#!/usr/bin/env python3
"""Offline tests for status_icons.py, the pick / merge / write half of generate.py --status-icons.

No network: the sources are small synthetic tables built here. The fetching half is covered by
test_generate_status_icons.py.

    python tools/duty-data-generator/test_status_icons.py
"""

from __future__ import annotations

import io
import json
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import game_names  # noqa: E402
import status_icons  # noqa: E402


def png(width=48, height=64):
    """The bytes png_size reads: signature, IHDR length and tag, then width and height."""
    return b"\x89PNG\r\n\x1a\n" + b"\x00\x00\x00\x0dIHDR" + struct.pack(">II", width, height) + b"rest"


def mark(text):
    """Stand-in for OpenCC: makes a converted name recognisable in assertions."""
    return "[tw]" + text


def merged(row_id, icon, zh_hans, en, ja, zh_hant="", tc_icon=None, cn_icon=None, path=""):
    return {"id": row_id, "icon": icon, "path_hr1": path, "cn_icon": icon if cn_icon is None else cn_icon,
            "zh-Hans": zh_hans, "zh-Hant": zh_hant, "tc_icon": tc_icon, "en": en, "ja": ja}


def stun_rows():
    """Stun (2) with a same-name, same-icon twin (142), a same-name row with another icon (99)
    and a row of another status (7)."""
    rows = [merged(2, 215004, "眩晕", "Stun", "スタン", "眩暈", 215004, path="ui/icon/215000/215004_hr1.tex"),
            merged(142, 215004, "眩晕", "Stun", "スタン", "眩暈", 215004),
            merged(99, 217004, "眩晕", "Stun", "スタン", "眩暈", 217004),
            merged(7, 215005, "沉默", "Silence", "沈黙", "沉默", 215005)]
    return {row["id"]: row for row in rows}


class CurationTests(unittest.TestCase):

    def test_the_shipped_tables_are_consistent(self):
        status_icons.check_curation()
        self.assertEqual(53, len(status_icons.CURATED))

    def test_a_repeated_or_excluded_key_is_refused(self):
        with self.assertRaises(game_names.SourceError):
            status_icons.check_curation((("stun", 2, ()), ("stun", 3, ())), {})
        with self.assertRaises(game_names.SourceError):
            status_icons.check_curation((("haste", 2, ()),), {"haste": "everyday word"})


