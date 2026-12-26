#!/usr/bin/env python3
"""Build data/duties/<region>.<version>.json from public sources.

Two sources, both public and both cited in the output:

  * XIVAPI v2 (https://v2.xivapi.com) for ContentFinderCondition row ids, English names,
    territory ids, content types, level requirements and party composition (party_size);
  * the thewakingsands/ffxiv-datamining-cn CSV export for the Simplified Chinese names.

The two are joined by ContentFinderCondition row id, which is the same key in both.

Constraints: no game data file is copied into the repository, no row is written that did
not come from one of the two sources, and a Chinese name is never invented. A row without
a Chinese name is written to the global file only; the Collector then shows it as the
unknown duty rather than as a guess.

Raw downloads are written to a scratch directory outside the repository (a --raw-dir inside
it is refused, and so is a default temporary directory - TMP/TEMP - inside it) and only their
SHA-256 digests are recorded, so the repository never carries a
redistributed copy of the upstream data. A dry run keeps no raw download at all.

--game-names builds data/i18n/game-names.<version>.json instead: zh-TW / en / ja names for
the ids of the bundled zh-Hans duty, job and roulette files. This script fetches the sources
(XIVAPI v2 with language=en / ja, and the CSVs of thewakingsands/ffxiv-datamining-tc and
-cn at one resolved commit each); game_names.py, which never touches the network, parses,
merges and writes them.

--status-icons builds the status-effect icons the Desktop shows in reminder text and their
names in four client languages: src/Desktop/resources/icons/statuses/icon_<id>.png and
statuses.json. This script fetches the XIVAPI v2 Status sheet (language=en / ja), the Status.csv
of thewakingsands/ffxiv-datamining-cn and -tc at one resolved commit each, and each chosen icon
from XIVAPI's asset endpoint; status_icons.py, which never touches the network, picks the
curated statuses, merges and writes them.

This is the only script that fetches game reference data; the static boundary check lets one
other Python script fetch: the CI-only release mirror, tools/release-mirror/sync_release.py.

Usage:
    python tools/duty-data-generator/generate.py [--version 2026-09-04] [--out-dir data/duties]
    python tools/duty-data-generator/generate.py --dry-run     # fetch and report, write nothing anywhere
    python tools/duty-data-generator/generate.py --add-party-size data/duties/cn.2026-09-04.json
        # add party_size to an existing file, pinned to the game version it was built from
    python tools/duty-data-generator/generate.py --add-name-preferences data/duties/cn.2026-09-04.json
        # add reviewed name-resolution preferences without changing existing duty facts;
        # a TC file is handled offline against its own rows (with_tc_name_preferences)
    python tools/duty-data-generator/generate.py --game-names [--version 2026-10-15] [--dry-run]
        # zh-TW / en / ja names into data/i18n, pinned to the duty file's game version
    python tools/duty-data-generator/generate.py --tc-catalogues --version 2026-10-24
        # TC-only native duty/roulette rows; --tc-ref pins the client export commit
    python tools/duty-data-generator/generate.py --mentor-pool [--dry-run]
        # independent current CN, TC and GLOBAL mentor roulette snapshots
    python tools/duty-data-generator/generate.py --status-icons [--dry-run]
        # status icons and names into src/Desktop/resources/icons; add --game-version <key>
        # --cn-ref <commit> --tc-ref <commit> to rebuild the versions statuses.json records
"""

from __future__ import annotations

import argparse
import csv
import datetime
import hashlib
import http.client
import io
import json
import os
import re
import ssl
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import game_names  # noqa: E402  (offline parse / merge / write half of --game-names)
import mentor_pool  # noqa: E402  (offline regional eligibility checks)
import output_files  # noqa: E402  (staged generator output replacement)
import tc_catalog  # noqa: E402  (offline TC catalogue parser; no cross-region fallback)
import status_icons  # noqa: E402  (offline pick / merge / write half of --status-icons)

XIVAPI_SHEET = "https://v2.xivapi.com/api/sheet/ContentFinderCondition"
# ContentMemberType is the game's own party composition row: MembersPerParty x PartyCount is
# the number of players the duty finder fills (4, 8, 24, ...). ContentType cannot tell an
# 8-player raid from a 24-player alliance raid; this can, without guessing from names.
XIVAPI_FIELDS = (
    "Name,ClassJobLevelRequired,ContentType.Name,TerritoryType.ExVersion.Name,"
    "ContentMemberType.MembersPerParty,ContentMemberType.PartyCount,"
    "HighEndDuty,MentorRoulette,TerritoryType.ContentFinderCondition.Name"
)
# Explicitly reviewed name-only resolution, not identity aliases or a general eligibility
# heuristic. A future game-data change must pass the reviewed fact checks below before the
# preferred row can be emitted. Both numeric identities remain available in every catalog.
NAME_MATCHING_PREFERENCES = {944: 69}
XIVAPI_PAGE_SIZE = 500
XIVAPI_MAX_PAGES = 10

# The Simplified Chinese names come from this sheet of ffxiv-datamining-cn (game_names.CN_REPOSITORY),
# fetched from one resolved commit of --cn-ref like the --game-names and --tc-catalogues sources,
# and that commit is recorded in provenance.datamining_cn.
DATAMINING_CN_SHEET = "ContentFinderCondition"

# --game-names: the three hosts it reads, all read-only. Every URL is built from these.
XIVAPI_SITE = "https://v2.xivapi.com"
XIVAPI_ROOT = XIVAPI_SITE + "/api"
GITHUB_API_ROOT = "https://api.github.com"
DATAMINING_RAW_ROOT = "https://raw.githubusercontent.com"
FETCH_ATTEMPTS = 3
# A redirect is followed only to https on one of these hosts, and only a few times: urllib alone
# follows ten, to any host, plain http included.
SOURCE_HOSTS = frozenset(urllib.parse.urlsplit(root).hostname
                         for root in (XIVAPI_SITE, GITHUB_API_ROOT, DATAMINING_RAW_ROOT))
MAX_REDIRECTS = 3
# Every answer is a few MiB at most (the largest is a datamining CSV); a longer one is not a source.
MAX_DOWNLOAD_BYTES = 64 * 1024 * 1024
# What a failed download or a source of the wrong shape raises; every mode ends on these with one line
# and writes nothing. Wrong JSON shapes raise KeyError / TypeError / AttributeError.
SOURCE_ERRORS = (urllib.error.URLError, ValueError, OSError, http.client.HTTPException, KeyError,
                 TypeError, AttributeError, csv.Error)

USER_AGENT ="MentorRecorder-duty-data-generator/1.0 (+local, no telemetry)"

# ContentType.Name (English, from the game's own ContentType sheet) to the category the UI
# groups by. Anything not listed becomes 其他 rather than being forced into a bucket.
#
# Alliance raids are deliberately not a separate category here: ContentFinderCondition's
# ContentType does not distinguish them from other raids. The distinction is carried by the
# separate party_size field (from ContentMemberType) instead of being folded into the category.
CATEGORY_BY_CONTENT_TYPE = {
    "Dungeons": "四人迷宫",
    "Guildhests": "行会令",
    "Trials": "讨伐歼灭战",
    "Raids": "大型任务",
    "PvP": "PVP",
    "Quest Battles": "任务战斗",
    "Treasure Hunt": "寻宝",
    "Deep Dungeons": "深层迷宫",
    "Adventuring Forays": "探索性任务",
    "Ultimate Raids": "绝境战",
    "V&C Dungeon Finder": "多变迷宫",
    "Chaotic Alliance Raid": "团队任务",
    "Duty Roulette": "随机任务",
    "Gold Saucer": "金碟游乐场",
    "The Masked Carnivale": "假面狂欢",
    "Disciples of the Land": "采集活动",
    "Eureka": "禁地探索",
    "Save the Queen": "南方战线",
    "Occult Crescent": "新月岛",
}

