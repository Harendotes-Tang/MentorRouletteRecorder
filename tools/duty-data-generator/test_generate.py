#!/usr/bin/env python3
"""Offline tests for the duty data generator.

They run against the tiny saved sample in sample/ and make no network request, so they can
run in CI on a machine with no outbound access at all. The --game-names mode is tested in
test_generate_game_names.py, its offline merge in test_game_names.py.

    python tools/duty-data-generator/test_generate.py
"""

from __future__ import annotations

import contextlib
import copy
import io
import itertools
import json
import os
import sys
import tempfile
import unittest
import urllib.error
import urllib.parse
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
SAMPLE = os.path.join(HERE, "sample")
sys.path.insert(0, HERE)

import game_names  # noqa: E402
import generate  # noqa: E402


# A fetch record of ffxiv-datamining-cn as fetch_chinese_names returns it. Hosts come from the
# generator's own constants, so this test names no network endpoint itself.
CN_FETCHED = {
    "repository": "cn-repository", "ref": "master",
    "commit": "e" * 40, "commit_message": "ver 2026.11.03.0000.0000",
    "requests": [{"url": generate.GITHUB_API_ROOT + "/repos/" + game_names.CN_REPOSITORY
                         + "/commits?sha=master&per_page=1", "sha256": "f" * 64},
                 {"url": "/".join((generate.DATAMINING_RAW_ROOT, game_names.CN_REPOSITORY, "e" * 40,
                                   "ContentFinderCondition.csv")), "sha256": "b" * 64}],
}


def load_sample_rows():
    with io.open(os.path.join(SAMPLE, "xivapi_page.json"), "r", encoding="utf-8") as handle:
        document = json.load(handle)
    return {int(row["row_id"]): row for row in document["rows"]}


def load_sample_names():
    with io.open(os.path.join(SAMPLE, "ContentFinderCondition.cn.csv"), "r",
                 encoding="utf-8-sig") as handle:
        return generate.parse_cn_csv(handle.read())


