"""Byte limits for the community snapshot, including the cost of future withdrawals."""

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