UNKNOWN_CATEGORY = "其他"


# --------------------------------------------------------------------------- fetching


class SourceRedirects(urllib.request.HTTPRedirectHandler):
    """Follows at most MAX_REDIRECTS redirects, each to an https URL on one of SOURCE_HOSTS."""

    max_redirections = MAX_REDIRECTS

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        target = urllib.parse.urlsplit(newurl)
        if target.scheme != "https" or target.hostname not in SOURCE_HOSTS:
            raise urllib.error.HTTPError(newurl, code, "redirect to a host this script does not read "
                                         "refused: %s" % newurl, headers, fp)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def http_get(url: str, timeout: int = 60, *, max_bytes: int | None = None) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    # TLS 1.2 or better, certificate verification on. Both are the defaults of a modern
    # Python; they are stated explicitly so that a downgrade would be a visible edit.
    context = ssl.create_default_context()
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    opener = urllib.request.build_opener(urllib.request.HTTPSHandler(context=context), SourceRedirects())
    limit = MAX_DOWNLOAD_BYTES if max_bytes is None else min(max_bytes, MAX_DOWNLOAD_BYTES)
    with opener.open(request, timeout=timeout) as response:
        body = response.read(limit + 1)
        if len(body) > limit:
            raise ValueError("download exceeds %d bytes: %s" % (limit, url))
        return body


def keep_raw(raw_dir: str | None, name: str, body: bytes) -> None:
    """Save one raw download under raw_dir; with no raw_dir (a dry run) keep nothing."""
    if raw_dir is None:
        return
    with open(os.path.join(raw_dir, name), "wb") as handle:
        handle.write(body)


def is_inside_repository(path: str) -> bool:
    """True when path is the repository or anything below it, after resolving links and case."""
    root = os.path.normcase(os.path.realpath(REPO))
    target = os.path.normcase(os.path.realpath(path))
    try:
        return os.path.commonpath([root, target]) == root
    except ValueError:
        # Different drives: never inside.
        return False


def checked_row_id(row, rows, source):
    """Reject ambiguous keys (including bool) and duplicates across all fetched pages."""
    key = row.get("row_id") if isinstance(row, dict) else None
    if type(key) is not int or key < 0 or key in rows:
        raise ValueError("%s invalid or repeated row %s" % (source, key))
    return key


def fetch_english_rows(raw_dir: str | None, game_version: str | None = None):
    """Page through ContentFinderCondition. Returns (rows, urls, digest, api_version).

    game_version pins every page to one XIVAPI game version (the key recorded as
    provenance.xivapi_game_version), so an existing data version can be rebuilt from the
    same game data it was first built from. raw_dir None keeps no raw download.
    """
    rows = {}
    urls = []
    pages = []
    after = 0
    api_version = None
    first_version = None
    for _ in range(XIVAPI_MAX_PAGES):
        params = {
            "fields": XIVAPI_FIELDS,
            "language": "en",
            "limit": XIVAPI_PAGE_SIZE,
            "after": after,
        }
        if game_version:
            params["version"] = game_version
        query = urllib.parse.urlencode(params)
        url = XIVAPI_SHEET + "?" + query
        urls.append(url)
        body = http_get_retrying(url)
        pages.append(body)
        document = json.loads(body.decode("utf-8"))
        page_version = document.get("version")
        # Every page must come from one game version (N3-4): unpinned, the pages of a run that
        # straddles a patch would mix two versions while provenance named only the last one. A
        # page that names no version cannot be shown to match the others, so it fails too.
        if not isinstance(page_version, str) or not page_version:
            raise ValueError(
                "XIVAPI ContentFinderCondition 第 %d 页没有给出游戏版本，无法确认各页来自同一版本。"
                % len(pages))
        if game_version and page_version != game_version:
            raise ValueError(
                "请求的 XIVAPI 游戏版本是 %s，ContentFinderCondition 第 %d 页却来自 %s。"
                % (game_version, len(pages), page_version))
        if first_version is None:
            first_version = page_version
        elif page_version != first_version:
            raise ValueError(
                "XIVAPI ContentFinderCondition 的各页来自不同的游戏版本（第 1 页 %s，第 %d 页 %s），"
                "多半是生成时恰逢数据更新；请稍后重新生成，或用 --game-version 固定版本。"
                % (first_version, len(pages), page_version))
        api_version = page_version
        page_rows = document.get("rows")
        if not isinstance(page_rows, list) or (not rows and not page_rows):
            raise ValueError("ContentFinderCondition 第 %d 页缺少有效的 rows 数据。" % len(pages))
        if not page_rows:
            break
        for row in page_rows:
            after = checked_row_id(row, rows, "ContentFinderCondition/en")
            rows[after] = row
        if len(page_rows) < XIVAPI_PAGE_SIZE:
            break
    else:
        # Reached only when the last allowed page still came back full, i.e. the sheet is
        # provably longer than XIVAPI_MAX_PAGES x XIVAPI_PAGE_SIZE rows. The loop used to fall
        # out of range() here without a word, and everything downstream treated the truncated
        # result as the whole sheet: a data/duties/*.json missing entries would ship with the
        # release, and the only symptom is a player seeing a duty named as the unknown one.
        raise ValueError(
            "ContentFinderCondition 分页已达到上限"
            "（%d 页 x %d 条），第 %d 页仍是满页，"
            "说明数据还没取完；请调大 XIVAPI_MAX_PAGES "
            "后重新生成。"
            % (XIVAPI_MAX_PAGES, XIVAPI_PAGE_SIZE, XIVAPI_MAX_PAGES))

    blob = b"".join(pages)
    # Named after the game version, so a backfill over several versions keeps each one's download.
    keep_raw(raw_dir, "xivapi_contentfindercondition.%s.json" % re.sub(r"[^A-Za-z0-9._-]", "_", api_version),
             blob)
    return rows, urls, hashlib.sha256(blob).hexdigest(), api_version


def fetch_chinese_names(raw_dir: str | None, ref: str = "master"):
    """Returns (names_by_row_id, fetch record, digest, territories_by_row_id). raw_dir None keeps no raw
    download.

    ref is resolved to one commit first and the CSV is read from that commit, so a shipped
    catalogue names the exact upstream source it was built from; the fetch record is what
    fetch_datamining_sheets returns (repository, ref, commit, commit_message, requests).
    """
    texts, fetched = fetch_datamining_sheets(
        game_names.CN_REPOSITORY, ref, (DATAMINING_CN_SHEET,), raw_dir)
    csv_request = fetched["requests"][-1]
    text = texts[DATAMINING_CN_SHEET]
    return parse_cn_csv(text), fetched, csv_request["sha256"], parse_cn_territories(text)


def cn_csv_column(text: str, column: str):
    """row_id -> the stripped value of one column of a SaintCoinach-style export.

    Line 1 is the column key row, line 2 the column names, line 3 the column types, and the
    data follows. The column is located by name rather than by index so a schema change
    upstream fails loudly instead of silently shifting every value by one column.
    """
    reader = csv.reader(io.StringIO(text))
    values = {}
    index = None
    for line, row in enumerate(reader):
        if line == 0 or line == 2:
            continue
        if line == 1:
            if column not in row:
                raise ValueError("the CN CSV has no %s column; upstream schema changed" % column)
            index = row.index(column)
            continue
        if not row or index is None or len(row) <= index:
            continue
        try:
            row_id = int(row[0])
        except ValueError:
            continue
        values[row_id] = row[index].strip()
    return values