class ParseCnCsvTests(unittest.TestCase):
    def test_header_only_or_unnamed_source_is_rejected(self):
        for text in ("key,0\n#,Name\nstr,str\n", "key,0\n#,Name\nstr,str\n1,\n"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                generate.parse_cn_csv(text)

    def test_empty_cn_download_does_not_replace_existing_output(self):
        def empty_cn_download(url, timeout=60):
            # The commit lookup resolves; the CSV read from that commit has no data rows.
            if url.startswith(generate.GITHUB_API_ROOT):
                return json.dumps([{"sha": "c" * 40, "commit": {"message": ""}}]).encode("utf-8")
            return b"key,0\n#,Name\nstr,str\n"

        with tempfile.TemporaryDirectory() as root:
            output = os.path.join(root, "cn.2026-10-23.json")
            with open(output, "w", encoding="utf-8") as handle:
                handle.write("existing catalogue")
            with mock.patch.object(generate, "fetch_english_rows", return_value=(load_sample_rows(), [], "a", "pinned")), \
                    mock.patch.object(generate, "name_matching_preferences", return_value={}), \
                    mock.patch.object(generate, "http_get", side_effect=empty_cn_download), \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as errors:
                code = generate.main(["--out-dir", root, "--raw-dir", os.path.join(root, "raw"),
                                      "--version", "2026-10-23"])
            self.assertEqual(1, code)
            self.assertIn("ffxiv-datamining-cn CSV", errors.getvalue())
            with open(output, encoding="utf-8") as handle:
                self.assertEqual("existing catalogue", handle.read())
            self.assertFalse(os.path.exists(os.path.join(root, "global.2026-10-23.json")))

    def test_nonempty_cn_names_without_matching_ids_do_not_write_catalogues(self):
        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(generate, "fetch_english_rows", return_value=(load_sample_rows(), [], "a", "pinned")), \
                    mock.patch.object(generate, "name_matching_preferences", return_value={}), \
                    mock.patch.object(generate, "fetch_chinese_names", return_value=({999999: "unknown"}, "url", "b", {})), \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                code = generate.main(["--out-dir", root, "--raw-dir", os.path.join(root, "raw"),
                                      "--version", "2026-10-23"])
            self.assertEqual(1, code)
            self.assertFalse(os.path.exists(os.path.join(root, "cn.2026-10-23.json")))
            self.assertFalse(os.path.exists(os.path.join(root, "global.2026-10-23.json")))

    def test_reads_names_by_row_id_and_skips_blanks(self):
        names = load_sample_names()

        self.assertEqual({1: "样例迷宫一", 2: "样例讨伐二"}, names)

    def test_locates_the_name_column_by_name_not_by_index(self):
        text = "key,0,1\n#,Something,Name\nint32,str,str\n7,x,名字\n"

        self.assertEqual({7: "名字"}, generate.parse_cn_csv(text))

    def test_a_schema_without_a_name_column_fails_loudly(self):
        text = "key,0\n#,Something\nint32,str\n7,x\n"

        with self.assertRaises(ValueError):
            generate.parse_cn_csv(text)


class BuildRowsTests(unittest.TestCase):
    def setUp(self):
        self.rows = load_sample_rows()
        self.names = load_sample_names()

    def test_global_rows_use_english_names_and_skip_unnamed_rows(self):
        duties = generate.build_rows(self.rows, self.names, "en")

        self.assertEqual([1, 2, 4], [row["content_id"] for row in duties])
        self.assertEqual("Sample Dungeon One", duties[0]["localized_name"])

    def test_cn_rows_use_chinese_names_and_never_fall_back_to_english(self):
        duties = generate.build_rows(self.rows, self.names, "zh-Hans")

        self.assertEqual([1, 2], [row["content_id"] for row in duties])
        self.assertEqual("样例迷宫一", duties[0]["localized_name"])
        self.assertNotIn(
            "Sample Unmapped Four", [row["localized_name"] for row in duties])

    def test_categories_come_from_content_type_and_unmapped_stays_other(self):
        duties = {row["content_id"]: row for row in generate.build_rows(self.rows, self.names, "en")}

        self.assertEqual("四人迷宫", duties[1]["duty_category"])
        self.assertEqual("讨伐歼灭战", duties[2]["duty_category"])
        self.assertEqual(generate.UNKNOWN_CATEGORY, duties[4]["duty_category"])

    def test_territory_expansion_and_level_are_carried_through(self):
        duties = {row["content_id"]: row for row in generate.build_rows(self.rows, self.names, "en")}

        self.assertEqual(1039, duties[1]["territory_id"])
        self.assertEqual("A Realm Reborn", duties[1]["expansion"])
        self.assertEqual(24, duties[1]["level"])
        self.assertEqual("Heavensward", duties[2]["expansion"])
        self.assertTrue(duties[1]["enabled"])

    def test_party_size_is_members_per_party_times_party_count(self):
        duties = {row["content_id"]: row for row in generate.build_rows(self.rows, self.names, "en")}

        self.assertEqual(4, duties[1]["party_size"])
        self.assertEqual(24, duties[2]["party_size"])
        # A row that does not state its composition is null, not a guess.
        self.assertIsNone(duties[4]["party_size"])

    def test_party_size_rejects_malformed_composition(self):
        for fields in ({}, {"MembersPerParty": 8}, {"MembersPerParty": 0, "PartyCount": 1},
                       {"MembersPerParty": True, "PartyCount": 1},
                       {"MembersPerParty": "8", "PartyCount": 1}):
            self.assertIsNone(generate.party_size({"fields": fields}), fields)
        self.assertIsNone(generate.party_size(None))
        self.assertEqual(8, generate.party_size({"fields": {"MembersPerParty": 8, "PartyCount": 1}}))

    def test_rows_are_sorted_by_content_id_so_diffs_stay_readable(self):
        duties = generate.build_rows(self.rows, self.names, "en")

        self.assertEqual(sorted(row["content_id"] for row in duties),
                         [row["content_id"] for row in duties])


class FetchEnglishRowsTests(unittest.TestCase):
    """The paging loop, with a fake XIVAPI: it must never hand back a half-read sheet.

    The other tests build english_rows by hand and never touch this path, which is exactly how a
    silent truncation could ship: a data/duties/*.json short of entries only shows up as a duty
    the Collector cannot name.
    """

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="duty-data-test-")
        self.addCleanup(directory.cleanup)
        self.raw_dir = directory.name
        self.addCleanup(setattr, generate, "http_get", generate.http_get)

    def serve(self, rows_on_page, version_on_page=lambda page: "sample-version"):
        """Replace the module's HTTP call with pages of rows_on_page(page_number) rows, each
        reporting the game version version_on_page(page_number)."""
        self.requests = []
        row_ids = itertools.count(1)

        def fake_get(url, timeout=60):
            self.requests.append(url)
            page = len(self.requests)
            rows = [{"row_id": next(row_ids), "fields": {}} for _ in range(rows_on_page(page))]
            return json.dumps({"version": version_on_page(page), "rows": rows}).encode("utf-8")

        generate.http_get = fake_get

    def test_a_short_last_page_ends_the_paging_and_returns_every_row(self):
        self.serve(lambda page: generate.XIVAPI_PAGE_SIZE if page == 1 else 3)

        rows, urls, digest, api_version = generate.fetch_english_rows(self.raw_dir)

        self.assertEqual(generate.XIVAPI_PAGE_SIZE + 3, len(rows))
        self.assertEqual(2, len(urls))
        self.assertEqual("sample-version", api_version)
        self.assertEqual(64, len(digest))

    def test_invalid_or_repeated_row_ids_cannot_replace_a_duty(self):
        for pages in ([[1, True], []], [[1, 1], []], [[1, 2], [1]], [[-1]], [["1"]], [[1.5]]):
            replies = [json.dumps({"version": "7.35", "rows": [{"row_id": key} for key in ids]})
                       .encode("utf-8") for ids in pages]
            with self.subTest(pages=pages), mock.patch.object(generate, "XIVAPI_PAGE_SIZE", 2), \
                    mock.patch.object(generate, "http_get", side_effect=replies):
                with self.assertRaisesRegex(ValueError, "invalid or repeated row"):
                    generate.fetch_english_rows(self.raw_dir)

    def test_an_empty_page_ends_the_paging(self):
        self.serve(lambda page: generate.XIVAPI_PAGE_SIZE if page == 1 else 0)

        rows, urls, _, _ = generate.fetch_english_rows(self.raw_dir)

        self.assertEqual(generate.XIVAPI_PAGE_SIZE, len(rows))
        self.assertEqual(2, len(urls))

    def test_a_full_last_allowed_page_fails_instead_of_returning_a_truncated_sheet(self):
        self.serve(lambda page: generate.XIVAPI_PAGE_SIZE)

        with self.assertRaises(ValueError) as caught:
            generate.fetch_english_rows(self.raw_dir)

        self.assertEqual(generate.XIVAPI_MAX_PAGES, len(self.requests))
        self.assertIn("XIVAPI_MAX_PAGES", str(caught.exception))
        # ValueError is what main() and add_party_size_to_files() already catch: both print the
        # failure and return 1 without writing a data/duties file.

    def test_pages_from_two_game_versions_are_refused(self):
        # N3-4 (audit 2026-10-20): without --game-version no page is pinned, and on patch day the
        # first pages can come from the old game data and the rest from the new; the file would
        # then mix both while provenance named only the last page's version.
        self.serve(lambda page: generate.XIVAPI_PAGE_SIZE if page == 1 else 3,
                   lambda page: "7.30" if page == 1 else "7.35")

        with self.assertRaises(ValueError) as caught:
            generate.fetch_english_rows(self.raw_dir)

        self.assertIn("7.30", str(caught.exception))
        self.assertIn("7.35", str(caught.exception))

    def test_a_page_without_a_game_version_is_refused(self):
        # Without the version a page cannot be shown to match the others: fail closed, whether the
        # first page or a later one leaves it out or leaves it empty.
        for name, version_on_page in (
                ("first page missing", lambda page: None if page == 1 else "7.35"),
                ("first page empty", lambda page: "" if page == 1 else "7.35"),
                ("later page missing", lambda page: "7.35" if page == 1 else None),
                ("every page missing", lambda page: None)):
            with self.subTest(name):
                self.serve(lambda page: generate.XIVAPI_PAGE_SIZE if page == 1 else 3, version_on_page)

                with self.assertRaises(ValueError) as caught:
                    generate.fetch_english_rows(self.raw_dir)

                self.assertIn("没有给出游戏版本", str(caught.exception))

    def test_a_pinned_version_the_answer_does_not_carry_is_refused(self):
        self.serve(lambda page: 3, lambda page: "7.35")

        with self.assertRaises(ValueError) as caught:
            generate.fetch_english_rows(self.raw_dir, "7.30")

        self.assertIn("7.30", str(caught.exception))
        self.assertIn("version=7.30", self.requests[0])

    def test_a_pinned_version_answered_on_every_page_is_accepted(self):
        self.serve(lambda page: generate.XIVAPI_PAGE_SIZE if page == 1 else 3, lambda page: "7.30")

        rows, urls, _, api_version = generate.fetch_english_rows(self.raw_dir, "7.30")

        self.assertEqual("7.30", api_version)
        self.assertEqual(2, len(urls))

    def test_the_raw_download_is_named_after_its_game_version(self):
        # Review 2026-12-16: one name for every version, so a backfill over several game versions
        # kept only the last one's raw download.
        self.serve(lambda page: 3, lambda page: "7.30/x")
        generate.fetch_english_rows(self.raw_dir, "7.30/x")
        self.assertEqual(["xivapi_contentfindercondition.7.30_x.json"], os.listdir(self.raw_dir))

    def test_a_dropped_connection_is_retried_and_a_malformed_page_ends_in_one_line(self):
        # Review 2026-12-16: the sheet was read without a retry, and a page whose rows lacked
        # row_id ended the run in a traceback instead of "no file was written".
        self.serve(lambda page: 3)
        served = generate.http_get
        attempts = []

        def flaky(url, timeout=60):
            attempts.append(url)
            if len(attempts) == 1:
                raise urllib.error.URLError("reset")
            return served(url)

        generate.http_get = flaky
        with mock.patch.object(generate.time, "sleep"):
            rows, _, _, _ = generate.fetch_english_rows(self.raw_dir)
        self.assertEqual(3, len(rows))
        self.assertEqual(2, len(attempts))
        generate.http_get = lambda url, timeout=60: json.dumps({"version": "v", "rows": [{}]}).encode()
        with tempfile.TemporaryDirectory() as root, contextlib.redirect_stderr(io.StringIO()) as errors:
            code = generate.main(["--out-dir", root, "--raw-dir", root, "--version", "2026-12-16"])
        self.assertEqual(1, code)
        self.assertIn("no file was written", errors.getvalue())


