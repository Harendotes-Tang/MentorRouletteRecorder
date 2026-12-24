#!/usr/bin/env python3
"""Validate and publish public reminder and macro submissions, and their authors' withdrawals,
from the trusted main checkout."""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys
import time
import unicodedata

if Path(__file__).parent.name == "community":
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from community_classification import MARKER, classify, labels
from workflow_checkout import require_checkout

ROOT = Path("community/v1")
INDEX = ROOT / "index.json"
SNAPSHOT = ROOT / "snapshot.json"
LEDGER = ROOT / "submissions.json"
# The 👍 count of each live entry, read by the app beside the snapshot (likes()). Not part of the
# snapshot or its hash: counts change without a new generation.
LIKES = ROOT / "likes.json"
# Like comments posted in one run at most; the rest follow on the next runs.
MAX_LIKE_POSTS = 20
LIKE_HEADER = re.compile(r"<!-- mr-community-like:([0-9a-f-]{36}) -->")
LIKE_NODE = re.compile(r"[A-Za-z0-9_=-]{1,100}")
RESULT_LABELS = {"published": "community-published", "failed": "community-failed",
                 "conflict": "community-classification", "duplicate": "community-duplicate",
                 "withdrawn": "community-withdrawn"}
# The JSON block of an Issue in which an author withdraws published entries, instead of a submission.
WITHDRAWAL = {"schema_version", "withdraw"}
# Added beside the result label while a published item reads like one already in the library.
SIMILAR_LABEL = "community-similar"
SIMILAR_HEADING = "Published, and reads like entries already in the library (a maintainer may review):"
FIELDS = {"schema_version", "id", "type", "content_id", "region", "language", "title", "body",
          "boss", "phase", "role", "tags", "game_version", "links", "source"}
PUBLIC_FIELDS = FIELDS | {"author", "license", "revision", "updated_at", "status", "issue"}
ID = re.compile(r"(?!00000000-0000-0000-0000-000000000000$)[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}")
LOGIN = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9-]{0,38}")
HEX = re.compile(r"[a-f0-9]{40}")
LICENSES = {"CC-BY-4.0", "CC-BY-SA-4.0"}
MAX_BYTES = 1_250_000
MAX_ISSUE = 30_000
MAX_ENTRIES = 400
# MAX_ENTRIES is what the app accepts in one snapshot, withdrawn entries included. Live entries
# have their own, lower capacity so that withdrawn ones never take a submission's place; the
# sweep removes a withdrawn entry WITHDRAWN_RETENTION after its withdrawal (purge_withdrawn), and a
# maintainer can remove one earlier (--status removed).
MAX_LIVE_ENTRIES = 350
# One account cannot fill the library: at most this many of its entries are live at a time, and
# at most this many of its Issues publish something on one day (by the Issue's update date).
MAX_ACCOUNT_ENTRIES = 40
MAX_ACCOUNT_DAILY = 5
DAILY_LIMIT = "daily-limit"
# Old ledgers stored only the displayed sentence, without a reason code.
LEGACY_DAILY_LIMIT = re.compile(r"This account has published [0-9]+ submissions today\. Edit this Issue again tomorrow\.")
# Withdrawn entries stay in the snapshot for WITHDRAWN_RETENTION. Since authors withdraw their
# own, publishing and withdrawing in turn could fill the snapshot for everyone meanwhile; an
# account's entries of any status are held to this many.
MAX_ACCOUNT_STORED = 60
# How long a withdrawn entry stays in the snapshot, marked withdrawn, so that copies already
# imported learn it was withdrawn; the sweep then deletes it as a maintainer's removal would.
WITHDRAWN_RETENTION = dt.timedelta(days=30)
MAX_BATCH = 20
# Two bodies at least this alike are reported to the maintainer; the app folds them together.
# The app computes the same number (src/Desktop/qml/dialogs/DutyCommunityMatch.js).
SIMILAR = 0.9
SOUND = re.compile(r"<se\.[0-9]+>", re.IGNORECASE | re.ASCII)
# Spelled out so that Python and the app's JavaScript (whose \s differs) drop the same characters.
SPACE = re.compile("[\t\n\x0b\x0c\r \x1c-\x1f\x85\xa0  - \u2028\u2029  　\ufeff]+")
TRAILING_SPACE = re.compile(SPACE.pattern + "$")
# Refused in every text field: bidirectional controls, which reorder what a reader sees, and the
# line and paragraph separators, which break a line where the line rules do not count one.
# Single-line fields also refuse the invisible characters. The app checks the same characters
# (src/Collector/Community/CommunityContent.cs, tests/Fixtures/shared-calibration/community-text-vectors.json).
REFUSED = "\u202a\u202b\u202c\u202d\u202e\u2066\u2067\u2068\u2069\u2028\u2029"
INVISIBLE = "\u200b\u200c\u200d\u2060\ufeff"


class Invalid(ValueError):
    """An explanation safe to publish, with no submitted text."""


