#!/usr/bin/env python3
"""index.py's reader of index.json, ported exactly from the client: the same inputs give the same readings.
The entry helpers are those of test_index.py."""

from __future__ import annotations

import json
import unittest

from testsupport import BUILD
import index as repo_index
from test_index import entry, sha



def index_bytes(*entries) -> bytes:
    return json.dumps({"schema_version": 1, "entries": list(entries)}).encode("utf-8")


class ReaderTests(unittest.TestCase):
    """Port of SharedCalibrationIndexTests.cs: the same inputs give the same readings."""

    def test_a_well_formed_index_reads_every_entry(self):
        first = entry(sha("a"), submitters=3)
        second = entry(sha("b"), region="GLOBAL", revoked=True, match_source="REPLY_STATE")
        read = repo_index.read_index(index_bytes(first, second))
        self.assertTrue(read.readable)
        self.assertEqual((), read.skipped)
        self.assertEqual((first, second), read.entries)

    def test_a_code_lives_under_its_region_and_build_named_by_twelve_hex_digits(self):
        self.assertEqual("cn/" + BUILD + "/aaaaaaaaaaaa.mrc", repo_index.code_path("CN", BUILD, sha("a")))
        self.assertEqual("global/" + BUILD + "/bbbbbbbbbbbb.mrc", repo_index.code_path("GLOBAL", BUILD, sha("b")))
        for args in (("UNKNOWN", BUILD, sha("a")), ("CN", "..", sha("a")), ("CN", BUILD, "abc"), ("CN", "a/b", sha("a"))):
            with self.subTest(args), self.assertRaises(ValueError):
                repo_index.code_path(*args)

    def test_unknown_fields_are_ignored_even_when_they_repeat_keys_inside(self):
        text = '{"schema_version":1,"generated_at":"whenever","x":{"a":1,"a":2},"entries":[%s]}' % (
            json.dumps(entry(sha("a")))[:-1] + ',"note":{"k":1,"k":2},"template_sha256":"%s"}' % sha("f"))
        read = repo_index.read_index(text.encode("utf-8"))
        self.assertEqual(1, len(read.entries))
        self.assertEqual((), read.skipped)

    MALFORMED = (
        ("region", "MISSING:region", None),
        ("region", "INVALID:region", '"MARS"'),
        ("region", "INVALID:region", '"UNKNOWN"'),
        ("region", "INVALID:region", '["CN"]'),
        ("game_build", "INVALID:game_build", '".."'),
        ("game_build", "INVALID:game_build", '"2026/09"'),
        ("game_build", "INVALID:game_build", "20260901"),
        ("code_sha256", "INVALID:code_sha256", json.dumps("A" * 64)),
        ("code_sha256", "INVALID:code_sha256", '"abc"'),
        ("match_source", "INVALID:match_source", '"GUESSED"'),
        ("match_source", "INVALID:match_source", '["REPLY_STATE"]'),
        ("submitters", "INVALID:submitters", "0"),
        ("submitters", "INVALID:submitters", '"3"'),
        ("submitters", "INVALID:submitters", "1.5"),
        ("submitters", "INVALID:submitters", "true"),
        ("submitters", "INVALID:submitters", "2147483648"),
        ("first_published_at", "INVALID:first_published_at", '"yesterday"'),
        ("first_published_at", "INVALID:first_published_at", '"2026-09-15T08:00:00"'),
        ("first_published_at", "INVALID:first_published_at", '"2026-13-15T08:00:00Z"'),
        ("first_published_at", "INVALID:first_published_at", '"2026-02-30T08:00:00Z"'),
        ("path", "INVALID:path", '"../index.json"'),
        ("path", "INVALID:path", json.dumps("cn/" + BUILD + "/bbbbbbbbbbbb.mrc")),
        ("path", "INVALID:path", json.dumps("CN/" + BUILD + "/aaaaaaaaaaaa.mrc")),
        ("commit", "MISSING:commit", None),
        ("commit", "INVALID:commit", '"main"'),
        ("revoked", "MISSING:revoked", None),
        ("revoked", "INVALID:revoked", '"false"'),
        ("conflicting", "INVALID:conflicting", '"true"'),
        ("conflicting", "INVALID:conflicting", "1"),
        ("conflicting", "INVALID:conflicting", "null"),
        ("shape_prior", "INVALID:shape_prior", '"true"'),
        ("shape_prior", "INVALID:shape_prior", "0"),
        ("shape_prior", "INVALID:shape_prior", "null"),
        ("template_sha12", "INVALID:template_sha12", '"ABCDEF012345"'),
        ("template_sha12", "INVALID:template_sha12", '"abcdef01234"'),
        ("template_sha12", "INVALID:template_sha12", json.dumps("a" * 64)),
        ("template_sha12", "INVALID:template_sha12", "123456789012"),
        ("template_sha12", "INVALID:template_sha12", "null"),
    )

    def test_a_malformed_entry_is_skipped_with_a_reason_and_the_rest_is_still_read(self):
        for field, reason, replacement in self.MALFORMED:
            with self.subTest(field=field, replacement=replacement):
                bad = entry(sha("a"))
                if replacement is None:
                    del bad[field]
                else:
                    bad[field] = json.loads(replacement)
                read = repo_index.read_index(index_bytes(bad, entry(sha("b"))))
                self.assertTrue(read.readable)
                self.assertEqual(((0, reason),), read.skipped)
                self.assertEqual([sha("b")], [item["code_sha256"] for item in read.entries])

    def test_an_entry_that_is_not_an_object_or_repeats_a_key_is_skipped(self):
        duplicated = json.dumps(entry(sha("a")))[:-1] + ',"submitters":900}'
        text = '{"schema_version":1,"entries":[5,' + duplicated + "," + json.dumps(entry(sha("b"))) + "]}"
        read = repo_index.read_index(text.encode("utf-8"))
        self.assertEqual(((0, "NOT_AN_OBJECT"), (1, "DUPLICATE_KEY")), read.skipped)
        self.assertEqual([sha("b")], [item["code_sha256"] for item in read.entries])

    def test_an_index_that_cannot_be_read_is_refused_whole(self):
        cases = (
            ("", "NOT_JSON"), ("not json at all", "NOT_JSON"), ("[]", "NOT_AN_OBJECT"),
            ('{"entries":[]}', "SCHEMA_VERSION"), ('{"schema_version":2,"entries":[]}', "SCHEMA_VERSION"),
            ('{"schema_version":"1","entries":[]}', "SCHEMA_VERSION"), ('{"schema_version":1.0,"entries":[]}', "SCHEMA_VERSION"),
            ('{"schema_version":true,"entries":[]}', "SCHEMA_VERSION"), ('{"schema_version":1}', "NO_ENTRIES"),
            ('{"schema_version":1,"entries":{}}', "NO_ENTRIES"),
            ('{"schema_version":1,"schema_version":1,"entries":[]}', "DUPLICATE_KEY"),
            ('{"schema_version":1,"entries":[],"x":NaN}', "NOT_JSON"),
        )
        for text, reason in cases:
            with self.subTest(text):
                read = repo_index.read_index(text.encode("utf-8"))
                self.assertFalse(read.readable)
                self.assertEqual(reason, read.refusal)
                self.assertEqual((), read.entries)
        self.assertEqual("NOT_JSON", repo_index.read_index(b"\x7b\xff\xfe\x7d").refusal)

    def test_text_that_is_not_well_formed_unicode_refuses_the_whole_index(self):
        # SharedCalibrationIndexTests.cs applies the same damage: .NET cannot read such a key or string.
        text = json.dumps({"schema_version": 1, "entries": [entry(sha("a"))]}, separators=(",", ":"))
        cases = {
            "a key inside an entry": ('{"region"', '{"\\ud800":1,"region"'),
            "a value the entry needs": ('"game_build":"%s"' % BUILD, '"game_build":"\\ud800"'),
            "a field nobody reads": ('{"schema_version"', '{"generated_at":"\\udfff","schema_version"'),
            "the value of a repeated key": ('{"schema_version":1', '{"schema_version":"\\ud800","schema_version":1'),
            "a string in an unknown entry field": ('"revoked":false', '"revoked":false,"note":["\\ud800"]'),
        }
        for why, (anchor, replacement) in cases.items():
            with self.subTest(why):
                self.assertIn(anchor, text)
                read = repo_index.read_index(text.replace(anchor, replacement).encode("utf-8"))
                self.assertEqual(("NOT_JSON", (), ()), (read.refusal, read.entries, read.skipped))
        not_utf8 = text.encode("utf-8").replace(b'"ANNOUNCEMENT"', b'"ANNOUNCEMENT\xff"')
        self.assertEqual("NOT_JSON", repo_index.read_index(not_utf8).refusal)

    def test_a_byte_order_mark_is_tolerated(self):
        self.assertEqual(1, len(repo_index.read_index(b"\xef\xbb\xbf" + index_bytes(entry(sha("a")))).entries))

    def test_an_index_with_more_entries_than_the_limit_is_refused_whole(self):
        at_limit = repo_index.read_index(index_bytes(*(entry(sha(i)) for i in range(repo_index.MAX_ENTRIES))))
        over = repo_index.read_index(index_bytes(*(entry(sha(i)) for i in range(repo_index.MAX_ENTRIES + 1))))
        self.assertEqual(repo_index.MAX_ENTRIES, len(at_limit.entries))
        self.assertEqual("TOO_MANY_ENTRIES", over.refusal)

    def test_selection_takes_this_region_and_build_skips_revoked_orders_and_stops_at_eight(self):
        read = repo_index.read_index(index_bytes(
            entry(sha("0"), submitters=99, revoked=True),
            entry(sha("1"), submitters=50, build="2026.08.05.0000.0000"),
            entry(sha("2"), submitters=50, region="GLOBAL"),
            entry(sha(16), submitters=1, published="2026-09-01T00:00:00Z"),
            entry(sha(17), submitters=3, published="2026-09-05T00:00:00Z"),
            entry(sha(18), submitters=2, published="2026-09-02T00:00:00Z"),
            entry(sha(19), submitters=3, published="2026-09-03T00:00:00Z"),
            entry(sha(20), submitters=1, published="2026-09-02T00:00:00Z"),
            entry(sha(21), submitters=2, published="2026-09-01T00:00:00Z"),
            entry(sha(22), submitters=1, published="2026-09-03T00:00:00Z"),
            entry(sha(23), submitters=5, published="2026-09-09T00:00:00Z"),
            entry(sha(24), submitters=1, published="2026-09-04T00:00:00Z"),
            entry(sha(25), submitters=2, published="2026-09-02T00:00:00Z")))
        chosen = repo_index.select(read.entries, "CN", BUILD)
        self.assertEqual([sha(23), sha(19), sha(17), sha(21), sha(18), sha(25), sha(16), sha(20)],
                         [item["code_sha256"] for item in chosen])
        self.assertEqual((sha("0"),), repo_index.revoked_codes(read.entries, "CN", BUILD))
        self.assertEqual((), repo_index.revoked_codes(read.entries, "GLOBAL", BUILD))

    def test_a_revocation_wins_over_another_entry_for_the_same_code_and_a_duplicate_is_chosen_once(self):
        read = repo_index.read_index(index_bytes(
            entry(sha("a"), submitters=5), entry(sha("a"), revoked=True),
            entry(sha("b"), submitters=4), entry(sha("b"), submitters=2)))
        chosen = repo_index.select(read.entries, "CN", BUILD)
        self.assertEqual([(sha("b"), 4)], [(item["code_sha256"], item["submitters"]) for item in chosen])

    def test_the_conflicting_flag_is_optional_and_read_as_written(self):
        read = repo_index.read_index(index_bytes(
            entry(sha("a")), entry(sha("b"), conflicting=True), entry(sha("c"), conflicting=False)))
        self.assertEqual((), read.skipped)
        self.assertEqual([None, True, False], [item.get("conflicting") for item in read.entries])
        self.assertEqual([False, True, False], [repo_index.is_conflicting(item) for item in read.entries])

    def test_the_conflict_mark_only_breaks_a_tie_in_submitters(self):
        # ConflictingEntriesAreOptionalReadAsFalseWhenAbsentAndOnlyBreakATieInSubmitters (audit 2026-10-03, ON1-1).
        # Until then a marked code went last whatever its submitters, and an earlier version of this test pinned that.
        read = repo_index.read_index(index_bytes(
            entry(sha("c"), submitters=9, conflicting=True),
            entry(sha("d"), submitters=3, conflicting=False),
            entry(sha("e"), submitters=1),
            entry(sha("a"), submitters=3, conflicting=True)))
        self.assertEqual([sha("c"), sha("d"), sha("a"), sha("e")],
                         [item["code_sha256"] for item in repo_index.select(read.entries, "CN", BUILD)])

    def test_among_equal_submitters_the_mark_outranks_first_publication_and_hash(self):
        read = repo_index.read_index(index_bytes(
            entry(sha("a"), submitters=2, published="2026-09-01T00:00:00Z", conflicting=True),
            entry(sha("b"), submitters=2, published="2026-09-05T00:00:00Z"),
            entry(sha("c"), submitters=1, published="2026-09-01T00:00:00Z", conflicting=False),
            entry(sha("d"), submitters=4, published="2026-09-09T00:00:00Z", conflicting=True)))
        self.assertEqual([sha("d"), sha("b"), sha("a"), sha("c")],
                         [item["code_sha256"] for item in repo_index.select(read.entries, "CN", BUILD)])

    def test_the_shape_prior_mark_is_optional_and_read_as_written(self):
        read = repo_index.read_index(index_bytes(
            entry(sha("a")), entry(sha("b"), shape_prior=True), entry(sha("c"), conflicting=True, shape_prior=False)))
        self.assertEqual((), read.skipped)
        self.assertEqual([None, True, False], [item.get("shape_prior") for item in read.entries])
        self.assertEqual([None, None, True], [item.get("conflicting") for item in read.entries])

    def test_the_marks_follow_the_nine_fields_in_one_order_and_only_when_an_entry_carries_them(self):
        # Inserted shape_prior first on purpose: the written order is the module's, not the dict's.
        both = dict(entry(sha("b")), shape_prior=False, conflicting=True)
        written = repo_index.serialize_index([entry(sha("a")), both, entry(sha("c"), shape_prior=True)])
        lines = written.decode("utf-8").splitlines()[1:-1]
        self.assertTrue(lines[0].endswith('"revoked":false},'), lines[0])
        self.assertTrue(lines[1].endswith('"revoked":false,"conflicting":true,"shape_prior":false},'), lines[1])
        self.assertTrue(lines[2].endswith('"revoked":false,"shape_prior":true}'), lines[2])
        read = repo_index.read_index(written)
        self.assertEqual((), read.skipped)
        self.assertEqual(written, repo_index.serialize_index(read.entries))

    def test_the_shape_prior_breaks_a_tie_after_the_conflict_mark_and_before_first_publication(self):
        """Plan section 20.3: submitters, then unmarked, then shape_prior == true, then publication, then hash."""
        read = repo_index.read_index(index_bytes(
            entry(sha("a"), submitters=2, published="2026-09-01T00:00:00Z", conflicting=True, shape_prior=False),
            entry(sha("b"), submitters=2, published="2026-09-05T00:00:00Z", conflicting=True, shape_prior=True),
            entry(sha("c"), submitters=2, published="2026-09-09T00:00:00Z"),
            entry(sha("d"), submitters=2, published="2026-09-02T00:00:00Z", shape_prior=False),
            entry(sha("e"), submitters=2, published="2026-09-08T00:00:00Z", shape_prior=True),
            entry(sha("f"), submitters=3, published="2026-09-09T00:00:00Z", conflicting=True, shape_prior=False),
            entry(sha("9"), submitters=1, published="2026-08-01T00:00:00Z", shape_prior=True)))
        # false and absent are the same "no prior": d before c only because it was published first.
        self.assertEqual([sha(name) for name in "fedcba9"],
                         [item["code_sha256"] for item in repo_index.select(read.entries, "CN", BUILD)])

    def test_codes_of_another_template_are_passed_over_before_the_eight_are_taken(self):
        # CodesOfAnotherTemplateArePassedOverBeforeTheEightAreTaken (review 2026-12-16, M9).
        mine, other = "1" * 64, "2" * 64
        entries = [dict(entry(sha(100 + i), submitters=9), template_sha12=other[:12])
                   for i in range(repo_index.MAX_CANDIDATES)]
        entries += [dict(entry(sha("a"), submitters=1), template_sha12=mine[:12]), entry(sha("b"), submitters=2)]
        read = repo_index.read_index(index_bytes(*entries))
        self.assertEqual((), read.skipped)
        self.assertEqual([sha("b"), sha("a")],
                         [item["code_sha256"] for item in repo_index.select(read.entries, "CN", BUILD, mine)])
        self.assertNotIn(sha("a"), [item["code_sha256"] for item in repo_index.select(read.entries, "CN", BUILD)])
        written = repo_index.serialize_index(read.entries).decode("utf-8")
        self.assertIn('"revoked":false,"template_sha12":"%s"}' % mine[:12], written)

    def test_stamps_are_what_the_client_parses(self):
        self.assertIsNotNone(repo_index.parse_stamp("2026-09-15T08:00:00.1234567Z"))
        self.assertIsNotNone(repo_index.parse_stamp("0001-01-01T00:00:00Z"))
        for text in ("2026-02-30T00:00:00Z", "2026-09-15T24:00:00Z", "2026-09-15T23:59:60Z", "2026-09-15 08:00:00Z", None, 5):
            with self.subTest(text):
                self.assertIsNone(repo_index.parse_stamp(text))


if __name__ == "__main__":
    unittest.main()