class BuildDocumentTests(unittest.TestCase):
    def test_catalogue_permissions_follow_existing_file_or_creation_defaults(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "catalogue.json")
            reference = os.path.join(root, "reference")
            with open(reference, "wb"):
                pass
            generate.write_document(path, {"generation": 1})
            self.assertEqual(os.stat(reference).st_mode & 0o777, os.stat(path).st_mode & 0o777)
            if os.name == "posix":
                os.chmod(path, 0o640)
            previous = os.stat(path).st_mode
            generate.write_document(path, {"generation": 2})
            self.assertEqual(previous & 0o777, os.stat(path).st_mode & 0o777)
            if os.name == "posix":
                os.chmod(path, 0o440)
                if not os.access(path, os.W_OK):
                    with self.assertRaises(PermissionError):
                        generate.write_document(path, {"generation": 3})
                    with open(path, encoding="utf-8") as stream:
                        self.assertEqual({"generation": 2}, json.load(stream))

    def test_a_partial_single_file_write_preserves_the_old_catalogue(self):
        real_fdopen = os.fdopen

        @contextlib.contextmanager
        def disk_full_after_writing_prefix(fd, mode):
            with real_fdopen(fd, mode) as stream:
                def partial_write(body):
                    stream.write(body[:5])
                    raise OSError(28, "No space left on device")

                yield mock.Mock(write=partial_write)

        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "existing.json")
            generate.write_document(path, {"old": True})
            with mock.patch.object(generate.output_files.os, "fdopen", disk_full_after_writing_prefix), \
                    self.assertRaisesRegex(OSError, "No space"):
                generate.write_document(path, {"old": False})
            with open(path, "rb") as stream:
                self.assertEqual(b'{\n  "old": true\n}\n', stream.read())
            self.assertEqual(["existing.json"], os.listdir(root))

    def test_document_carries_provenance_and_is_not_a_sample(self):
        rows = load_sample_rows()
        names = load_sample_names()
        provenance = generate.make_provenance(
            ["https://example.invalid/page1"],
            {"xivapi": "a" * 64, "cn": "b" * 64},
            {"xivapi_rows": len(rows), "datamining_cn_rows": len(names)},
            "sample-version", CN_FETCHED)

        document = generate.build_document(
            "CN", "zh-Hans", "2026-09-04", generate.build_rows(rows, names, "zh-Hans"), provenance)

        self.assertEqual(1, document["schema_version"])
        self.assertEqual("CN", document["region"])
        self.assertEqual("2026-09-04", document["data_version"])
        self.assertFalse(document["sample"])
        self.assertIn("SQUARE ENIX", document["source"])
        self.assertEqual("a" * 64, document["provenance"]["xivapi_sha256"])
        self.assertEqual("b" * 64, document["provenance"]["datamining_cn_sha256"])
        self.assertEqual(CN_FETCHED["requests"][-1]["url"], document["provenance"]["datamining_cn_url"])
        self.assertEqual(CN_FETCHED["commit"], document["provenance"]["datamining_cn"]["commit"])
        self.assertEqual(2, len(document["duties"]))