def parse_cn_csv(text: str):
    """Extract row_id -> Chinese name from a SaintCoinach-style export (cn_csv_column)."""
    names = {row_id: value for row_id, value in cn_csv_column(text, "Name").items() if value}
    if not names:
        raise ValueError("the CN CSV contains no named duty rows; refusing an empty catalogue")
    return names


def parse_cn_territories(text: str):
    """row_id -> the CN client's TerritoryType, for the rows where it names one (a positive number;
    0 is no territory, as build_rows reads XIVAPI's)."""
    territories = {}
    for row_id, value in cn_csv_column(text, "TerritoryType").items():
        territory = game_names.territory_of(value)
        if territory:
            territories[row_id] = territory
    return territories


def audit_cn_territories(english_rows, chinese_names, cn_territories):
    """The CN-named content ids whose CN-client territory differs from XIVAPI's (global) one.

    The CN catalogue is looked up by the territory the CN client sends, so its rows take the CN
    client's own TerritoryType (build_rows); XIVAPI describes the global client, which may already
    have moved a remastered duty to a new territory. As in game_names.TerritoryAudit, a CN column
    readable on too few named rows, or disagreeing on too many, means the export changed shape or
    its row ids shifted, and stops the run (game_names.SourceError, a ValueError).
    """
    audit = game_names.TerritoryAudit(("zh-Hans",), reference="XIVAPI")
    for row_id in sorted(chinese_names):
        fields = (english_rows.get(row_id) or {}).get("fields") or {}
        audit.note("zh-Hans", row_id, cn_territories.get(row_id), linked(fields.get("TerritoryType")) or None)
    audit.verify()
    return audit.mismatches["zh-Hans"]


# --------------------------------------------------------------------------- building


def linked(field):
    """Value of a linked field: the numeric target, or None."""
    if not isinstance(field, dict):
        return None
    return field.get("value")


def nested_name(field):
    if not isinstance(field, dict):
        return None
    fields = field.get("fields")
    if not isinstance(fields, dict):
        return None
    value = fields.get("Name")
    return value if isinstance(value, str) and value else None


def deep_name(field, key):
    """Name of a link reached through one more link, for example TerritoryType.ExVersion."""
    if not isinstance(field, dict):
        return None
    fields = field.get("fields")
    if not isinstance(fields, dict):
        return None
    return nested_name(fields.get(key))


def party_size(field):
    """Players the duty finder fills: MembersPerParty x PartyCount, or None.

    4 for a light party, 8 for a full party, 24 for an alliance of three parties. A row that
    does not state its composition is None rather than a guess.
    """
    if not isinstance(field, dict):
        return None
    fields = field.get("fields")
    if not isinstance(fields, dict):
        return None
    members = fields.get("MembersPerParty")
    parties = fields.get("PartyCount")
    if isinstance(members, bool) or isinstance(parties, bool):
        return None
    if not isinstance(members, int) or not isinstance(parties, int):
        return None
    if members <= 0 or parties <= 0:
        return None
    return members * parties


def name_matching_preferences(english_rows, *, require_complete=False):
    """Return reviewed preferred-id -> duplicate-id rules after checking source facts.

    Direct row-building tests may use tiny fixtures with neither member. Production CLI modes
    require_complete=True so a fetch missing both members is never mistaken for a valid empty
    rule set. The reviewed pair must still be a same-name, level-90, eight-player normal trial.
    Qualification fields never cause unrelated entries to be preferred automatically.
    """
    result = {}
    for preferred, duplicate in NAME_MATCHING_PREFERENCES.items():
        if preferred not in english_rows and duplicate not in english_rows:
            if not require_complete:
                continue
        if preferred not in english_rows or duplicate not in english_rows:
            raise ValueError("name preference %d/%d needs both source rows" % (preferred, duplicate))
        preferred_fields = english_rows[preferred].get("fields") or {}
        duplicate_fields = english_rows[duplicate].get("fields") or {}
        preferred_name = preferred_fields.get("Name")
        duplicate_name = duplicate_fields.get("Name")
        if (not isinstance(preferred_name, str) or not preferred_name.strip()
                or not isinstance(duplicate_name, str)
                or preferred_name.strip().casefold() != duplicate_name.strip().casefold()):
            raise ValueError("name preference %d/%d no longer has the same English name"
                             % (preferred, duplicate))
        for row_id, fields in ((preferred, preferred_fields), (duplicate, duplicate_fields)):
            territory_fields = (fields.get("TerritoryType") or {}).get("fields") or {}
            backlink = linked(territory_fields.get("ContentFinderCondition"))
            if (nested_name(fields.get("ContentType")) != "Trials"
                    or type(fields.get("ClassJobLevelRequired")) is not int
                    or fields["ClassJobLevelRequired"] != 90
                    or party_size(fields.get("ContentMemberType")) != 8
                    or fields.get("HighEndDuty") is not False
                    or fields.get("MentorRoulette") is not (row_id == preferred)
                    or type(backlink) is not int or backlink != preferred):
                raise ValueError("name preference %d/%d source facts changed at row %d"
                                 % (preferred, duplicate, row_id))
        result[preferred] = duplicate
    return result


def preference_rules(preferences):
    return [{"preferred_content_id": preferred, "duplicate_content_id": duplicate}
            for preferred, duplicate in sorted(preferences.items())]


def build_rows(english_rows, chinese_names, language, territories=None):
    """Builds the duty rows of one localisation. Sorted by content_id for a stable diff.

    territories (row_id -> territory) replaces XIVAPI's territory where it has one: the CN rows
    take the CN client's own (audit_cn_territories).
    """
    preferences = name_matching_preferences(english_rows)
    duties = []
    for row_id in sorted(english_rows):
        row = english_rows[row_id]
        fields = row.get("fields") or {}
        english = (fields.get("Name") or "").strip()
        chinese = chinese_names.get(row_id, "").strip()
        name = chinese if language == "zh-Hans" else english
        if not name:
            continue
        territory = (territories or {}).get(row_id) or linked(fields.get("TerritoryType"))
        duties.append({
            "content_id": row_id,
            "territory_id": territory if territory else None,
            "localized_name": name,
            "duty_category": CATEGORY_BY_CONTENT_TYPE.get(
                nested_name(fields.get("ContentType")) or "", UNKNOWN_CATEGORY),
            "expansion": deep_name(fields.get("TerritoryType"), "ExVersion") or "UNKNOWN",
            "level": int(fields.get("ClassJobLevelRequired") or 0),
            "party_size": party_size(fields.get("ContentMemberType")),
            "enabled": True,
        })
        if row_id in preferences:
            duties[-1]["preferred_for_name_matching"] = True
    return duties


def with_name_preferences(document, english_rows, source):
    """Append reviewed name-only preferences; retain existing facts, order and source hashes.

    The historical file must still contain both enabled, same-localized-name identities.
    This supplements the original provenance rather than rewriting its old fetch metadata.
    """
    existing = {row.get("content_id"): row for row in document.get("duties") or []}
    for preferred, duplicate in NAME_MATCHING_PREFERENCES.items():
        pair_ids = {preferred, duplicate}
        if pair_ids.intersection(existing) and not pair_ids.issubset(english_rows):
            raise ValueError("existing duty document rows %d/%d need both source rows"
                             % (preferred, duplicate))
    preferences = name_matching_preferences(english_rows)
    for preferred, duplicate in preferences.items():
        pair = [existing.get(row_id) for row_id in (preferred, duplicate)]
        if any(row is None or row.get("enabled") is not True for row in pair):
            raise ValueError("existing duty document needs both enabled rows %d/%d"
                             % (preferred, duplicate))
        names = [row.get("localized_name") for row in pair]
        if (not all(isinstance(name, str) and name.strip() for name in names)
                or names[0].strip().casefold() != names[1].strip().casefold()):
            raise ValueError("existing duty document rows %d/%d no longer share a name"
                             % (preferred, duplicate))
    duties = []
    for row in document.get("duties") or []:
        updated = dict(row)
        if row.get("content_id") in preferences:
            updated["preferred_for_name_matching"] = True
        elif row.get("preferred_for_name_matching") is True:
            raise ValueError("unreviewed preferred_for_name_matching at row %s"
                             % row.get("content_id"))
        duties.append(updated)
    provenance = dict(document.get("provenance") or {})
    provenance["name_matching"] = dict(source, rules=preference_rules(preferences))
    return dict(document, provenance=provenance, duties=duties)