def encode(value):
    return (json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")


def decode(raw):
    def unique(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise Invalid("Duplicate JSON field.")
        return result

    def depth(value, remaining):
        if remaining < 0:
            raise Invalid("JSON nesting limit exceeded.")
        children = value.values() if isinstance(value, dict) else value if isinstance(value, list) else ()
        for child in children:
            depth(child, remaining - 1)

    try:
        value = json.loads(raw, object_pairs_hook=unique, parse_constant=lambda _: None)
        depth(value, 12)
        return value
    except (UnicodeError, ValueError, RecursionError) as error:
        raise Invalid("Invalid JSON data.") from error


def text(value, maximum, multiline=False, legacy=False):
    """legacy: the rule before REFUSED and INVISIBLE were refused, for entries already published."""
    if not isinstance(value, str):
        return False
    try:
        if len(value.encode("utf-16-le")) // 2 > maximum:
            return False
    except UnicodeEncodeError:
        return False
    normalized = value.replace("\r\n", "\n") if multiline else value
    refused = "" if legacy else REFUSED if multiline else REFUSED + INVISIBLE
    return all((unicodedata.category(char) != "Cc" or (multiline and char in "\n\t")) and char not in refused
               for char in normalized)


def integer(value, low, high=2_147_483_647):
    return type(value) is int and low <= value <= high


def values(value, maximum, predicate):
    return isinstance(value, list) and len(value) <= maximum and all(predicate(x) for x in value) and len(set(value)) == len(value)


def validate(item, published=False, legacy=False):
    """legacy checks an entry with the rule it was published under: REFUSED and INVISIBLE are
    refused only in items an Issue adds or changes, never in entries already in the library."""
    fields = PUBLIC_FIELDS if published else FIELDS
    if not isinstance(item, dict) or set(item) != fields or not integer(item["schema_version"], 1, 1):
        raise Invalid("Unexpected content fields or schema version.")
    if not isinstance(item["id"], str) or ID.fullmatch(item["id"]) is None:
        raise Invalid("Invalid stable content ID.")
    if item["type"] not in ("reminder", "macro") or item["region"] not in ("ALL", "CN", "GLOBAL", "TC") or \
            item["language"] not in ("zh-Hans", "zh-Hant", "en", "ja") or not integer(item["content_id"], 0, 65535):
        raise Invalid("Invalid type, region, language, or duty ID.")
    if not text(item["title"], 120, legacy=legacy) or not item["title"].strip() or \
            not text(item["body"], 1600, True, legacy) or not item["body"].strip():
        raise Invalid("Title or body is empty, invalid, or too long.")
    if not text(item["source"], 240, legacy=legacy) or \
            any(not text(item[key], 80, legacy=legacy) for key in ("role", "boss", "phase", "game_version")):
        raise Invalid("Invalid metadata or source.")
    if not values(item["tags"], 10, lambda tag: text(tag, 40, legacy=legacy) and bool(tag)) or not values(
            item["links"], 10, lambda link: text(link, 36) and ID.fullmatch(link) and link != item["id"]):
        raise Invalid("Invalid tags or links.")
    if item["type"] == "macro":
        lines = item["body"].replace("\r\n", "\n").split("\n")
        if len(lines) > 15 or any(len(line.encode("utf-8")) > 180 for line in lines):
            raise Invalid("A macro supports 15 lines with up to 180 UTF-8 bytes per line.")
    if published:
        author = item["author"]
        if not isinstance(author, dict) or set(author) != {"id", "login"} or \
                not integer(author["id"], 1, 2**63-1) or not isinstance(author["login"], str) or \
                not LOGIN.fullmatch(author["login"]) or item["license"] not in ("CC-BY-4.0", "CC-BY-SA-4.0") or \
                not integer(item["revision"], 1) or not integer(item["issue"], 1) or \
                item["status"] not in ("community", "verified", "outdated", "withdrawn"):
            raise Invalid("Invalid published metadata.")
        try:
            dt.datetime.strptime(item["updated_at"], "%Y-%m-%dT%H:%M:%SZ")
        except (ValueError, TypeError) as error:
            raise Invalid("Invalid publication date.") from error


def validate_links(entries):
    for item in entries.values():
        for link in item["links"]:
            target = entries.get(link)
            if target is None or target["type"] == item["type"]:
                raise Invalid("Links must refer to published items of the other content type.")


def exact_text(body):
    """The body as the game runs it: line breaks unified, spaces at line ends and blank lines
    at either end dropped. Two items of one type with the same exact text are the same item."""
    lines = [TRAILING_SPACE.sub("", line) for line in body.replace("\r\n", "\n").replace("\r", "\n").split("\n")]
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    return "\n".join(lines)


def loose_text(body):
    """What a reader compares: NFKC (full- and half-width and other compatibility forms folded),
    sound cues and all spacing dropped, lower case with the Greek final sigma as plain sigma."""
    return SPACE.sub("", SOUND.sub("", unicodedata.normalize("NFKC", body))).lower().replace("ς", "σ")


def similarity(first, second):
    """Dice coefficient over neighbouring character pairs of two loose texts, 0 to 1."""
    if first == second:
        return 1.0
    if len(first) < 2 or len(second) < 2:
        return 0.0
    left = Counter(first[i:i + 2] for i in range(len(first) - 1))
    right = Counter(second[i:i + 2] for i in range(len(second) - 1))
    return 2 * sum((left & right).values()) / (len(first) - 1 + len(second) - 1)


def reachable(first, second):
    """Whether texts of these lengths can reach SIMILAR at all; skips most comparisons."""
    a, b = max(len(first) - 1, 0), max(len(second) - 1, 0)
    return a + b == 0 or 2 * min(a, b) / (a + b) >= SIMILAR


def twin_of(draft, entries):
    """A live item of the same type with the same exact text under another ID, or None."""
    wanted = exact_text(draft["body"])
    for identifier in sorted(entries):
        item = entries[identifier]
        if identifier != draft["id"] and item["type"] == draft["type"] and item["status"] != "withdrawn" \
                and exact_text(item["body"]) == wanted:
            return item
    return None


def repeats(drafts, entries, author):
    """Which of a submission's new or changed items repeat live text, as {id: twin}.

    Revisions are weighed first, in ID order and against the library as the submission would
    leave it, until none changes: a revision found repeating keeps its old text, which can make
    another revision a repeat in turn. A revision that keeps its text is never a repeat. So the
    order of the items does not decide for revisions. New items are weighed next, in order,
    against that library and the new items accepted before them: of two new items with the same
    text the first stays."""
    view = dict(entries)
    revisions = sorted((draft for draft in drafts if draft["id"] in entries), key=lambda draft: draft["id"])
    for draft in revisions:
        view[draft["id"]] = dict(entries[draft["id"]], body=draft["body"])
    found = {}
    settled = False
    while not settled:
        settled = True
        for draft in revisions:
            current = entries[draft["id"]]
            if draft["id"] in found or exact_text(current["body"]) == exact_text(draft["body"]):
                continue
            twin = twin_of(draft, view)
            if twin is not None:
                found[draft["id"]] = twin
                view[draft["id"]] = current
                settled = False
    for draft in drafts:
        if draft["id"] in entries:
            continue
        twin = twin_of(draft, view)
        if twin is not None:
            found[draft["id"]] = twin
        else:
            view[draft["id"]] = dict(draft, author=author, status="community")
    return found


def similar_to(item, entries):
    """Live items of the same type whose text reads like this one, best match first, at most 5."""
    wanted = loose_text(item["body"])
    found = []
    for identifier, other in entries.items():
        if identifier == item["id"] or other["type"] != item["type"] or other["status"] == "withdrawn":
            continue
        text = loose_text(other["body"])
        if reachable(wanted, text) and similarity(wanted, text) >= SIMILAR:
            found.append((-similarity(wanted, text), identifier))
    return [{"id": identifier, "author": entries[identifier]["author"]["login"]} for _, identifier in sorted(found)[:5]]


def issue_block(issue):
    """The JSON block the app copied into the Issue: a submission or a withdrawal."""
    body = issue.get("body") or ""
    if len(body.encode("utf-8")) > MAX_ISSUE + 200:
        raise Invalid("Submission exceeds the size limit.")
    match = re.fullmatch(r"(?:### Community submission\s+)?"
                         + re.escape(MARKER) + r"\s+```json\r?\n(.*)\r?\n```\s*", body, re.DOTALL)
    if not match:
        raise Invalid("Paste the complete structured submission block from the app.")
    return decode(match[1])


def is_withdrawal(data):
    return isinstance(data, dict) and "withdraw" in data


def parse_withdrawal(data):
    """The IDs an author withdraws: 1 to 20, each a stable content ID, none twice."""
    if set(data) != WITHDRAWAL:
        raise Invalid("Paste the complete withdrawal block from the app.")
    ids = data["withdraw"]
    if not integer(data["schema_version"], 1, 1) or not isinstance(ids, list) or not ids or \
            not values(ids, MAX_BATCH, lambda value: text(value, 36) and ID.fullmatch(value)):
        raise Invalid("A withdrawal names between 1 and 20 published IDs, each once.")
    return ids


def parse_submission(issue):
    data = issue_block(issue)
    if not isinstance(data, dict) or set(data) != {"schema_version", "license", "consent", "items", "base_revisions"} or \
            not integer(data["schema_version"], 1, 1) or data["consent"] is not True or data["license"] not in ("CC-BY-4.0", "CC-BY-SA-4.0"):
        raise Invalid("Choose a supported license and confirm permission to publish the content.")
    items = data["items"]
    if not isinstance(items, list) or not 1 <= len(items) <= MAX_BATCH:
        raise Invalid("A submission must contain between 1 and 20 items.")
    # An item the Issue leaves as published is not judged again; evaluate checks the added and
    # changed items with the current rule.
    for item in items:
        validate(item, legacy=True)
    ids = {item["id"] for item in items}
    if len(ids) != len(items):
        raise Invalid("A submission contains a repeated ID.")
    bases = data["base_revisions"]
    if not isinstance(bases, dict) or not set(bases) <= ids or not all(integer(x, 1) for x in bases.values()):
        raise Invalid("Invalid source revision.")
    return data


def live(entries, author_id=None):
    """How many entries are not withdrawn, all of them or one account's."""
    return sum(item["status"] != "withdrawn" and (author_id is None or item["author"]["id"] == author_id)
               for item in entries.values())


def stored(entries, author_id):
    """How many of one account's entries the snapshot holds, withdrawn ones included."""
    return sum(item["author"]["id"] == author_id for item in entries.values())


def snapshot(entries, generation):
    return {"schema_version": 1, "generation": generation, "entries": list(entries.values())}


def oversized(entries, generation=1, *, reserve_withdrawals=False):
    size = len(encode(snapshot(entries, generation)))
    if reserve_withdrawals:
        # An author can withdraw each live item separately. Timestamps are fixed width.
        active = [item for item in entries.values() if item["status"] != "withdrawn"]
        size += len(str(generation + len(active))) - len(str(generation))
        for item in active:
            size += len("withdrawn") - len(item["status"])
            size += len(str(item["revision"] + 1)) - len(str(item["revision"]))
    return size > MAX_BYTES


def validate_capacity(entries, revised, author_id, generation=1, *, reserve_withdrawals=True):
    own = live(revised, author_id)
    if own > MAX_ACCOUNT_ENTRIES and own > live(entries, author_id):
        raise Invalid(f"An account can have at most {MAX_ACCOUNT_ENTRIES} live entries in the library.")
    held = stored(revised, author_id)
    if held > MAX_ACCOUNT_STORED and held > stored(entries, author_id):
        raise Invalid(f"An account can have at most {MAX_ACCOUNT_STORED} entries in the library, withdrawn ones "
                      "included. Withdrawn entries leave the library 30 days after their withdrawal.")
    if ((live(revised) > MAX_LIVE_ENTRIES and live(revised) > live(entries)) or len(revised) > MAX_ENTRIES
            or oversized(revised, generation, reserve_withdrawals=reserve_withdrawals)):
        raise Invalid("The current community release has reached its capacity.")


def published_on(ledger, author_id, day):
    """How many times this account published something on this day (edits of an Issue included),
    from the ledger's tally. The tally only grows: an Issue edited into a failing body afterwards
    keeps its count."""
    return (ledger.get("daily") or {}).get(str(author_id), {}).get(day, 0)


def count_publication(ledger, record):
    """Counts an Issue that changed the library toward its author's daily limit (record from
    ledger_record). Only a publication counts; a withdrawal does not (see withdraw)."""
    if record["result"]["status"] != "published":
        return
    days = ledger.setdefault("daily", {}).setdefault(str(record["author"]), {})
    days[record["day"]] = days.get(record["day"], 0) + 1


def issue_day(issue):
    return str(issue.get("updated_at") or "")[:10]


def same_fingerprint(record, digest):
    return bool(record) and record["fingerprint"] == digest


def may_retry_daily_limit(record, issue):
    """An Issue update on a later UTC day may carry an author's title edit."""
    result = record["result"]
    daily_limit = result["status"] == "failed" and (
        result.get("reason") == DAILY_LIMIT or
        ("reason" not in result and LEGACY_DAILY_LIMIT.fullmatch(result.get("detail") or "")))
    return daily_limit and record.get("day") and issue_day(issue) > record["day"]


def ledger_record(issue, digest, result, previous=None):
    user = issue.get("user") or {}
    record = {"fingerprint": digest, "result": result, "author": user.get("id"),
              "day": issue_day(issue)}
    if previous:
        # A -> B -> A can produce a different decision on the second A.
        record["receipt_sequence"] = previous.get("receipt_sequence", 1) + 1
    return record


def without(entries, identifier, now):
    """The library with one entry removed: links to it are dropped and the entries that had
    them get a new revision, so that installed copies can update."""
    revised = {}
    for key, item in entries.items():
        if key == identifier:
            continue
        if identifier in item["links"]:
            # A withdrawn entry expires relative to its withdrawal, even if a linked item disappears.
            updated_at = item["updated_at"] if item["status"] == "withdrawn" else now
            item = dict(item, links=[link for link in item["links"] if link != identifier],
                        revision=item["revision"] + 1, updated_at=updated_at)
            validate(item, published=True, legacy=True)
        revised[key] = item
    validate_links(revised)
    return revised


def expired_withdrawals(entries, now):
    """The withdrawn entries whose withdrawal (their last update) is WITHDRAWN_RETENTION old, in ID
    order. now is an aware UTC datetime."""
    limit = now - WITHDRAWN_RETENTION
    return sorted(identifier for identifier, item in entries.items() if item["status"] == "withdrawn"
                  and dt.datetime.strptime(item["updated_at"], "%Y-%m-%dT%H:%M:%SZ")
                  .replace(tzinfo=dt.timezone.utc) <= limit)


def purge(entries, now):
    """The expired withdrawn entries and the library without them; links to them are dropped and
    the entries that had them get a new revision, as for a maintainer's removal."""
    identifiers = expired_withdrawals(entries, now)
    revised = entries
    for identifier in identifiers:
        revised = without(revised, identifier, now.strftime("%Y-%m-%dT%H:%M:%SZ"))
    return identifiers, revised


def withdraw(identifiers, entries, author, timestamp, generation=1):
    """An author takes their own entries out of use: each is marked withdrawn with a new revision,
    so that installed copies say so and nobody can import it any more. Its text and its links stay,
    as when a maintainer withdraws it. An entry already withdrawn stays as it is, so the same
    Issue processed again changes nothing. A withdrawal is not a publication: it is open to an
    account that reached its daily limit, and is not counted toward it."""
    revised = dict(entries)
    for identifier in identifiers:
        current = entries.get(identifier)
        if current is None:
            raise Invalid("Only published IDs can be withdrawn. Refresh the community library in the app.")
        if current["author"]["id"] != author["id"]:
            raise Invalid("Only the original author can withdraw a published ID. "
                          "Submit the withdrawal with the GitHub account that published it.")
        if current["status"] != "withdrawn":
            revised[identifier] = dict(current, status="withdrawn", revision=current["revision"] + 1,
                                       updated_at=timestamp)
            validate(revised[identifier], published=True, legacy=True)
    if revised != entries and oversized(revised, generation):
        raise Invalid("The current community release has reached its capacity.")
    return {"status": "withdrawn", "ids": list(identifiers)}, revised


def issue_author(issue):
    user = issue.get("user") or {}
    if user.get("type") != "User" or not integer(user.get("id"), 1, 2**63-1) or \
            not isinstance(user.get("login"), str) or not LOGIN.fullmatch(user["login"]):
        raise Invalid("A GitHub user account is required.")
    return {"id": user["id"], "login": user["login"]}


def evaluate(issue, entries, ledger=None, *, generation=1):
    """ledger: the submissions ledger (its daily tally and removed IDs); None for an empty one."""
    ledger = ledger or {}
    category = classify(issue)
    if issue.get("state") != "open" or "pull_request" in issue or category == "other":
        return None, entries
    if category == "conflict":
        return {"status": "conflict", "detail": "Remove the calibration category labels from this community submission."}, entries
    try:
        block = issue_block(issue)
        author = issue_author(issue)
        timestamp = dt.datetime.strptime(issue["updated_at"], "%Y-%m-%dT%H:%M:%SZ").strftime("%Y-%m-%dT%H:%M:%SZ")
        if is_withdrawal(block):
            return withdraw(parse_withdrawal(block), entries, author, timestamp, generation)
        data = parse_submission(issue)
        revised = dict(entries)
        unchanged, candidates, withdrawn, refused, carried = set(), [], [], [], []
        for draft in data["items"]:
            # Two kinds of item are refused on their own, and the rest of the submission is still
            # published: an ID the library removed (a maintainer, or 30 days after a withdrawal; the
            # app cannot see that list, so an author's linked item can carry one), and a published
            # ID of another account that the player edited. Both are named in the receipt. Another
            # account's live entry carried along unchanged is not refused: like an own unchanged
            # entry it is left as it is, and the receipt names it as already in the library
            # (audit 2026-12-06, R1-3).
            if draft["id"] in ledger.get("removed", ()):
                refused.append({"id": draft["id"], "reason": "removed"})
                continue
            current = entries.get(draft["id"])
            base = data["base_revisions"].get(draft["id"])
            if current:
                if current["type"] != draft["type"]:
                    raise Invalid("A published ID cannot change content type.")
                if current["author"]["id"] != author["id"]:
                    if current["status"] != "withdrawn" and all(current[key] == draft[key] for key in FIELDS):
                        carried.append({"id": draft["id"], "author": current["author"]["login"]})
                    else:
                        refused.append({"id": draft["id"], "reason": "author", "author": current["author"]["login"]})
                    continue
                # A withdrawn entry is never published again under its ID. Left as it was (an
                # edit of the Issue that first published it), it is named in the receipt instead
                # of being reported as published.
                if current["status"] == "withdrawn":
                    if any(current[key] != draft[key] for key in FIELDS) or current["license"] != data["license"]:
                        raise Invalid("This ID was withdrawn. Publish the text again under a new ID.")
                    withdrawn.append(draft["id"])
                    continue
                if all(current[key] == draft[key] for key in FIELDS) and current["license"] == data["license"]:
                    unchanged.add(draft["id"])
                    continue
                if current["issue"] != issue["number"] and current["revision"] != base:
                    raise Invalid("Update conflict. Refresh the community library and review the latest source revision.")
            elif base is not None:
                raise Invalid("The base revision does not exist.")
            validate(draft)
            candidates.append(draft)
        if candidates and published_on(ledger, author["id"], timestamp[:10]) >= MAX_ACCOUNT_DAILY:
            return {"status": "failed", "reason": DAILY_LIMIT,
                    "detail": f"This account has published {MAX_ACCOUNT_DAILY} submissions today. Edit this Issue again tomorrow."}, entries
        # The same text twice is published once: the first stays and a later one is named in the
        # receipt and left out. Links to a left-out new item point at the first; a left-out
        # revision keeps the published version, so links to it stay.
        twins = repeats(candidates, entries, author)
        changed, skipped = [], []
        for draft in candidates:
            current = entries.get(draft["id"])
            twin = twins.get(draft["id"])
            if twin is not None:
                skipped.append({"id": draft["id"], "same_as": twin["id"], "author": twin["author"]["login"],
                                "own": twin["author"]["id"] == author["id"], "revision": current is not None})
                continue
            published = dict(draft, author=author, license=data["license"],
                             revision=current["revision"] + 1 if current else 1, updated_at=timestamp,
                             status="community", issue=issue["number"])
            validate(published, published=True)
            revised[draft["id"]] = published
            changed.append(draft["id"])
        kept = [draft["id"] for draft in data["items"] if draft["id"] in unchanged or draft["id"] in changed]
        redirect = {entry["id"]: entry["same_as"] for entry in skipped if not entry["revision"]}
        # A link to a refused ID that is not in the library (a removed one) is dropped, as the purge
        # dropped it from the published entries; a refused ID of another account stays linkable.
        gone = {entry["id"] for entry in refused if entry["id"] not in revised}
        for identifier in changed:
            item = revised[identifier]
            links = list(dict.fromkeys(redirect.get(link, link) for link in item["links"]
                                       if link not in gone))
            if links != item["links"]:
                revised[identifier] = dict(item, links=links)
                validate(revised[identifier], published=True)
        validate_links(revised)
        if changed:
            validate_capacity(entries, revised, author["id"], generation)
        if not kept and not skipped:
            if carried and not withdrawn:
                result = {"status": "duplicate", "skipped": [], "carried": carried}
            elif refused and not withdrawn:
                return {"status": "failed", "detail": "\n".join(refused_lines(refused)), "refused": refused}, entries
            else:
                result = {"status": "withdrawn", "ids": withdrawn, "earlier": True}
                if carried:
                    result["carried"] = carried
            if refused:
                result["refused"] = refused
            return result, entries
        result = {"status": "published", "ids": kept} if kept else {"status": "duplicate", "skipped": skipped}
        if kept and skipped:
            result["skipped"] = skipped
        if withdrawn:
            result["withdrawn"] = withdrawn
        if carried:
            result["carried"] = carried
        if refused:
            result["refused"] = refused
        if not kept:
            return result, entries
        similar = {identifier: similar_to(revised[identifier], revised) for identifier in changed}
        if any(similar.values()):
            result["similar"] = {identifier: found for identifier, found in similar.items() if found}
        return result, revised
    except Invalid as error:
        return {"status": "failed", "detail": str(error)}, entries


# Every git and gh call ends within this many seconds. The job has a limit of its own
# (publish-community-content.yml), but one hung push or API call would use all of it and leave
# every other Issue of the sweep unprocessed; a call that times out fails like a failed call.
COMMAND_TIMEOUT_SECONDS = 300

# The exit code a call that timed out reports, as coreutils timeout(1) does.
TIMEOUT_EXIT_CODE = 124


def run_command(args, **options):
    """subprocess.run with COMMAND_TIMEOUT_SECONDS. A call that times out fails like a failed call:
    with check=True it raises CalledProcessError, otherwise it returns a CompletedProcess with
    TIMEOUT_EXIT_CODE and whatever output was captured, so the caller's own handling of a failed
    call - a retried push, a "not pushed" answer - runs rather than a traceback (review 2026-12-16, CR Q1)."""
    try:
        return subprocess.run(args, timeout=COMMAND_TIMEOUT_SECONDS, **options)
    except subprocess.TimeoutExpired as error:
        if options.get("check"):
            raise subprocess.CalledProcessError(TIMEOUT_EXIT_CODE, args, error.stdout, error.stderr) from error
        return subprocess.CompletedProcess(args, TIMEOUT_EXIT_CODE, error.stdout, error.stderr)


def checked(*args, check=True):
    return run_command(args, check=check, stdout=subprocess.PIPE).stdout.strip()


def git(*args):
    return checked("git", *args).decode("utf-8")


def api(repo, route, *args):
    return json.loads(checked("gh", "api", f"repos/{repo}/{route}", *args))


def retry_edit_time(repo, issue, after_day):
    """Find the latest title edit by the author after the day of the refused submission."""
    author_id = issue_author(issue)["id"]
    pages = api(repo, f"issues/{issue['number']}/events?per_page=100", "--paginate", "--slurp")
    latest = None
    for page in pages:
        for event in page:
            actor = event.get("actor") or {}
            if event.get("event") != "renamed" or actor.get("type") != "User" or actor.get("id") != author_id:
                continue
            created = event.get("created_at")
            if (isinstance(created, str) and after_day < created[:10] and created <= issue["updated_at"]
                    and (latest is None or created > latest)):
                latest = created
    return latest


def fingerprint(issue):
    user = issue.get("user") or {}
    return hashlib.sha256(encode([issue.get("body"), issue.get("state"), classify(issue),
                                  user.get("id"), user.get("login")])).hexdigest()


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = encode(value)
    path.write_bytes(data)
    return data


def load():
    index = decode(INDEX.read_bytes())
    ledger = decode(LEDGER.read_bytes())
    # The tally, removed IDs, like comments and next retry ID are optional for older ledgers.
    if not isinstance(ledger, dict) or not {"schema_version", "issues"} <= set(ledger) <= \
            {"schema_version", "issues", "daily", "removed", "likes", "next_like"} or ledger["schema_version"] != 1 or \
            ("next_like" in ledger and not (isinstance(ledger["next_like"], str) and ID.fullmatch(ledger["next_like"]))) or \
            not valid_like_links(ledger.get("likes", {})) or \
            not isinstance(ledger["issues"], dict) or not isinstance(ledger.get("daily", {}), dict) or \
            not isinstance(ledger.get("removed", []), list) or not all(isinstance(days, dict) and all(integer(count, 1) for count in days.values())
                    for days in ledger.get("daily", {}).values()) or \
            not all(isinstance(removed, str) and ID.fullmatch(removed) for removed in ledger.get("removed", [])):
        raise Invalid("Existing submission ledger is invalid.")
    if not SNAPSHOT.exists() and index["generation"] == 0:
        return index, ledger, {}
    commit = index["snapshot_commit"]
    if not isinstance(commit, str) or not HEX.fullmatch(commit):
        raise Invalid("Existing snapshot commit is invalid.")
    if run_command(("git", "merge-base", "--is-ancestor", commit, "HEAD"), check=False).returncode:
        raise Invalid("Snapshot commit is not reachable from main.")
    raw = SNAPSHOT.read_bytes()
    if raw != run_command(("git", "show", f"{commit}:{SNAPSHOT.as_posix()}"), check=True,
                          stdout=subprocess.PIPE).stdout or \
            hashlib.sha256(raw).hexdigest() != index["snapshot_sha256"] or len(raw) > MAX_BYTES:
        raise Invalid("Existing snapshot does not match the index.")
    snapshot = decode(raw)
    if snapshot["schema_version"] != 1 or snapshot["generation"] != index["generation"]:
        raise Invalid("Existing snapshot generation is invalid.")
    items = {}
    for item in snapshot["entries"]:
        validate(item, published=True, legacy=True)
        if item["id"] in items:
            raise Invalid("Existing snapshot contains duplicate IDs.")
        items[item["id"]] = item
    validate_links(items)
    return index, ledger, items


def files_for(entries, revised, generation):
    paths = [SNAPSHOT.as_posix()]
    for identifier, item in revised.items():
        if entries.get(identifier) == item:
            continue
        folder = "reminders" if item["type"] == "reminder" else "macros"
        target = ROOT / folder / (identifier + ".json")
        write(target, item)
        paths.append(target.as_posix())
    digest = hashlib.sha256(write(SNAPSHOT, snapshot(revised, generation))).hexdigest()
    git("add", "--", *paths)
    git("commit", "-m", f"Publish community snapshot {generation}")
    return {"schema_version": 1, "generation": generation, "snapshot_commit": git("rev-parse", "HEAD"),
            "snapshot_sha256": digest}


def receipt_marker(number, digest, receipt_day=None):
    day = f":{receipt_day}" if receipt_day else ""
    return f"<!-- mr-community-receipt:{number}:{digest}{day} -->"


def record_marker(number, record):
    # Older retries used the UTC date. Keep matching those receipts until re-evaluation.
    suffix = record.get("receipt_sequence", record.get("receipt_day"))
    return receipt_marker(number, record["fingerprint"], suffix)


def bot_comment_header(comment):
    user = comment.get("user") or {}
    if user.get("type") == "Bot" and user.get("login") == "github-actions[bot]":
        return (comment.get("body") or "").partition("\n")[0].rstrip("\r")
    return None


def bot_receipts(repo, number):
    comments = api(repo, f"issues/{number}/comments?per_page=100", "--paginate", "--slurp")
    for page in comments:
        for comment in page:
            header = bot_comment_header(comment)
            if header:
                yield header, comment["body"]


def has_receipt(repo, number, marker):
    return any(header == marker for header, _ in bot_receipts(repo, number))


def reply(repo, number, record):
    live = api(repo, f"issues/{number}")
    digest = fingerprint(live)
    if not same_fingerprint(record, digest):
        return
    present = labels(live)
    result = record["result"]
    label = RESULT_LABELS[result["status"]]
    marker = record_marker(number, record)
    # A new decision gets a new comment. Only the first similarity notice for this
    # fingerprint gets a label, even when the author restores an earlier body.
    needs_comment = True
    add_similar = bool(result.get("similar")) and SIMILAR_LABEL not in present
    prefix = receipt_marker(number, digest).removesuffix(" -->")
    same_body = re.compile(re.escape(prefix) + r"(?::(?:[0-9]+|[0-9]{4}-[0-9]{2}-[0-9]{2}))? -->")
    for header, body in bot_receipts(repo, number):
        if header == marker:
            needs_comment = False
            break
        if add_similar and same_body.fullmatch(header) and SIMILAR_HEADING in body.splitlines():
            add_similar = False

    def edit(flag, name):
        checked("gh", "issue", "edit", str(number), "--repo", repo, flag, name)

    for old in sorted((present & set(RESULT_LABELS.values())) - {label}):
        edit("--remove-label", old)
    # Set the result label last so the sweep retries earlier failures.
    if needs_comment and add_similar:
        edit("--add-label", SIMILAR_LABEL)
    elif not result.get("similar") and SIMILAR_LABEL in present:
        edit("--remove-label", SIMILAR_LABEL)
    if needs_comment:
        checked("gh", "issue", "comment", str(number), "--repo", repo, "--body", marker + "\n" + receipt(result))
    if label not in present:
        edit("--add-label", label)


def refused_lines(refused):
    """The receipt's lines for the items refused on their own (see evaluate); IDs and logins only."""
    lines = []
    removed = [entry["id"] for entry in refused if entry["reason"] == "removed"]
    foreign = [entry for entry in refused if entry["reason"] == "author"]
    if removed:
        lines += ["Not published, because these IDs were removed from the library (by a maintainer, or 30 days "
                  "after they were withdrawn) and are never published again; links to them were dropped. "
                  "To share the text again, submit it as a new entry: " + ", ".join(f"`{x}`" for x in removed)]
    if foreign:
        if lines:
            lines.append("")
        lines += ["Not published, because only the original author can revise a published ID; the published "
                  "version stays. For your adaptation, save a personal copy in MentorRecorder and submit that:"]
        lines += [f"- `{entry['id']}` is published by `{entry['author']}`" for entry in foreign]
    return lines


def carried_lines(carried):
    """The receipt's lines for another account's entries carried along unchanged (see evaluate)."""
    if not carried:
        return []
    return (["Already in the library, so left as published (another account's entry, carried along unchanged):"]
            + [f"- `{entry['id']}` is published by `{entry['author']}`" for entry in carried])


def receipt(result):
    """The bot comment. It names IDs and GitHub logins only, never submitted text, and writes a
    login in code style so that nobody is notified."""
    status = result["status"]
    refused = refused_lines(result.get("refused", []))
    carried = carried_lines(result.get("carried", []))
    if status == "withdrawn" and result.get("earlier"):
        return "\n".join([
            "Nothing was published: these entries were withdrawn earlier and are not published again under their IDs."
            " To share the text again, submit it as a new entry.",
            "", "IDs: " + ", ".join(result["ids"])] + ([""] + carried if carried else []) + ([""] + refused if refused else []))
    if status == "withdrawn":
        return "\n".join([
            "Withdrawn from the community library. Copies already imported show the entry as withdrawn,"
            " and nobody can import it any more. Its text stays in the history of this repository.",
            "", "IDs: " + ", ".join(result["ids"]), "",
            "A withdrawn ID is not published again, and the entry is deleted from the library 30 days after its "
            "withdrawal. To share the text again, submit it as a new entry.",
            "", "[Public index](../blob/main/community/v1/index.json)"])
    if status not in ("published", "duplicate"):
        return result.get("detail", "")
    lines = ["Published as community content. Format validation does not verify game mechanics.",
             "", "IDs: " + ", ".join(result["ids"])] if status == "published" else \
        ["Nothing new was published: every item repeats text that is already in the library."]
    def owner(entry):
        return "your" if entry["own"] else "`" + entry["author"] + "`'s"

    left_out = [entry for entry in result.get("skipped", []) if not entry.get("revision")]
    kept_back = [entry for entry in result.get("skipped", []) if entry.get("revision")]
    if left_out:
        lines += ["", "Not published again, because the same text is already in the library (import that entry instead):"]
        lines += [f"- `{entry['id']}` is the same as {owner(entry)} `{entry['same_as']}`" for entry in left_out]
    if kept_back:
        lines += ["", "Edits not applied, because the new text is already in the library; the published text stays:"]
        lines += [f"- `{entry['id']}`: the new text is the same as {owner(entry)} `{entry['same_as']}`" for entry in kept_back]
    if result.get("withdrawn"):
        lines += ["", "Withdrawn earlier, so not published again: " + ", ".join(f"`{x}`" for x in result["withdrawn"])]
    if carried:
        lines += [""] + carried
    if refused:
        lines += [""] + refused
    if result.get("similar"):
        lines += ["", SIMILAR_HEADING]
        for identifier, found in result["similar"].items():
            others = ", ".join(f"`{entry['id']}` by `{entry['author']}`" for entry in found)
            lines.append(f"- `{identifier}`: {others}")
    lines += ["", "[Public index](../blob/main/community/v1/index.json)"]
    return "\n".join(lines)


def latest_checkout():
    require_checkout("publish-community-content")
    git("fetch", "origin", "main")
    git("reset", "--hard", "origin/main")


def process(repo, number):
    for attempt in range(3):
        latest_checkout()
        issue = api(repo, f"issues/{number}")
        if issue.get("number") != number or issue.get("state") != "open" or "pull_request" in issue or classify(issue) == "other":
            return
        index, ledger, entries = load()
        digest = fingerprint(issue)
        previous = ledger["issues"].get(str(number))
        retried_at = None
        if same_fingerprint(previous, digest):
            if may_retry_daily_limit(previous, issue):
                retried_at = retry_edit_time(repo, issue, previous["day"])
            if retried_at is None:
                reply(repo, number, previous)
                return
        # Comments and labels can advance updated_at. Only the author's title edit supplies the
        # new quota date for a retry of the same submission.
        submission = issue | {"updated_at": retried_at} if retried_at else issue
        generation = index["generation"] + 1
        result, revised = evaluate(submission, entries, ledger, generation=generation)
        if result is None:
            return
        record = ledger_record(submission, digest, result, previous)
        if revised != entries:
            index = files_for(entries, revised, generation)
            count_publication(ledger, record)
        ledger["issues"][str(number)] = record
        write(INDEX, index)
        write(LEDGER, ledger)
        git("add", "--", INDEX.as_posix(), LEDGER.as_posix())
        git("commit", "-m", f"Record community issue #{number}")
        live = api(repo, f"issues/{number}")
        if fingerprint(live) != digest or issue_day(live) != issue_day(issue):
            continue
        push = run_command(("git", "push", "origin", "HEAD:main"), check=False)
        if push.returncode == 0:
            reply(repo, number, record)
            return
        time.sleep(attempt + 1)
    raise RuntimeError(f"Community issue #{number} changed or main advanced during all attempts.")


def missing_receipts(repo, expected):
    """Read each repository comment page once; a receipt belongs to its Issue and body revision."""
    remaining = {f"https://api.github.com/repos/{repo}/issues/{number}".casefold(): (number, marker)
                 for number, marker in expected.items()}
    # The repository also receives calibration comments. Do not traverse years of those
    # to find a single old receipt: budget one repository page per 100 expected receipts.
    for page in range(1, (len(expected) + 99) // 100 + 1):
        comments = api(repo, f"issues/comments?sort=created&direction=desc&per_page=100&page={page}")
        for comment in comments:
            issue_url = (comment.get("issue_url") or "").casefold()
            expected_receipt = remaining.get(issue_url)
            if expected_receipt and bot_comment_header(comment) == expected_receipt[1]:
                del remaining[issue_url]
        if not remaining or len(comments) < 100:
            return [number for number, _ in remaining.values()]
    missing = []
    for number, marker in remaining.values():
        try:
            if has_receipt(repo, number, marker):
                continue
        except subprocess.CalledProcessError:
            pass  # Let the ordinary per-Issue retry reconcile this one and report a persistent failure.
        missing.append(number)
    return missing


# Likes. Each live entry gets one comment in its Issue; the 👍 reactions on that comment are the
# entry's likes, so one Issue that published several entries still counts them apart. The app reads
# likes.json; it adds or removes the player's own 👍 only when the player clicks 点赞 in a build with
# GitHub sign-in, and otherwise opens the like comment in the player's browser.
MAX_COMMENT = 9_007_199_254_740_991
MAX_LIKES = 1_000_000
LIKES_QUERY = ("query($ids: [ID!]!) { nodes(ids: $ids) "
               "{ ... on IssueComment { id reactions(content: THUMBS_UP) { totalCount } } } }")


def like_marker(identifier):
    return f"<!-- mr-community-like:{identifier} -->"


def like_text(item):
    """The comment that collects an entry's 👍. Like a receipt it names the ID, never submitted text."""
    kind, kind_zh = ("macro", "宏") if item["type"] == "macro" else ("reminder", "提醒")
    return "\n".join([
        like_marker(item["id"]),
        f"👍 Like this {kind} (`{item['id']}`): react to this comment with 👍."
        " MentorRecorder shows the count in its shared library.",
        "",
        f"给这条{kind_zh}（`{item['id']}`）点赞：在这条评论上点 👍，导随记录器的共享库会显示点赞数。"])


def valid_like_links(links):
    """The ledger's "likes": entry ID -> {"issue", "comment", "node"} of its like comment."""
    return isinstance(links, dict) and all(
        isinstance(identifier, str) and ID.fullmatch(identifier) and isinstance(link, dict)
        and set(link) == {"issue", "comment", "node"} and integer(link["issue"], 1)
        and integer(link["comment"], 1, MAX_COMMENT) and isinstance(link["node"], str)
        and LIKE_NODE.fullmatch(link["node"]) is not None
        for identifier, link in links.items())


def like_comments(repo, number):
    """The like comments the workflow posted in Issue `number`, the first one per entry ID."""
    found = {}
    for page in api(repo, f"issues/{number}/comments?per_page=100", "--paginate", "--slurp"):
        for comment in page:
            match = LIKE_HEADER.fullmatch(bot_comment_header(comment) or "")
            if match and match.group(1) not in found and LIKE_NODE.fullmatch(comment.get("node_id") or ""):
                found[match.group(1)] = {"issue": number, "comment": comment["id"], "node": comment["node_id"]}
    return found


def post_like(repo, item):
    comment = api(repo, f"issues/{item['issue']}/comments", "-f", "body=" + like_text(item))
    return {"issue": item["issue"], "comment": comment["id"], "node": comment["node_id"]}


def thumbs_up(nodes):
    """Returns ({node: 👍 count}, {nodes of comments that no longer exist}), 100 nodes a query.
    GitHub answers a deleted comment with null and a NOT_FOUND error beside the others; any other
    gap stops the run, so that a passing failure never makes a like comment look deleted."""
    counts, gone = {}, set()
    for start in range(0, len(nodes), 100):
        batch = nodes[start:start + 100]
        reply = run_command(("gh", "api", "graphql", "--input", "-"), check=False, stdout=subprocess.PIPE,
                            input=encode({"query": LIKES_QUERY, "variables": {"ids": batch}}))
        try:
            data = json.loads(reply.stdout or b"null") or {}
        except ValueError:
            data = {}
        found = (data.get("data") or {}).get("nodes") if isinstance(data, dict) else None
        if not isinstance(found, list) or len(found) != len(batch):
            raise RuntimeError("GitHub did not report the like counts.")
        missing = {tuple(error.get("path") or ()) for error in data.get("errors") or []
                   if isinstance(error, dict) and error.get("type") == "NOT_FOUND"}
        for position, (node_id, node) in enumerate(zip(batch, found)):
            total = ((node or {}).get("reactions") or {}).get("totalCount") if isinstance(node, dict) else None
            if isinstance(node, dict) and node.get("id") == node_id and integer(total, 0, MAX_COMMENT):
                counts[node_id] = min(total, MAX_LIKES)
            elif node is None and ("nodes", position) in missing:
                gone.add(node_id)
            else:
                raise RuntimeError("GitHub did not report the like counts.")
    return counts, gone


def likes_file(entries, links, counts):
    """likes.json: the count of every live entry whose like comment was read."""
    return {"schema_version": 1, "likes": {
        identifier: {"count": counts[link["node"]], "issue": link["issue"], "comment": link["comment"]}
        for identifier, link in sorted(links.items())
        if entries[identifier]["status"] != "withdrawn" and link["node"] in counts}}


def new_like_links(repo, entries, known, start):
    """The like comments of live entries that have none recorded: one an earlier run posted but
    did not record, or a new one (at most MAX_LIKE_POSTS a run, a second apart, as GitHub asks of
    requests that create content). Return links, failed IDs and the first ID deferred by the cap.
    Resume there on the next run, wrapping at the end even if the saved ID has since disappeared."""
    links, failed, in_issue, unreachable, posts = {}, [], {}, set(), 0
    deferred = None
    for identifier in sorted(entries, key=lambda key: (key < start, key)):
        item = entries[identifier]
        if identifier in known or item["status"] == "withdrawn":
            continue
        if item["issue"] in unreachable:
            failed.append(identifier)
            continue
        try:
            if item["issue"] not in in_issue:
                in_issue[item["issue"]] = like_comments(repo, item["issue"])
            link = in_issue[item["issue"]].get(identifier)
            if link is None and posts < MAX_LIKE_POSTS:
                if posts:
                    time.sleep(1)
                posts += 1
                link = post_like(repo, item)
        except subprocess.CalledProcessError:
            # A failed GET affects the whole Issue. A failed POST affects only
            # this entry, and cached comments for its neighbours remain valid.
            if item["issue"] not in in_issue:
                unreachable.add(item["issue"])
            failed.append(identifier)
            continue
        if link is None:
            if deferred is None:
                deferred = identifier
            continue
        # What GitHub answered goes into the ledger only in the shape load() accepts.
        if valid_like_links({identifier: link}):
            links[identifier] = link
        else:
            failed.append(identifier)
    return links, failed, deferred


def refresh_likes(repo):
    """Scheduled: gives live entries without one a like comment in their Issue (new_like_links),
    reads the 👍 on every like comment, and commits likes.json with the ledger's "likes" when
    they changed. A withdrawn entry keeps its comment and leaves likes.json; a removed one loses
    both. A like comment that was deleted is forgotten, so the next run posts a new one. Entries
    whose Issue could not be reached are reported after the counts were committed."""
    latest_checkout()
    _, ledger, entries = load()
    posted, failed, deferred = new_like_links(repo, entries, ledger.get("likes", {}), ledger.get("next_like", ""))
    for attempt in range(3):
        if attempt:
            time.sleep(attempt)
        latest_checkout()
        _, ledger, entries = load()
        links = {identifier: link for identifier, link in {**ledger.get("likes", {}), **posted}.items()
                 if identifier in entries}
        counts, gone = thumbs_up([link["node"] for link in links.values()])
        links = {identifier: link for identifier, link in links.items() if link["node"] not in gone}
        likes = likes_file(entries, links, counts)
        # Advance even when every attempted POST failed and the published counts stayed unchanged.
        if (deferred == ledger.get("next_like") and links == ledger.get("likes", {})
                and LIKES.exists() and decode(LIKES.read_bytes()) == likes):
            break
        if deferred is None:
            ledger.pop("next_like", None)
        else:
            ledger["next_like"] = deferred
        if links:
            ledger["likes"] = links
        else:
            ledger.pop("likes", None)
        write(LIKES, likes)
        write(LEDGER, ledger)
        git("add", "--", LIKES.as_posix(), LEDGER.as_posix())
        git("commit", "-m", "Record community likes")
        if run_command(("git", "push", "origin", "HEAD:main"), check=False).returncode == 0:
            break
    else:
        raise RuntimeError("main advanced during all like attempts.")
    if failed:
        raise RuntimeError(f"Like comments to retry, their Issue could not be read or commented on: {failed}")


def sweep(repo):
    failed = []
    expected = {}
    ledger = decode(LEDGER.read_bytes())

    def retry(number):
        try:
            process(repo, number)
        except (Invalid, RuntimeError, subprocess.CalledProcessError):
            failed.append(number)

    page = 1
    while True:
        issues = api(repo, f"issues?state=open&sort=created&direction=asc&per_page=100&page={page}")
        for issue in issues:
            if "pull_request" in issue or classify(issue) == "other":
                continue
            number = issue["number"]
            previous = ledger["issues"].get(str(number))
            digest = fingerprint(issue)
            if (same_fingerprint(previous, digest) and not may_retry_daily_limit(previous, issue)
                    and RESULT_LABELS[previous["result"]["status"]] in labels(issue)):
                expected[number] = record_marker(number, previous)
            else:
                retry(number)
        if len(issues) < 100:
            break
        page += 1
    for number in missing_receipts(repo, expected):
        retry(number)
    if failed:
        raise RuntimeError(f"Community issues to retry: {failed}")


def scheduled(repo):
    """The scheduled run (and a manual run without an ID): withdrawn entries whose retention ended
    leave the library first, then pending Issues and missing receipts are swept, and last the
    likes are read. An Issue the sweep could not process does not hold the likes back."""
    purge_withdrawn()
    try:
        sweep(repo)
    finally:
        refresh_likes(repo)


def moderate(identifier, status, expected_revision):
    if not ID.fullmatch(identifier) or expected_revision is None or status is None:
        raise Invalid("A valid ID, status and expected revision are required.")
    for attempt in range(3):
        latest_checkout()
        index, _, entries = load()
        current = entries.get(identifier)
        if current is None or current["revision"] != expected_revision:
            raise Invalid("The item or its expected revision is no longer current.")
        if current["status"] == status:
            return
        now = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        updated = dict(current, status=status, revision=expected_revision + 1, updated_at=now)
        revised = dict(entries)
        revised[identifier] = updated
        validate_capacity(entries, revised, current["author"]["id"], index["generation"] + 1,
                          reserve_withdrawals=status != "withdrawn")
        index = files_for(entries, revised, index["generation"] + 1)
        write(INDEX, index)
        git("add", "--", INDEX.as_posix())
        git("commit", "-m", "Record maintainer review of community content")
        if run_command(("git", "push", "origin", "HEAD:main"), check=False).returncode == 0:
            return
        time.sleep(attempt + 1)
    raise RuntimeError("main advanced during all review attempts.")


def remove(identifier, expected_revision):
    """Deletes one entry from the library (spam, or a withdrawn entry taking up room) and drops
    the links to it. The ID is recorded in the ledger and can never be published again, by an
    edit of the same Issue or by a new one."""
    if not ID.fullmatch(identifier) or expected_revision is None:
        raise Invalid("A valid ID and expected revision are required.")
    for attempt in range(3):
        latest_checkout()
        index, ledger, entries = load()
        current = entries.get(identifier)
        if current is None or current["revision"] != expected_revision:
            raise Invalid("The item or its expected revision is no longer current.")
        now = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        if record_removal(index, ledger, entries, without(entries, identifier, now), [identifier],
                          "Remove community content"):
            return
        time.sleep(attempt + 1)
    raise RuntimeError("main advanced during all removal attempts.")


def purge_withdrawn(now=None):
    """Deletes, in one commit, the withdrawn entries whose WITHDRAWN_RETENTION has ended. Called by
    scheduled(), so it runs on the workflow's schedule. Returns the IDs it removed."""
    for attempt in range(3):
        latest_checkout()
        index, ledger, entries = load()
        identifiers, revised = purge(entries, now or dt.datetime.now(dt.timezone.utc).replace(microsecond=0))
        if not identifiers:
            return []
        if record_removal(index, ledger, entries, revised, identifiers,
                          "Remove community entries withdrawn 30 days ago"):
            return identifiers
        time.sleep(attempt + 1)
    raise RuntimeError("main advanced during all purge attempts.")


def record_removal(index, ledger, entries, revised, identifiers, message):
    """Commits the library without these entries: their files go, their IDs are recorded in the
    ledger so that they are never published again. Returns whether the push went through."""
    for identifier in identifiers:
        folder = "reminders" if entries[identifier]["type"] == "reminder" else "macros"
        git("rm", "-q", "--ignore-unmatch", "--", (ROOT / folder / (identifier + ".json")).as_posix())
    index = files_for(entries, revised, index["generation"] + 1)
    ledger["removed"] = sorted(set(ledger.get("removed", [])) | set(identifiers))
    write(INDEX, index)
    write(LEDGER, ledger)
    git("add", "--", INDEX.as_posix(), LEDGER.as_posix())
    git("commit", "-m", message)
    return run_command(("git", "push", "origin", "HEAD:main"), check=False).returncode == 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--event", type=Path)
    parser.add_argument("--moderate")
    parser.add_argument("--status", choices=["community", "verified", "outdated", "withdrawn", "removed"])
    parser.add_argument("--revision", type=int)
    args = parser.parse_args()
    try:
        repo = require_checkout("publish-community-content")
    except RuntimeError as error:
        parser.error(str(error))
    git("config", "user.name", "github-actions[bot]")
    git("config", "user.email", "41898282+github-actions[bot]@users.noreply.github.com")
    if args.event:
        issue = json.loads(args.event.read_bytes())["issue"]
        if classify(issue) != "other":
            process(repo, issue["number"])
    elif args.moderate and args.status == "removed":
        remove(args.moderate, args.revision)
    elif args.moderate:
        moderate(args.moderate, args.status, args.revision)
    else:
        latest_checkout()
        scheduled(repo)


if __name__ == "__main__":
    main()
