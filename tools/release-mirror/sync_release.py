#!/usr/bin/env python3
"""Copy an official GitHub release to GitCode, publishing metadata last.

Git refs are synchronized by the preceding Actions ref-sync step. This tool never creates or changes
tags, deletes attachments or releases, or replaces a conflicting attachment. An edited GitHub title or
notes is copied only after the tag, the channel and every registered attachment verify.
API contracts: https://docs.gitcode.com/docs/apis/ (Release and Tag sections).
"""

from __future__ import annotations

import argparse
from collections.abc import Callable, Container
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

OWNER = "Harendotes-Tang"
REPO = "MentorRouletteRecorder"
GH = f"https://api.github.com/repos/{OWNER}/{REPO}"
GC = f"https://api.gitcode.com/api/v5/repos/{OWNER}/{REPO}"
TAG = re.compile(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")
PRERELEASE_TAG = re.compile(
    r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)-"
    r"([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)\Z")
SHA = re.compile(r"[0-9a-f]{40}\Z")
MAX_INSTALLER = 2 * 1024**3
MAX_OCR_COMPONENT = 160 * 1024**2
MAX_JSON = 2 * 1024**2
LEGACY_METADATA = "BUILD-METADATA.json"
POLICY_METADATA = "UPDATE-METADATA.json"
LAST_LEGACY = (1, 10, 1)
DOWNLOAD_TARGETS = ("all", "CN", "TC", "GLOBAL")
RELEASE_BUDGET_SECONDS = 5 * 60 * 60
UPLOAD_MINIMUM_SPEED = 4 * 1024
UPLOAD_TIMEOUT_SECONDS = 3 * 60 * 60
UPLOAD_PROGRESS_SECONDS = 30
CDN_HOST = "file-cdn.gitcode.com"
UPLOAD_HOST = "file-upload.gitcode.com"
UPLOAD_FILE_HOST = "file.gitcode.com"
UPLOAD_HEADERS = {"x-obs-meta-project-id", "x-obs-acl", "x-obs-callback", "content-type"}
# "<old commit> <new commit>" for every commit the 2026-12-04 history rewrite renamed. Trees did not
# change, so a package built from an old commit is a build of its new one; the formal 1.10.0 package
# names a30feacc while the tag now names 3d46bd12 (audit 2026-12-06, N3-1).
REWRITTEN_COMMITS = Path(__file__).resolve().parents[2] / "scripts" / "rewritten-commits.txt"
MAX_REWRITE_MAP = 256 * 1024


class MirrorError(Exception):
    """A sanitized diagnostic safe to print in public Actions logs."""


class Missing(MirrorError):
    """The requested public resource returned HTTP 404."""


class UploadInterrupted(MirrorError):
    """A native upload timed out; the remote file may already be registered."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise MirrorError(message)


def secure_url(url: str) -> urllib.parse.SplitResult:
    p = urllib.parse.urlsplit(url)
    require(p.scheme == "https" and p.hostname is not None and p.port in (None, 443)
            and not p.username and not p.password and not p.fragment,
            "Refused unsafe remote URL")
    return p


def upload_url_allowed(url: str) -> bool:
    p = secure_url(url)
    # The API returns a signed OBS upload URL; never send the API token there.
    return p.hostname in {UPLOAD_HOST, UPLOAD_FILE_HOST, CDN_HOST} or bool(
        re.fullmatch(r"[a-z0-9-]+\.obs\.[a-z0-9-]+\.myhuaweicloud\.com", p.hostname or ""))


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def curl_quote(value: str) -> str:
    """Quote one curl config value without permitting additional config lines."""
    require(all(ord(c) >= 32 and ord(c) != 127 for c in value), "Unsafe upload configuration value")
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def run_curl(argv, *, input, env, timeout, total_bytes):
    """Drain curl's private stderr; expose only validated numeric progress every 30s."""
    progress = [None]

    def read_progress(stream):
        line = ""
        for char in iter(lambda: stream.read(1), b""):
            char = char.decode("ascii", errors="replace")
            if char in "\r\n":
                fields = line.split()
                # curl versions vary in time width and omit unknown ETA columns.
                # Validate the complete row; never relay raw errors,
                # URLs, headers, or a line that merely contains a numeric prefix.
                if (9 <= len(fields) <= 12
                        and all(re.fullmatch(r"[0-9]+(?:\.[0-9]+)?[kMGTP]?", fields[i])
                                for i in (*range(8), len(fields) - 1))
                        and all(re.fullmatch(r"(?:(?:[0-9]+:)?[0-9]{2}:[0-9]{2}|--:--:--)", field)
                                for field in fields[8:-1])
                        and fields[4].isdigit() and 0 <= int(fields[4]) <= 100):
                    progress[0] = (int(fields[4]), fields[5], fields[7])
                line = ""
            elif len(line) < 512:
                line += char
            else:
                # Discard the complete overlong line, including numeric tails.
                line = "!" * 513

    started = time.monotonic()
    with subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, env=env) as process:
        reader = threading.Thread(target=read_progress, args=(process.stderr,), daemon=True)
        reader.start()
        try:
            process.stdin.write(input.encode("utf-8"))
            process.stdin.close()
            while True:
                remaining = timeout - (time.monotonic() - started)
                if remaining <= 0:
                    raise subprocess.TimeoutExpired(argv, timeout)
                try:
                    process.wait(timeout=min(UPLOAD_PROGRESS_SECONDS, remaining))
                    break
                except subprocess.TimeoutExpired:
                    elapsed = int(time.monotonic() - started)
                    latest = progress[0]
                    detail = "awaiting transfer progress"
                    if latest is not None:
                        percent, sent, speed = latest
                        detail = (f"uploaded={percent}%; approximate_bytes={sent}/{total_bytes}; "
                                  f"average_upload_bytes_per_second={speed}")
                        if percent == 100:
                            detail += "; awaiting server response"
                    print(f"Native upload progress: elapsed_seconds={elapsed}; {detail}", flush=True)
            return subprocess.CompletedProcess(argv, process.returncode, process.stdout.read(257).decode("utf-8", errors="replace"))
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()
            reader.join(timeout=2)