TC_NAME_MATCHING_BASIS = (
    "Content ids reviewed against XIVAPI for the CN/GLOBAL tables (NAME_MATCHING_PREFERENCES); "
    "a content id is the same duty on every service. The TC export carries no English name or "
    "MentorRoulette flag to review again, so each rule was applied offline only after the TC rows "
    "were checked: both enabled, one shared localized name, the same required level, two territories."
)


def with_tc_name_preferences(document):
    """Apply the reviewed name preferences to a TC duty document, offline (audit 2026-11-03 H2-6).

    TC lists 69 and 944 under one name, so without the preference a TC record named that way
    resolves to no duty. A rule applies only while the TC pair still looks like the reviewed one;
    a pair the export lacks is left alone, and a pair that no longer matches is refused for review.
    Row order, every other field and the rest of the provenance stay as they are.
    """
    rows = {row.get("content_id"): row for row in document.get("duties") or []}
    applied = {}
    for preferred, duplicate in NAME_MATCHING_PREFERENCES.items():
        pair = [rows.get(preferred), rows.get(duplicate)]
        if pair[0] is None or pair[1] is None:
            continue
        names = [row.get("localized_name") for row in pair]
        if (any(row.get("enabled") is not True for row in pair)
                or not all(isinstance(name, str) and name.strip() for name in names)
                or names[0].strip() != names[1].strip()
                or pair[0].get("level") != pair[1].get("level")
                or pair[0].get("territory_id") == pair[1].get("territory_id")):
            raise ValueError("TC rows %d/%d no longer match the reviewed name preference"
                             % (preferred, duplicate))
        applied[preferred] = duplicate
    duties = []
    for row in document.get("duties") or []:
        updated = dict(row)
        if row.get("content_id") in applied:
            updated["preferred_for_name_matching"] = True
        elif row.get("preferred_for_name_matching") is True:
            raise ValueError("unreviewed preferred_for_name_matching at row %s"
                             % row.get("content_id"))
        duties.append(updated)
    provenance = dict(document.get("provenance") or {})
    provenance["name_matching"] = {"basis": TC_NAME_MATCHING_BASIS,
                                   "rules": preference_rules(applied)}
    return dict(document, provenance=provenance, duties=duties)


def add_name_preferences_to_files(paths, raw_dir, game_version=None, *, dry_run=False):
    """Backfill at each file's original game version, validating all files before writing."""
    try:
        documents = []
        for path in paths:
            with io.open(path, "r", encoding="utf-8") as handle:
                document = json.load(handle)
            if document.get("region") == "TC":
                # Built from the TC client export, not XIVAPI: checked offline against its own rows.
                if game_version is not None:
                    raise ValueError("%s is a TC table; --game-version does not apply" % path)
                documents.append((path, document, None))
                continue
            pinned = (document.get("provenance") or {}).get("xivapi_game_version")
            if not isinstance(pinned, str) or not pinned:
                raise ValueError("%s records no xivapi_game_version" % path)
            if game_version is not None and game_version != pinned:
                raise ValueError("%s records version %s; refusing override %s"
                                 % (path, pinned, game_version))
            documents.append((path, document, pinned))
        fetched = {}
        for _, _, pinned in documents:
            if pinned is not None and pinned not in fetched:
                rows, urls, digest, api_version = fetch_english_rows(raw_dir, pinned)
                if api_version != pinned:
                    raise ValueError("asked XIVAPI for game version %s, got %s"
                                     % (pinned, api_version))
                name_matching_preferences(rows, require_complete=True)
                fetched[pinned] = (rows, {"fields": XIVAPI_FIELDS,
                    "fetched_at_utc": utc_timestamp(), "xivapi_game_version": api_version,
                    "xivapi_urls": urls, "xivapi_sha256": digest})
        updated = [(path, with_tc_name_preferences(document) if pinned is None
                        else with_name_preferences(document, *fetched[pinned]))
                   for path, document, pinned in documents]
    except SOURCE_ERRORS as error:
        print("FAILED to add name preferences: %s" % error, file=sys.stderr)
        print("no file was written", file=sys.stderr)
        return 1
    for path, result in updated:
        print("%s: %d reviewed name preference(s)" %
              (path, len(result["provenance"]["name_matching"]["rules"])))
    if dry_run:
        print("dry run: nothing written")
        return 0
    return write_catalogues(updated)


def with_party_size(document, english_rows, source):
    """A copy of an existing duty document with party_size filled in from english_rows.

    Every other field, the key order inside each row and the row order stay exactly as they
    were: this is how a data version that was generated before party_size existed gains the
    field without also picking up whatever changed upstream since (new rows, renamed duties).
    The fetch that supplied the value is recorded under provenance.party_size.
    """
    duties = []
    missing = 0
    for row in document.get("duties") or []:
        source_row = english_rows.get(row.get("content_id"))
        value = party_size((source_row or {}).get("fields", {}).get("ContentMemberType"))
        if value is None:
            missing += 1
        updated = {}
        for key, item in row.items():
            if key == "party_size":
                continue
            if key == "enabled" and "party_size" not in updated:
                updated["party_size"] = value
            updated[key] = item
            if key == "level":
                updated["party_size"] = value
        if "party_size" not in updated:
            updated["party_size"] = value
        duties.append(updated)

    provenance = dict(document.get("provenance") or {})
    provenance["party_size"] = dict(source, rows_without_party_size=missing)
    result = dict(document)
    result["provenance"] = provenance
    result["duties"] = duties
    return result


def add_party_size_to_files(paths, raw_dir, game_version=None, *, dry_run=False):
    """--add-party-size: rewrite existing files in place. Returns a process exit code."""
    documents = []
    try:
        for path in paths:
            with io.open(path, "r", encoding="utf-8") as handle:
                document = json.load(handle)
            if not isinstance(document, dict) or document.get("region") not in ("CN", "GLOBAL"):
                raise ValueError("%s is not a CN or GLOBAL duty table; "
                                 "use --tc-catalogues for TC data" % path)
            # The version the file records wins; --game-version only stands in where it records none.
            recorded = (document.get("provenance") or {}).get("xivapi_game_version")
            if recorded and game_version and game_version != recorded:
                raise ValueError("%s records version %s; refusing override %s"
                                 % (path, recorded, game_version))
            pinned = recorded or game_version
            if not isinstance(pinned, str) or not pinned:
                raise ValueError("%s records no xivapi_game_version; pass --game-version" % path)
            documents.append((path, document, pinned))
    except (OSError, ValueError, AttributeError) as error:
        print("FAILED to read party-size inputs: %s" % error, file=sys.stderr)
        print("no file was written", file=sys.stderr)
        return 1

    fetched = {}
    for _, _, pinned in documents:
        if pinned not in fetched:
            try:
                rows, urls, digest, api_version = fetch_english_rows(raw_dir, pinned)
            except SOURCE_ERRORS as error:
                print("FAILED to fetch XIVAPI ContentFinderCondition: %s" % error,
                      file=sys.stderr)
                print("no file was written", file=sys.stderr)
                return 1
            if api_version != pinned:
                print("FAILED: asked XIVAPI for game version %s, got %s" % (pinned, api_version),
                      file=sys.stderr)
                return 1
            fetched[pinned] = (rows, {
                "fields": "ContentMemberType.MembersPerParty * ContentMemberType.PartyCount",
                "fetched_at_utc": datetime.datetime.now(datetime.timezone.utc)
                .strftime("%Y-%m-%dT%H:%M:%S.000Z"),
                "xivapi_game_version": api_version,
                "xivapi_urls": urls,
                "xivapi_sha256": digest,
            })

    updated = []
    for path, document, pinned in documents:
        rows, source = fetched[pinned]
        result = with_party_size(document, rows, source)
        counts = party_size_counts(result["duties"])
        if not any(size is not None for size in counts):
            print("FAILED: no usable party sizes for %s; no file was written" % path, file=sys.stderr)
            return 1
        updated.append((path, result))
        print("%s: %d rows" % (path, len(result["duties"])))
        for size, count in sorted(counts.items(), key=lambda item: str(item[0])):
            print("  party_size %-5s %d" % (size, count))

    if dry_run:
        print("dry run: nothing written")
        return 0

    return write_catalogues(updated)


