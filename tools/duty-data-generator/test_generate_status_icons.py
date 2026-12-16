#!/usr/bin/env python3
"""Offline tests for the --status-icons mode of the duty data generator: fetching the XIVAPI
Status sheet, the CN / TC clients' Status.csv and the icons, and writing statuses.json.

The sources are small synthetic tables served by a fake transport routed by the URL roots
generate.py declares, so no network request is made. The offline merge is covered by
test_status_icons.py.

    python tools/duty-data-generator/test_generate_status_icons.py
"""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import sys
import tempfile
import unittest
import urllib.error
import urllib.parse
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import game_names  # noqa: E402
import generate  # noqa: E402
import status_icons  # noqa: E402
from test_status_icons import png as make_png  # noqa: E402

SAMPLE_VERSION = "sample-version"
TC_SHA = "a" * 40
CN_SHA = "b" * 40
CURATED = (("stun", 2, ()), ("silence", 7, ()), ("poison", 18, ()))
# row id: (icon, zh-Hans, zh-Hant or None when the TC client lacks it, en, ja)
STATUSES = {
    2: (215004, "眩晕", "眩暈", "Stun", "スタン"),
    7: (215005, "沉默", "沉默", "Silence", "沈黙"),
    18: (215007, "中毒", None, "Poison", "毒"),
    142: (215004, "眩晕", "眩暈", "Stun", "スタン"),
}


def png(icon):
    return make_png(value=icon % 256)


def status_csv(column):
    """A SaintCoinach-style Status.csv: key row, column names, types, then the rows."""
    lines = ["key,0,1,2", "#,Name,Description,Icon", "int32,str,str,Image", "0,,,0"]
    for row_id, entry in sorted(STATUSES.items()):
        if entry[column] is not None:
            lines.append("%d,%s,,%d" % (row_id, entry[column], entry[0]))
    return ("\n".join(lines) + "\n").encode("utf-8")


class FakeConverter:
    """Stands in for game_names.Converter (OpenCC): marks what it converted."""

    def __init__(self):
        self.info = None

    def __call__(self, text):
        self.info = {"method": "fake"}
        return "[tw]" + text