def upload_with_curl(url: str, headers: dict, path: Path, deadline: float) -> None:
    """PUT via native curl; credentials stay on stdin and only numeric metrics escape."""
    require(upload_url_allowed(url), "Refused upload storage host")
    require(set(headers) == UPLOAD_HEADERS and all(isinstance(v, str) and "\r" not in v
            and "\n" not in v for v in headers.values()), "Unexpected upload headers")
    total_bytes = path.stat().st_size
    require(0 < total_bytes <= MAX_INSTALLER, "Invalid upload size")
    remaining = min(UPLOAD_TIMEOUT_SECONDS, deadline - time.monotonic())
    require(remaining > 0, "Release mirror time budget exhausted")
    # Let curl emit its numeric timeout metrics before the parent hard deadline.
    transfer_seconds = max(remaining - 2.0, remaining / 2.0)
    # A single upload has its own hard cap. Keep a modest stall guard here:
    # deriving this from the full file size and remaining budget misclassifies
    # a healthy but slow storage route, and makes retries progressively stricter.
    # -q is first on argv, so a user curlrc cannot enable traces, netrc or redirects.
    # Signed URL/header values are never argv, persisted files, stdout or stderr.
    options = [
        ("url", url), ("upload-file", str(path.resolve())), ("request", "PUT"),
        ("proto", "=https"), ("max-redirs", "0"), ("max-time", f"{transfer_seconds:.6f}"),
        ("connect-timeout", str(min(60, remaining))), ("speed-limit", str(UPLOAD_MINIMUM_SPEED)), ("speed-time", "120"),
        ("expect100-timeout", "1"), ("output", os.devnull), ("max-filesize", str(MAX_JSON)),
        ("user-agent", "MentorRecorder-Release-Mirror"),
        ("write-out", "%{http_code}|%{size_upload}|%{speed_upload}|%{time_total}"),
    ]
    config = "progress-meter\nfail\nno-location\nno-netrc\ngloboff\nhttp1.1\n"
    config += "\n".join(key + " = " + curl_quote(value) for key, value in options) + "\n"
    config += "\n".join("header = " + curl_quote(key + ": " + value)
                        for key, value in headers.items()) + "\n"
    env = {key: value for key, value in os.environ.items()
           if "TOKEN" not in key.upper() and not key.upper().startswith(("GIT_", "CURL_"))
           and key.upper() != "SSLKEYLOGFILE"}
    print("Uploading to verified storage host: " + secure_url(url).hostname, flush=True)
    try:
        result = run_curl(["curl", "-q", "--config", "-"], input=config,
                          env=env, timeout=remaining, total_bytes=total_bytes)
    except subprocess.TimeoutExpired:
        raise UploadInterrupted("Native upload exceeded single-transfer or release time budget") from None
    except OSError:
        raise MirrorError("Native upload could not start; curl is required") from None
    # Never relay curl errors: they can contain the signed URL or callback headers.
    metrics = re.fullmatch(r"([0-9]{3})\|([0-9]+)\|([0-9]+(?:\.[0-9]+)?)\|([0-9]+(?:\.[0-9]+)?)",
                           result.stdout) if len(result.stdout) <= 256 else None
    require(metrics is not None, "Native upload returned invalid diagnostics")
    code, count = int(metrics[1]), int(metrics[2])
    print(f"Native upload metrics: HTTP {code}; bytes={count}/{total_bytes}; "
          f"average_bytes_per_second={metrics[3]}; seconds={metrics[4]}", flush=True)
    if result.returncode == 28:
        raise UploadInterrupted(f"Native upload timed out (HTTP {code})")
    require(result.returncode == 0 and 200 <= code < 300 and count == total_bytes,
            f"Native upload failed (exit {result.returncode}, HTTP {code})")
    require(time.monotonic() < deadline, "Release mirror time budget exhausted")