def party_size_counts(duties):
    """party_size -> number of rows, for the run summary."""
    counts = {}
    for row in duties:
        key = row.get("party_size")
        counts[key] = counts.get(key, 0) + 1
    return counts


def build_document(region, language, version, duties, provenance):
    return {
        "schema_version": 1,
        "region": region,
        "language": language,
        "data_version": version,
        "sample": False,
        "updated_at_utc": provenance["fetched_at_utc"],
        "source": (
            "Generated by tools/duty-data-generator/generate.py from XIVAPI v2 and the "
            "thewakingsands/ffxiv-datamining-cn CSV export (community export of the Chinese "
            "client text; no licence file upstream, credited here as the source). Display "
            "data only: it never identifies a roulette and never makes a protocol profile "
            "usable. The duty names are FINAL FANTASY XIV game text, © SQUARE ENIX CO., LTD., "
            "used for non-commercial display under the FINAL FANTASY XIV Materials Usage "
            "License with attribution."
        ),
        "provenance": provenance,
        "duties": duties,
    }


def make_provenance(urls, digests, counts, api_version, cn_fetched):
    """cn_fetched is the ffxiv-datamining-cn fetch record from fetch_chinese_names."""
    return {
        "fetched_at_utc": datetime.datetime.now(datetime.timezone.utc)
        .strftime("%Y-%m-%dT%H:%M:%S.000Z"),
        "xivapi_urls": urls,
        "xivapi_sha256": digests["xivapi"],
        "xivapi_game_version": api_version,
        "datamining_cn_url": cn_fetched["requests"][-1]["url"],
        "datamining_cn_sha256": digests["cn"],
        "datamining_cn": game_names.datamining_provenance(cn_fetched),
        "row_counts": counts,
        "note": (
            "Raw downloads are kept outside the repository; only their SHA-256 digests are "
            "recorded here so the result stays reproducible without redistributing upstream "
            "data."
        ),
    }


def write_document(path, document):
    write_documents([(path, document)])


