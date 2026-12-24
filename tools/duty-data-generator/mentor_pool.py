"""Offline validation, projection and review of regional mentor roulette snapshots."""

from __future__ import annotations

import csv
import hashlib
import io
import json
from pathlib import Path

import tc_catalog

SHEET = "ContentFinderCondition"
FLAG = "MentorRoulette"
# Fingerprints cover column names AND types, never data rows. In this CN export
# LevelingRoulette labels a byte, and the complete roulette bool block starts
# one column later. Applying the label without correction returns six duties.
CN_SHIFTED = "8cbff9793b2dc43015976f4f267ab663ff2464a5ae58e39f2dad5d6fc6c26d5d"
ALIGNED = "568c71356a5519214adb2812e9a24da874fb4eeb30d7c9f59cbd57f14eeb0655"


def parse_export(region, text, provenance):
    """Resolve the reviewed layout before the common strict CSV parser indexes columns."""
    source = list(csv.reader(io.StringIO(text), strict=True))
    if len(source) < 4:
        raise ValueError(f"{region}: missing {SHEET} header or data")
    names, types = source[1:3]
    signature = hashlib.sha256((",".join(names) + "\n" + ",".join(types)).encode()).hexdigest()
    shifted = region == "CN" and signature == CN_SHIFTED
    if not shifted and signature != ALIGNED:
        raise ValueError(f"{region}: unreviewed {SHEET} layout {signature}")
    if shifted:
        start = names.index("LevelingRoulette")
        end = names.index("NormalRaidRoulette") + 1
        names[start:end + 1] = ["", *names[start:end]]
    provenance["layout_sha256"] = signature
    provenance["roulette_column_offset"] = int(shifted)
    rows = tc_catalog.parse_rows(source, {"Name": "str", FLAG: "bool"}, SHEET)
    for row_id, row in rows.items():
        if row[FLAG] not in ("True", "False"):
            raise ValueError(f"{region}: invalid {FLAG} at row {row_id}")
        row[FLAG] = row[FLAG] == "True"
    return rows


def display_text(value, limit):
    """Keep single-line printable text within the Collector's UTF-16 length budget."""
    return (isinstance(value, str) and bool(value.strip()) and value.isprintable()
            and len(value.encode("utf-16-le")) <= 2 * limit)


def snapshot(region, generation, version, rows, provenance):
    """Project all and only eligible rows. Never join another region or an older version."""
    if (not display_text(version, 128) or type(generation) is not int
            or not 1 <= generation <= 253402300799):
        raise ValueError(f"{region}: invalid game version or generation")
    duties = []
    for row_id, row in sorted(rows.items()):
        if not isinstance(row.get(FLAG), bool):
            raise ValueError(f"{region}: missing or invalid {FLAG} at row {row_id}")
        if not row[FLAG]:
            continue
        name = row.get("Name")
        if type(row_id) is not int or not 1 <= row_id <= 2147483647 or not display_text(name, 160):
            raise ValueError(f"{region}: invalid identity or name at row {row_id}")
        duties.append({"content_id": row_id, "name": name.strip()})
    if not 1 <= len(duties) <= 1500:
        raise ValueError(f"{region}: invalid pool size {len(duties)}")
    return {
        "schema_version": 1, "region": region, "generation": generation,
        "game_version": version, "duties": duties,
        "provenance": {
            "sheet": SHEET, "flag": FLAG, "source_rows": len(rows),
            "copyright": "FINAL FANTASY XIV © SQUARE ENIX CO., LTD.",
            **provenance,
        },
    }


def review(directory, documents):
    """Report complete membership changes before writing. Skip unchanged snapshots."""
    changed = []
    for doc in documents:
        region = doc["region"]
        path = Path(directory) / (region.lower() + ".json")
        old = None
        if path.exists():
            old = json.loads(path.read_text(encoding="utf-8"))
            if old["region"] != region or old["schema_version"] != 1:
                raise ValueError(f"{path}: unexpected region or schema")
        print(f"{region} {doc['game_version']}: {len(doc['duties'])} duties")
        if old is not None:
            before = {row["content_id"]: row["name"] for row in old["duties"]}
            after = {row["content_id"]: row["name"] for row in doc["duties"]}
            for key in sorted(before.keys() | after.keys()):
                if before.get(key) != after.get(key):
                    print(f"  {key}: {before.get(key, '-')} -> {after.get(key, '-')}")
            if (old["game_version"] == doc["game_version"] and old["duties"] == doc["duties"]
                    and old["provenance"].get("commit") == doc["provenance"].get("commit")
                    and old["provenance"].get("xivapi_game_version") == doc["provenance"].get("xivapi_game_version")):
                print("  unchanged")
                continue
            if doc["generation"] <= old["generation"]:
                raise ValueError(f"{region}: new generation must be newer than {old['generation']}")
        changed.append((path, doc))
    return changed