class Http:
    """Bounded HTTP with explicit redirect policy and no cookie jar."""

    def __init__(self, gitcode_token: str, github_token: str = "") -> None:
        self.gc_token = gitcode_token
        self.gh_token = github_token
        self.opener = urllib.request.build_opener(NoRedirect())
        self.deadline = time.monotonic() + RELEASE_BUDGET_SECONDS

    def open(self, url, *, method="GET", data=None, headers=None, auth=False,
             redirects=()):
        initial = secure_url(url)
        request_headers = {"User-Agent": "MentorRecorder-Release-Mirror", **(headers or {})}
        if auth:
            if url.startswith(GC + "/"):
                require(bool(self.gc_token), "GITCODE_MIRROR_TOKEN is required")
                request_headers["PRIVATE-TOKEN"] = self.gc_token
            elif url.startswith(GH + "/") and self.gh_token:
                request_headers["Authorization"] = "Bearer " + self.gh_token
            else:
                require(url.startswith(GH + "/"), "Refused credential destination")
        for attempt in range(4):
            remaining = self.deadline - time.monotonic()
            require(remaining > 0, "Release mirror time budget exhausted")
            request = urllib.request.Request(url, data=data, headers=request_headers, method=method)
            try:
                return self.opener.open(request, timeout=min(60, remaining))
            except urllib.error.HTTPError as error:
                status = error.code
                location = error.headers.get("Location")
                error.close()
                if status in (301, 302, 303, 307, 308) and location and method == "GET" and not auth:
                    target = urllib.parse.urljoin(url, location)
                    p = secure_url(target)
                    require(attempt < 3 and p.hostname in redirects and p.hostname != initial.hostname,
                            "Refused download redirect")
                    url = target
                    continue
                if status == 404:
                    raise Missing("Remote resource not found (HTTP 404)") from None
                raise MirrorError(f"Remote request failed (HTTP {status})") from None
            except (urllib.error.URLError, TimeoutError, OSError):
                raise MirrorError("Remote request failed; check connectivity or retry later") from None
        raise MirrorError("Too many redirects")

    def read(self, response, limit: int, output=None) -> tuple[int, str, bytes]:
        count, digest, chunks = 0, hashlib.sha256(), []
        length = response.headers.get("Content-Length")
        if length is not None:
            require(length.isdigit() and int(length) <= limit, "Remote content exceeds size limit")
        while True:
            require(time.monotonic() < self.deadline, "Release mirror time budget exhausted")
            # HTTPResponse.read(size) waits to fill size under a slow trickle. read1
            # returns after one underlying read so the deadline is checked per chunk.
            block = response.read1(min(1024**2, limit - count + 1))
            require(time.monotonic() < self.deadline, "Release mirror time budget exhausted")
            if not block:
                break
            count += len(block)
            require(count <= limit, "Remote content exceeds size limit")
            digest.update(block)
            if output:
                output.write(block)
            else:
                chunks.append(block)
        require(length is None or count == int(length), "Truncated remote content")
        return count, digest.hexdigest(), b"".join(chunks)

    def api(self, url, *, auth=False, method="GET", payload=None):
        require(url.startswith(GH + "/") or url.startswith(GC + "/"), "Refused API destination")
        data = None if payload is None else json.dumps(payload).encode("utf-8")
        with self.open(url, auth=auth, method=method, data=data,
                       headers={"Accept": "application/json", "Content-Type": "application/json"}) as response:
            _, _, body = self.read(response, MAX_JSON)
        return json.loads(body)

    def download(self, url, path, limit, hosts):
        with self.open(url, redirects=hosts) as response, path.open("wb") as output:
            size, digest, _ = self.read(response, limit, output)
        return size, digest