def catalogue_bytes(document):
    return (json.dumps(document, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def write_documents(documents):
    # Resolve symlinks as the original in-place writer did when opening its destination.
    files = {os.path.realpath(path): catalogue_bytes(document) for path, document in documents}
    # A writable directory permits replacing a read-only file on POSIX. Keep the catalogue
    # writer's original permission check without truncating the file before all outputs are ready.
    for path in files:
        try:
            descriptor = os.open(path, os.O_WRONLY)
        except FileNotFoundError:
            continue
        os.close(descriptor)
    output_files.write_files(files)


def write_catalogues(documents):
    """Write all duty catalogue outputs and report their paths only after success."""
    try:
        write_documents(documents)
    except (OSError, ValueError) as error:
        print("FAILED to write catalogues: %s" % error, file=sys.stderr)
        return 1
    for path, _ in documents:
        print("wrote %s" % path)
    return 0


# --------------------------------------------------------------------------- game names: fetching


def utc_timestamp():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.000Z")


def http_get_retrying(url, *, max_bytes=None):
    """http_get with a short retry for dropped connections; a 4xx answer is not retried."""
    options = {} if max_bytes is None else {"max_bytes": max_bytes}
    for attempt in range(1, FETCH_ATTEMPTS + 1):
        try:
            return http_get(url, **options)
        except urllib.error.HTTPError as error:
            if error.code < 500 or attempt == FETCH_ATTEMPTS:
                raise
        except (urllib.error.URLError, OSError, http.client.HTTPException):
            if attempt == FETCH_ATTEMPTS:
                raise
        time.sleep(2 * attempt)
    raise AssertionError("unreachable")


def fetch_recorded(url, requests, raw_dir, raw_name):
    """Fetch url, record {url, sha256}, keep the raw body under raw_dir (None keeps nothing)."""
    body = http_get_retrying(url)
    requests.append({"url": url, "sha256": hashlib.sha256(body).hexdigest()})
    keep_raw(raw_dir, raw_name, body)
    return body


def fetch_name_sheet(sheet, fields, language, game_version, requests, raw_dir, max_pages=None):
    """Every row of one sheet in one language, {row_id: fields}, all pages at one version.

    max_pages defaults to XIVAPI_MAX_PAGES; a longer sheet (Status) passes its own limit.
    """
    rows = {}
    after = None
    page_limit = max_pages or XIVAPI_MAX_PAGES
    for page in range(1, page_limit + 1):
        params = {"fields": fields, "language": language, "limit": XIVAPI_PAGE_SIZE}
        if after is not None:
            params["after"] = after
        if game_version:
            params["version"] = game_version
        url = "%s/sheet/%s?%s" % (XIVAPI_ROOT, sheet, urllib.parse.urlencode(params))
        body = fetch_recorded(url, requests, raw_dir,
                              "xivapi.%s.%s.%d.json" % (sheet, language, page))
        document = json.loads(body.decode("utf-8"))
        if game_version and document.get("version") != game_version:
            raise ValueError("asked XIVAPI for game version %s, %s/%s answered %s"
                             % (game_version, sheet, language, document.get("version")))
        page_rows = document.get("rows")
        if not isinstance(page_rows, list):
            raise ValueError("%s/%s has no valid rows array" % (sheet, language))
        for row in page_rows:
            after = checked_row_id(row, rows, "%s/%s" % (sheet, language))
            rows[after] = row.get("fields") or {}
        if len(page_rows) < XIVAPI_PAGE_SIZE:
            return rows
    raise ValueError("%s/%s still returned a full page after %d pages; raise XIVAPI_MAX_PAGES "
                     "or the sheet's own page limit" % (sheet, language, page_limit))


def resolve_xivapi_version(game_version, requests, raw_dir):
    """(version key, patch names such as ["7.55x2"]) from XIVAPI's version list.

    None asks for the key XIVAPI currently names "latest", so every later request is pinned
    to one version even when the caller did not choose one.
    """
    body = fetch_recorded(XIVAPI_ROOT + "/version", requests, raw_dir, "xivapi.version.json")
    for entry in json.loads(body.decode("utf-8")).get("versions") or []:
        names = entry.get("names", [])
        if not isinstance(names, list) or not all(isinstance(name, str) for name in names):
            raise ValueError("XIVAPI version names must be an array of strings")
        if game_version is None:
            if "latest" not in names:
                continue
            game_version = entry.get("key")
            break
        if entry.get("key") == game_version:
            break
    else:
        if game_version is None:
            raise ValueError("XIVAPI's version list names no latest version")
        names = []  # An explicit key may no longer have an alias in the listing.
    if not isinstance(game_version, str) or not game_version.strip():
        raise ValueError("XIVAPI did not identify a game version")
    return game_version, names


def fetch_xivapi_names(game_version, raw_dir):
    """({sheet: {language: rows}} for game_names.XIVAPI_FIELDS, provenance block)."""
    requests = []
    game_version, names = resolve_xivapi_version(game_version, requests, raw_dir)
    sheets = {sheet: {language: fetch_name_sheet(sheet, fields, language, game_version,
                                                 requests, raw_dir)
                      for language in game_names.XIVAPI_LANGUAGES}
              for sheet, fields in game_names.XIVAPI_FIELDS.items()}
    provenance = {
        "url": XIVAPI_SITE,
        "languages": list(game_names.XIVAPI_LANGUAGES),
        "game_version": game_version,
        "game_version_names": names,
        "fields": dict(game_names.XIVAPI_FIELDS),
        "requests": requests,
    }
    return sheets, provenance


def resolve_commit(repository, ref, requests, raw_dir):
    """(commit sha, commit message) of ref, so every CSV comes from one recorded commit.

    The list endpoint is used because the single-commit one also returns every changed file's
    patch, which for a datamining commit runs to megabytes.
    """
    url = "%s/repos/%s/commits?%s" % (GITHUB_API_ROOT, repository,
                                      urllib.parse.urlencode({"sha": ref, "per_page": 1}))
    body = fetch_recorded(url, requests, raw_dir, "%s.commit.json" % repository.split("/")[1])
    listing = json.loads(body.decode("utf-8"))
    document = listing[0] if isinstance(listing, list) and listing else {}
    sha = document.get("sha") or ""
    if not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise ValueError("GitHub returned no commit for %s@%s" % (repository, ref))
    return sha, ((document.get("commit") or {}).get("message") or "").strip()


def fetch_datamining_sheets(repository, ref, sheets, raw_dir):
    """({sheet: CSV text}, fetch record) for each sheet, all from one resolved commit."""
    requests = []
    sha, message = resolve_commit(repository, ref, requests, raw_dir)
    short = repository.split("/")[1]
    texts = {}
    for sheet in sheets:
        url = "%s/%s/%s/%s.csv" % (DATAMINING_RAW_ROOT, repository, sha, sheet)
        body = fetch_recorded(url, requests, raw_dir, "%s.%s.csv" % (short, sheet))
        texts[sheet] = body.decode("utf-8-sig")
    return texts, {"repository": "https://github.com/" + repository, "ref": ref,
                   "commit": sha, "commit_message": message, "requests": requests}


# --------------------------------------------------------------------------- game names: run


def choose_game_version(requested, pinned):
    """--game-version, else the duty file's version; 'latest' resolves later (None)."""
    if requested == "latest":
        return None
    if requested:
        return requested
    if not pinned:
        raise game_names.SourceError("the duty file records no xivapi_game_version; pass "
                                     "--game-version <key> or --game-version latest")
    return pinned


def gather_game_names(args, raw_dir, converter):
    """(maps, provenance, base paths): every fetch, then the offline merge. Raises on failure."""
    base, data_version, pinned = game_names.load_base(args.duties, args.jobs, args.roulettes)
    game_version = choose_game_version(args.game_version, pinned)
    xivapi, xivapi_provenance = fetch_xivapi_names(game_version, raw_dir)
    tc_texts, tc_fetched = fetch_datamining_sheets(
        game_names.TC_REPOSITORY, args.tc_ref, game_names.TC_COLUMNS, raw_dir)
    cn_texts, cn_fetched = fetch_datamining_sheets(
        game_names.CN_REPOSITORY, args.cn_ref, game_names.CN_COLUMNS, raw_dir)
    maps = game_names.build_maps(
        base, xivapi, game_names.parse_sheets(tc_texts, game_names.TC_COLUMNS),
        game_names.parse_sheets(cn_texts, game_names.CN_COLUMNS), converter,
        CATEGORY_BY_CONTENT_TYPE)
    provenance = game_names.make_provenance(utc_timestamp(), xivapi_provenance, tc_fetched,
                                            cn_fetched, converter.info)
    base_paths = {
        "duties": game_names.repository_path(args.duties),
        "duties_data_version": data_version,
        "jobs": game_names.repository_path(args.jobs),
        "roulettes": game_names.repository_path(args.roulettes),
    }
    return maps, provenance, base_paths


def run_game_names(args, raw_dir, version):
    """--game-names: returns a process exit code; writes nothing unless every step succeeded."""
    converter = game_names.Converter()
    try:
        maps, provenance, base_paths = gather_game_names(args, raw_dir, converter)
    except SOURCE_ERRORS as error:
        # Wrong JSON shapes (KeyError / TypeError / AttributeError) end here too: one line
        # instead of a traceback, and nothing has been written yet.
        print("FAILED: %s: %s" % (type(error).__name__, error), file=sys.stderr)
        print("no file was written; the existing data/i18n files are unchanged", file=sys.stderr)
        return 1
    game_names.report(maps, provenance, raw_dir)
    if args.dry_run:
        print("dry run: nothing written")
        return 0
    out_dir = args.out_dir or os.path.join(REPO, "data", "i18n")
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, "game-names.%s.json" % version)
    try:
        game_names.write_document(path, game_names.build_document(version, base_paths, maps,
                                                                  provenance))
    except (OSError, ValueError) as error:
        print("FAILED to write %s: %s" % (path, error), file=sys.stderr)
        return 1
    print("wrote %s" % path)
    return 0


# --------------------------------------------------------------------------- status icons: run


def status_asset_url(source_path, game_version):
    """XIVAPI's PNG of one game icon (an _hr1.tex path), at the version the sheet was read at."""
    return "%s/asset?path=%s&format=png&version=%s" % (
        XIVAPI_ROOT, urllib.parse.quote(source_path, safe="/"), urllib.parse.quote(game_version))


def gather_status_icons(args, raw_dir, version, converter):
    """(manifest header, rows, {icon_id: PNG}): every download, then the offline merge.

    Raises on any failure; nothing is written here.
    """
    status_icons.check_curation()
    fetched_at = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0)
    requests = []
    game_version = None if args.game_version in (None, "latest") else args.game_version
    game_version, version_names = resolve_xivapi_version(game_version, requests, raw_dir)
    sheets = {language: status_icons.xivapi_rows(fetch_name_sheet(
                  status_icons.SHEET, status_icons.XIVAPI_FIELDS, language, game_version,
                  requests, raw_dir, max_pages=status_icons.XIVAPI_MAX_PAGES))
              for language in status_icons.XIVAPI_LANGUAGES}
    cn_texts, cn_fetched = fetch_datamining_sheets(
        game_names.CN_REPOSITORY, args.cn_ref, [status_icons.SHEET], raw_dir)
    tc_texts, tc_fetched = fetch_datamining_sheets(
        game_names.TC_REPOSITORY, args.tc_ref, [status_icons.SHEET], raw_dir)
    rows = status_icons.merge_rows(sheets,
                                   status_icons.parse_status_csv(cn_texts[status_icons.SHEET]),
                                   status_icons.parse_status_csv(tc_texts[status_icons.SHEET]))
    built = status_icons.build_rows(rows, converter)
    icons = {}
    for row in built:
        if row["icon_id"] not in icons:
            body = http_get_retrying(status_asset_url(row["source_path"], game_version),
                                     max_bytes=status_icons.MAX_ICON_PNG_BYTES)
            keep_raw(raw_dir, "icon_%d.png" % row["icon_id"], body)
            icons[row["icon_id"]] = body
    xivapi = {
        "url": XIVAPI_SITE,
        "game_version": game_version,
        "game_version_names": [name for name in version_names if name != "latest"],
        "languages": list(status_icons.XIVAPI_LANGUAGES),
        "fields": status_icons.XIVAPI_FIELDS,
        "asset_url_template": XIVAPI_ROOT + "/asset?path={source_path}&format=png&version="
                              + game_version,
        "requests": requests,
    }
    header = status_icons.build_header(
        version, fetched_at.isoformat().replace("+00:00", "Z"), xivapi,
        status_icons.datamining_provenance(cn_fetched),
        status_icons.datamining_provenance(tc_fetched), converter.info)
    return header, status_icons.with_icons(built, icons), icons