class WithPartySizeTests(unittest.TestCase):
    def existing_document(self):
        # A file generated before party_size existed; row 9 is not in the sample fetch.
        return {
            "schema_version": 1,
            "region": "CN",
            "data_version": "2026-09-04",
            "provenance": {"xivapi_game_version": "sample-version", "xivapi_sha256": "a" * 64},
            "duties": [
                {"content_id": 2, "territory_id": 1040, "localized_name": "样例讨伐二",
                 "duty_category": "讨伐歼灭战", "expansion": "Heavensward", "level": 50,
                 "enabled": True},
                {"content_id": 1, "territory_id": 1039, "localized_name": "样例迷宫一",
                 "duty_category": "四人迷宫", "expansion": "A Realm Reborn", "level": 24,
                 "enabled": True},
                {"content_id": 9, "localized_name": "无等级", "enabled": False},
            ],
        }

    def test_adds_party_size_after_level_and_keeps_everything_else(self):
        before = self.existing_document()
        source = {"xivapi_game_version": "sample-version", "xivapi_sha256": "c" * 64}

        after = generate.with_party_size(before, load_sample_rows(), source)

        self.assertEqual([2, 1, 9], [row["content_id"] for row in after["duties"]])
        self.assertEqual(
            ["content_id", "territory_id", "localized_name", "duty_category", "expansion",
             "level", "party_size", "enabled"],
            list(after["duties"][0].keys()))
        self.assertEqual(24, after["duties"][0]["party_size"])
        self.assertEqual(4, after["duties"][1]["party_size"])
        # No level: inserted before enabled. Not in the fetch: null.
        self.assertEqual(["content_id", "localized_name", "party_size", "enabled"],
                         list(after["duties"][2].keys()))
        self.assertIsNone(after["duties"][2]["party_size"])
        for original, updated in zip(before["duties"], after["duties"]):
            self.assertEqual(original, {k: v for k, v in updated.items() if k != "party_size"})
        self.assertEqual("a" * 64, after["provenance"]["xivapi_sha256"])
        self.assertEqual("c" * 64, after["provenance"]["party_size"]["xivapi_sha256"])
        self.assertEqual(1, after["provenance"]["party_size"]["rows_without_party_size"])
        # The input document is not modified.
        self.assertNotIn("party_size", before["duties"][0])
        self.assertNotIn("party_size", before["provenance"])

    def test_a_file_is_read_at_its_own_version_and_another_override_is_refused(self):
        # Review 2026-12-16: --game-version replaced the version each file records, so a batch of files
        # built from different game versions all got the party sizes of that one version.
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "cn.json")
            generate.write_document(path, self.existing_document())
            with mock.patch.object(generate, "fetch_english_rows") as fetch, \
                    contextlib.redirect_stderr(io.StringIO()) as errors:
                code = generate.add_party_size_to_files([path], root, "other-version")
        self.assertEqual(1, code)
        fetch.assert_not_called()
        self.assertIn("sample-version", errors.getvalue())

    def test_running_twice_replaces_rather_than_duplicates(self):
        rows = load_sample_rows()
        once = generate.with_party_size(self.existing_document(), rows, {})
        twice = generate.with_party_size(once, rows, {})

        self.assertEqual(once["duties"], twice["duties"])

    def test_cli_refuses_tc_in_mixed_batch_before_fetching_either_region(self):
        with tempfile.TemporaryDirectory() as root:
            global_path = os.path.join(root, "global.json")
            tc_path = os.path.join(root, "tc.json")
            documents = {
                global_path: dict(self.existing_document(), region="GLOBAL"),
                tc_path: {"region": "TC", "duties": [{"content_id": 1, "party_size": None}]},
            }
            originals = {}
            for path, document in documents.items():
                generate.write_document(path, document)
                with open(path, "rb") as stream:
                    originals[path] = stream.read()

            with mock.patch.object(generate, "fetch_english_rows") as fetch, \
                    contextlib.redirect_stderr(io.StringIO()) as errors:
                code = generate.main(["--add-party-size", global_path, tc_path, "--raw-dir", root,
                                      "--game-version", "sample-version"])

            self.assertEqual(1, code)
            self.assertIn("--tc-catalogues", errors.getvalue())
            fetch.assert_not_called()
            for path, original in originals.items():
                with open(path, "rb") as stream:
                    self.assertEqual(original, stream.read())

    def test_unusable_party_sizes_leave_the_whole_batch_intact(self):
        first = self.existing_document()
        second = dict(first, region="GLOBAL", duties=[{"content_id": 9, "party_size": 24}])
        matched = load_sample_rows()[1]
        for page in ({}, {"rows": []}, {"rows": [{"row_id": 99}]},
                     {"rows": [matched]}, {"rows": [matched, {"row_id": 9, "fields": {}}]}):
            with self.subTest(page=page), tempfile.TemporaryDirectory() as directory:
                originals = {os.path.join(directory, doc["region"]): json.dumps(doc).encode()
                             for doc in (first, second)}
                for path, data in originals.items():
                    with open(path, "wb") as handle:
                        handle.write(data)
                response = json.dumps(dict(page, version="sample-version")).encode()
                with mock.patch.object(generate, "http_get", return_value=response), \
                        contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(1, generate.add_party_size_to_files(list(originals), None))
                for path, data in originals.items():
                    with open(path, "rb") as handle:
                        self.assertEqual(data, handle.read())

    def test_cli_dry_run_reports_party_sizes_without_rewriting_existing_data(self):
        for dry_run in (True, False):
            with self.subTest(dry_run=dry_run), tempfile.TemporaryDirectory() as directory:
                path = os.path.join(directory, "existing.json")
                before = json.dumps(self.existing_document(), ensure_ascii=False).encode("utf-8")
                with open(path, "wb") as handle:
                    handle.write(before)
                args = ["--add-party-size", path, "--raw-dir", directory]
                if dry_run:
                    args.append("--dry-run")
                output = io.StringIO()
                response = (load_sample_rows(), ["https://example.invalid/page"], "c" * 64,
                            "sample-version")
                with mock.patch.object(generate, "fetch_english_rows", return_value=response) as fetch, \
                        contextlib.redirect_stdout(output):
                    code = generate.main(args)
                self.assertEqual(0, code)
                # A dry run keeps no raw download, so it hands the fetcher no directory at all.
                fetch.assert_called_once_with(None if dry_run else directory, "sample-version")
                self.assertIn("party_size", output.getvalue())
                with open(path, "rb") as handle:
                    after = handle.read()
                if dry_run:
                    self.assertEqual(before, after)
                    self.assertIn("dry run", output.getvalue())
                else:
                    self.assertEqual(24, json.loads(after)["duties"][0]["party_size"])


