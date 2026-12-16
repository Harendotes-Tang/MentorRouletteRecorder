#!/usr/bin/env python3
"""index.py's marks on published codes: ``conflicting`` (codes of one build that disagree) and ``shape_prior``
(the shape of the latest earlier build), as update_marks and refresh_marks compute them. The submission
helpers are those of test_index.py."""

from __future__ import annotations

import datetime as dt
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

import testsupport
from testsupport import BUILD, NOW
import index as repo_index
import sharecode
from test_index import BUILD_B, BUILD_C, _code, _submit, entry, sha



# The opcodes every code of the mark tests shares unless a test says otherwise, so that only the field under
# test differs between two codes. testsupport.payload alone gives every number its own zone, territory and job.
SHARED = dict(zone_opcode=1100, territory_opcode=3100, job_opcode=4100)


def _pop(number, length, roulette_offset=None, selector_values=None) -> dict:
    pop = {"opcode": 2000 + number}
    if length is not None:
        pop["length"] = length
    if roulette_offset is not None:
        pop["roulette_offset"] = roulette_offset
    if selector_values is not None:
        pop["selector_values"] = selector_values
    return pop


class MarkTestCase(unittest.TestCase):
    """A repository checkout with code files, for update_marks, refresh_marks and disputes."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="mr-marks-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.state = repo_index.empty_index()
        self.accounts = 0

    def publish(self, number, source="ANNOUNCEMENT", region="CN", build=BUILD, account=None, **fields) -> str:
        """Publishes code ``number`` and writes its file where the index says it lives.

        From a fresh account unless ``account`` names one. The code carries SHARED unless ``fields`` overrides
        a key (None removes it); ``pop`` replaces the pop.
        """
        payload = dict(SHARED, **fields)
        self.accounts += 1
        outcome = _submit(self.state, number=number, account=1000 + self.accounts if account is None else account,
                          source=source, region=region, build=build, when=NOW + dt.timedelta(minutes=self.accounts),
                          **payload)
        self.assertEqual(repo_index.PUBLISHED, outcome.status, outcome.reason)
        self.state = outcome.index
        self.write(outcome.new_code_path, _code(number, source, region, build, **payload))
        return outcome.code_sha256

    def write(self, relative, text) -> None:
        target = self.root / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="ascii")

    def recompute(self, region="CN", build=BUILD, log=None) -> None:
        self.state = repo_index.update_marks(self.state, self.root, region, build, log=log)

    def flags(self, region="CN", build=BUILD, log=None) -> dict:
        """``conflicting`` of every entry after recomputing (region, build)."""
        self.recompute(region, build, log)
        return {item["code_sha256"]: item.get("conflicting") for item in self.state.entries}

    def priors(self, region="CN", build=BUILD) -> dict:
        """``shape_prior`` of the entries of (region, build) after recomputing it."""
        self.recompute(region, build)
        return {item["code_sha256"]: item.get("shape_prior") for item in self.state.entries
                if (item["region"], item["game_build"]) == (region, build)}

    def disputes(self, region="CN", build=BUILD) -> dict:
        return repo_index.disputes(self.state, self.root, region, build)

    def entry_for(self, code_sha, state=None) -> dict:
        return next(item for item in (state or self.state).entries if item["code_sha256"] == code_sha)


class ConflictMarkTests(MarkTestCase):
    """update_marks' ``conflicting`` (plan section 20.3): codes are compared field by field, not as a whole."""

    def test_two_codes_that_differ_only_in_the_match_flag_each_other(self):
        first, second = self.publish(1), self.publish(2)
        self.assertEqual({first: True, second: True}, self.flags())
        self.assertEqual({first: {"match": [second]}, second: {"match": [first]}}, self.disputes())
        files = repo_index.dump(self.state)
        template = testsupport.payload()["template_sha256"][:12].encode("ascii")
        self.assertIn(b'"revoked":false,"conflicting":true,"template_sha12":"' + template + b'"}', files[repo_index.INDEX_FILE])
        self.assertEqual(self.state, repo_index.parse(files[repo_index.INDEX_FILE], files[repo_index.LEDGER_FILE]))
        self.assertEqual((), repo_index.read_index(files[repo_index.INDEX_FILE]).skipped)

    def test_a_zone_dispute_flags_codes_of_different_match_sources(self):
        """The section-18.6 rule grouped codes by match source and would have flagged neither of these."""
        announced = self.publish(1, zone_opcode=1101)
        marker = self.publish(2, source="MARKER_OFFSET", zone_opcode=1102)
        self.assertEqual({announced: True, marker: True}, self.flags())
        self.assertEqual({announced: {"zone": [marker]}, marker: {"zone": [announced]}}, self.disputes())

    def test_different_match_sources_that_agree_on_every_shared_field_are_not_flagged(self):
        """The match is only compared within one match source: another source answers another question."""
        codes = [self.publish(1), self.publish(2, source="MARKER_OFFSET"), self.publish(3, source="REPLY_STATE"),
                 self.publish(4, source="QUEUE_REQUEST")]
        self.assertEqual(dict.fromkeys(codes), self.flags())
        self.assertEqual({}, self.disputes())

    def test_a_field_a_code_leaves_out_never_votes_and_never_disputes(self):
        # Same match and zone; one code leaves the job out, the other the territory. Different codes, which the
        # section-18.6 rule flagged as a pair, yet they agree on everything both of them state.
        no_job = self.publish(1, job_opcode=None)
        no_territory = self.publish(1, territory_opcode=None)
        self.assertNotEqual(no_job, no_territory)
        self.assertEqual({no_job: None, no_territory: None}, self.flags())
        other_job = self.publish(2, source="MARKER_OFFSET", job_opcode=4199)
        self.assertEqual({no_job: None, no_territory: True, other_job: True}, self.flags())
        self.assertEqual({no_territory: {"job": [other_job]}, other_job: {"job": [no_territory]}}, self.disputes())

    def test_every_rival_is_listed_under_each_field_it_disputes_in_a_fixed_order(self):
        first, second = self.publish(1), self.publish(2)
        third = self.publish(3, source="MARKER_OFFSET", zone_opcode=1199, territory_opcode=3199)
        found = self.disputes()
        self.assertEqual({"zone": [third], "territory": [third], "match": [second]}, found[first])
        self.assertEqual(["zone", "territory", "match"], list(found[first]))
        self.assertEqual({"zone": sorted([first, second]), "territory": sorted([first, second])}, found[third])
        self.assertEqual(set(found), {sha for sha, flag in self.flags().items() if flag})

    def test_codes_of_another_template_are_never_compared(self):
        mine = self.publish(1)
        other = self.publish(2, zone_opcode=1199, template_sha256="e" * 64)
        self.assertEqual({mine: None, other: None}, self.flags())
        self.assertEqual({}, self.disputes())

    def test_another_submitter_of_the_same_code_is_no_conflict(self):
        only = self.publish(1)
        added = _submit(self.state, number=1, account=77, when=NOW + dt.timedelta(hours=1), **SHARED)
        self.assertEqual(repo_index.ADDED, added.status)
        self.state = added.index
        self.assertEqual({only: None}, self.flags())

    def test_a_revoked_code_neither_counts_nor_keeps_a_mark(self):
        first, second = self.publish(1), self.publish(2)
        self.assertEqual({first: True, second: True}, self.flags())
        self.state = repo_index.revoke(self.state, first)
        self.assertEqual({first: None, second: None}, self.flags())
        self.assertEqual({}, self.disputes())
        self.assertTrue(self.entry_for(first)["revoked"])

    def test_recomputing_twice_changes_nothing(self):
        self.publish(1), self.publish(2), self.publish(3, source="REPLY_STATE")
        once, written = self.flags(), repo_index.dump(self.state)
        self.assertEqual(once, self.flags())
        self.assertEqual(written, repo_index.dump(self.state))
        self.assertEqual({True, None}, set(once.values()))

    def test_a_code_file_that_cannot_be_read_is_skipped_and_named_while_the_rest_still_counts(self):
        first, second, third = self.publish(1), self.publish(2), self.publish(3)
        (self.root / repo_index.code_path("CN", BUILD, third)).unlink()
        notes = []
        self.assertEqual({first: True, second: True, third: None}, self.flags(log=notes.append))
        self.assertEqual(1, len(notes))
        self.assertIn(third[:12], notes[0])
        self.write(repo_index.code_path("CN", BUILD, first), "not a code at all")
        self.write(repo_index.code_path("CN", BUILD, second), _code(9))
        self.assertEqual({first: None, second: None, third: None}, self.flags())

    def test_only_the_named_region_and_build_are_recomputed(self):
        first, second = self.publish(1), self.publish(2)
        third, fourth = self.publish(3, region="GLOBAL"), self.publish(4, region="GLOBAL")
        self.assertEqual({first: True, second: True, third: None, fourth: None}, self.flags())
        self.assertEqual({first: True, second: True, third: True, fourth: True}, self.flags(region="GLOBAL"))
        self.assertEqual([third, fourth], [item["code_sha256"] for item in repo_index.select(self.state.entries, "GLOBAL", BUILD)])

    def test_an_entry_published_before_template_sha12_existed_gains_it_from_its_code_file(self):
        """Review 2026-12-16, M9: refresh_marks after a publication names every readable code's template."""
        first, second, third = self.publish(1), self.publish(2, template_sha256="e" * 64), self.publish(3)
        self.state = repo_index.revoke(self.state, third)
        (self.root / repo_index.code_path("CN", BUILD, second)).unlink()
        self.state = replace(self.state, entries=tuple(
            {name: value for name, value in item.items() if name != repo_index.TEMPLATE_SHA12} for item in self.state.entries))
        self.recompute()
        shipped = testsupport.payload()["template_sha256"][:12]
        # The revoked code and the code whose file is gone are left as they were: nothing says which template they had.
        self.assertEqual({first: shipped, second: None, third: None},
                         {item["code_sha256"]: item.get(repo_index.TEMPLATE_SHA12) for item in self.state.entries})
        once = repo_index.dump(self.state)
        self.recompute()
        self.assertEqual(once, repo_index.dump(self.state))

    def test_the_section_18_6_name_still_recomputes_both_marks(self):
        self.assertIs(repo_index.update_marks, repo_index.update_conflicts)