def run_status_icons(args, raw_dir, version):
    """--status-icons: returns a process exit code; writes nothing unless every step succeeded."""
    converter = game_names.Converter()
    try:
        header, rows, icons = gather_status_icons(args, raw_dir, version, converter)
    except SOURCE_ERRORS as error:
        print("FAILED: %s: %s" % (type(error).__name__, error), file=sys.stderr)
        print("no file was written; the bundled status icons are unchanged", file=sys.stderr)
        return 1
    status_icons.print_table(rows)
    print("raw downloads: %s" % (raw_dir or "not kept (dry run)"))
    if args.dry_run:
        print("dry run: nothing written")
        return 0
    icon_root = args.out_dir or status_icons.ICON_ROOT
    try:
        manifest = status_icons.write_outputs(icon_root, header, rows, icons)
    except (OSError, ValueError) as error:
        print("FAILED to write %s: %s" % (icon_root, error), file=sys.stderr)
        return 1
    print("wrote %d statuses, %d icons (%d bytes) and %s"
          % (len(rows), len(icons), sum(len(body) for body in icons.values()), manifest))
    return 0


# --------------------------------------------------------------------------- entry point


def add_game_names_arguments(parser):
    parser.add_argument("--game-names", action="store_true",
                        help="write data/i18n/game-names.<version>.json (zh-TW / en / ja names) "
                             "instead of duty files; --game-version defaults to the one the "
                             "duty file records, 'latest' asks for XIVAPI's newest")
    parser.add_argument("--duties", default=game_names.latest_duty_file(),
                        help="--game-names: zh-Hans duty file whose ids to cover; newest by default")
    parser.add_argument("--jobs", default=os.path.join(REPO, "data", "jobs", "jobs.json"),
                        help="--game-names: zh-Hans job file")
    parser.add_argument("--roulettes", default=os.path.join(REPO, "data", "roulettes", "cn.json"),
                        help="--game-names: zh-Hans roulette file")
    parser.add_argument("--tc-ref", default="main",
                        help="--game-names / --tc-catalogues / --status-icons: "
                             "ffxiv-datamining-tc branch or commit")
    parser.add_argument("--cn-ref", default="master",
                        help="ordinary run / --game-names / --status-icons: ffxiv-datamining-cn "
                             "branch or commit, resolved to one commit that provenance records")


def check_game_names_arguments(parser, args):
    if args.add_party_size or args.add_name_preferences:
        parser.error("--game-names and duty backfill modes are separate runs")
    if not args.duties:
        parser.error("no data/duties/cn.<date>.json found; pass --duties")


def run_tc_catalogues(args, raw_dir, version):
    """Fetch one pinned TC export and validate both documents before writing either."""
    try:
        texts, fetched = fetch_datamining_sheets(
            tc_catalog.REPOSITORY, args.tc_ref, tc_catalog.SHEETS, raw_dir)
        timestamp = args.tc_fetched_at or utc_timestamp()
        duties, roulettes = tc_catalog.build_catalogues(texts, fetched, version, timestamp)
        duties = with_tc_name_preferences(duties)
    except SOURCE_ERRORS as error:
        print("FAILED to generate TC catalogues: %s" % error, file=sys.stderr)
        print("no catalogue was written; existing TC data is unchanged", file=sys.stderr)
        return 1
    print("TC source commit: %s" % fetched["commit"])
    print("TC client build: %s" % duties["provenance"]["client_build"])
    print("TC named duties: %d; named roulettes: %d" %
          (len(duties["duties"]), len(roulettes["roulettes"])))
    print("TC duties without named party-size columns: %d" %
          duties["provenance"]["party_size_missing_named_columns"])
    print("raw downloads: %s" % (raw_dir or "not kept (dry run)"))
    if args.dry_run:
        print("dry run: nothing written")
        return 0
    duty_dir = args.out_dir or os.path.join(REPO, "data", "duties")
    roulette_dir = args.roulettes_out_dir or os.path.join(REPO, "data", "roulettes")
    duty_path = os.path.join(duty_dir, "tc.%s.json" % version)
    roulette_path = os.path.join(roulette_dir, "tc.json")
    return write_catalogues([(duty_path, duties), (roulette_path, roulettes)])