class DryRunTests(unittest.TestCase):
    """--dry-run writes nothing anywhere, and raw downloads never land in the repository.

    Audit 2026-10-03 (OX-7 / ON2-8): the ordinary dry run used to save both raw downloads to
    --raw-dir, or to a fresh mkdtemp directory it then left behind.
    """

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="duty-data-dry-run-")
        self.addCleanup(directory.cleanup)
        self.scratch = directory.name
        with io.open(os.path.join(SAMPLE, "xivapi_page.json"), "rb") as handle:
            self.page = handle.read()
        with io.open(os.path.join(SAMPLE, "ContentFinderCondition.cn.csv"), "rb") as handle:
            self.csv = handle.read()
        self.requests = []

    CN_COMMIT = "d" * 40

    def fake_get(self, url, timeout=60):
        # The ordinary run resolves --cn-ref to one commit (GitHub API), then reads the CN CSV
        # from that commit; every other request is the XIVAPI page.
        self.requests.append(url)
        if url.startswith(generate.GITHUB_API_ROOT + "/repos/" + game_names.CN_REPOSITORY + "/commits?"):
            return json.dumps([{"sha": self.CN_COMMIT, "commit": {
                "message": "ver 2026.11.03.0000.0000"}}]).encode("utf-8")
        if url.startswith(generate.DATAMINING_RAW_ROOT + "/" + game_names.CN_REPOSITORY + "/"):
            return self.csv
        return self.page

    def run_main(self, args):
        output = io.StringIO()
        with mock.patch.object(generate, "http_get", side_effect=self.fake_get), \
                mock.patch.dict(generate.NAME_MATCHING_PREFERENCES, {}, clear=True), \
                mock.patch.object(generate.tempfile, "mkdtemp",
                                  side_effect=AssertionError("a dry run made a temp directory")), \
                contextlib.redirect_stdout(output):
            code = generate.main(args)
        return code, output.getvalue()

    def test_an_ordinary_dry_run_fetches_both_sources_and_writes_nothing(self):
        out_dir = os.path.join(self.scratch, "out")

        code, output = self.run_main(["--dry-run", "--out-dir", out_dir])

        self.assertEqual(0, code)
        self.assertEqual(3, len(self.requests))  # XIVAPI page, CN commit lookup, CN CSV
        self.assertIn("dry run: nothing written", output)
        self.assertIn("cn duties:          2", output)
        self.assertFalse(os.path.exists(out_dir))
        self.assertEqual([], os.listdir(self.scratch))

    def test_a_dry_run_leaves_an_explicit_raw_dir_untouched(self):
        existing = os.path.join(self.scratch, "raw")
        os.makedirs(existing)
        missing = os.path.join(self.scratch, "missing")

        for raw_dir in (existing, missing):
            with self.subTest(raw_dir=raw_dir):
                code, _ = self.run_main(["--dry-run", "--raw-dir", raw_dir,
                                         "--out-dir", os.path.join(self.scratch, "out")])

                self.assertEqual(0, code)
        self.assertEqual([], os.listdir(existing))
        self.assertFalse(os.path.exists(missing))
        self.assertEqual(["raw"], os.listdir(self.scratch))

    def test_a_raw_dir_inside_the_repository_is_refused_before_any_fetch(self):
        # Only directories that already exist, and a fetch that fails: even a generator that
        # does not refuse cannot write a single byte into the repository from this test.
        def no_fetch(url, timeout=60):
            raise AssertionError("fetched %s before refusing --raw-dir" % url)

        for raw_dir in (generate.REPO, os.path.join(generate.REPO, "tools"),
                        os.path.join(generate.REPO, "tools", "..", "data")):
            for extra in ([], ["--dry-run"], ["--add-party-size", "unused.json"]):
                with self.subTest(raw_dir=raw_dir, extra=extra), \
                        mock.patch.object(generate, "http_get", side_effect=no_fetch), \
                        contextlib.redirect_stderr(io.StringIO()) as errors:
                    with self.assertRaises(SystemExit) as caught:
                        generate.main(["--raw-dir", raw_dir,
                                       "--out-dir", os.path.join(self.scratch, "out")] + extra)

                    self.assertEqual(2, caught.exception.code)
                    self.assertIn("inside the repository", errors.getvalue())
        self.assertEqual([], os.listdir(self.scratch))

    def test_a_temporary_directory_inside_the_repository_is_refused_before_any_fetch(self):
        # Without --raw-dir the raw downloads go to a fresh directory under the temporary
        # directory, which TMP/TEMP choose; one pointing into the repository used to put the
        # downloads there unchecked (audit 2026-10-03, R2T-13). mkdtemp fails the test if called.
        def no_fetch(url, timeout=60):
            raise AssertionError("fetched %s before refusing the temporary directory" % url)

        for scratch in (generate.REPO, os.path.join(generate.REPO, "tools")):
            for extra in ([], ["--add-party-size", "unused.json"]):
                with self.subTest(scratch=scratch, extra=extra), \
                        mock.patch.object(generate.tempfile, "tempdir", scratch), \
                        mock.patch.object(generate.tempfile, "mkdtemp",
                                          side_effect=AssertionError("made a raw directory")), \
                        mock.patch.object(generate, "http_get", side_effect=no_fetch), \
                        contextlib.redirect_stderr(io.StringIO()) as errors:
                    with self.assertRaises(SystemExit) as caught:
                        generate.main(["--out-dir", os.path.join(self.scratch, "out")] + extra)

                    self.assertEqual(2, caught.exception.code)
                    self.assertIn("inside the repository", errors.getvalue())
        self.assertEqual([], os.listdir(self.scratch))

    def test_the_default_raw_directory_is_made_under_the_temporary_directory(self):
        made = []

        def fake_mkdtemp(prefix=None, dir=None):
            made.append((prefix, dir))
            path = os.path.join(self.scratch, "raw")
            os.makedirs(path)
            return path

        out_dir = os.path.join(self.scratch, "out")
        with mock.patch.object(generate.tempfile, "tempdir", self.scratch), \
                mock.patch.object(generate.tempfile, "mkdtemp", side_effect=fake_mkdtemp), \
                mock.patch.dict(generate.NAME_MATCHING_PREFERENCES, {}, clear=True), \
                mock.patch.object(generate, "http_get", side_effect=self.fake_get), \
                contextlib.redirect_stdout(io.StringIO()):
            code = generate.main(["--out-dir", out_dir, "--version", "2026-10-03"])

        self.assertEqual(0, code)
        self.assertEqual([("duty-data-", self.scratch)], made)
        # The XIVAPI page, the CN commit listing and the CN CSV.
        self.assertEqual(3, len(os.listdir(os.path.join(self.scratch, "raw"))))

    def test_the_ordinary_run_reads_the_cn_names_from_one_recorded_commit(self):
        # Audit 2026-12-02, N3-2: the CN CSV used to come from the moving master branch with only
        # its body hash recorded, so a shipped catalogue could not be re-fetched or re-checked.
        out_dir = os.path.join(self.scratch, "out")
        with mock.patch.object(generate.tempfile, "tempdir", self.scratch), \
                mock.patch.dict(generate.NAME_MATCHING_PREFERENCES, {}, clear=True), \
                mock.patch.object(generate, "http_get", side_effect=self.fake_get), \
                contextlib.redirect_stdout(io.StringIO()):
            code = generate.main(["--out-dir", out_dir, "--version", "2026-12-02",
                                  "--raw-dir", os.path.join(self.scratch, "raw"),
                                  "--cn-ref", "some-branch"])

        self.assertEqual(0, code)
        lookups = [url for url in self.requests if url.startswith(generate.GITHUB_API_ROOT)]
        self.assertEqual(1, len(lookups))
        self.assertIn("sha=some-branch", lookups[0])
        cn_csv = [url for url in self.requests
                  if url.startswith(generate.DATAMINING_RAW_ROOT + "/" + game_names.CN_REPOSITORY)]
        self.assertEqual(["%s/%s/%s/ContentFinderCondition.csv" % (
            generate.DATAMINING_RAW_ROOT, game_names.CN_REPOSITORY, self.CN_COMMIT)], cn_csv)
        with io.open(os.path.join(out_dir, "cn.2026-12-02.json"), encoding="utf-8") as handle:
            provenance = json.load(handle)["provenance"]
        self.assertEqual(cn_csv[0], provenance["datamining_cn_url"])
        self.assertNotIn("/master/", provenance["datamining_cn_url"])
        self.assertEqual(self.CN_COMMIT, provenance["datamining_cn"]["commit"])
        self.assertEqual("some-branch", provenance["datamining_cn"]["ref"])
        self.assertEqual("2026.11.03.0000.0000", provenance["datamining_cn"]["client_version"])
        self.assertEqual(provenance["datamining_cn"]["requests"][-1]["sha256"],
                         provenance["datamining_cn_sha256"])

    def test_a_version_that_is_not_a_date_is_refused_before_any_fetch(self):
        # Review 2026-12-16: only the other modes checked --version; "2026-9-4" wrote a file the
        # game-names run never finds, and "a/b" a subdirectory.
        for version in ("2026-9-4", "a/b"):
            with self.subTest(version=version), \
                    mock.patch.object(generate, "http_get", side_effect=AssertionError("fetched")), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as caught:
                generate.main(["--dry-run", "--version", version])
            self.assertEqual(2, caught.exception.code)

    def test_only_the_repository_itself_counts_as_inside(self):
        sibling = generate.REPO.rstrip("\\/") + "-raw"

        self.assertTrue(generate.is_inside_repository(os.path.join(generate.REPO, "x")))
        self.assertFalse(generate.is_inside_repository(sibling))
        self.assertFalse(generate.is_inside_repository(self.scratch))


