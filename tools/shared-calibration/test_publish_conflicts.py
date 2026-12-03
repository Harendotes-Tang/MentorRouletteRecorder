#!/usr/bin/env python3
"""publish.py on rival codes: the conflict reply and notices (plan section 20.4) and ``remark``, which recomputes
the conflict and shape-prior marks. Its fixture is PublishTestCase from test_publish.py."""

from __future__ import annotations

import contextlib
import io
import json
import unittest
from unittest import mock

import testsupport
from testsupport import BUILD
import index as repo_index
import publish
import sharecode
from test_publish import SHARED_WITH_FIRST, PublishTestCase


class ConflictReplyTests(PublishTestCase):
    """Plan section 20.4: a code that disagrees with a published one says so, and the rival issues are told."""

    def rival(self, source="ANNOUNCEMENT", number=3, **overrides) -> tuple:
        payload = testsupport.payload(source, number, **dict(SHARED_WITH_FIRST, **overrides))
        return sharecode.encode(payload), sharecode.code_sha256(payload)

    def conflict_files(self) -> dict:
        return {path.name: path.read_text(encoding="utf-8") for path in sorted(self.out.glob("conflict-*.md"))}

    def test_a_code_that_disagrees_names_the_rival_and_leaves_a_notice_for_its_issue(self):
        first = self.publish_as(4242, "Octo-Cat")
        self.assertEqual(([], "", ""), (first["conflicts"], first["conflict_issues"], first["conflict_label"]))
        self.assertEqual({}, self.conflict_files())

        code, _ = self.rival()
        result = self.publish_as(5151, "Other-One", number=8, code=code)

        self.assertEqual(("published", "conflicting", "7"), (result["status"], result["conflict_label"], result["conflict_issues"]))
        self.assertEqual([{"code": self.sha[:12], "issues": [7], "fields": ["匹配报文"]}], result["conflicts"])
        self.assertIn("**提示：仓库里已有另一份同版本的校准码与这份在「匹配报文」上不一致**（Issue #7）。" + publish._CONFLICT_ADVICE,
                      result["comment"])
        self.assertLess(result["comment"].index("- 匹配方式"), result["comment"].index("**提示"), "after the summary")
        self.assertEqual({"conflict-7.md": "**提示：后来提交的校准码（Issue #8）与你这份在「匹配报文」上不一致。** " +
                                           publish._CONFLICT_RULE + "如果后来发现是自己这份有误，在软件里重新分享一次即可替换。\n\n"
                                           "<sub>MentorRecorder 共享校准 · 自动回复</sub>\n"}, self.conflict_files())
        # What the client does (plan section 20.5): the repository's prior only orders, the machine's own profile decides.
        for text in (result["comment"], self.conflict_files()["conflict-7.md"]):
            for phrase in ("它自己在上一版本核实过的档案", "只决定下载与核实的先后", "两份都要先在玩家本机完整核实"):
                self.assertIn(phrase, text)
        self.assertEqual((0, "7\n"), self.call("field", "--out", self.out, "--name", "conflict_issues"))
        self.assertEqual((0, "conflicting\n"), self.call("field", "--out", self.out, "--name", "conflict_label"))

    def test_every_field_and_every_issue_of_each_rival_is_named(self):
        self.publish_as(4242, "Octo-Cat")
        self.assertEqual("added", self.publish_as(5151, "Other-One", number=9, basis="verified")["status"])
        other, _ = self.rival("MARKER_OFFSET", 4, zone_opcode=1099)
        self.assertEqual("published", self.publish_as(6161, "Third-One", number=12, code=other)["status"])
        code, _ = self.rival("ANNOUNCEMENT", 5, zone_opcode=1099, job_opcode=4099)

        result = self.publish_as(7171, "Fourth-One", number=15, code=code)

        # The rival two accounts submitted comes first.
        self.assertEqual([{"code": self.sha[:12], "issues": [7, 9], "fields": ["换区报文", "职业报文", "匹配报文"]},
                          {"code": sharecode.decode(other).code_sha256[:12], "issues": [12], "fields": ["职业报文"]}],
                         result["conflicts"])
        self.assertEqual("7 9 12", result["conflict_issues"])
        self.assertIn("在「换区报文、职业报文、匹配报文」上不一致**（Issue #7、#9）。", result["comment"])
        self.assertIn("在「职业报文」上不一致**（Issue #12）。", result["comment"])
        files = self.conflict_files()
        self.assertEqual(["conflict-12.md", "conflict-7.md", "conflict-9.md"], sorted(files))
        self.assertIn("（Issue #15）与你这份在「换区报文、职业报文、匹配报文」上不一致", files["conflict-9.md"])
        self.assertIn("（Issue #15）与你这份在「职业报文」上不一致", files["conflict-12.md"])

    def test_a_code_that_agrees_on_every_field_it_shares_names_no_rival(self):
        self.publish_as(4242, "Octo-Cat")
        code, _ = self.rival("MARKER_OFFSET", 4)
        result = self.publish_as(5151, "Other-One", number=8, code=code)
        self.assertEqual(("published", [], "", ""),
                         (result["status"], result["conflicts"], result["conflict_issues"], result["conflict_label"]))
        self.assertNotIn("**提示", result["comment"])
        self.assertEqual({}, self.conflict_files())

    def test_at_most_eight_issues_of_a_rival_are_named_and_told(self):
        for offset in range(10):
            self.assertIn(self.publish_as(4300 + offset, "Player-%d" % offset, number=20 + offset)["status"],
                          ("published", "added"))
        code, _ = self.rival()
        published = self.publish_as(5151, "Other-One", number=40, code=code)
        self.assertEqual("published", published["status"])
        self.assertEqual([{"code": self.sha[:12], "issues": list(range(20, 28)), "fields": ["匹配报文"]}], published["conflicts"])
        self.assertEqual(" ".join(str(number) for number in range(20, 28)), published["conflict_issues"])
        self.assertIn("（Issue #20、#21、#22、#23、#24、#25、#26、#27）", published["comment"])
        self.assertEqual(["conflict-%d.md" % number for number in range(20, 28)], sorted(self.conflict_files()))

    def test_one_more_submitter_of_a_disputed_code_is_told_but_the_rival_issues_are_not_told_again(self):
        self.publish_as(4242, "Octo-Cat")
        code, _ = self.rival()
        self.assertEqual("7", self.publish_as(5151, "Other-One", number=8, code=code)["conflict_issues"])
        added = self.publish_as(6161, "Third-One", number=9, code=code, basis="verified")
        self.assertEqual(("added", "conflicting", ""), (added["status"], added["conflict_label"], added["conflict_issues"]))
        self.assertEqual([{"code": self.sha[:12], "issues": [7], "fields": ["匹配报文"]}], added["conflicts"])
        # Not "#7": GitHub would put one more cross-reference on issue 7 for every account that joins the code.
        self.assertIn("**提示：仓库里已有另一份同版本的校准码与这份在「匹配报文」上不一致**（Issue ＃7）。", added["comment"])
        self.assertNotIn("#7", added["comment"])
        self.assertEqual({}, self.conflict_files())
        self.assertEqual((0, "\n"), self.call("field", "--out", self.out, "--name", "conflict_issues"))
        self.assertEqual((0, "conflicting\n"), self.call("field", "--out", self.out, "--name", "conflict_label"))

    def test_a_publication_names_at_most_eight_rival_issues_the_most_submitted_rivals_first(self):
        rivals = (("ANNOUNCEMENT", 1, 20, 3), ("ANNOUNCEMENT", 3, 30, 5), ("ANNOUNCEMENT", 4, 40, 4))
        codes = {}
        for source, number, first_issue, submitters in rivals:
            code, sha = self.rival(source, number)
            codes[number] = sha
            for offset in range(submitters):
                result = self.publish_as(first_issue * 100 + offset, "Player-%d-%d" % (number, offset),
                                         number=first_issue + offset, code=code)
                self.assertIn(result["status"], ("published", "added"))
        code, _ = self.rival("ANNOUNCEMENT", 5)

        result = self.publish_as(9999, "Last-One", number=50, code=code)

        self.assertEqual([{"code": codes[3][:12], "issues": [30, 31, 32, 33, 34], "fields": ["匹配报文"]},
                          {"code": codes[4][:12], "issues": [40, 41, 42], "fields": ["匹配报文"]},
                          {"code": codes[1][:12], "issues": [], "fields": ["匹配报文"]}], result["conflicts"])
        self.assertEqual("30 31 32 33 34 40 41 42", result["conflict_issues"])
        self.assertEqual(sorted("conflict-%d.md" % number for number in (30, 31, 32, 33, 34, 40, 41, 42)),
                         sorted(self.conflict_files()))
        self.assertIn("**（校准码编号 `%s`）。" % codes[1][:12], result["comment"])

    def test_the_conflicting_mark_is_written_even_when_shape_prior_does_not_fit(self):
        old = sharecode.encode(testsupport.payload("ANNOUNCEMENT", 2, build="2026.08.01.0000.0000", **SHARED_WITH_FIRST))
        code, rival_sha = self.rival()
        real = repo_index.check_caps

        def no_room_for_shape_prior(index):
            if any("shape_prior" in entry for entry in index.entries):
                raise repo_index.IndexFull(repo_index.INDEX_FULL_BYTES)
            real(index)

        errors = io.StringIO()
        with mock.patch.object(repo_index, "check_caps", no_room_for_shape_prior), contextlib.redirect_stderr(errors):
            self.assertEqual("published", self.publish_as(5151, "Other-One", number=8, code=old)["status"])
            self.assertEqual("published", self.publish_as(4242, "Octo-Cat")["status"])
            self.assertEqual("published", self.publish_as(6161, "Third-One", number=9, code=code)["status"])
        marks = {entry["code_sha256"]: (entry.get("conflicting"), entry.get("shape_prior"))
                 for entry in repo_index.load(self.repo).entries}
        self.assertEqual((True, None), marks[self.sha])
        self.assertEqual((True, None), marks[rival_sha])
        self.assertIn("writing the conflicting marks without them", errors.getvalue())

    def test_a_rival_whose_ledger_names_no_issue_is_named_by_its_code(self):
        self.publish_as(4242, "Octo-Cat")
        state = repo_index.load(self.repo)
        repo_index.write_files(self.repo, repo_index.Index(state.entries, tuple(dict(row, issue=None) for row in state.submissions)))
        code, _ = self.rival()
        result = self.publish_as(5151, "Other-One", number=8, code=code)
        self.assertEqual(([{"code": self.sha[:12], "issues": [], "fields": ["匹配报文"]}], "", "conflicting"),
                         (result["conflicts"], result["conflict_issues"], result["conflict_label"]))
        self.assertIn("**（校准码编号 `%s`）。" % self.sha[:12], result["comment"])
        self.assertEqual({}, self.conflict_files())

    def test_no_notice_outlives_the_decision_it_was_written_for(self):
        self.publish_as(4242, "Octo-Cat")
        code, _ = self.rival()
        self.publish_as(5151, "Other-One", number=8, code=code)
        self.assertEqual(["conflict-7.md"], sorted(self.conflict_files()))
        self.assertEqual(0, self.call("push-failed", "--out", self.out)[0])
        self.assertEqual({}, self.conflict_files())
        self.assertEqual((0, "\n"), self.call("field", "--out", self.out, "--name", "conflict_label"))