def is_prerelease(tag: str) -> bool:
    require(isinstance(tag, str), "Invalid release tag")
    if TAG.fullmatch(tag):
        return False
    match = PRERELEASE_TAG.fullmatch(tag)
    require(match is not None and all(not part.isdigit() or part == "0" or not part.startswith("0")
                                    for part in match[4].split(".")), "Invalid release tag")
    return True


def stable_version(value: str) -> tuple[int, int, int]:
    """Only stable versions that name a canonical tag and fit the Collector's parser."""
    require(isinstance(value, str) and TAG.fullmatch("v" + value) is not None
            and all(len(part) <= 6 for part in value.split(".")), "Invalid stable release version")
    major, minor, patch = value.split(".")
    return int(major), int(minor), int(patch)


def ocr_component_name(tag: str) -> str:
    return f"MentorRecorder-{tag[1:]}-ocr-win-x64.zip"


def artifact_names(tag: str, available: Container[str] = ()) -> tuple[str, ...]:
    prerelease = is_prerelease(tag)
    exe = f"MentorRecorder-{tag[1:]}-setup.exe"
    names = (exe, exe + ".sha256")
    if prerelease:
        portable = f"MentorRecorder-{tag[1:]}-win-x64.zip"
        names += (portable, portable + ".sha256")
    # Historical releases bundled OCR. When either detached file appears, require
    # the exact pair and verify both before making a formal release visible.
    component = ocr_component_name(tag)
    pair = (component, component + ".sha256")
    if any(name in available for name in pair):
        require(all(name in available for name in pair), "Source OCR component attachments incomplete")
        names += pair
    if prerelease:
        return names
    # A client that only knows the old name must not see a regional release as universal.
    if stable_version(tag[1:]) <= LAST_LEGACY:
        return names + (LEGACY_METADATA,)
    return names + (POLICY_METADATA, LEGACY_METADATA)


def publication_names(names: tuple[str, ...], installer_only: bool) -> tuple[str, ...]:
    # An installer backfill still needs its OCR component but must not advertise
    # a superseded update policy.
    if installer_only:
        return tuple(name for name in names if name not in (POLICY_METADATA, LEGACY_METADATA))
    return names


def asset_map(release: dict) -> dict:
    result = {}
    require(isinstance(release.get("assets"), list), "Release assets are missing")
    for asset in release["assets"]:
        require(isinstance(asset, dict) and isinstance(asset.get("name"), str), "Invalid release asset")
        # GitCode also lists generated source archives; they are not release attachments.
        if asset.get("type") == "source":
            continue
        name = asset["name"]
        require(name not in result, "Duplicate release asset name")
        result[name] = asset
    if POLICY_METADATA in result and not release.get("prerelease"):
        # A new client prefers this name. An unverified extra on a historical tag
        # would silently override the only file that tag was supposed to publish.
        require(POLICY_METADATA in artifact_names(release.get("tag_name")),
                "Unexpected update policy on a legacy release")
    return result


def tag_commit(http: Http, tag: str) -> str:
    obj = http.api(GH + "/git/ref/tags/" + tag, auth=True)["object"]
    for _ in range(5):
        require(bool(SHA.fullmatch(obj.get("sha", ""))), "Invalid source tag SHA")
        if obj.get("type") == "commit":
            return obj["sha"]
        require(obj.get("type") == "tag", "Source tag does not identify a commit")
        obj = http.api(GH + "/git/tags/" + obj["sha"], auth=True)["object"]
    raise MirrorError("Source tag nesting exceeds limit")


def verify_mirror_tag(http: Http, tag: str, commit: str) -> None:
    for page in range(1, 11):
        tags = http.api(GC + f"/tags?per_page=100&page={page}")
        require(isinstance(tags, list), "Invalid mirror tag listing")
        for item in tags:
            if item.get("name") == tag:
                require(item.get("commit", {}).get("sha") == commit,
                        "Mirror tag differs from GitHub; rerun repository synchronization")
                return
        if len(tags) < 100:
            break
    raise MirrorError("Mirror tag not found; rerun repository synchronization")


def download_url(host: str, tag: str, name: str) -> str:
    return f"https://{host}/{OWNER}/{REPO}/releases/download/{tag}/{name}"


def rewritten_commits(path: Path = REWRITTEN_COMMITS) -> dict[str, str]:
    """Old commit -> the commit that now holds its tree; a missing map renames nothing."""
    try:
        with path.open("rb") as stream:
            data = stream.read(MAX_REWRITE_MAP + 1)
    except FileNotFoundError:
        return {}
    except OSError:
        raise MirrorError("Commit rewrite map could not be read") from None
    require(len(data) <= MAX_REWRITE_MAP, "Commit rewrite map exceeds size limit")
    try:
        lines = data.decode("ascii").splitlines()
    except UnicodeDecodeError:
        raise MirrorError("Invalid commit rewrite map") from None
    result = {}
    for line in (raw.strip() for raw in lines):
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        require(len(fields) == 2 and all(SHA.fullmatch(field) for field in fields)
                and fields[0] not in result, "Invalid commit rewrite map")
        result[fields[0]] = fields[1]
    return result