def audited_name_rows():
    """Synthetic source facts for the one explicitly reviewed preference; no network."""
    return {row_id: {"row_id": row_id, "fields": {
        "Name": "The Gilded Araya" if row_id == 69 else "the Gilded Araya",
        "ClassJobLevelRequired": 90,
        "ContentType": {"fields": {"Name": "Trials"}},
        "TerritoryType": {"value": 509 if row_id == 69 else 1136, "fields": {
            "ContentFinderCondition": {"value": 944}}},
        "ContentMemberType": {"fields": {"MembersPerParty": 8, "PartyCount": 1}},
        "HighEndDuty": False, "MentorRoulette": row_id == 944,
    }} for row_id in (69, 944)}


class NamePreferenceTests(unittest.TestCase):
    def existing_document(self):
        return {"data_version": "2026-09-04", "region": "CN",
                "provenance": {"xivapi_game_version": "pinned", "xivapi_sha256": "old"},
                "duties": [
                    {"content_id": 944, "localized_name": "阿修罗歼灭战", "enabled": True},
                    {"content_id": 1, "localized_name": "其他", "enabled": True},
                    {"content_id": 69, "localized_name": "阿修罗歼灭战", "enabled": True}]}

    def test_full_generation_only_marks_the_audited_preferred_id(self):
        rows = audited_name_rows()
        rows[9000] = copy.deepcopy(rows[944])
        rows[9000]["row_id"] = 9000
        for language in ("en", "zh-Hans"):
            with self.subTest(language=language):
                duties = generate.build_rows(rows, {69: "阿修罗歼灭战", 944: "阿修罗歼灭战",
                                                    9000: "其他同名"}, language)
                self.assertEqual([944], [row["content_id"] for row in duties
                                         if row.get("preferred_for_name_matching")])
                self.assertNotIn("preferred_for_name_matching", duties[0])

    def test_a_changed_source_fact_refuses_to_emit_a_preference(self):
        mutations = (
            (69, "Name", "Another Trial"),
            (944, "ContentType", {"fields": {"Name": "Raids"}}),
            (944, "ClassJobLevelRequired", 100),
            (944, "ClassJobLevelRequired", "90"),
            (69, "ContentMemberType", {"fields": {"MembersPerParty": 4, "PartyCount": 1}}),
            (69, "HighEndDuty", True), (944, "HighEndDuty", None),
            (69, "MentorRoulette", True), (944, "MentorRoulette", False),
            (69, "HighEndDuty", 0), (944, "MentorRoulette", 1),
            (69, "TerritoryType", {"fields": {"ContentFinderCondition": {"value": 69}}}),
            (944, "TerritoryType", {"fields": {"ContentFinderCondition": {"value": "944"}}}),
        )
        for row_id, field, value in mutations:
            with self.subTest(row_id=row_id, field=field, value=value):
                rows = audited_name_rows()
                rows[row_id]["fields"][field] = value
                with self.assertRaises(ValueError):
                    generate.build_rows(rows, {}, "en")

    def test_only_one_member_of_the_audited_pair_is_refused(self):
        for missing in (69, 944):
            rows = audited_name_rows()
            del rows[missing]
            with self.subTest(missing=missing), self.assertRaises(ValueError):
                generate.build_rows(rows, {}, "en")

    def test_full_cli_retains_preference_and_records_its_source(self):
        with tempfile.TemporaryDirectory() as directory:
            response = (audited_name_rows(), ["https://example.invalid/pinned"], "c" * 64,
                        "pinned")
            with mock.patch.object(generate, "fetch_english_rows", return_value=response), \
                    mock.patch.object(generate, "fetch_chinese_names", return_value=(
                        {69: "阿修罗歼灭战", 944: "阿修罗歼灭战"}, CN_FETCHED, "d" * 64, {69: 509, 944: 1136})), \
                    contextlib.redirect_stdout(io.StringIO()):
                code = generate.main(["--version", "2026-10-22", "--game-version", "pinned",
                                      "--out-dir", directory, "--raw-dir", directory])
            self.assertEqual(0, code)
            for region in ("cn", "global"):
                with io.open(os.path.join(directory, region + ".2026-10-22.json"),
                             encoding="utf-8") as handle:
                    document = json.load(handle)
                self.assertEqual([944], [row["content_id"] for row in document["duties"]
                                         if row.get("preferred_for_name_matching")])
                self.assertEqual("c" * 64,
                                 document["provenance"]["name_matching"]["xivapi_sha256"])
                self.assertEqual("pinned",
                                 document["provenance"]["name_matching"]["xivapi_game_version"])

    def test_backfill_preserves_every_existing_field_order_and_provenance(self):
        before = self.existing_document()
        original = copy.deepcopy(before)
        source = {"xivapi_game_version": "pinned", "xivapi_sha256": "new"}

        after = generate.with_name_preferences(before, audited_name_rows(), source)

        self.assertEqual(original, before)
        self.assertEqual([944, 1, 69], [row["content_id"] for row in after["duties"]])
        for old, new in zip(before["duties"], after["duties"]):
            self.assertEqual(list(old), [key for key in new if key != "preferred_for_name_matching"])
            self.assertEqual(old, {key: value for key, value in new.items()
                                   if key != "preferred_for_name_matching"})
        self.assertTrue(after["duties"][0]["preferred_for_name_matching"])
        self.assertEqual("old", after["provenance"]["xivapi_sha256"])
        self.assertEqual("new", after["provenance"]["name_matching"]["xivapi_sha256"])
        self.assertEqual([{"preferred_content_id": 944, "duplicate_content_id": 69}],
                         after["provenance"]["name_matching"]["rules"])
        twice = generate.with_name_preferences(after, audited_name_rows(), source)
        self.assertEqual(after, twice)

    def test_backfill_refuses_missing_or_renamed_localized_pair(self):
        for missing, renamed in ((True, False), (False, True)):
            document = self.existing_document()
            if missing:
                document["duties"].pop()
            if renamed:
                document["duties"][-1]["localized_name"] = "阿修罗歼殛战"
            with self.subTest(missing=missing, renamed=renamed), self.assertRaises(ValueError):
                generate.with_name_preferences(document, audited_name_rows(), {})

    def test_backfill_cli_pins_old_version_and_never_fetches_chinese_names(self):
        for dry_run in (False, True):
            with self.subTest(dry_run=dry_run), tempfile.TemporaryDirectory() as directory:
                path = os.path.join(directory, "existing.json")
                before = json.dumps(self.existing_document(), ensure_ascii=False).encode("utf-8")
                with open(path, "wb") as handle:
                    handle.write(before)
                args = ["--add-name-preferences", path, "--raw-dir", directory]
                if dry_run:
                    args.append("--dry-run")
                response = (audited_name_rows(), ["https://example.invalid/pinned"], "c" * 64,
                            "pinned")
                with mock.patch.object(generate, "fetch_english_rows", return_value=response) as fetch, \
                        mock.patch.object(generate, "fetch_chinese_names",
                                          side_effect=AssertionError("fetched current CN names")), \
                        contextlib.redirect_stdout(io.StringIO()):
                    code = generate.main(args)
                self.assertEqual(0, code)
                fetch.assert_called_once_with(None if dry_run else directory, "pinned")
                with open(path, "rb") as handle:
                    after = handle.read()
                if dry_run:
                    self.assertEqual(before, after)
                else:
                    self.assertTrue(json.loads(after)["duties"][0]["preferred_for_name_matching"])

    def test_backfill_rejects_game_version_override_without_writing_or_fetching(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "existing.json")
            generate.write_document(path, self.existing_document())
            with open(path, "rb") as handle:
                before = handle.read()
            with mock.patch.object(generate, "fetch_english_rows") as fetch, \
                    contextlib.redirect_stderr(io.StringIO()):
                code = generate.main(["--add-name-preferences", path, "--game-version", "other",
                                      "--raw-dir", directory])
            self.assertEqual(1, code)
            fetch.assert_not_called()
            with open(path, "rb") as handle:
                self.assertEqual(before, handle.read())

    def test_backfill_validates_all_files_before_writing_any(self):
        with tempfile.TemporaryDirectory() as directory:
            paths = [os.path.join(directory, name + ".json") for name in ("first", "second")]
            first, second = self.existing_document(), self.existing_document()
            second["duties"][-1]["localized_name"] = "changed"
            for path, document in zip(paths, (first, second)):
                generate.write_document(path, document)
            before = []
            for path in paths:
                with open(path, "rb") as handle:
                    before.append(handle.read())
            response = (audited_name_rows(), [], "c" * 64, "pinned")
            with mock.patch.object(generate, "fetch_english_rows", return_value=response), \
                    contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()):
                code = generate.main(["--add-name-preferences", *paths, "--raw-dir", directory])
            self.assertEqual(1, code)
            for path, original in zip(paths, before):
                with open(path, "rb") as handle:
                    self.assertEqual(original, handle.read())

    def test_backfill_missing_source_pair_refuses_the_entire_batch_without_writing(self):
        for missing_ids in ((69,), (944,), (69, 944)):
            with self.subTest(missing_ids=missing_ids), tempfile.TemporaryDirectory() as directory:
                paths = [os.path.join(directory, name + ".json") for name in ("first", "second")]
                first, second = self.existing_document(), self.existing_document()
                first["duties"] = [row for row in first["duties"] if row["content_id"] == 1]
                for path, document in zip(paths, (first, second)):
                    generate.write_document(path, document)
                before = []
                for path in paths:
                    with open(path, "rb") as handle:
                        before.append(handle.read())
                rows = audited_name_rows()
                for row_id in missing_ids:
                    del rows[row_id]
                response = (rows, [], "c" * 64, "pinned")
                with mock.patch.object(generate, "fetch_english_rows", return_value=response), \
                        contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(io.StringIO()):
                    code = generate.main(["--add-name-preferences", *paths, "--raw-dir", directory])
                self.assertEqual(1, code)
                for path, original in zip(paths, before):
                    with open(path, "rb") as handle:
                        self.assertEqual(original, handle.read())

    def test_modes_are_mutually_exclusive(self):
        for args in (["--add-name-preferences", "unused", "--add-party-size", "unused"],
                     ["--game-names", "--add-name-preferences", "unused"]):
            with self.subTest(args=args), mock.patch.object(generate, "http_get") as fetch, \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as caught:
                generate.main(["--dry-run", *args])
            self.assertEqual(2, caught.exception.code)
            fetch.assert_not_called()

    def test_production_modes_refuse_incomplete_failed_or_wrong_version_fetches_without_writing(self):
        cases = (
            ("missing-pair", json.dumps({"version": "pinned", "rows": []}).encode()),
            ("wrong-version", json.dumps({"version": "other", "rows":
                                         list(audited_name_rows().values())}).encode()),
            ("network-failure", urllib.error.URLError("offline")),
        )
        for mode in ("full", "backfill"):
            for case, response in cases:
                with self.subTest(mode=mode, case=case), tempfile.TemporaryDirectory() as directory:
                    path = os.path.join(directory, "existing.json")
                    generate.write_document(path, self.existing_document())
                    with open(path, "rb") as handle:
                        before = handle.read()
                    out_dir = os.path.join(directory, "output")
                    args = ["--game-version", "pinned", "--raw-dir", directory]
                    args += (["--add-name-preferences", path] if mode == "backfill"
                             else ["--out-dir", out_dir])
                    transport = ({"side_effect": response} if isinstance(response, Exception)
                                 else {"return_value": response})
                    with mock.patch.object(generate, "http_get", **transport), \
                            mock.patch.object(generate, "fetch_chinese_names") as chinese, \
                            contextlib.redirect_stdout(io.StringIO()), \
                            contextlib.redirect_stderr(io.StringIO()):
                        code = generate.main(args)
                    self.assertEqual(1, code)
                    chinese.assert_not_called()
                    self.assertFalse(os.path.exists(out_dir))
                    with open(path, "rb") as handle:
                        self.assertEqual(before, handle.read())