class RemarkTests(PublishTestCase):
    """``remark``: the maintainer's one-off backfill of both marks over builds nothing has touched since."""

    OLD_BUILD = "2026.08.01.0000.0000"

    def setUp(self):
        super().setUp()
        old = sharecode.encode(testsupport.payload("ANNOUNCEMENT", 2, build=self.OLD_BUILD, **SHARED_WITH_FIRST))
        rival = sharecode.encode(testsupport.payload("ANNOUNCEMENT", 3, **SHARED_WITH_FIRST))
        self.assertEqual("published", self.publish_as(5151, "Other-One", number=8, code=old)["status"])
        self.assertEqual("published", self.publish_as(4242, "Octo-Cat")["status"])
        self.assertEqual("published", self.publish_as(6161, "Third-One", number=9, code=rival)["status"])
        self.rival_sha = sharecode.decode(rival).code_sha256
        self.old_sha = sharecode.decode(old).code_sha256
        self.marked = (self.repo / "index.json").read_bytes()
        state = repo_index.load(self.repo)
        # What an index written before section 20.3 looks like: no shape_prior, and the old flag where it was.
        self.unmarked = repo_index.Index(tuple(
            {name: value for name, value in entry.items() if name != "shape_prior"} for entry in state.entries), state.submissions)
        repo_index.write_files(self.repo, self.unmarked)

    def marks(self) -> dict:
        return {entry["code_sha256"]: (entry.get("conflicting"), entry.get("shape_prior"))
                for entry in repo_index.load(self.repo).entries}

    def remark(self, *argv) -> tuple:
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            exit_code, stdout = self.call("remark", "--repo", self.repo, *argv)
        return exit_code, json.loads(stdout) if stdout else None, errors.getvalue()

    def test_every_build_is_recomputed_and_written(self):
        self.assertEqual({self.old_sha: (None, None), self.sha: (True, None), self.rival_sha: (True, None)}, self.marks())
        exit_code, printed, _ = self.remark()
        self.assertEqual((0, {"recomputed": [{"region": "CN", "game_build": self.OLD_BUILD}, {"region": "CN", "game_build": BUILD}],
                              "changed": 2, "dropped": []}), (exit_code, printed))
        self.assertEqual({self.old_sha: (None, None), self.sha: (True, True), self.rival_sha: (True, True)}, self.marks())
        self.assertEqual(self.marked, (self.repo / "index.json").read_bytes(), "the same marks publication writes")
        self.assertEqual((0, 0), (self.remark()[0], self.remark()[1]["changed"]), "recomputing again changes nothing")

    def test_only_the_builds_named_are_recomputed(self):
        stale = repo_index.Index(tuple(dict(entry, conflicting=True) if entry["code_sha256"] == self.old_sha else entry
                                       for entry in self.unmarked.entries), self.unmarked.submissions)
        repo_index.write_files(self.repo, stale)
        exit_code, printed, _ = self.remark("--region", "CN", "--build", BUILD)
        self.assertEqual((0, [{"region": "CN", "game_build": BUILD}], 2), (exit_code, printed["recomputed"], printed["changed"]))
        self.assertEqual({self.old_sha: (True, None), self.sha: (True, True), self.rival_sha: (True, True)}, self.marks())
        exit_code, printed, _ = self.remark("--region", "CN", "--build", self.OLD_BUILD, "--region", "CN", "--build", self.OLD_BUILD)
        self.assertEqual((0, [{"region": "CN", "game_build": self.OLD_BUILD}], 1), (exit_code, printed["recomputed"], printed["changed"]))
        self.assertEqual((None, None), self.marks()[self.old_sha])

    def test_conflicting_survives_when_only_shape_prior_does_not_fit(self):
        bare = repo_index.Index(tuple({name: value for name, value in entry.items() if name not in repo_index.OPTIONAL_FIELDS}
                                      for entry in self.unmarked.entries), self.unmarked.submissions)
        repo_index.write_files(self.repo, bare)
        real = repo_index.check_caps

        def no_room_for_shape_prior(index):
            if any(entry["game_build"] == BUILD and "shape_prior" in entry for entry in index.entries):
                raise repo_index.IndexFull(repo_index.INDEX_FULL_BYTES)
            real(index)

        with mock.patch.object(repo_index, "check_caps", no_room_for_shape_prior):
            exit_code, printed, errors = self.remark()
        self.assertEqual((0, [{"region": "CN", "game_build": BUILD, "kept": "conflicting"}]), (exit_code, printed["dropped"]))
        self.assertIn("would not fit", errors)
        # Released clients still gate on conflicting: it is written although the file had none.
        self.assertEqual({self.old_sha: (None, None), self.sha: (True, None), self.rival_sha: (True, None)}, self.marks())

    def test_the_marks_a_build_had_are_kept_when_not_even_conflicting_fits(self):
        stale = repo_index.Index(tuple(dict(entry, shape_prior=False) if entry["game_build"] == BUILD else entry
                                       for entry in self.unmarked.entries), self.unmarked.submissions)
        repo_index.write_files(self.repo, stale)
        before = {entry["code_sha256"]: entry for entry in stale.entries if entry["game_build"] == BUILD}
        real = repo_index.check_caps

        def no_room_for_any_change_to_the_build(index):
            if any(entry["game_build"] == BUILD and entry != before[entry["code_sha256"]] for entry in index.entries):
                raise repo_index.IndexFull(repo_index.INDEX_FULL_BYTES)
            real(index)

        with mock.patch.object(repo_index, "check_caps", no_room_for_any_change_to_the_build):
            exit_code, printed, _ = self.remark()
        self.assertEqual((0, [{"region": "CN", "game_build": BUILD, "kept": "previous"}]), (exit_code, printed["dropped"]))
        self.assertEqual({self.old_sha: (None, None), self.sha: (True, False), self.rival_sha: (True, False)}, self.marks())

    def test_a_build_the_index_does_not_list_or_a_build_without_its_region_writes_nothing(self):
        before = [(self.repo / name).read_bytes() for name in ("index.json", "submissions.json")]
        for argv in (("--region", "CN", "--build", "2026.07.01.0000.0000"), ("--region", "GLOBAL", "--build", BUILD),
                     ("--region", "CN", "--build", BUILD, "--region", "CN"), ("--build", BUILD)):
            with self.subTest(argv=argv):
                exit_code, printed, _ = self.remark(*argv)
                self.assertEqual((2, None), (exit_code, printed))
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            publish.main(["remark", "--repo", str(self.repo), "--region", "MARS", "--build", BUILD])
        self.assertEqual(before, [(self.repo / name).read_bytes() for name in ("index.json", "submissions.json")])


if __name__ == "__main__":
    unittest.main()
