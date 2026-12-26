"""Community snapshot revisions, including link resolution and space for withdrawals."""

import unittest
from unittest.mock import patch

import community_publish as publisher
import test_community_publish as fixtures


class CommunitySnapshotTests(unittest.TestCase):
    def setUp(self):
        example = fixtures.CommunityWithdrawalTests()
        items = [dict(example.published(i, 201), revision=9, status="verified") for i in (1, 2)]
        self.entries = {item["id"]: item for item in items}
        self.issue = example.withdrawal(self.entries)
        self.expected = {key: dict(item, revision=10, status="withdrawn", updated_at=self.issue["updated_at"])
                         for key, item in self.entries.items()}
        self.limit = len(publisher.encode({"schema_version": 1, "generation": 10,
                                           "entries": list(self.expected.values())}))

    def redirected_submission(self):
        example = fixtures.CommunityRepeatTests()
        first, library = example.library()
        repeat = example.item(3, library[first]["body"])
        note = example.item(4, "BOSS 2 记得分散", kind="reminder", links=[repeat["id"]])
        issue = example.issue([note, repeat], number=11, user=201)
        _, entries = publisher.evaluate(issue, library)
        self.assertEqual([first], entries[note["id"]]["links"])
        entries[note["id"]] = dict(entries[note["id"]], revision=2, status="verified")
        return issue, entries, note, repeat

    def test_issue_format_edit_preserves_verified_snapshot_even_at_daily_limit(self):
        issue, entries, note, repeat = self.redirected_submission()
        edit = dict(issue, body=issue["body"] + "\n", updated_at="2026-11-23T12:00:00Z")
        self.assertNotEqual(publisher.fingerprint(issue), publisher.fingerprint(edit))
        for count in (0, publisher.MAX_ACCOUNT_DAILY):
            with self.subTest(count=count):
                ledger = {"daily": {"201": {"2026-11-23": count}}}
                result, revised = publisher.evaluate(edit, entries, ledger)
                self.assertEqual("published", result["status"])
                self.assertEqual([note["id"]], result["ids"])
                self.assertEqual(repeat["id"], result["skipped"][0]["id"])
                self.assertEqual(entries, revised)  # process() counts only changes to the snapshot.

    def test_redirect_and_purge_do_not_revise_a_note_alongside_a_real_edit(self):
        example = fixtures.CommunityRepeatTests()
        _, entries, note, repeat = self.redirected_submission()
        removed = example.item(5, "/p 已删除")
        note["links"].append(removed["id"])
        macro = example.item(6, "/p 这条宏会更新")
        _, entries = publisher.evaluate(example.issue([macro], number=11, user=201), entries)
        macro["body"] = "/p 已经更新"
        issue = example.issue([note, repeat, removed, macro], number=11, user=201)
        result, revised = publisher.evaluate(issue, entries, {"removed": [removed["id"]]})
        self.assertEqual([note["id"], macro["id"]], result["ids"])
        self.assertEqual(entries[note["id"]], revised[note["id"]])
        self.assertEqual(2, revised[macro["id"]]["revision"])
        self.assertEqual(macro["body"], revised[macro["id"]]["body"])

    def test_stale_base_conflicts_only_if_effective_content_changes(self):
        example = fixtures.CommunityRepeatTests()
        _, entries, note, repeat = self.redirected_submission()
        def submit(draft):
            issue = example.issue([draft, repeat], number=12, user=201, bases={note["id"]: 1})
            return publisher.evaluate(issue, entries)
        result, revised = submit(note)
        self.assertEqual("published", result["status"])
        self.assertEqual(entries, revised)
        result, revised = submit(dict(note, links=[]))
        self.assertEqual("failed", result["status"])
        self.assertIn("conflict", result["detail"])
        self.assertEqual(entries, revised)

    def test_batch_withdrawal_fits_exactly_at_the_limit(self):
        with patch.object(publisher, "MAX_BYTES", self.limit):
            result, revised = publisher.evaluate(self.issue, self.entries, generation=10)
        self.assertEqual("withdrawn", result["status"])
        self.assertEqual(self.expected, revised)

    def test_batch_one_byte_over_the_limit_is_rejected_atomically(self):
        with patch.object(publisher, "MAX_BYTES", self.limit - 1):
            result, revised = publisher.evaluate(self.issue, self.entries, generation=10)
        self.assertEqual("failed", result["status"])
        self.assertIn("capacity", result["detail"])
        self.assertIs(self.entries, revised)

    def test_publication_reserves_revision_status_and_generation_growth(self):
        with patch.object(publisher, "MAX_BYTES", self.limit):
            publisher.validate_capacity({}, self.entries, 201, generation=8)
        with patch.object(publisher, "MAX_BYTES", self.limit - 1), self.assertRaises(publisher.Invalid):
            publisher.validate_capacity({}, self.entries, 201, generation=8)


if __name__ == "__main__":
    unittest.main()
