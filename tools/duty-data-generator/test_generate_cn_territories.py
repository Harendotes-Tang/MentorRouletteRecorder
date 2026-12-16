#!/usr/bin/env python3
"""Offline tests: the CN duty rows carry the CN client's own territory (review 2026-12-16).

XIVAPI describes the global client. A remastered duty moves to a new territory there first, and the
CN rows used to take that territory although the CN client still sent the old one, while the Collector
looks CN duties up by the territory the CN client sends. The CN rows now take the TerritoryType of the
ffxiv-datamining-cn export; as in game_names.TerritoryAudit, a column readable on too few rows or
disagreeing on too many stops the run. Synthetic CSVs only, no network.

    python tools/duty-data-generator/test_generate_cn_territories.py
"""

from __future__ import annotations

import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import generate  # noqa: E402

SAMPLE = os.path.join(HERE, "sample")
CN_COMMIT = "d" * 40


def sample_rows():
    with open(os.path.join(SAMPLE, "xivapi_page.json"), encoding="utf-8") as handle:
        return {int(row["row_id"]): row for row in json.load(handle)["rows"]}


def cn_csv(rows):
    """A ffxiv-datamining-cn ContentFinderCondition.csv: (row id, territory, name) per row."""
    lines = ["key,0,1,2", "#,TerritoryType,Something,Name", "int32,TerritoryType,str,str"]
    lines += ["%d,%s,x,%s" % row for row in rows]
    return "\n".join(lines) + "\n"


def numbered_rows(count, territory=lambda row_id: 100 + row_id):
    return {row_id: {"row_id": row_id, "fields": {"Name": "Duty %d" % row_id,
                                                  "TerritoryType": {"value": territory(row_id)}}}
            for row_id in range(1, count + 1)}


class ParseTests(unittest.TestCase):
    def test_the_territory_column_is_found_by_name_and_only_numbers_count(self):
        text = cn_csv([(1, "172", "甲"), (2, "", "乙"), (3, "abc", "丙")])
        self.assertEqual({1: 172}, generate.parse_cn_territories(text))
        self.assertEqual({1: "甲", 2: "乙", 3: "丙"}, generate.parse_cn_csv(text))
        with self.assertRaises(ValueError):
            generate.parse_cn_territories("key,0\n#,Name\nint32,str\n1,甲\n")


class BuildTests(unittest.TestCase):
    def test_cn_rows_take_the_cn_territory_and_global_rows_keep_xivapis(self):
        rows, names = sample_rows(), {1: "样例迷宫一", 2: "样例讨伐二"}
        cn = {row["content_id"]: row for row in generate.build_rows(rows, names, "zh-Hans", territories={1: 172})}
        world = {row["content_id"]: row for row in generate.build_rows(rows, names, "en")}
        self.assertEqual((172, 1040), (cn[1]["territory_id"], cn[2]["territory_id"]))
        self.assertEqual(1039, world[1]["territory_id"])

    def test_the_audit_lists_differences_and_stops_on_a_shifted_or_unreadable_column(self):
        rows = numbered_rows(20)
        names = {row_id: "副本%d" % row_id for row_id in rows}
        same = {row_id: 100 + row_id for row_id in rows}
        self.assertEqual([], generate.audit_cn_territories(rows, names, same))
        self.assertEqual([3], generate.audit_cn_territories(rows, names, {**same, 3: 7}))
        # Only rows with a CN name count; a row the CN export lacks is not unreadable.
        self.assertEqual([], generate.audit_cn_territories(rows, {1: "甲"}, {1: 101}))
        shifted = {row_id: 101 + row_id for row_id in rows}
        unreadable = {1: 101, 2: 102}
        for territories in (shifted, unreadable):
            with self.subTest(territories=territories), self.assertRaises(ValueError):
                generate.audit_cn_territories(rows, names, territories)


class RunTests(unittest.TestCase):
    def test_a_run_writes_the_cn_territory_and_records_where_it_differs(self):
        csv_text = cn_csv([(1, "172", "样例迷宫一"), (2, "1040", "样例讨伐二")]).encode("utf-8")

        def fake_get(url, timeout=60):
            if url.startswith(generate.GITHUB_API_ROOT):
                return json.dumps([{"sha": CN_COMMIT, "commit": {"message": "ver 2026.07.16"}}]).encode()
            return csv_text

        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(generate, "fetch_english_rows",
                                   return_value=(sample_rows(), [], "a" * 64, "pinned")), \
                    mock.patch.dict(generate.NAME_MATCHING_PREFERENCES, {}, clear=True), \
                    mock.patch.object(generate, "http_get", side_effect=fake_get), \
                    contextlib.redirect_stdout(io.StringIO()):
                code = generate.main(["--out-dir", root, "--raw-dir", root, "--version", "2026-12-16"])
            self.assertEqual(0, code)
            documents = {}
            for region in ("cn", "global"):
                with open(os.path.join(root, region + ".2026-12-16.json"), encoding="utf-8") as handle:
                    documents[region] = json.load(handle)
        territory = {region: {row["content_id"]: row["territory_id"] for row in document["duties"]}
                     for region, document in documents.items()}
        self.assertEqual({1: 172, 2: 1040}, territory["cn"])
        self.assertEqual(1039, territory["global"][1])
        self.assertEqual([1], documents["cn"]["provenance"]["datamining_cn_territory_differs_from_xivapi"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