class BundledDataTests(unittest.TestCase):
    """The committed files, offline: every roulette-relevant row states its party size."""

    def test_bundled_files_carry_party_size_for_roulette_categories(self):
        duties_dir = os.path.join(generate.REPO, "data", "duties")
        for name in ("cn.2026-09-04.json", "global.2026-09-04.json"):
            with io.open(os.path.join(duties_dir, name), "r", encoding="utf-8") as handle:
                document = json.load(handle)
            self.assertIn("party_size", document["provenance"], name)
            rows = document["duties"]
            self.assertTrue(all("party_size" in row for row in rows), name)
            by_category = {}
            for row in rows:
                by_category.setdefault(row["duty_category"], set()).add(row["party_size"])
            self.assertEqual({4}, by_category["四人迷宫"], name)
            self.assertEqual({24}, by_category["团队任务"], name)
            # 大型任务 holds both 8-player raids and 24-player alliance raids.
            self.assertEqual({8, 24}, by_category["大型任务"], name)

    def test_bundled_preferences_keep_both_numeric_identities_and_source_version(self):
        for name in ("cn.2026-09-04.json", "global.2026-09-04.json"):
            with io.open(os.path.join(generate.REPO, "data", "duties", name),
                         encoding="utf-8") as handle:
                document = json.load(handle)
            self.assertEqual(857, len(document["duties"]), name)
            self.assertEqual([944], [row["content_id"] for row in document["duties"]
                                     if row.get("preferred_for_name_matching")], name)
            rows = {row["content_id"]: row for row in document["duties"]}
            self.assertEqual(509, rows[69]["territory_id"])
            self.assertEqual(1136, rows[944]["territory_id"])
            self.assertEqual(rows[69]["localized_name"].casefold(),
                             rows[944]["localized_name"].casefold())
            source = document["provenance"]["name_matching"]
            self.assertEqual(document["provenance"]["xivapi_game_version"],
                             source["xivapi_game_version"])
            self.assertEqual([{"preferred_content_id": 944, "duplicate_content_id": 69}],
                             source["rules"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
