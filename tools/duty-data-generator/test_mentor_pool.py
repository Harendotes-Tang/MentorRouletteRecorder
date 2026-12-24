"""Offline tests of the three regional snapshots, including a shifted synthetic export."""

import contextlib
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import generate
import mentor_pool


# Synthetic labels are deliberately shorter than the game's. Only the bool block
# offset is relevant; use these two test fingerprints in place of the audited ones.
CN_HEADER = "#,Name,LevelingRoulette,MentorRoulette,NormalRaidRoulette,\nint32,str,byte,bool,bool,bool"
TC_HEADER = "#,Name,LevelingRoulette,MentorRoulette,NormalRaidRoulette,\nint32,str,bool,bool,bool,bool"
CN = ("key,0,1,2,3,4\n" + CN_HEADER +
      "\n5,旧同名,0,True,False,False\n3,新同名,0,False,True,False\n")
TC = ("key,0,1,2,3,4\n" + TC_HEADER +
      "\n4,繁中,False,True,False,False\n5,舊同名,True,False,False,False\n")


class MentorPoolTests(unittest.TestCase):
    def setUp(self):
        for key, header in (("CN_SHIFTED", CN_HEADER), ("ALIGNED", TC_HEADER)):
            patch = mock.patch.object(mentor_pool, key, hashlib.sha256(header.encode()).hexdigest())
            patch.start()
            self.addCleanup(patch.stop)
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.target = Path(folder.name) / "pool"
        self.output = io.StringIO()
        self.aliases = ["latest", "7.5"]
        self.pages = [{"version": "abc", "rows": [
            {"row_id": 9, "fields": {"Name": "Later", "MentorRoulette": True}},
            {"row_id": 2, "fields": {"Name": "Earlier", "MentorRoulette": True}},
            {"row_id": 3, "fields": {"Name": "Excluded", "MentorRoulette": False}},
        ]}]

    def fetch(self, url):
        if url.startswith(generate.GITHUB_API_ROOT + "/repos/"):
            return json.dumps([{"sha": "a" * 40, "commit": {
                "message": "ver 2026.11.25.0000.0000"}}]).encode()
        if url.startswith(generate.DATAMINING_RAW_ROOT + "/"):
            self.assertTrue(url.endswith("/" + "a" * 40 + "/ContentFinderCondition.csv"))
            return (TC if generate.game_names.TC_REPOSITORY in url else CN).encode()
        if url == generate.XIVAPI_ROOT + "/version":
            return json.dumps({"versions": [{"key": "abc", "names": self.aliases}]}).encode()
        self.assertTrue(url.startswith(generate.XIVAPI_SHEET + "?"))
        self.assertIn("version=abc", url)
        self.assertIn("Name%2CMentorRoulette", url)
        return json.dumps(self.pages[1 if "after=" in url else 0]).encode()

    def invoke(self, *extra):
        args = ["--mentor-pool", "--out-dir", str(self.target), *extra]
        with mock.patch.object(generate, "http_get", side_effect=self.fetch), \
                contextlib.redirect_stdout(self.output), contextlib.redirect_stderr(self.output):
            return generate.main(args)

    def test_independent_ids_names_order_and_versions(self):
        self.assertEqual(0, self.invoke())
        docs = {p.stem: json.loads(p.read_bytes()) for p in self.target.glob("*.json")}
        self.assertEqual({"cn", "tc", "global"}, set(docs))
        self.assertEqual([{"content_id": 3, "name": "新同名"}], docs["cn"]["duties"])
        self.assertEqual([{"content_id": 4, "name": "繁中"}], docs["tc"]["duties"])
        self.assertEqual([2, 9], [row["content_id"] for row in docs["global"]["duties"]])
        self.assertEqual("7.5", docs["global"]["game_version"])
        self.assertEqual("abc", docs["global"]["provenance"]["xivapi_game_version"])
        self.assertEqual("2026.11.25.0000.0000", docs["cn"]["game_version"])
        self.assertEqual(1, docs["cn"]["provenance"]["roulette_column_offset"])
        self.assertEqual(0, docs["tc"]["provenance"]["roulette_column_offset"])

    def test_unknown_layout_or_shift_outside_cn_rejected(self):
        for region, text in (("TC", CN), ("CN", CN.replace("byte", "int32")),
                             ("CN", CN.replace("LevelingRoulette", "Unknown"))):
            with self.subTest(region=region), self.assertRaisesRegex(ValueError, "unreviewed"):
                mentor_pool.parse_export(region, text, {})

    def test_malformed_export_rows_rejected(self):
        for text in (CN.replace("3,新", "5,新"), CN.replace("True,False,False", "True,0,False"),
                     CN.replace("5,旧", "5,,旧")):
            with self.subTest(text=text), self.assertRaises(ValueError):
                mentor_pool.parse_export("CN", text, {})

    def test_malformed_global_or_empty_result_does_not_replace_any_region(self):
        self.assertEqual(0, self.invoke())
        before = {p: p.read_bytes() for p in self.target.iterdir()}
        for rows in ([], [{"row_id": 1, "fields": {"MentorRoulette": 1, "Name": "Trial"}}],
                     [{"row_id": 1, "fields": {"MentorRoulette": True, "Name": " "}}],
                     [{"row_id": 1, "fields": {"Name": "Trial"}}],
                     [self.pages[0]["rows"][0]] * 2, None):
            self.pages[0]["rows"] = rows
            with self.subTest(rows=rows):
                self.assertEqual(1, self.invoke())
                self.assertEqual(before, {p: p.read_bytes() for p in self.target.iterdir()})

    def test_mixed_page_versions_are_not_published(self):
        self.pages.append({"version": "other", "rows": []})
        with mock.patch.object(generate, "XIVAPI_PAGE_SIZE", 3):
            self.assertEqual(1, self.invoke())
        self.assertFalse(self.target.exists())

    def test_malformed_version_aliases_never_truncate_a_pinned_version(self):
        for aliases in ("7.58x1", {"7.58x1": 1}, ["7.58x1", 1], None):
            self.aliases = aliases
            with self.subTest(aliases=aliases):
                self.assertEqual(1, self.invoke("--game-version", "abc"))
                self.assertFalse(self.target.exists())

    def test_collector_limits_apply_to_names_ids_versions_and_generation(self):
        def project(key=1, name="Dungeon", version="7.5", generation=1):
            return mentor_pool.snapshot("GLOBAL", generation, version,
                                        {key: {"Name": name, "MentorRoulette": True}}, {})

        self.assertEqual(1, len(project(2147483647, "𠮷" * 80, "a" * 128, 253402300799)["duties"]))
        for kwargs in ({"key": 0}, {"key": 2147483648}, {"key": True}, {"name": "𠮷" * 81},
                       {"name": "  "}, {"name": "a\u202eb"}, {"name": "\n"}, {"name": "a\u200bb"},
                       {"version": "a" * 129}, {"version": "\t"}, {"version": "x\u2066"},
                       {"generation": 0}, {"generation": 253402300800}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                project(**kwargs)

    def test_too_many_duties_or_too_many_bytes_prevents_all_writes(self):
        def rows(count, name):
            return {i: {"Name": name, "MentorRoulette": True} for i in range(1, count + 1)}

        with self.assertRaisesRegex(ValueError, "pool size"):
            mentor_pool.snapshot("GLOBAL", 1, "7.5", rows(1501, "Duty"), {})
        with mock.patch.object(generate, "fetch_name_sheet", return_value=rows(1500, "迷宫" * 80)):
            self.assertEqual(1, self.invoke())
        self.assertIn("256 KiB", self.output.getvalue())
        self.assertFalse(self.target.exists())

    def test_review_only_changes_affected_region_and_never_backfills(self):
        self.assertEqual(0, self.invoke("--dry-run"))
        self.assertFalse(self.target.exists())
        with mock.patch.object(generate.time, "time", return_value=100):
            self.assertEqual(0, self.invoke())
            self.pages[0]["rows"][0]["fields"]["MentorRoulette"] = False
            self.assertEqual(1, self.invoke())  # cannot reuse a generation for changed data
        with mock.patch.object(generate.time, "time", return_value=101):
            self.assertEqual(0, self.invoke())
        self.assertIn("9: Later -> -", self.output.getvalue())
        self.assertEqual(100, json.loads((self.target / "tc.json").read_bytes())["generation"])
        global_pool = json.loads((self.target / "global.json").read_bytes())
        self.assertEqual(101, global_pool["generation"])
        self.assertEqual([{"content_id": 2, "name": "Earlier"}], global_pool["duties"])

    def test_other_modes_refused_before_fetch(self):
        for arg in ("--tc-catalogues", "--status-icons", "--game-names"):
            with self.subTest(arg=arg), self.assertRaises(SystemExit) as error:
                self.invoke(arg)
            self.assertEqual(2, error.exception.code)


if __name__ == "__main__":
    unittest.main()