def read_metadata(path: Path) -> dict:
    def unique_fields(pairs):
        fields = dict(pairs)
        require(len(fields) == len(pairs), "Duplicate release metadata field")
        return fields

    try:
        doc = json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_fields)
    except (ValueError, RecursionError):
        raise MirrorError("Invalid release metadata") from None
    require(isinstance(doc, dict), "Invalid release metadata")
    return doc


def validate_channels(doc: dict, paths: dict[str, Path]) -> None:
    """Match UpdatePolicy.IsValidFor and the packager's legacy projection before uploading either."""
    policy = doc.get("update_policy")
    require(isinstance(policy, dict) and set(policy) == {*DOWNLOAD_TARGETS, "security"},
            "Missing or malformed update policy")
    latest = stable_version(doc["version"])
    baseline = stable_version(policy["all"])
    targets = [stable_version(policy[region]) for region in DOWNLOAD_TARGETS if region != "all"]
    require(LAST_LEGACY < baseline <= min(targets) and max(targets) == latest
            and (policy["security"] is None or stable_version(policy["security"]) <= baseline),
            "Invalid regional or security target")
    if latest == baseline:
        require(paths[LEGACY_METADATA].read_bytes() == paths[POLICY_METADATA].read_bytes(),
                "Universal release metadata differs across channels")
    else:
        require(read_metadata(paths[LEGACY_METADATA]) == {"version": policy["all"]},
                "Legacy metadata must contain only the universal version")


def validate_source(tag: str, commit: str, paths: dict[str, Path], hashes: dict,
                    rewritten: dict[str, str] | None = None) -> dict | None:
    """Return this release's validated policy, absent on legacy releases and prereleases."""
    names = artifact_names(tag, paths)
    for checksum in names:
        if not checksum.endswith(".sha256"):
            continue
        binary = checksum.removesuffix(".sha256")
        line = paths[checksum].read_text(encoding="utf-8-sig").strip()
        match = re.fullmatch(r"([0-9a-fA-F]{64})[ \t]+\*?" + re.escape(binary), line)
        require(match is not None and match[1].lower() == hashes[binary][1], "Source binary checksum mismatch")
    prerelease = is_prerelease(tag)
    if prerelease and LEGACY_METADATA not in paths:
        return None
    metadata = POLICY_METADATA if POLICY_METADATA in names else LEGACY_METADATA
    doc = read_metadata(paths[metadata])
    if "ocr_component" in doc:
        require(doc["ocr_component"] == ocr_component_name(tag) and doc["ocr_component"] in names,
                "Source OCR component does not match release metadata")
    if prerelease:
        return None
    source = doc.get("source_commit")
    # A package built before the history rewrite names the old commit of the tag's tree. Only a
    # commit the committed rewrite map names is translated; any other difference still fails.
    if source != commit and isinstance(source, str):
        source = (rewritten_commits() if rewritten is None else rewritten).get(source, source)
    require(doc.get("product") == "MentorRecorder" and doc.get("version") == tag[1:]
            and doc.get("prerelease") is False and source == commit
            and doc.get("source_worktree_dirty") is False
            and doc.get("public_distribution_ready") is True,
            "Source build metadata is not a clean distributable build of the release tag")
    if metadata == POLICY_METADATA:
        validate_channels(doc, paths)
        return doc["update_policy"]
    return None


def validate_dependency(parent: dict, version: str, prior: dict | None) -> None:
    """Reject a rollback, or an installer used outside its originally published scope."""
    require(prior is not None, "Missing referenced update policy")
    for key, earlier in prior.items():
        offered = parent[key]
        if earlier is not None:
            require(offered is not None and stable_version(offered) >= stable_version(earlier),
                    "Update target regresses: " + key)
        if offered == version:
            require(earlier == version, "Referenced release does not cover target: " + key)


def notes_equal(source: str, mirror) -> bool:
    """GitCode normalizes newlines; preserve all text, whitespace and final newlines."""
    if not isinstance(mirror, str):
        return False
    return source.replace("\r\n", "\n").replace("\r", "\n") == mirror.replace("\r\n", "\n").replace("\r", "\n")