def _marker(number, length=24, roulette_offset=2) -> dict:
    return {"source": "MARKER_OFFSET", "pop": _pop(number, length, roulette_offset)}


class ShapePriorTests(MarkTestCase):
    """update_marks' ``shape_prior`` (plan section 20.3): the shape of the latest earlier build, a prior only."""

    def test_true_for_the_shape_of_the_earlier_build_and_false_for_another_as_on_2026_10_13(self):
        """The first real conflict: two MARKER_OFFSET codes, length 24 as the build before and length 40."""
        earlier = self.publish(1, **_marker(1, 24))
        other = self.publish(3, build=BUILD_B, **_marker(3, 40))
        same = self.publish(2, build=BUILD_B, **_marker(2, 24))
        self.assertEqual({same: True, other: False}, self.priors(build=BUILD_B))
        self.assertEqual({earlier: None}, self.priors(), "the first build has nothing to compare with")
        self.assertEqual({same: True, other: True}, {sha: flag for sha, flag in self.flags(build=BUILD_B).items()
                                                     if sha != earlier})
        # One submitter each and both conflicting: the prior decides, though the other was published first.
        self.assertEqual([same, other], [item["code_sha256"] for item in repo_index.select(self.state.entries, "CN", BUILD_B)])
        files = repo_index.dump(self.state)
        self.assertIn(b'"revoked":false,"conflicting":true,"shape_prior":true,"template_sha12":"', files[repo_index.INDEX_FILE])
        self.assertEqual(self.state, repo_index.parse(files[repo_index.INDEX_FILE], files[repo_index.LEDGER_FILE]))

    def test_only_the_latest_earlier_build_counts(self):
        self.publish(1, **_marker(1, 40))
        self.publish(2, build=BUILD_B, **_marker(2, 24))
        older_shape = self.publish(3, build=BUILD_C, **_marker(3, 40))
        latest_shape = self.publish(4, build=BUILD_C, **_marker(4, 24))
        self.assertEqual({older_shape: False, latest_shape: True}, self.priors(build=BUILD_C))

    def test_announcement_and_reply_state_shapes(self):
        self.publish(1, pop=_pop(1, 40))
        self.publish(2, source="REPLY_STATE", pop=_pop(2, None, selector_values=[3]))
        announced = self.publish(3, build=BUILD_B, pop=_pop(3, 40))
        longer = self.publish(4, build=BUILD_B, pop=_pop(4, 48))
        replied = self.publish(5, source="REPLY_STATE", build=BUILD_B, pop=_pop(5, None, selector_values=[3]))
        other_state = self.publish(6, source="REPLY_STATE", build=BUILD_B, pop=_pop(6, None, selector_values=[3, 7]))
        self.assertEqual({announced: True, longer: False, replied: True, other_state: False}, self.priors(build=BUILD_B))

    def test_absent_without_a_comparable_earlier_build_or_without_a_shape(self):
        # Earlier codes of another match source, another template and another region compare with nothing;
        # a QUEUE_REQUEST code has no shape even with an earlier QUEUE_REQUEST code.
        self.publish(1)
        self.publish(2, template_sha256="e" * 64, **_marker(2))
        self.publish(3, region="GLOBAL", **_marker(3))
        self.publish(4, source="QUEUE_REQUEST")
        marker = self.publish(5, build=BUILD_B, **_marker(5))
        queue = self.publish(6, source="QUEUE_REQUEST", build=BUILD_B)
        self.assertEqual({marker: None, queue: None}, self.priors(build=BUILD_B))
        self.assertNotIn(b"shape_prior", repo_index.dump(self.state)[repo_index.INDEX_FILE])

    def test_builds_without_a_date_or_of_the_same_date_are_not_earlier(self):
        # add_submission only takes dated builds, but an older index may list another kind, which the client reads.
        undated = "beta-1"
        code = _code(1, "MARKER_OFFSET", "CN", undated, pop=_pop(1, 24, 2), **SHARED)
        decoded = sharecode.decode(code)
        placed = entry(decoded.code_sha256, build=undated, match_source="MARKER_OFFSET", published="2026-08-01T00:00:00Z")
        self.state = repo_index.Index((placed,), ())
        self.write(placed["path"], code)
        first = self.publish(2, **_marker(2, 24))
        same_day_build = "2026.09.01.0001.0000"
        same_day = self.publish(3, build=same_day_build, **_marker(3, 40))
        self.assertEqual({first: None}, self.priors())
        self.assertEqual({same_day: None}, self.priors(build=same_day_build))
        self.assertEqual({decoded.code_sha256: None}, self.priors(build=undated))
        # Of two builds of one date, the later build number is the latest earlier build.
        later_shape = self.publish(4, build=BUILD_B, **_marker(4, 40))
        earlier_shape = self.publish(5, build=BUILD_B, **_marker(5, 24))
        self.assertEqual({later_shape: True, earlier_shape: False}, self.priors(build=BUILD_B))

    def test_a_revoked_earlier_code_is_no_prior_and_refresh_marks_recomputes_the_later_builds(self):
        old = self.publish(1, **_marker(1))
        new = self.publish(2, build=BUILD_B, **_marker(2))
        self.assertEqual({new: True}, self.priors(build=BUILD_B))
        self.state = repo_index.revoke(self.state, old)
        only_its_build = repo_index.update_marks(self.state, self.root, "CN", BUILD)
        self.assertIs(True, self.entry_for(new, only_its_build).get("shape_prior"), "update_marks leaves other builds alone")
        refreshed = repo_index.refresh_marks(self.state, self.root, "CN", BUILD)
        self.assertNotIn("shape_prior", self.entry_for(new, refreshed))
        self.assertNotIn("shape_prior", self.entry_for(old, refreshed))
        self.assertEqual(refreshed, repo_index.refresh_marks(refreshed, self.root, "CN", BUILD))

    def test_an_invented_earlier_build_cannot_give_its_accounts_rival_the_prior(self):
        """Security review 2026-10-15: one account publishes its own shape for an invented build dated between the
        real previous build and this one, then a rival here. Without the account rule the invented build is the
        latest earlier build: the rival alone would get shape_prior true and the honest code false."""
        self.publish(1, **_marker(1, 24))
        legit = self.publish(2, build=BUILD_C, **_marker(2, 24))
        self.assertEqual({legit: True}, self.priors(build=BUILD_C))
        self.publish(3, build=BUILD_B, account=666, **_marker(3, 40))
        rival = self.publish(4, build=BUILD_C, account=666, **_marker(4, 40))
        # The rival still compares with the honest codes of the real previous build: false, never true.
        self.assertEqual({legit: True, rival: False}, self.priors(build=BUILD_C))
        self.assertEqual([legit, rival], [item["code_sha256"] for item in repo_index.select(self.state.entries, "CN", BUILD_C)])
        # A maintainer revoking the rival does not hand the invented build back to the honest code.
        self.state = repo_index.revoke(self.state, rival)
        self.assertEqual({legit: True, rival: None}, self.priors(build=BUILD_C))

    def test_a_late_code_for_the_real_earlier_build_from_a_rivals_account_does_not_count(self):
        self.publish(1, **_marker(1, 24))
        legit = self.publish(2, build=BUILD_C, **_marker(2, 24))
        rival = self.publish(3, build=BUILD_C, account=666, **_marker(3, 40))
        self.publish(4, account=666, **_marker(4, 40))
        self.assertEqual({legit: True, rival: False}, self.priors(build=BUILD_C))

    def test_honest_accounts_give_the_prior_as_before_but_an_account_never_confirms_itself(self):
        self.publish(1, account=7, **_marker(1, 24))
        other = self.publish(2, build=BUILD_B, account=8, **_marker(2, 24))
        self.assertEqual({other: True}, self.priors(build=BUILD_B))
        mine = self.publish(3, build=BUILD_C, account=7, **_marker(3, 24))
        later = self.publish(4, build=BUILD_C, account=9, **_marker(4, 24))
        # Account 7 has a stake in BUILD_C, so its BUILD code counts for no code there; BUILD_B is the latest left.
        self.assertEqual({mine: True, later: True}, self.priors(build=BUILD_C))
        self.state = repo_index.revoke(self.state, other)
        self.assertEqual({mine: None, later: None}, self.priors(build=BUILD_C))

    def test_an_earlier_code_file_that_holds_another_code_is_no_prior(self):
        earlier = self.publish(1, **_marker(1, 24))
        later = self.publish(2, build=BUILD_B, **_marker(2, 24))
        self.assertEqual({later: True}, self.priors(build=BUILD_B))
        self.write(repo_index.code_path("CN", BUILD, earlier), _code(9, "MARKER_OFFSET", pop=_pop(9, 24, 2), **SHARED))
        notes = []
        self.state = repo_index.update_marks(self.state, self.root, "CN", BUILD_B, log=notes.append)
        self.assertNotIn("shape_prior", self.entry_for(later))
        self.assertEqual(1, len(notes))
        self.assertIn(earlier[:12], notes[0])

    def test_refresh_marks_never_touches_an_earlier_build_or_another_region(self):
        first, second = self.publish(1), self.publish(2)
        global_one, global_two = self.publish(3, region="GLOBAL"), self.publish(4, region="GLOBAL")
        later = self.publish(5, build=BUILD_B)
        refreshed = repo_index.refresh_marks(self.state, self.root, "CN", BUILD_B)
        for sha in (first, second, global_one, global_two):
            self.assertNotIn("conflicting", self.entry_for(sha, refreshed))
        self.assertIs(True, self.entry_for(later, refreshed).get("shape_prior"))
        refreshed = repo_index.refresh_marks(self.state, self.root, "CN", BUILD)
        self.assertEqual((True, True, True), (self.entry_for(first, refreshed).get("conflicting"),
                                              self.entry_for(second, refreshed).get("conflicting"),
                                              self.entry_for(later, refreshed).get("shape_prior")))
        self.assertNotIn("conflicting", self.entry_for(global_one, refreshed))


if __name__ == "__main__":
    unittest.main()
