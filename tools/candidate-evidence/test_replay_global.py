from contextlib import redirect_stderr, redirect_stdout
from dataclasses import replace
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from derive_fields import Evidence, EvidenceError, Observation
import replay_global
from replay_global import NOTICE, PROFILE_ID, QUEUE, ZONE, candidate_shapes, replay, shape_notes


class GlobalReplayTests(unittest.TestCase):
    def event(self, kind, t, value, *, connection="a"):
        direction, opcode, length = candidate_shapes()[kind]
        payload = bytearray(length)
        if kind == QUEUE:
            payload[0] = value
        else:
            payload[2:4] = value.to_bytes(2, "little")
        return Observation(str(t), PROFILE_ID, kind, opcode, direction, length, "session",
                           connection, t, None, bytes(payload))

    def entries(self, *events):
        return replay(Evidence(events, 0, ""), {430})["session"]

    @staticmethod
    def observed(kind, direction, opcode, t, payload):
        return Observation(str(t), PROFILE_ID, kind, opcode, direction, len(payload), "session",
                           "connection", t, None, payload)

    def test_the_beta4_export_shapes_replay_to_the_observed_entry(self):
        queue = self.observed(QUEUE, "C2S", 0x0215, 84_761, bytes([9]) + bytes(23))
        notice = self.observed(NOTICE, "S2C", 0x03bf, 169_800, bytes([3, 0, 9, 0]) + bytes(36))
        zone = self.observed(ZONE, "S2C", 0x00ab, 195_454, bytes([0, 0, 0xae, 1]) + bytes(132))
        self.assertEqual([{"matched_ms": 169_800, "entered_ms": 195_454, "territory_id": 430}],
                         self.entries(queue, notice, zone))

    def test_an_export_taken_before_a_profile_edit_replays_by_its_own_shapes(self):
        # Shapes no current candidate profile declares: an older export keeps what it recorded.
        current = candidate_shapes()
        queue = self.observed(QUEUE, "C2S", 0x0216, 84_761, bytes([9]) + bytes(27))
        notice = self.observed(NOTICE, "S2C", 0x03c0, 169_800, bytes([3, 0, 9, 0]) + bytes(40))
        zone = self.observed(ZONE, "S2C", 0x00ac, 195_454, bytes([0, 0, 0xae, 1]) + bytes(140))
        for row in (queue, notice, zone):
            self.assertNotEqual(current[row.hypothesis_name], (row.direction, row.opcode, row.length))

        self.assertEqual([{"matched_ms": 169_800, "entered_ms": 195_454, "territory_id": 430}],
                         self.entries(queue, notice, zone))
        self.assertEqual(3, len(shape_notes((queue, notice, zone))))
        self.assertEqual([], shape_notes((self.event(QUEUE, 1, 9), self.event(NOTICE, 2, 9), self.event(ZONE, 3, 430))))

    def test_a_missing_candidate_profile_still_prints_the_replay(self):
        # Audit 2026-12-02, N3-1: the profile comparison is diagnostic only, so a candidate profile
        # retired after promotion must not turn a successful replay into "Cannot replay evidence".
        queue = self.observed(QUEUE, "C2S", 0x0215, 84_761, bytes([9]) + bytes(23))
        notice = self.observed(NOTICE, "S2C", 0x03bf, 169_800, bytes([3, 0, 9, 0]) + bytes(36))
        zone = self.observed(ZONE, "S2C", 0x00ab, 195_454, bytes([0, 0, 0xae, 1]) + bytes(132))
        evidence = Evidence((queue, notice, zone), 0, "0" * 64)
        with tempfile.TemporaryDirectory() as directory:
            empty_checkout = Path(directory) / "checkout"
            empty_checkout.mkdir()
            catalog = Path(directory) / "global.json"
            catalog.write_text(json.dumps({"region": "GLOBAL", "duties": [
                {"territory_id": 430, "enabled": True}]}), encoding="utf-8")
            out, err = io.StringIO(), io.StringIO()
            argv = ["replay_global.py", str(Path(directory) / "export.json"), str(catalog)]
            with mock.patch.object(replay_global, "ROOT", empty_checkout), \
                    mock.patch.object(replay_global, "load_evidence", return_value=evidence), \
                    mock.patch.object(sys, "argv", argv), redirect_stdout(out), redirect_stderr(err):
                replay_global.main()
        printed = json.loads(out.getvalue())
        self.assertEqual([{"matched_ms": 169_800, "entered_ms": 195_454, "territory_id": 430}],
                         printed["sessions"]["session"])
        self.assertIsNone(printed["shape_notes"])
        self.assertIn(PROFILE_ID, err.getvalue())
        self.assertNotIn("Cannot replay evidence", err.getvalue())

    def test_one_hypothesis_with_two_shapes_in_one_export_is_refused(self):
        zone = self.event(ZONE, 3_000, 430)
        other = replace(zone, t_ms=4_000, length=zone.length + 4)
        with self.assertRaises(EvidenceError):
            replay(Evidence((self.event(QUEUE, 1, 9), zone, other), 0, ""), {430})

    def test_long_queue_then_match_and_entry_records_once_at_the_two_observed_times(self):
        queue = self.event(QUEUE, 1, 9)
        notice = self.event(NOTICE, 3_660_000, 9)
        duty = self.event(ZONE, 3_680_000, 430)
        town = self.event(ZONE, 5_000, 341)
        self.assertEqual([{"matched_ms": notice.t_ms, "entered_ms": duty.t_ms, "territory_id": 430}],
                         self.entries(duty, notice, town, queue, duty, self.event(ZONE, 3_700_000, 430)))

    def test_no_entry_without_a_matching_mentor_notice_and_following_known_duty(self):
        q = self.event(QUEUE, 0, 9)
        pop = self.event(NOTICE, 5_000, 9)
        zone = self.event(ZONE, 10_000, 430)
        for events in [(q, zone), (q, pop), (pop, zone), (q, self.event(ZONE, 2_000, 341)),
                       (self.event(QUEUE, 0, 2), pop, zone), (q, self.event(NOTICE, 5_000, 2), zone),
                       (q, pop, self.event(QUEUE, 8_000, 2), zone),
                       (q, pop, self.event(ZONE, 7_000, 341), zone),
                       (q, pop, replace(zone, t_ms=125_001)), (q, pop, replace(zone, session="elsewhere")),
                       (q, replace(pop, connection="elsewhere"), zone),
                       (q, pop, replace(zone, t_ms=pop.t_ms)), (q, replace(pop, payload=None), zone)]:
            with self.subTest(events=events):
                result = replay(Evidence(events, 0, ""), {430})
                self.assertFalse(any(result.values()))


if __name__ == "__main__":
    unittest.main()