class RemoteMirror:
    def __init__(self, http: Http, tag: str, directory: Path):
        self.http, self.tag, self.directory = http, tag, directory

    def release(self):
        try:
            return self.http.api(GC + "/releases/tags/" + self.tag)
        except Missing:
            return None

    def create(self, source, commit):
        if source["prerelease"]:
            status = "pre"
        else:
            # Historical formal releases and prereleases must not replace latest.
            latest = self.http.api(GH + "/releases/latest", auth=True)
            require(isinstance(latest, dict) and latest.get("draft") is False
                    and latest.get("prerelease") is False and isinstance(latest.get("tag_name"), str)
                    and not is_prerelease(latest["tag_name"]),
                    "Cannot establish the current formal GitHub release")
            status = "latest" if self.tag == latest["tag_name"] else "none"
        # Recheck immediately before POST: no tool-driven creation of missing tags.
        verify_mirror_tag(self.http, self.tag, commit)
        self.http.api(GC + "/releases", auth=True, method="POST", payload={
            "tag_name": self.tag, "name": source["name"], "body": source["body"],
            "target_commitish": commit, "release_status": status})

    def update(self, source, commit):
        """Copy an edited GitHub title and notes; nothing else about the release changes."""
        verify_mirror_tag(self.http, self.tag, commit)
        self.http.api(GC + "/releases/" + self.tag, auth=True, method="PATCH",
                      payload={"name": source["name"], "body": source["body"]})

    def verify(self, name, expected):
        path = self.directory / ("mirror-" + name)
        actual = self.http.download(download_url("gitcode.com", self.tag, name), path,
                                    expected[0], {CDN_HOST})
        require(actual == expected, "Mirror asset content conflicts with GitHub: " + name)

    def verify_release(self, source, *, installer_only=False):
        current = self.release()
        validate_mirror_identity(current, source)
        assets = asset_map(current)
        names = artifact_names(self.tag, asset_map(source))
        require(all(name in assets for name in publication_names(names, installer_only)),
                "Mirror release is missing required attachments")

    def upload(self, name, path):
        response = self.http.api(GC + "/releases/" + self.tag + "/upload_url?" +
                                 urllib.parse.urlencode({"file_name": name}), auth=True)
        require(upload_url_allowed(response["url"]), "Refused upload storage host")
        headers = {key.lower(): value for key, value in response["headers"].items()}
        upload_with_curl(response["url"], headers, path, self.http.deadline)


def validate_mirror_release(existing, source):
    """Tag and channel must match; the title and notes may still predate a GitHub edit."""
    require(isinstance(existing, dict) and existing.get("tag_name") == source["tag_name"]
            and existing.get("draft", False) is False
            and existing.get("prerelease") is source["prerelease"]
            and (not source["prerelease"] or existing.get("release_status") == "pre"),
            "Existing mirror release identity conflicts with GitHub")


def text_current(existing, source) -> bool:
    return existing.get("name") == source["name"] and notes_equal(source["body"], existing.get("body"))


def validate_mirror_identity(existing, source):
    validate_mirror_release(existing, source)
    require(text_current(existing, source), "Existing mirror release identity or notes conflict with GitHub")


def publish(mirror, source: dict, commit: str, paths: dict, hashes: dict,
            *, check_targets: Callable[[], None] | None = None, installer_only: bool = False) -> None:
    """Validate every preexisting asset before mutating; commit metadata last."""
    names = artifact_names(source["tag_name"], paths)
    existing = mirror.release()
    assets = {}
    if existing is not None:
        validate_mirror_release(existing, source)
        assets = asset_map(existing)
        if not source["prerelease"]:
            # Either metadata file can make a release visible. A retry may fill in only the
            # final compatibility file after the policy-aware file has been verified.
            for i, name in enumerate(names):
                if name in (POLICY_METADATA, LEGACY_METADATA) and name in assets:
                    require(all(n in assets for n in names[:i]),
                            "Existing completion metadata has missing attachments; refusing repair in place")
        for name in names:
            if name in assets:
                mirror.verify(name, hashes[name])
    if check_targets:
        check_targets()
    if existing is not None:
        if not text_current(existing, source):
            # The GitHub title or notes were edited after mirroring. Every registered
            # attachment matched, so only the text follows; missing attachments come next.
            mirror.update(source, commit)
    else:
        mirror.create(source, commit)
    for name in publication_names(names, installer_only):
        if name not in assets:
            try:
                mirror.upload(name, paths[name])
            except UploadInterrupted:
                if not source["prerelease"]:
                    raise
                # A lost response can follow a completed PUT. Reconcile every
                # registered original before requesting one fresh upload URL.
                current = mirror.release()
                validate_mirror_identity(current, source)
                assets = asset_map(current)
                for registered in names:
                    if registered in assets:
                        mirror.verify(registered, hashes[registered])
                if name in assets:
                    continue
                print("Retrying interrupted prerelease upload with a fresh upload address", flush=True)
                mirror.upload(name, paths[name])
            mirror.verify(name, hashes[name])


