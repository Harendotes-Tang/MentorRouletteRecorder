#!/usr/bin/env python3
"""Offline tests for status_icons.py, the pick / merge / write half of generate.py --status-icons.

No network: the sources are small synthetic tables built here. The fetching half is covered by
test_generate_status_icons.py.

    python tools/duty-data-generator/test_status_icons.py
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import re
import struct
import sys
import tempfile
import unittest
import zlib
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import game_names  # noqa: E402
import status_icons  # noqa: E402


def png_chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def png(width=48, height=64, *, value=255):
    """A complete synthetic RGBA PNG of a solid color."""
    pixels = (b"\x00" + bytes((value, 180, 90, 255)) * width) * height
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + png_chunk(b"IDAT", zlib.compress(pixels)) + png_chunk(b"IEND", b""))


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

    def test_every_excluded_name_belongs_to_a_curated_status_and_language(self):
        keys = {key for key, _, _ in status_icons.CURATED}
        for key, languages in status_icons.EXCLUDED_NAMES.items():
            with self.subTest(key=key):
                self.assertIn(key, keys)
                self.assertLessEqual(set(languages), set(status_icons.LANGUAGES))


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

    def test_a_short_status_csv_row_is_refused_as_a_source_error(self):
        # Audit 2026-12-06, N3-4: an IndexError escaped generate.py's one-line "FAILED ... no file was written".
        with self.assertRaises(game_names.SourceError):
            status_icons.parse_status_csv("key,0,1,2\n#,Name,Description,Icon\nint32,str,str,Image\n2,眩晕\n")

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

    def test_an_everyday_word_is_left_out_of_matching_and_the_other_names_stay(self):
        # Owner, 2026-12-06 (audit R2a-5): 加重 in 伤害加重, "Heavy" and "Slow" opening a sentence drew an icon.
        rows = {14: merged(14, 215002, "加重", "Heavy", "ヘヴィ", "加重", 215002),
                9: merged(9, 215009, "减速", "Slow", "スロウ", "減速", 215009)}

        heavy = status_icons.build_row("heavy", 14, (), rows, mark)
        slow = status_icons.build_row("slow", 9, (), rows, mark)

        self.assertEqual({"zh-Hans": [], "zh-Hant": [], "en": [], "ja": ["ヘヴィ"]}, heavy["names"])
        self.assertEqual({"zh-Hans": ["加重"], "zh-Hant": ["加重"], "en": ["Heavy"]}, heavy["left_out_names"])
        self.assertEqual({"zh-Hans": ["减速"], "zh-Hant": ["減速"], "en": [], "ja": ["スロウ"]}, slow["names"])
        self.assertEqual({"en": ["Slow"]}, slow["left_out_names"])
        self.assertEqual(["Stun"], status_icons.build_row("stun", 2, (), stun_rows(), mark)["names"]["en"])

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

    def test_a_truncated_png_is_refused_as_a_source_error(self):
        body = png()
        for size in range(len(body)):
            with self.subTest(size=size), self.assertRaises(game_names.SourceError):
                status_icons.png_size(body[:size])
        self.assertEqual((48, 64), status_icons.png_size(body))

    def test_png_refuses_invalid_crc_or_image_data_even_with_a_trailer(self):
        body = png(1, 1)
        header, trailer = body[:33], body[-12:]
        compressed = zlib.compress(b"\x00\x10\x20\x30\xff")
        for description, broken in (
                ("CRC", body[:41] + bytes([body[41] ^ 1]) + body[42:]),
                ("no image data", header + trailer),
                ("incomplete compressed stream", header + png_chunk(b"IDAT", compressed[:-1]) + trailer),
                ("short scanline", header + png_chunk(b"IDAT", zlib.compress(b"\x00\x10")) + trailer),
                ("excess scanline", header + png_chunk(b"IDAT", zlib.compress(b"\x00" * 10)) + trailer),
                ("invalid filter", header + png_chunk(b"IDAT", zlib.compress(b"\x05\x10\x20\x30\xff")) + trailer),
                ("trailing compressed bytes", header + png_chunk(b"IDAT", compressed + b"extra") + trailer),
                ("second compressed stream", header + png_chunk(b"IDAT", compressed * 2) + trailer),
                ("trailing payload", body + b"rest")):
            with self.subTest(description), self.assertRaises(game_names.SourceError):
                status_icons.png_size(broken)

    def test_png_accepts_an_image_stream_split_across_idat_chunks(self):
        body = png()
        header, compressed, trailer = body[:33], body[41:-16], body[-12:]
        split = header + png_chunk(b"IDAT", compressed[:1]) + png_chunk(b"IDAT", compressed[1:]) + trailer
        self.assertEqual((48, 64), status_icons.png_size(split))

    def test_png_transparency_must_match_the_color_type_and_chunk_order(self):
        def sample(color_type, before_data, after_data=b""):
            header = struct.pack(">IIBBBBB", 1, 1, 8, color_type, 0, 0, 0)
            pixel_bytes = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
            return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + before_data
                    + png_chunk(b"IDAT", zlib.compress(bytes(1 + pixel_bytes)))
                    + after_data + png_chunk(b"IEND", b""))

        palette = png_chunk(b"PLTE", b"\x00\x00\x00\xff\xff\xff")
        gray = png_chunk(b"tRNS", b"\x00\x10")
        rgb = png_chunk(b"tRNS", b"\x00\x10\x00\x20\x00\x30")
        indexed = png_chunk(b"tRNS", b"\x00")
        empty = png_chunk(b"tRNS", b"")
        for color_type, before in ((0, gray), (2, rgb), (2, palette + rgb), (3, palette + indexed)):
            with self.subTest(color_type=color_type, before=before):
                self.assertEqual((1, 1), status_icons.png_size(sample(color_type, before)))

        for description, body in (
                ("empty grayscale", sample(0, empty)),
                ("empty truecolor", sample(2, empty)),
                ("empty indexed", sample(3, palette + empty)),
                ("empty RGBA", sample(6, empty)),
                ("wrong grayscale length", sample(0, rgb)),
                ("wrong truecolor length", sample(2, gray)),
                ("excess palette entries", sample(3, palette + png_chunk(b"tRNS", b"\x00\x80\xff"))),
                ("grayscale already has alpha", sample(4, gray)),
                ("before required palette", sample(3, indexed + palette)),
                ("before optional palette", sample(2, rgb + palette)),
                ("after image data", sample(2, b"", rgb)),
                ("duplicate transparency", sample(2, rgb + rgb))):
            with self.subTest(description), self.assertRaises(game_names.SourceError):
                status_icons.png_size(body)

    def test_png_checks_the_encoded_file_and_dimension_limits(self):
        body = png()
        with mock.patch.object(status_icons, "MAX_ICON_PNG_BYTES", len(body) - 1), \
                self.assertRaisesRegex(game_names.SourceError, "exceeds .* bytes"):
            status_icons.png_size(body)
        with self.assertRaisesRegex(game_names.SourceError, "dimensions"):
            status_icons.png_size(png(status_icons.MAX_ICON_SIDE + 1, 1))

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

    def test_a_failed_write_leaves_the_old_icons_and_manifest_and_no_temporary_file(self):
        # Audit 2026-12-06, N3-4: stale icons were deleted first and the PNGs rewritten in place, so a failure in
        # between left the old manifest naming icons that were gone. Now nothing changes until every file is
        # written, and stale icons go last.
        rows, icons = self.built()
        real_stage, real_replace = status_icons.output_files._stage, os.replace
        made = []

        def disk_full_on_the_second_file(*args, **kwargs):
            made.append(args)
            if len(made) == 2:
                raise OSError(28, "No space left on device")
            return real_stage(*args, **kwargs)

        def first_icon_held_open(source, target):
            if target.name == "icon_215004.png":
                raise PermissionError(13, "The file is in use")
            return real_replace(source, target)

        # RV-T5 (audit 2026-12-06): the manifest is replaced last. Failing there used to leave both new icons
        # beside the old manifest, whose sizes and digests no longer matched them.
        def manifest_held_open(source, target):
            if target.name == status_icons.MANIFEST_NAME:
                raise PermissionError(13, "The file is in use")
            return real_replace(source, target)

        for name, patch in (("staging", mock.patch.object(status_icons.output_files, "_stage", disk_full_on_the_second_file)),
                            ("replacing", mock.patch.object(status_icons.os, "replace", first_icon_held_open)),
                            ("replacing the last file", mock.patch.object(status_icons.os, "replace", manifest_held_open))):
            made.clear()
            with self.subTest(name), tempfile.TemporaryDirectory() as root:
                folder = os.path.join(root, status_icons.ICON_DIR_NAME)
                os.makedirs(folder)
                old = {"icon_1.png": b"stale", "icon_215004.png": b"old"}
                for file_name, body in old.items():
                    with open(os.path.join(folder, file_name), "wb") as handle:
                        handle.write(body)
                with open(os.path.join(root, status_icons.MANIFEST_NAME), "wb") as handle:
                    handle.write(b"old manifest")

                with patch, self.assertRaises(OSError):
                    status_icons.write_outputs(root, self.header(), rows, icons)

                self.assertEqual(sorted(old), sorted(os.listdir(folder)))
                for file_name, body in old.items():
                    with open(os.path.join(folder, file_name), "rb") as handle:
                        self.assertEqual(body, handle.read())
                with open(os.path.join(root, status_icons.MANIFEST_NAME), "rb") as handle:
                    self.assertEqual(b"old manifest", handle.read())
                self.assertEqual(["statuses", "statuses.json"], sorted(os.listdir(root)))

    def test_a_restore_that_fails_preserves_and_names_the_backup(self):
        rows, icons = self.built()
        real_replace = os.replace

        def manifest_and_restore_held_open(source, target):
            if target.name == status_icons.MANIFEST_NAME or source.name.startswith(".old_"):
                raise PermissionError(13, "The file is in use")
            return real_replace(source, target)

        with tempfile.TemporaryDirectory() as root:
            folder = os.path.join(root, status_icons.ICON_DIR_NAME)
            os.makedirs(folder)
            with open(os.path.join(folder, "icon_215004.png"), "wb") as handle:
                handle.write(b"old")
            held_open = mock.patch.object(status_icons.os, "replace", manifest_and_restore_held_open)
            with held_open, self.assertRaises(OSError) as caught:
                status_icons.write_outputs(root, self.header(), rows, icons)
            self.assertIn("icon_215004.png", str(caught.exception))
            self.assertIn("again", str(caught.exception))
            names = sorted(os.listdir(folder))
            self.assertEqual(2, len(names))
            backup, remaining_icon = names
            self.assertEqual("icon_215004.png", remaining_icon)
            self.assertTrue(backup.startswith(".old_"))
            self.assertIn(backup, str(caught.exception))
            with open(os.path.join(folder, backup), "rb") as handle:
                self.assertEqual(b"old", handle.read())
            self.assertEqual(["statuses"], sorted(os.listdir(root)), "no temporary file or copy is left")

    def test_the_table_lists_one_line_per_status(self):
        rows, _ = self.built()
        out = io.StringIO()

        status_icons.print_table(rows, out)

        lines = out.getvalue().splitlines()
        self.assertEqual(2, len(lines))
        self.assertTrue(lines[0].startswith("stun") and "眩晕" in lines[0] and "[2, 142]" in lines[0])


class BundledStatusIconsTests(unittest.TestCase):
    """The committed statuses.json and statuses/*.png against CURATED, the naming rules and their own
    recorded digests (audit 2026-12-06, N3-3), as test_generate.py and test_game_names.py pin their files.
    A later edit of the tables, or a hand-copied icon or manifest, fails here instead of reaching the app."""

    @classmethod
    def setUpClass(cls):
        cls.folder = os.path.join(status_icons.ICON_ROOT, status_icons.ICON_DIR_NAME)
        with open(os.path.join(status_icons.ICON_ROOT, status_icons.MANIFEST_NAME), "r", encoding="utf-8") as handle:
            cls.text = handle.read()
        cls.manifest = json.loads(cls.text)
        cls.rows = cls.manifest["rows"]

    def test_the_rows_follow_curated_in_order_and_the_manifest_renders_as_the_generator_writes_it(self):
        self.assertEqual([key for key, _, _ in status_icons.CURATED], [row["key"] for row in self.rows])
        for (key, canonical, aliases), row in zip(status_icons.CURATED, self.rows):
            with self.subTest(key=key):
                self.assertLessEqual({canonical, *aliases}, set(row["status_ids"]))
                self.assertEqual("%s/icon_%d.png" % (status_icons.ICON_DIR_NAME, row["icon_id"]), row["file"])
        self.assertEqual(status_icons.NOTE, self.manifest["note"])
        self.assertEqual(status_icons.GENERATOR, self.manifest["provenance"]["generator"])
        header = {field: value for field, value in self.manifest.items() if field != "rows"}
        self.assertEqual(self.text, status_icons.render_manifest(header, self.rows))

    def test_every_icon_has_the_size_and_digest_its_row_records_and_no_icon_lacks_a_row(self):
        for row in self.rows:
            with self.subTest(key=row["key"]):
                with open(os.path.join(status_icons.ICON_ROOT, row["file"]), "rb") as handle:
                    body = handle.read()
                self.assertEqual((row["bytes"], row["sha256"]), (len(body), hashlib.sha256(body).hexdigest()))
                self.assertEqual((row["width"], row["height"]), status_icons.png_size(body))
        icons = sorted(name for name in os.listdir(self.folder) if re.fullmatch(r"icon_\d+\.png", name))
        self.assertEqual(sorted({row["file"].rsplit("/", 1)[1] for row in self.rows}), icons)

    def test_no_matched_name_is_too_short_or_an_excluded_everyday_word(self):
        for row in self.rows:
            excluded = status_icons.EXCLUDED_NAMES.get(row["key"], {})
            left_out = row.get("left_out_names", {})
            for language in status_icons.LANGUAGES:
                with self.subTest(key=row["key"], language=language):
                    names = row["names"][language]
                    self.assertTrue(all(len(name) >= status_icons.MIN_MATCH_LENGTH for name in names), names)
                    self.assertFalse(set(names) & set(excluded.get(language, ())), names)
                    self.assertLessEqual(set(excluded.get(language, ())), set(left_out.get(language, ())))


if __name__ == "__main__":
    unittest.main()