def run_mentor_pool(args, raw_dir):
    """Fetch each region independently. No target changes until all inputs validate."""
    generation = int(time.time())
    documents = []
    sheet = mentor_pool.SHEET
    try:
        for region, repo, ref in (("CN", game_names.CN_REPOSITORY, args.cn_ref),
                                  ("TC", game_names.TC_REPOSITORY, args.tc_ref)):
            texts, fetched = fetch_datamining_sheets(repo, ref, [sheet], raw_dir)
            source = game_names.datamining_provenance(fetched)
            rows = mentor_pool.parse_export(region, texts[sheet], source)
            documents.append(mentor_pool.snapshot(region, generation, source["client_version"],
                                                  rows, source))
        requests = []
        requested = None if args.game_version == "latest" else args.game_version
        key, names = resolve_xivapi_version(requested, requests, raw_dir)
        rows = fetch_name_sheet(sheet, "Name,MentorRoulette", "en", key, requests, raw_dir)
        version = next((label for label in names if label != "latest"), key)
        documents.append(mentor_pool.snapshot("GLOBAL", generation, version, rows, {
            "xivapi_game_version": key, "requests": requests,
        }))
        for document in documents:
            if len(catalogue_bytes(document)) > 256 * 1024:
                raise ValueError(f"{document['region']}: mentor pool exceeds 256 KiB")
        changed = mentor_pool.review(args.out_dir or os.path.join(REPO, "data", "mentor-pool"),
                                     documents)
    except SOURCE_ERRORS as error:
        print("FAILED to generate mentor pools: %s" % error, file=sys.stderr)
        return 1
    if args.dry_run:
        print("dry run: nothing written")
        return 0
    return write_catalogues(changed)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", default=None,
                        help="data version label used in the file name; defaults to today (UTC)")
    parser.add_argument("--out-dir", default=None,
                        help="output directory; data/duties by default, data/i18n with "
                             "--game-names, src/Desktop/resources/icons with --status-icons")
    parser.add_argument("--raw-dir", default=None,
                        help="where to keep the raw downloads, outside the repository; a temp "
                             "directory by default; a dry run keeps none")
    parser.add_argument("--game-version", default=None,
                        help="pin every XIVAPI request to this game version key (see "
                             "provenance.xivapi_game_version); XIVAPI's latest by default")
    parser.add_argument("--dry-run", action="store_true", help="fetch and report, write nothing")
    parser.add_argument("--mentor-pool", action="store_true",
                        help="generate data/mentor-pool snapshots for CN, TC and GLOBAL; "
                             "--cn-ref, --tc-ref and --game-version pin sources")
    parser.add_argument("--add-party-size", nargs="+", metavar="FILE", default=None,
                        help="add party_size to existing CN and GLOBAL files, fetched at the "
                             "game version each file records; nothing else in them changes")
    parser.add_argument("--add-name-preferences", nargs="+", metavar="FILE", default=None,
                        help="add reviewed preferred_for_name_matching flags and their provenance "
                             "to existing files, fetched at each file's original game version")
    parser.add_argument("--tc-catalogues", action="store_true",
                        help="generate TC-only duty and roulette catalogues from a pinned TC "
                             "client export; no CN/GLOBAL or converted fallback")
    parser.add_argument("--roulettes-out-dir", default=None,
                        help="--tc-catalogues: roulette output directory; data/roulettes by default")
    parser.add_argument("--tc-fetched-at", default=None,
                        help="--tc-catalogues: recorded UTC timestamp YYYY-MM-DDTHH:MM:SS.000Z "
                             "for byte-identical regeneration; current UTC by default")
    parser.add_argument("--status-icons", action="store_true",
                        help="write the status-effect icons and their names (statuses.json) "
                             "into src/Desktop/resources/icons instead of duty files; "
                             "--game-version, --cn-ref and --tc-ref pin the sources")
    add_game_names_arguments(parser)
    args = parser.parse_args(argv)
    if args.mentor_pool and (args.version is not None or args.status_icons or args.game_names
                             or args.tc_catalogues or args.add_party_size or args.add_name_preferences):
        parser.error("--mentor-pool cannot be combined with --version or other modes")
    if args.version is not None and not re.fullmatch(r"\d{4}-\d{2}-\d{2}", args.version):
        parser.error("--version must be a UTC date such as 2026-12-06")
    if args.status_icons:
        if (args.game_names or args.tc_catalogues or args.add_party_size
                or args.add_name_preferences):
            parser.error("--status-icons and other generator modes are separate runs")
    if args.tc_catalogues:
        if args.game_names or args.add_party_size or args.add_name_preferences:
            parser.error("--tc-catalogues and other generator modes are separate runs")
        if args.game_version:
            parser.error("--tc-catalogues uses the TC commit's client build, not --game-version")
        if args.tc_fetched_at:
            try:
                datetime.datetime.strptime(args.tc_fetched_at, "%Y-%m-%dT%H:%M:%S.000Z")
            except ValueError:
                parser.error("--tc-fetched-at must be YYYY-MM-DDTHH:MM:SS.000Z")
    elif args.roulettes_out_dir or args.tc_fetched_at:
        parser.error("--roulettes-out-dir and --tc-fetched-at require --tc-catalogues")
    if args.game_names:
        check_game_names_arguments(parser, args)
    if args.add_party_size and args.add_name_preferences:
        parser.error("--add-party-size and --add-name-preferences are separate runs")
    if args.raw_dir and is_inside_repository(args.raw_dir):
        parser.error("--raw-dir %s is inside the repository; raw downloads are upstream data "
                     "and must stay outside it" % args.raw_dir)

    version = args.version or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
    if args.dry_run or (args.mentor_pool and not args.raw_dir):
        # Raw downloads stay in memory. Mentor pools need no scratch directory by default.
        raw_dir = None
    elif args.raw_dir:
        raw_dir = args.raw_dir
        os.makedirs(raw_dir, exist_ok=True)
    else:
        # The default raw directory is made under the temporary directory, which TMP/TEMP
        # choose: refuse it there too, before anything is created or fetched.
        scratch = tempfile.gettempdir()
        if is_inside_repository(scratch):
            parser.error("the temporary directory %s is inside the repository; raw downloads "
                         "are upstream data and must stay outside it (pass --raw-dir)" % scratch)
        raw_dir = tempfile.mkdtemp(prefix="duty-data-", dir=scratch)

    if args.mentor_pool:
        return run_mentor_pool(args, raw_dir)

    if args.add_party_size:
        return add_party_size_to_files(args.add_party_size, raw_dir, args.game_version,
                                       dry_run=args.dry_run)

    if args.add_name_preferences:
        return add_name_preferences_to_files(args.add_name_preferences, raw_dir, args.game_version,
                                             dry_run=args.dry_run)

    if args.game_names:
        return run_game_names(args, raw_dir, version)

    if args.tc_catalogues:
        return run_tc_catalogues(args, raw_dir, version)

    if args.status_icons:
        return run_status_icons(args, raw_dir, version)

    try:
        english_rows, urls, xivapi_digest, api_version = fetch_english_rows(
            raw_dir, args.game_version)
        preferences = name_matching_preferences(english_rows, require_complete=True)
    except SOURCE_ERRORS as error:
        print("FAILED to fetch XIVAPI ContentFinderCondition: %s" % error, file=sys.stderr)
        print("no file was written; the existing data/duties/*.json are unchanged",
              file=sys.stderr)
        return 1

    try:
        chinese_names, cn_fetched, cn_digest, cn_territories = fetch_chinese_names(raw_dir, args.cn_ref)
    except SOURCE_ERRORS as error:
        print("FAILED to fetch the ffxiv-datamining-cn CSV: %s" % error, file=sys.stderr)
        print("no file was written; the existing data/duties/*.json are unchanged",
              file=sys.stderr)
        return 1

    try:
        territory_differs = audit_cn_territories(english_rows, chinese_names, cn_territories)
        global_duties = build_rows(english_rows, chinese_names, "en")
        cn_duties = build_rows(english_rows, chinese_names, "zh-Hans", territories=cn_territories)
        if not global_duties or not cn_duties:
            raise ValueError("no matching named duties in one source; refusing an empty catalogue")
    except SOURCE_ERRORS as error:
        print("FAILED to build the duty rows: %s" % error, file=sys.stderr)
        print("no file was written; the existing data/duties/*.json are unchanged", file=sys.stderr)
        return 1
    counts = {
        "xivapi_rows": len(english_rows),
        "datamining_cn_rows": len(chinese_names),
        "global_duties": len(global_duties),
        "cn_duties": len(cn_duties),
    }
    provenance = make_provenance(
        urls, {"xivapi": xivapi_digest, "cn": cn_digest}, counts, api_version, cn_fetched)
    provenance["name_matching"] = {
        "fields": XIVAPI_FIELDS, "fetched_at_utc": provenance["fetched_at_utc"],
        "xivapi_game_version": api_version, "xivapi_urls": urls,
        "xivapi_sha256": xivapi_digest, "rules": preference_rules(preferences),
    }
    # The CN rows carry the CN client's territory; these are the ones where XIVAPI's differs.
    provenance["datamining_cn_territory_differs_from_xivapi"] = territory_differs

    print("raw downloads:      %s" % (raw_dir or "not kept (dry run)"))
    print("xivapi rows:        %d (%d request(s))" % (len(english_rows), len(urls)))
    print("datamining-cn rows: %d (commit %s)" % (len(chinese_names), cn_fetched["commit"]))
    print("global duties:      %d" % len(global_duties))
    print("cn duties:          %d" % len(cn_duties))
    print("cn territories differing from XIVAPI: %d %s" % (len(territory_differs), territory_differs or ""))
    for size, count in sorted(party_size_counts(cn_duties).items(), key=lambda item: str(item[0])):
        print("cn party_size %-5s %d" % (size, count))
    if args.dry_run:
        print("dry run: nothing written")
        return 0

    out_dir = args.out_dir or os.path.join(REPO, "data", "duties")
    global_path = os.path.join(out_dir, "global.%s.json" % version)
    cn_path = os.path.join(out_dir, "cn.%s.json" % version)
    return write_catalogues([
        (global_path, build_document("GLOBAL", "en", version, global_duties, provenance)),
        (cn_path, build_document("CN", "zh-Hans", version, cn_duties, provenance)),
    ])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