def published_tag(source: object, tag: str | None) -> str:
    require(isinstance(source, dict) and source.get("draft") is False
            and type(source.get("prerelease")) is bool,
            "Only published releases can be mirrored")
    require(tag is None or source.get("tag_name") == tag, "Source release tag differs from request")
    tag = source.get("tag_name")
    require(source["prerelease"] == is_prerelease(tag), "Release identity disagrees with tag")
    return tag


def synchronize(http: Http, tag: str | None, directory: Path,
                *, checked_targets: dict[str, dict] | None = None,
                parent: dict | None = None) -> str:
    if tag is not None:
        artifact_names(tag)
    source = http.api(GH + ("/releases/tags/" + tag if tag else "/releases/latest"), auth=True)
    tag = published_tag(source, tag)
    require(isinstance(source.get("name"), str) and isinstance(source.get("body"), str), "Missing release notes")
    assets = asset_map(source)
    names = artifact_names(tag, assets)
    # A prerelease may declare detached OCR before either file is uploaded.
    # Check that declaration with its GitHub digest, but keep it out of the
    # publication list returned by artifact_names() for prereleases.
    if source["prerelease"] and LEGACY_METADATA in assets:
        names = (LEGACY_METADATA, *names)
    require(all(n in assets for n in names), "Source release assets incomplete; retry after publishing finishes")
    # GitHub's digest is the only check that does not come from the same download as the assets
    # (the .sha256 files and release metadata do), so a release without one is not mirrored,
    # formal or prerelease (review 2026-12-14, item 58).
    require(all(isinstance(assets[n].get("digest"), str)
                and re.fullmatch(r"sha256:[0-9a-f]{64}", assets[n]["digest"]) for n in names),
            "Source asset digest missing or invalid")
    commit = tag_commit(http, tag)
    verify_mirror_tag(http, tag, commit)
    paths, hashes = {}, {}
    for name in names:
        if name.endswith(".sha256"):
            limit = 1024
        elif name in (POLICY_METADATA, LEGACY_METADATA):
            limit = 16 * 1024
        elif name == ocr_component_name(tag):
            limit = MAX_OCR_COMPONENT
        else:
            limit = MAX_INSTALLER
        asset = assets[name]
        require(type(asset.get("size")) is int and 0 < asset["size"] <= limit,
                "Invalid source asset size")
        path = directory / name
        paths[name] = path
        hashes[name] = http.download(download_url("github.com", tag, name), path, limit,
                                     {"release-assets.githubusercontent.com", "objects.githubusercontent.com"})
        require(hashes[name][0] == asset["size"], "Source asset size changed during download")
        require(asset["digest"] == "sha256:" + hashes[name][1], "GitHub asset digest mismatch")
    policy = validate_source(tag, commit, paths, hashes)
    if parent is not None:
        validate_dependency(parent, tag[1:], policy)
    checked = checked_targets if checked_targets is not None else {}

    # Only the current publication determines which installers must be available.
    # An older regional release can refer to a withdrawn, now superseded target.
    # Supply its installer without advertising that obsolete policy in the listing.
    targets = {policy[key] for key in DOWNLOAD_TARGETS} - {tag[1:]} if policy else set()
    installer_only = parent is not None and any("v" + version not in checked for version in targets)

    def check_targets() -> None:
        # Check even on scheduled retries. Processing oldest first lets us validate
        # the direct dependencies of a historical policy before advertising it.
        for version in sorted(targets, key=stable_version):
            target = "v" + version
            try:
                if parent is not None:
                    validate_dependency(policy, version, checked[target])
                    continue
                with tempfile.TemporaryDirectory(dir=directory) as scratch:
                    synchronize(http, target, Path(scratch), checked_targets=checked, parent=policy)
            except MirrorError as error:
                raise MirrorError(f"Referenced installer {target}: {error}") from error

    mirror = RemoteMirror(http, tag, directory)
    publish(mirror, source, commit, paths, hashes, installer_only=installer_only,
            check_targets=check_targets if targets and not installer_only else None)
    if installer_only:
        mirror.verify_release(source, installer_only=True)
    else:
        mirror.verify_release(source)
    if policy:
        checked[tag] = policy
    return tag