class SourceTests(unittest.TestCase):

    def test_status_csv_reads_name_and_icon_from_the_named_columns(self):
        text = ("key,0,1,2\n#,Name,Description,Icon\nint32,str,str,Image\n"
                "0,,,0\n2,眩晕,无法行动,215004\n7, 沉默 ,不能咏唱,215005\nnot-a-row,x,y,1\n")

        rows = status_icons.parse_status_csv(text)

        self.assertEqual({0: {"name": "", "icon": 0}, 2: {"name": "眩晕", "icon": 215004},
                          7: {"name": "沉默", "icon": 215005}}, rows)

    def test_a_status_csv_without_the_icon_column_is_refused(self):
        with self.assertRaises(game_names.SourceError):
            status_icons.parse_status_csv("key,0\n#,Name\nint32,str\n2,眩晕\n")

    def test_xivapi_rows_keep_name_icon_id_and_hr1_path(self):
        rows = status_icons.xivapi_rows({"2": {"Name": " Stun ", "Icon": {
            "id": 215004, "path_hr1": "ui/icon/215000/215004_hr1.tex"}}, 3: {}})

        self.assertEqual({"name": "Stun", "icon": 215004, "path_hr1": "ui/icon/215000/215004_hr1.tex"}, rows[2])
        self.assertEqual({"name": "", "icon": 0, "path_hr1": ""}, rows[3])

    def test_client_version_comes_from_the_commit_message(self):
        self.assertEqual("2026.11.25.0000.0000", status_icons.client_version("ver 2026.11.25.0000.0000"))
        self.assertIsNone(status_icons.client_version("refresh"))

    def test_datamining_provenance_names_the_commit_and_csv_digest_but_no_url(self):
        fetched = {"repository": "https://github.com/thewakingsands/ffxiv-datamining-cn", "ref": "master",
                   "commit": "b" * 40, "commit_message": "ver 2026.11.25.0000.0000",
                   "requests": [{"url": "https://example.invalid/commits", "sha256": "1" * 64},
                                {"url": "https://example.invalid/%s/Status.csv" % ("b" * 40), "sha256": "2" * 64}]}

        provenance = status_icons.datamining_provenance(fetched)

        self.assertEqual({"repository": fetched["repository"], "ref": "master", "commit": "b" * 40,
                          "client_version": "2026.11.25.0000.0000", "file": "Status.csv",
                          "sha256": "2" * 64}, provenance)
        self.assertNotIn("example.invalid", json.dumps(provenance))

    def test_merge_needs_both_xivapi_languages_and_the_cn_client(self):
        sheets = {"en": {2: {"name": "Stun", "icon": 215004, "path_hr1": ""},
                         5: {"name": "Amnesia", "icon": 215015, "path_hr1": ""}},
                  "ja": {2: {"name": "スタン", "icon": 215004, "path_hr1": ""}}}
        cn = {2: {"name": "眩晕", "icon": 215004}, 5: {"name": "能力封印", "icon": 215015}}

        rows = status_icons.merge_rows(sheets, cn, {})

        self.assertEqual([2], list(rows))
        self.assertEqual(("眩晕", "", None), (rows[2]["zh-Hans"], rows[2]["zh-Hant"], rows[2]["tc_icon"]))


class BuildRowTests(unittest.TestCase):

    def test_status_ids_take_every_row_with_the_same_names_and_icon(self):
        row = status_icons.build_row("stun", 2, (), stun_rows(), mark)

        self.assertEqual([2, 142], row["status_ids"])
        self.assertEqual(215004, row["icon_id"])
        self.assertEqual("statuses/icon_215004.png", row["file"])
        self.assertEqual("ui/icon/215000/215004_hr1.tex", row["source_path"])
        self.assertEqual({"zh-Hans": ["眩晕"], "zh-Hant": ["眩暈"], "en": ["Stun"], "ja": ["スタン"]}, row["names"])
        self.assertEqual("client", row["zh_hant_source"])
        self.assertNotIn("left_out_names", row)

    def test_an_extra_row_adds_its_spelling_after_the_canonical_one(self):
        rows = stun_rows()
        rows[1519] = merged(1519, 215004, "眩晕", "Drubbed", "スタン", "眩暈", 215004)

        row = status_icons.build_row("stun", 2, (1519,), rows, mark)

        self.assertEqual([2, 142, 1519], row["status_ids"])
        self.assertEqual(["Stun", "Drubbed"], row["names"]["en"])

    def test_an_extra_row_with_another_icon_is_refused(self):
        with self.assertRaises(game_names.SourceError):
            status_icons.build_row("stun", 2, (99,), stun_rows(), mark)

    def test_a_one_character_name_is_left_out_of_matching(self):
        rows = {18: merged(18, 215007, "中毒", "Poison", "毒", "中毒", 215007)}

        row = status_icons.build_row("poison", 18, (), rows, mark)

        self.assertEqual([], row["names"]["ja"])
        self.assertEqual({"ja": ["毒"]}, row["left_out_names"])

    def test_a_status_the_tc_client_lacks_takes_the_converted_name(self):
        rows = {7: merged(7, 215005, "沉默", "Silence", "沈黙")}

        row = status_icons.build_row("silence", 7, (), rows, mark)

        self.assertEqual(["[tw]沉默"], row["names"]["zh-Hant"])
        self.assertEqual("opencc", row["zh_hant_source"])

    def test_a_cn_icon_that_differs_from_xivapi_is_refused(self):
        rows = {7: merged(7, 215005, "沉默", "Silence", "沈黙", cn_icon=215999)}
        with self.assertRaises(game_names.SourceError):
            status_icons.build_row("silence", 7, (), rows, mark)

    def test_a_missing_canonical_row_is_refused(self):
        with self.assertRaises(game_names.SourceError):
            status_icons.build_row("stun", 3, (), stun_rows(), mark)

    def test_a_path_without_hr1_falls_back_to_the_icon_folder(self):
        row = status_icons.build_row("silence", 7, (), stun_rows(), mark)

        self.assertEqual("ui/icon/215000/215005_hr1.tex", row["source_path"])

    def test_build_rows_follows_the_table_it_is_given(self):
        rows = status_icons.build_rows(stun_rows(), mark, (("stun", 2, ()), ("silence", 7, ())))

        self.assertEqual(["stun", "silence"], [row["key"] for row in rows])