class FakeStatusSources:
    """Serves the --status-icons sources. A URL built from anything but generate.py's roots
    fails the test instead of reaching a host."""

    def __init__(self, page_size=None, filler=0, failing_icon=None, truncated_icon=None):
        self.page_size = page_size
        self.failing_icon = failing_icon
        self.truncated_icon = truncated_icon
        self.requests = []
        self.statuses = dict(STATUSES)
        for offset in range(filler):
            self.statuses[1000 + offset] = (215900 + offset, "填充%d" % offset, "填充%d" % offset,
                                            "Filler %d" % offset, "フィラー%d" % offset)

    def __call__(self, url, timeout=60, *, max_bytes=None):
        self.requests.append(url)
        if url == generate.XIVAPI_ROOT + "/version":
            return self.encode({"versions": [{"key": SAMPLE_VERSION, "names": ["7.58x1"]},
                                             {"key": "sample-latest", "names": ["7.59", "latest"]}]})
        if url.startswith(generate.XIVAPI_ROOT + "/sheet/Status?"):
            return self.sheet(url)
        if url.startswith(generate.XIVAPI_ROOT + "/asset?"):
            if max_bytes != status_icons.MAX_ICON_PNG_BYTES:
                raise AssertionError("asset request has no PNG byte limit")
            query = dict(urllib.parse.parse_qsl(urllib.parse.urlparse(url).query))
            icon = int(query["path"].rsplit("/", 1)[1].split("_")[0])
            if icon == self.failing_icon:
                raise urllib.error.HTTPError(url, 404, "not found", {}, None)
            if icon == self.truncated_icon:
                return png(icon)[:24]
            return png(icon)
        if url.startswith(generate.GITHUB_API_ROOT + "/repos/"):
            sha = TC_SHA if game_names.TC_REPOSITORY in url else CN_SHA
            return self.encode([{"sha": sha, "commit": {"message": "ver 2026.11.25.0000.0000"}}])
        if url.startswith(generate.DATAMINING_RAW_ROOT + "/") and url.endswith("/Status.csv"):
            return status_csv(2 if game_names.TC_REPOSITORY in url else 1)
        raise AssertionError("unexpected request %s" % url)

    def sheet(self, url):
        query = dict(urllib.parse.parse_qsl(urllib.parse.urlparse(url).query))
        column = 3 if query["language"] == "en" else 4
        rows = [{"row_id": row_id, "fields": {"Name": entry[column], "Icon": {
                    "id": entry[0], "path_hr1": "ui/icon/%06d/%06d_hr1.tex" % (entry[0] // 1000 * 1000, entry[0])}}}
                for row_id, entry in sorted(self.statuses.items())
                if row_id > int(query.get("after", -1))]
        limit = self.page_size or int(query["limit"])
        return self.encode({"version": query.get("version"), "rows": rows[:limit]})

    @staticmethod
    def encode(document):
        return json.dumps(document, ensure_ascii=False).encode("utf-8")


class StatusIconsRunTests(unittest.TestCase):
    """generate.py --status-icons end to end, against the fake transport."""

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.out = os.path.join(self.scratch.name, "icons")
        self.raw = os.path.join(self.scratch.name, "raw")

    def tearDown(self):
        self.scratch.cleanup()

    def run_generator(self, sources, *extra):
        argv = ["--status-icons", "--out-dir", self.out, "--raw-dir", self.raw,
                "--game-version", SAMPLE_VERSION, "--version", "2026-12-06"] + list(extra)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(generate, "http_get", side_effect=sources), \
                mock.patch.object(generate.time, "sleep"), \
                mock.patch.object(status_icons, "CURATED", CURATED), \
                mock.patch.object(game_names, "Converter", FakeConverter), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = generate.main(argv)
        return code, out.getvalue(), err.getvalue()

    def manifest(self):
        with open(os.path.join(self.out, status_icons.MANIFEST_NAME), "r", encoding="utf-8") as handle:
            return handle.read()

    def test_a_run_writes_the_icons_and_a_manifest_without_github_addresses(self):
        sources = FakeStatusSources()

        code, out, err = self.run_generator(sources)

        self.assertEqual(0, code, err)
        text = self.manifest()
        document = json.loads(text)
        self.assertEqual(["stun", "silence", "poison"], [row["key"] for row in document["rows"]])
        stun, _, poison = document["rows"]
        self.assertEqual([2, 142], stun["status_ids"])
        self.assertEqual(hashlib.sha256(png(215004)).hexdigest(), stun["sha256"])
        self.assertEqual((["[tw]中毒"], "opencc"), (poison["names"]["zh-Hant"], poison["zh_hant_source"]))
        self.assertEqual({"ja": ["毒"]}, poison["left_out_names"])
        provenance = document["provenance"]
        self.assertEqual("tools/duty-data-generator/generate.py --status-icons", provenance["generator"])
        self.assertEqual({"method": "fake"}, provenance["zh_hant_fallback"])
        self.assertEqual("2026-12-06", document["data_version"])
        self.assertEqual((SAMPLE_VERSION, ["7.58x1"]), (provenance["xivapi"]["game_version"],
                                                       provenance["xivapi"]["game_version_names"]))
        self.assertEqual(CN_SHA, provenance["datamining_cn"]["commit"])
        self.assertEqual(hashlib.sha256(status_csv(1)).hexdigest(), provenance["datamining_cn"]["sha256"])
        self.assertEqual(hashlib.sha256(status_csv(2)).hexdigest(), provenance["datamining_tc"]["sha256"])
        self.assertEqual("2026.11.25.0000.0000", provenance["datamining_tc"]["client_version"])
        for host in (generate.GITHUB_API_ROOT, generate.DATAMINING_RAW_ROOT):
            self.assertNotIn(host, text)
        self.assertEqual(["icon_215004.png", "icon_215005.png", "icon_215007.png"],
                         sorted(os.listdir(os.path.join(self.out, status_icons.ICON_DIR_NAME))))
        assets = [url for url in sources.requests if "/asset?" in url]
        self.assertEqual(3, len(assets))
        self.assertTrue(all("version=" + SAMPLE_VERSION in url and "format=png" in url for url in assets))
        raw = os.listdir(self.raw)
        self.assertIn("ffxiv-datamining-cn.Status.csv", raw)
        self.assertIn("icon_215004.png", raw)
        self.assertIn("wrote 3 statuses, 3 icons", out)

    def test_asset_download_does_not_read_past_the_byte_limit(self):
        response = io.BytesIO(b"oversized response")
        with mock.patch.object(response, "read", wraps=response.read) as read, \
                mock.patch("urllib.request.OpenerDirector.open", return_value=response), \
                self.assertRaisesRegex(ValueError, "exceeds 4 bytes"):
            generate.http_get_retrying("https://example.invalid/", max_bytes=4)
        read.assert_called_once_with(5)

    def test_the_status_sheet_may_run_past_the_ten_page_default(self):
        sources = FakeStatusSources(page_size=1, filler=12)

        with mock.patch.object(generate, "XIVAPI_PAGE_SIZE", 1):
            code, _, err = self.run_generator(sources)

        self.assertEqual(0, code, err)
        pages = [url for url in sources.requests if "/sheet/Status?" in url and "language=en" in url]
        self.assertGreater(len(pages), generate.XIVAPI_MAX_PAGES)

    def test_a_dry_run_prints_the_table_and_writes_nothing(self):
        argv = ["--status-icons", "--dry-run", "--out-dir", self.out, "--game-version", SAMPLE_VERSION]
        out = io.StringIO()
        with mock.patch.object(generate, "http_get", side_effect=FakeStatusSources()), \
                mock.patch.object(status_icons, "CURATED", CURATED), \
                mock.patch.object(game_names, "Converter", FakeConverter), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            code = generate.main(argv)

        self.assertEqual(0, code)
        self.assertFalse(os.path.exists(self.out))
        self.assertIn("dry run: nothing written", out.getvalue())
        self.assertIn("眩晕", out.getvalue())

    def test_a_failed_icon_download_leaves_the_bundled_files_alone(self):
        os.makedirs(self.out)
        with open(os.path.join(self.out, status_icons.MANIFEST_NAME), "w", encoding="utf-8") as handle:
            handle.write("old")

        code, _, err = self.run_generator(FakeStatusSources(failing_icon=215005))

        self.assertEqual(1, code)
        self.assertIn("no file was written", err)
        self.assertEqual("old", self.manifest())
        self.assertFalse(os.path.exists(os.path.join(self.out, status_icons.ICON_DIR_NAME)))

    def test_a_truncated_icon_response_never_replaces_the_existing_outputs(self):
        icon_dir = os.path.join(self.out, status_icons.ICON_DIR_NAME)
        os.makedirs(icon_dir)
        icon_path = os.path.join(icon_dir, "icon_215005.png")
        with open(icon_path, "wb") as handle:
            handle.write(png(215005))
        with open(os.path.join(self.out, status_icons.MANIFEST_NAME), "w", encoding="utf-8") as handle:
            handle.write("old")

        code, _, err = self.run_generator(FakeStatusSources(truncated_icon=215005))

        self.assertEqual(1, code)
        self.assertIn("PNG", err)
        self.assertIn("no file was written", err)
        self.assertEqual("old", self.manifest())
        self.assertEqual([os.path.basename(icon_path)], os.listdir(icon_dir))
        with open(icon_path, "rb") as handle:
            self.assertEqual(png(215005), handle.read())

    def test_status_icons_is_a_run_of_its_own(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as caught:
            generate.main(["--status-icons", "--game-names"])
        self.assertEqual(2, caught.exception.code)


if __name__ == "__main__":
    unittest.main()
