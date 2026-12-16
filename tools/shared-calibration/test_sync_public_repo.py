#!/usr/bin/env python3
"""sync_public_repo.py: the public repository's file set, and that its tools run on their own."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import testsupport
import index as repo_index
import rebuild
import sharecode
import sync_public_repo

EXPECTED = {
    ".gitattributes", ".gitignore", ".github/ISSUE_TEMPLATE/config.yml", ".github/ISSUE_TEMPLATE/share-calibration.yml",
    ".github/ISSUE_TEMPLATE/report-calibration.yml", ".github/workflows/publish-calibration.yml",
    ".github/workflows/report-calibration.yml", "LICENSE.md", "LICENSES/GPL-3.0-or-later.txt", "README.md",
    "README.en.md", "README.ja.md", "README.zh-TW.md",
    ".github/workflows/mirror-repository.yml", "tools/sync_refs.py",
    "index.json", "submissions.json", "templates/cn.2026.08.05.json", "templates/global.2026.11.03.json",
    "tools/index.py", "tools/issue.py",
    # index.py writes index.json and submissions.json together through it (review 2026-12-16).
    "tools/output_files.py",
    "tools/publish.py", "tools/publish_issue.sh", "tools/rebuild.py", "tools/report_issue.sh", "tools/sharecode.py",
    "tools/sweep_issues.sh", "tools/workflow_checkout.py",
    "tools/evidence.py", "tools/evidence_workflow.py", "schemas/calibration-evidence-v1.schema.json",
    ".github/ISSUE_TEMPLATE/evidence-calibration.yml", ".github/ISSUE_TEMPLATE/template-observation.yml",
    ".github/workflows/evidence-calibration.yml",
    ".github/workflows/publish-community-content.yml", ".github/ISSUE_TEMPLATE/share-community-content.yml",
    "community/README.md", "community/v1/index.json", "community/v1/submissions.json",
    "tools/community/publish.py", "tools/community_classification.py", "schemas/community-content-v1.schema.json",
}
TEXT_SUFFIXES = {".py", ".sh", ".yml", ".md", ".txt", ""}


class SyncTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="mr-sync-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.out = self.root / "public"
        self.names = sync_public_repo.sync(self.out)

    def test_the_file_set_is_exactly_the_public_layout(self):
        self.assertEqual(EXPECTED, set(self.names))
        on_disk = {path.relative_to(self.out).as_posix() for path in self.out.rglob("*") if path.is_file()}
        self.assertEqual(EXPECTED, on_disk)

    def test_updates_preserve_existing_calibration_and_community_state(self):
        preserved = ["index.json", "submissions.json", "evidence/submissions.json",
                     "cn/example.mrc1", "global/example.mrc1", "templates/cn.2026.08.05.json",
                     "community/v1/index.json", "community/v1/submissions.json",
                     "community/v1/reminders/kept.json", "community/v1/snapshot.json"]
        for name in preserved:
            path = self.out / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode("ascii"))
        (self.out / "tools/community_classification.py").write_text("old", encoding="utf-8")
        deployed = self.out / "tools/publish.py"
        deployed.write_text(deployed.read_text(encoding="utf-8") + "\n# Deployment-specific calibration code\n", encoding="utf-8")
        names = sync_public_repo.update_existing(self.out)
        self.assertIn("# Deployment-specific calibration code", deployed.read_text(encoding="utf-8"))
        self.assertFalse(set(preserved) & set(names))
        for name in preserved:
            self.assertEqual(name.encode("ascii"), (self.out / name).read_bytes())
        self.assertIn("def classify(", (self.out / "tools/community_classification.py").read_text(encoding="utf-8"))

    def test_updates_bring_a_deployed_publish_py_to_the_community_refusal(self):
        # Audit 2026-12-02 N1-1: a deployed publish.py keeps its own calibration code, whether it predates the
        # community guard or carries the 11-26 one that only stepped aside; either ends up refusing the Issue
        # once and listing it for the sweep, exactly as publish.py here does.
        deployed = self.out / "tools/publish.py"
        source = deployed.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
        refusal = '        return None, Result(REFUSED, COMMUNITY_FORMAT, issue=number)\n'
        pending = '        and classify_community(item, _label_names(item)) == "other"\n'
        added = (refusal, 'COMMUNITY_FORMAT = "COMMUNITY_FORMAT"\n', sync_public_repo._COMMUNITY_REFUSAL,
                 sync_public_repo._COMMUNITY_REFUSAL_TAIL)
        for text in added:
            self.assertEqual(1, source.count(text), text)
        skip = refusal.replace("REFUSED, COMMUNITY_FORMAT", "SKIPPED, NOT_LABELLED")
        listed = "        and not (_label_names(item) & ANSWER_LABELS)\n    )"
        # Audit 2026-12-02 M-1: an earlier `unchanged` called every refused Issue changed, so the refusal
        # above was never posted; the update brings in the comparison that lets it be answered.
        compared = ("    before, after = _unchanged_view(original, original), _unchanged_view(original, current)\n"
                    "    if before is None or after is None or before != after:\n")
        self.assertEqual(1, source.count(compared))
        old_compare = ('    event = {"issue": original}\n    before, stop_before = _read_issue(event, original)\n'
                       "    after, stop_after = _read_issue(event, current)\n"
                       "    if stop_before is not None or stop_after is not None or before != after:\n")
        old_guard = (source.replace(sync_public_repo._unchanged_view_source(), "").replace(compared, old_compare)
                     .replace(refusal, skip).replace(listed, listed[:-6] + "\n" + pending + "    )"))
        for text in added[1:]:
            old_guard = old_guard.replace(text, "")
        no_guard = old_guard.replace('    if classify_community(issue, labels) != "other":\n' + skip, "")
        refusal_only = source.replace(sync_public_repo._unchanged_view_source(), "").replace(compared, old_compare)
        for name, before in (("11-26 guard", old_guard), ("no guard", no_guard), ("refusal only", refusal_only),
                             ("current", source)):
            with self.subTest(name):
                deployed.write_bytes(before.encode("utf-8"))
                sync_public_repo.update_existing(self.out)
                self.assertEqual(source, deployed.read_text(encoding="utf-8"))

    def test_updates_write_the_public_documents_and_the_form_configuration(self):
        # Audit 2026-12-02 N1-2: README, LICENSE and the Issue-form configuration describe both lanes and are
        # whole-file copies, so the documented update path must write them.
        # Audit 2026-12-06 N1-4 / N1-2: the evidence forms carry the CC0 consent, and the sweep script lists Issues
        # without their bodies; both reach a deployed repository only through this path.
        documents = {"README.md", "README.en.md", "README.ja.md", "README.zh-TW.md", "LICENSE.md",
                     ".github/ISSUE_TEMPLATE/config.yml", ".github/ISSUE_TEMPLATE/evidence-calibration.yml",
                     ".github/ISSUE_TEMPLATE/template-observation.yml", "tools/sweep_issues.sh"}
        expected = {name: (self.out / name).read_bytes() for name in documents}
        for name in documents:
            (self.out / name).write_bytes(b"stale\n")
        self.assertLessEqual(documents, set(sync_public_repo.update_existing(self.out)))
        for name in documents:
            self.assertEqual(expected[name], (self.out / name).read_bytes(), name)

    def test_update_installs_the_checkout_guard_without_overwriting_existing_calibration_tools(self):
        tools = self.out / "tools"
        guard = tools / "workflow_checkout.py"
        guard.unlink()
        shell = tools / "publish_issue.sh"
        evidence = tools / "evidence_workflow.py"
        old_shell = shell.read_bytes().replace(b"  python -B tools/workflow_checkout.py\n", b"")
        old_evidence = (evidence.read_bytes().replace(b"from workflow_checkout import require_checkout\n", b"")
                        .replace(b'    repo = require_checkout("evidence-calibration", "report-calibration")',
                                 b'    repo = os.environ.get("GH_REPO", "")\n'
                                 b'    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo): raise RuntimeError("GH_REPO invalid")'))
        tail = b"\n# Deployment-specific change\n"
        shell.write_bytes(old_shell + tail)
        evidence.write_bytes(old_evidence + tail)
        sync_public_repo.update_existing(self.out)
        self.assertTrue(guard.is_file())
        self.assertIn(b"main() {\n  python -B tools/workflow_checkout.py\n", shell.read_bytes())
        self.assertIn(b'    repo = require_checkout("evidence-calibration", "report-calibration")\n', evidence.read_bytes())
        self.assertTrue(shell.read_bytes().endswith(tail))
        self.assertTrue(evidence.read_bytes().endswith(tail))

    def test_updates_seed_community_only_when_both_data_files_are_absent(self):
        for name in sync_public_repo.COMMUNITY_SEEDS:
            (self.out / name).unlink()
        self.assertTrue(sync_public_repo.COMMUNITY_SEEDS.keys() <= set(sync_public_repo.update_existing(self.out)))
        (self.out / "community/v1/submissions.json").unlink()
        with self.assertRaisesRegex(sync_public_repo.SyncError, "incomplete community state"):
            sync_public_repo.update_existing(self.out)

    def test_a_new_repository_starts_with_an_empty_index_the_client_reads(self):
        data = (self.out / "index.json").read_bytes()
        self.assertEqual(b'{"schema_version":1,"entries":[]}\n', data)
        read = repo_index.read_index(data)
        self.assertEqual((True, (), ()), (read.readable, read.entries, read.skipped))
        self.assertEqual(repo_index.empty_index(), repo_index.load(self.out))

    def test_templates_are_byte_for_byte_copies_of_the_shipped_ones(self):
        self.assertEqual(testsupport.TEMPLATE_PATH.read_bytes(), (self.out / "templates/cn.2026.08.05.json").read_bytes())
        self.assertEqual(testsupport.shipped_template().sha256, rebuild.load_templates(self.out / "templates")[0].sha256)

    def test_tools_are_the_runtime_files_only_with_lf_line_endings(self):
        for name in sync_public_repo.RUNTIME_FILES:
            with self.subTest(name):
                source = (testsupport.HERE / name).read_bytes().replace(b"\r\n", b"\n")
                self.assertEqual(source, (self.out / "tools" / name).read_bytes())
        for path in self.out.rglob("*"):
            if path.is_file() and path.suffix in TEXT_SUFFIXES and path.parent.name != "templates":
                with self.subTest(path.name):
                    self.assertNotIn(b"\r\n", path.read_bytes())

    def test_ref_mirror_tool_comes_from_the_single_main_repository_source(self):
        canonical = testsupport.REPO / "tools/release-mirror/sync_refs.py"
        self.assertEqual(canonical.read_bytes().replace(b"\r\n", b"\n"),
                         (self.out / "tools/sync_refs.py").read_bytes())
        self.assertFalse((sync_public_repo.PUBLIC_DIRECTORY / "tools/sync_refs.py").exists())
        self.assertFalse((testsupport.HERE / "sync_refs.py").exists())

    def test_a_missing_mapped_runtime_tool_fails_verification(self):
        (self.out / "tools/sync_refs.py").unlink()
        with self.assertRaisesRegex(sync_public_repo.SyncError, "tools/sync_refs.py"):
            sync_public_repo.verify(self.out)

    def test_the_synced_mirror_entrypoint_can_show_help_without_source_repository_or_credentials(self):
        environment = dict(os.environ)
        for name in ("PYTHONPATH", "GITHUB_TOKEN", "GITCODE_MIRROR_TOKEN"):
            environment.pop(name, None)
        result = subprocess.run([sys.executable, "-B", str(self.out / "tools/sync_refs.py"), "--help"],
                                cwd=self.root, env=environment, capture_output=True, text=True, timeout=30)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("--repo", result.stdout)

    def test_the_licence_text_is_the_projects(self):
        licence = (testsupport.REPO / "LICENSE").read_bytes().replace(b"\r\n", b"\n")
        self.assertEqual(licence, (self.out / "LICENSES/GPL-3.0-or-later.txt").read_bytes())
        text = (self.out / "LICENSE.md").read_text(encoding="utf-8")
        self.assertIn("GPL-3.0-or-later", text)
        # The data licence was decided on 2026-09-16: CC0-1.0, with submission through the issue
        # form counting as agreement. Both halves have to be stated, and the form has to say it
        # too -- a player agrees where they submit, not only where the licence file says so.
        self.assertIn("CC0-1.0", text)
        self.assertIn("提交即同意", text)
        form = (self.out / ".github/ISSUE_TEMPLATE/share-calibration.yml").read_text(encoding="utf-8")
        self.assertIn("CC0-1.0", form)

    def test_a_directory_that_is_not_empty_is_refused(self):
        with self.assertRaises(sync_public_repo.SyncError):
            sync_public_repo.sync(self.out)
        stray = self.root / "stray"
        stray.mkdir()
        (stray / "keep.txt").write_text("mine", encoding="utf-8")
        with self.assertRaises(sync_public_repo.SyncError):
            sync_public_repo.sync(stray)
        self.assertEqual("mine", (stray / "keep.txt").read_text(encoding="utf-8"))

    def test_the_synced_tools_run_on_their_own_outside_this_repository(self):
        payload = testsupport.payload("REPLY_STATE", 4)
        issue = {"number": 3, "state": "open", "title": "[共享校准] CN " + testsupport.BUILD,
                 "body": testsupport.issue_body(sharecode.encode(payload)), "labels": [{"name": "share-calibration"}],
                 "user": {"id": 77, "login": "someone", "type": "User"}}
        event, account, out = self.root / "event.json", self.root / "account.json", self.root / "result"
        event.write_text(json.dumps({"issue": issue}, ensure_ascii=False), encoding="utf-8")
        account.write_text(json.dumps({"id": 77, "type": "User", "created_at": "2019-05-05T00:00:00Z"}), encoding="utf-8")
        environment = dict(os.environ)
        environment.pop("PYTHONPATH", None)
        command = [sys.executable, "-B", str(self.out / "tools" / "publish.py"), "check", "--repo", str(self.out),
                   "--event", str(event), "--account", str(account), "--out", str(out), "--now", "2026-09-16T08:00:00Z"]
        completed = subprocess.run(command, cwd=self.root, env=environment, capture_output=True, text=True, timeout=120)
        self.assertEqual(0, completed.returncode, completed.stderr)
        result = json.loads((out / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(("published", repo_index.code_path("CN", testsupport.BUILD, sharecode.code_sha256(payload))),
                         (result["status"], result["file"]))
        self.assertFalse(list(self.out.rglob("__pycache__")))

    def test_the_command_line_prints_the_tree_and_refuses_a_used_directory(self):
        import contextlib
        import io

        fresh = self.root / "fresh"
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            self.assertEqual(0, sync_public_repo.main(["--out", str(fresh)]))
        self.assertEqual(sorted(EXPECTED), buffer.getvalue().splitlines())
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(1, sync_public_repo.main(["--out", str(fresh)]))


if __name__ == "__main__":
    unittest.main()