class OutputTests(unittest.TestCase):

    def built(self):
        rows = status_icons.build_rows(stun_rows(), mark, (("stun", 2, ()), ("silence", 7, ())))
        icons = {215004: png(), 215005: png(24, 32)}
        return status_icons.with_icons(rows, icons), icons

    def header(self):
        xivapi = {"url": "https://v2.xivapi.com", "game_version": "v", "requests": []}
        return status_icons.build_header("2026-12-06", "2026-12-06T10:00:00Z", xivapi,
                                         {"commit": "b" * 40}, {"commit": "a" * 40}, None)

    def test_rows_carry_each_icons_size_and_digest_in_the_manifest_order(self):
        rows, _ = self.built()

        self.assertEqual(["key", "status_ids", "icon_id", "file", "source_path", "width", "height", "bytes",
                          "sha256", "names", "zh_hant_source"], list(rows[0]))
        self.assertEqual((24, 32), (rows[1]["width"], rows[1]["height"]))
        self.assertEqual(len(png()), rows[0]["bytes"])

    def test_something_other_than_a_png_is_refused(self):
        with self.assertRaises(game_names.SourceError):
            status_icons.png_size(b"<html>not found</html>")

    def test_the_manifest_reads_back_with_one_line_lists(self):
        rows, _ = self.built()
        header = self.header()

        text = status_icons.render_manifest(header, rows)

        self.assertEqual(dict(header, rows=rows), json.loads(text))
        self.assertIn('"status_ids": [2, 142]', text)
        self.assertIn('"zh-Hans": ["眩晕"]', text)
        self.assertEqual("tools/duty-data-generator/generate.py --status-icons",
                         header["provenance"]["generator"])

    def test_writing_replaces_the_manifest_and_drops_stale_icons(self):
        rows, icons = self.built()
        with tempfile.TemporaryDirectory() as root:
            folder = os.path.join(root, status_icons.ICON_DIR_NAME)
            os.makedirs(folder)
            for name in ("icon_1.png", "keep.txt"):
                with open(os.path.join(folder, name), "wb") as handle:
                    handle.write(b"old")

            manifest = status_icons.write_outputs(root, self.header(), rows, icons)

            self.assertEqual(["icon_215004.png", "icon_215005.png", "keep.txt"], sorted(os.listdir(folder)))
            with open(os.path.join(folder, "icon_215005.png"), "rb") as handle:
                self.assertEqual(png(24, 32), handle.read())
            with open(manifest, "r", encoding="utf-8") as handle:
                self.assertEqual(2, len(json.load(handle)["rows"]))
            self.assertEqual(["statuses", "statuses.json"], sorted(os.listdir(root)))

    def test_the_table_lists_one_line_per_status(self):
        rows, _ = self.built()
        out = io.StringIO()

        status_icons.print_table(rows, out)

        lines = out.getvalue().splitlines()
        self.assertEqual(2, len(lines))
        self.assertTrue(lines[0].startswith("stun") and "眩晕" in lines[0] and "[2, 142]" in lines[0])


if __name__ == "__main__":
    unittest.main()