def withdrawn_formal_releases(http: Http) -> list[str]:
    """Formal GitCode releases without a matching published formal GitHub release; reported, never deleted."""
    # The same listing the Collector's GitCode update fallback reads.
    releases = http.api(GC + "/releases?page=1&per_page=20")
    require(isinstance(releases, list) and len(releases) <= 20
            and all(isinstance(release, dict) for release in releases), "Invalid mirror release listing")
    withdrawn = []
    for release in releases:
        tag = release.get("tag_name")
        # Like the Collector, an absent draft/prerelease flag counts as formal. Only
        # formal version tags are offered as updates, and only they enter a URL.
        if (not isinstance(tag, str) or not TAG.fullmatch(tag)
                or any(release.get(key, False) is not False for key in ("draft", "prerelease"))):
            continue
        try:
            source = http.api(GH + "/releases/tags/" + tag, auth=True)
        except Missing:
            withdrawn.append(tag)
            continue
        try:
            published_tag(source, tag)
        except MirrorError:
            withdrawn.append(tag)
    return withdrawn


def catch_up(http: Http, directory: Path) -> list[str]:
    """Bounded catch-up for the two channels and the withdrawal report; none starves another."""
    total_deadline = getattr(http, "deadline", None)
    tags = []
    failures = []
    for channel in ("formal", "prerelease", "withdrawal"):
        if total_deadline is not None:
            # Discovery is a small JSON request, not an artifact transfer. A
            # slow stream must leave time for the other channel and uploads.
            http.deadline = min(total_deadline, time.monotonic() + 60)
        try:
            if channel == "formal":
                latest = http.api(GH + "/releases/latest", auth=True)
                require(isinstance(latest, dict) and latest.get("draft") is False
                        and latest.get("prerelease") is False and not is_prerelease(latest.get("tag_name")),
                        "Cannot establish the latest formal release")
                tags.append(latest["tag_name"])
            elif channel == "withdrawal":
                # A withdrawn formal release can stay on GitCode, where the Collector would
                # still offer it. Removing it there is the maintainer's decision.
                for tag in withdrawn_formal_releases(http):
                    failures.append(tag + ": no matching formal release on GitHub but still published on GitCode;"
                                    " review the GitCode release manually")
            else:
                releases = http.api(GH + "/releases?per_page=20&page=1", auth=True)
                require(isinstance(releases, list) and len(releases) <= 20, "Invalid bounded source release listing")
                candidates = []
                for release in releases:
                    require(isinstance(release, dict), "Invalid source release")
                    if release.get("draft") is False and release.get("prerelease") is True:
                        require(is_prerelease(release.get("tag_name")), "Prerelease tag identity mismatch")
                        published = datetime.fromisoformat(release["published_at"])
                        require(published.tzinfo is not None, "Source publication time has no timezone")
                        candidates.append((published, release["tag_name"]))
                if candidates:
                    tags.append(max(candidates)[1])
        except MirrorError as error:
            failures.append(channel + ": " + str(error))
        except Exception:
            # Do not expose raw parsing/transport errors or skip the other channel.
            failures.append(channel + ": invalid response, interrupted transfer, or local I/O error")
        finally:
            if total_deadline is not None:
                http.deadline = total_deadline
    for index, tag in enumerate(tags):
        if total_deadline is not None:
            now = time.monotonic()
            http.deadline = now + max(0, total_deadline - now) / (len(tags) - index)
        try:
            synchronize(http, tag, directory)
            print("Verified complete GitCode mirror: " + tag, flush=True)
        except MirrorError as error:
            failures.append(tag + ": " + str(error))
        except Exception:
            failures.append(tag + ": invalid response, interrupted transfer, or local I/O error")
        finally:
            if total_deadline is not None:
                http.deadline = total_deadline
    require(not failures, "; ".join(failures))
    return tags


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", default=None, help="Published tag; omitted catches up latest formal and prerelease")
    args = parser.parse_args()
    try:
        token = os.environ.get("GITCODE_MIRROR_TOKEN", "")
        require(bool(token), "Configure the repository Actions secret GITCODE_MIRROR_TOKEN first")
        with tempfile.TemporaryDirectory(prefix="mentor-release-mirror-") as directory:
            http = Http(token, os.environ.get("GITHUB_TOKEN", ""))
            if args.tag:
                tag = synchronize(http, args.tag, Path(directory))
                print(f"Verified complete GitCode mirror: {tag}")
            else:
                catch_up(http, Path(directory))
        return 0
    except MirrorError as error:
        print("Release mirror failed: " + str(error), file=sys.stderr)
    except Exception:
        # HTTP/JSON/OS exceptions may contain signed URLs or response bodies. Never dump them.
        print("Release mirror failed: invalid response, interrupted transfer, or local I/O error", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
