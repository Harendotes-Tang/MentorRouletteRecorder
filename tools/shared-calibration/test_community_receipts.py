"""A new evaluation gets its own receipt, but maintainer advice is per submission."""

import unittest
from unittest.mock import patch

import community_publish as publisher
import test_community_publish as fixtures


class CommunityReceiptTests(unittest.TestCase):
    def setUp(self):
        example = fixtures.CommunityPublishTests()
        self.issue = example.issue("A", labels=[{"name": "community-published"}])
        self.digest = publisher.fingerprint(self.issue)
        self.similar = {"status": "published", "ids": ["a"],
                        "similar": {"a": [{"id": "b", "author": "other"}]}}
        original = publisher.ledger_record(self.issue, self.digest, self.similar)
        edit = example.issue("B")
        self.edited = publisher.ledger_record(edit, publisher.fingerprint(edit), self.similar, original)
        self.restored = publisher.ledger_record(self.issue, self.digest, self.similar, self.edited)

    def comment(self, marker, result):
        return {"user": {"login": "github-actions[bot]", "type": "Bot"},
                "body": marker + "\r\n" + publisher.receipt(result)}

    def reply(self, original):
        edited = self.comment(publisher.record_marker(45, self.edited), self.similar)
        with patch.object(publisher, "api", side_effect=[self.issue, [[edited], [original]]]) as api, \
                patch.object(publisher, "checked") as commands:
            publisher.reply("fixture", 45, self.restored)
        self.assertEqual(2, api.call_count)
        calls = [call.args for call in commands.call_args_list]
        posts = [args[-1] for args in calls if args[2] == "comment"]
        self.assertEqual([publisher.receipt_marker(45, self.digest, 3) + "\n" + publisher.receipt(self.similar)], posts)
        return [args[-2:] for args in calls if args[2] == "edit"]

    def test_restored_body_keeps_a_removed_similarity_label_off(self):
        for suffix in (None, "2026-11-18", 1):
            with self.subTest(suffix=suffix):
                prior = self.comment(publisher.receipt_marker(45, self.digest, suffix), self.similar)
                self.assertEqual([], self.reply(prior))

    def test_a_prior_quota_failure_does_not_hide_the_first_similarity_notice(self):
        prior = self.comment(publisher.receipt_marker(45, self.digest), {"status": "failed", "detail": "quota"})
        self.assertEqual([("--add-label", publisher.SIMILAR_LABEL)], self.reply(prior))

    def test_a_user_copy_of_the_notice_cannot_suppress_the_label(self):
        prior = self.comment(publisher.receipt_marker(45, self.digest), self.similar)
        prior["user"] = self.issue["user"]
        self.assertEqual([("--add-label", publisher.SIMILAR_LABEL)], self.reply(prior))


if __name__ == "__main__":
    unittest.main()
