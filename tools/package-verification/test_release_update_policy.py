#!/usr/bin/env python3
"""Self-test for the release update policy helpers in scripts/package-version.ps1.

scripts/release-update-policy.txt says which regions each release is offered to and at which
level. package.ps1 reads it in its version preflight (Read-ReleaseUpdatePolicy), checks every
later stable tag against the ledger of spent numbers and reads the decision that tag published
(Read-TaggedUpdatePolicies), and for a verified package requires the file to be the one its
source commit holds (Get-UncommittedUpdatePolicyRefusal). Split from test_package_version.py,
whose PackageHelperTestCase runs the helpers the same way.

Discovered and run by scripts/run-python-tool-tests.ps1, which verify.ps1 calls.
"""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_package_version import PackageHelperTestCase, ps_literal


def run_git(*arguments, cwd):
    return subprocess.run(
        ["git", "-c", "user.name=package test", "-c", "user.email=package-test@example.invalid",
         "-c", "commit.gpgsign=false", *arguments], cwd=cwd, check=True,
        capture_output=True, text=True).stdout.strip()


class ReleaseUpdatePolicyTests(PackageHelperTestCase):
    """Read-ReleaseUpdatePolicy, Read-TaggedUpdatePolicies and Get-UncommittedUpdatePolicyRefusal."""

    def update_policies(self, cases):
        with tempfile.TemporaryDirectory(prefix="mr policy ") as directory:
            calls = []
            for i, (version, decisions, skip) in enumerate(cases):
                path = Path(directory) / f"policy-{i}.txt"
                if decisions is not None:
                    path.write_text(decisions, encoding="utf-8")
                calls.append(
                    f"try {{ $policy = Read-ReleaseUpdatePolicy -Path {ps_literal(path)}"
                    f" -Version {ps_literal(version)} -SkipVerify:${str(skip).lower()}\n"
                    "  @{ policy = $policy } } catch { @{ error = $_.Exception.Message } }")
            return self.run_helpers("@(\n" + "\n".join(calls) + "\n) | ConvertTo-Json -Depth 4 -AsArray")

    def test_release_assets_keep_the_real_build_and_offer_only_all_to_legacy_clients(self):
        with tempfile.TemporaryDirectory(prefix="mr channels ") as directory:
            root = Path(directory)
            source = root / "original.json"
            for version in ("1.10.2", "1.10.3"):
                public = root / version
                doc = self.metadata()
                doc["version"] = doc["update_policy"]["CN"] = version
                source.write_text(json.dumps(doc), encoding="utf-8")
                self.assertTrue(self.run_helpers(
                    f"Write-ReleaseUpdateAssets -BuildMetadataPath {ps_literal(source)} "
                    f"-Directory {ps_literal(public)}; ConvertTo-Json $true"))
                self.assertEqual(source.read_bytes(), (public / "UPDATE-METADATA.json").read_bytes())
                legacy = public / "BUILD-METADATA.json"
                if version == "1.10.2":
                    self.assertEqual(source.read_bytes(), legacy.read_bytes())
                else:
                    self.assertEqual({"version": "1.10.2"}, json.loads(legacy.read_bytes()))

    @staticmethod
    def metadata():
        return dict(product="MentorRecorder", version="1.10.2", public_distribution_ready=True,
                    source_commit="a" * 40, prerelease=False, source_worktree_dirty=False,
                    update_policy=dict(all="1.10.2", CN="1.10.2", TC="1.10.2", GLOBAL="1.10.2", security=None))

    def test_security_supplement_requires_a_new_universal_security_release(self):
        with tempfile.TemporaryDirectory(prefix="mr supplement ") as directory:
            root = Path(directory)
            previous = root / "previous.json"
            ordinary = root / "ordinary.json"
            doc = self.metadata()
            ordinary.write_text(json.dumps(doc), encoding="utf-8")
            doc["update_policy"]["security"] = doc["version"]
            previous.write_text(json.dumps(doc), encoding="utf-8")
            wrong = root / "wrong.json"
            wrong.write_text(json.dumps(dict(doc, source_commit="f" * 40)), encoding="utf-8")
            duplicate = root / "duplicate.json"
            duplicate.write_text(json.dumps(doc).replace('"security":', '"security":null,"security":'),
                                 encoding="utf-8")
            commands = []
            for i, (asset, decision) in enumerate([
                    (ordinary, "CN NORMAL"), (previous, "CN NORMAL"), (previous, "ALL NORMAL"),
                    (previous, "ALL SECURITY"), (wrong, "ALL SECURITY"), (duplicate, "ALL SECURITY"),
                    (root / "missing.json", "ALL SECURITY")]):
                path = root / f"policy-{i}.txt"
                path.write_text("1.10.1 ALL NORMAL\n1.10.2 ALL NORMAL\n1.10.3 ALL NORMAL UNPUBLISHED\n"
                                f"1.10.4 {decision}\n", encoding="ascii")
                commands.append(f"""
$prior = $null
$policy = Read-ReleaseUpdatePolicy -Path {ps_literal(path)} -Version 1.10.4 -PreviousPublished ([ref]$prior)
try {{
    Assert-PublishedUpdateContinuity -Previous $prior -Commit ('a' * 40) -Policy $policy -MetadataPath {ps_literal(asset)}
    'accepted'
}} catch {{ $_.Exception.Message }}
""")
            answers = self.run_helpers("@(\n" + "".join(commands) + "\n) | ConvertTo-Json -AsArray")
            self.assertEqual("accepted", answers[0])
            for answer in answers[1:3]:
                self.assertIn("ALL SECURITY", answer)
            self.assertEqual("accepted", answers[3])
            self.assertIn("来源不一致", answers[4])
            self.assertIn("重复字段", answers[5])
            self.assertIn("-PreviousUpdateMetadata", answers[6])

    def test_regional_policy_accumulates_only_stable_decisions_and_preserves_security(self):
        history = [
            "1.10.1 ALL NORMAL",
            "1.10.2-beta.1 TC NORMAL",
            "1.10.2 ALL NORMAL",
            "1.10.3 TC NORMAL",
            "1.10.4 CN NORMAL",
            "1.10.5 ALL SECURITY",
            "1.10.6 CN,GLOBAL NORMAL",
            "1.10.7-beta.1 ALL SECURITY",
            "1.10.9 ALL NORMAL",
            "1.10.10 ALL SECURITY",
        ]
        snapshots = self.update_policies([
            (row.split()[0], "\n".join(history[:i + 1]), False) for i, row in enumerate(history)])

        def expected(baseline, *, cn=None, tc=None, global_=None, security=None):
            return {"policy": {"all": baseline, "CN": cn or baseline, "TC": tc or baseline,
                               "GLOBAL": global_ or baseline, "security": security}}

        self.assertEqual([
            expected("1.10.1"), expected("1.10.1"), expected("1.10.2"),
            expected("1.10.2", tc="1.10.3"), expected("1.10.2", tc="1.10.3", cn="1.10.4"),
            expected("1.10.5", security="1.10.5"),
            expected("1.10.5", cn="1.10.6", global_="1.10.6", security="1.10.5"),
            expected("1.10.5", cn="1.10.6", global_="1.10.6", security="1.10.5"),
            expected("1.10.9", security="1.10.5"), expected("1.10.10", security="1.10.10"),
        ], snapshots)

    def test_regional_policy_requires_an_exact_explicit_valid_release_decision(self):
        legacy = "1.10.1 ALL NORMAL\n"
        base = legacy + "1.10.2 ALL NORMAL\n"
        cases = [
            ("1.10.3", None, False),
            ("1.10.3", base, False),
            ("1.10.3-beta.1", base, False),
            ("1.10.3", "1.10.3 ALL NORMAL", False),
            ("1.10.3", legacy + "1.10.3-beta.1 ALL NORMAL\n1.10.3 CN NORMAL", False),
            ("1.10.3", base + "1.10.3 TC NORMAL\n1.10.3 CN NORMAL", False),
            ("1.10.3", base + "1.10.4 ALL SECURITY\n1.10.3 TC NORMAL", False),
            ("1.10.3", base + "1.10.3 TC NORMAL\n1.10.4 CN NORMAL", False),
            ("1.10.3-beta.1", base + "1.10.3-beta.1 TC SECURITY", False),
            ("1.10.1000000", base + "1.10.1000000 ALL NORMAL", False),
            *(("1.10.3", base + "1.10.3 " + decision, False) for decision in (
                "NORMAL", "ALL", "CN DEFAULT", "tc NORMAL", "OTHER NORMAL", "CN,CN NORMAL",
                "ALL,CN NORMAL", "TC,CN,GLOBAL NORMAL", "CN SECURITY", "TC,GLOBAL SECURITY")),
        ]
        for case, result in zip(cases, self.update_policies(cases), strict=True):
            with self.subTest(case=case):
                self.assertIn("error", result)
        self.assertEqual([{"policy": None}], self.update_policies([("1.10.3-beta.1", base, True)]))

    def test_regional_policy_replaces_every_withdrawn_target_without_rollback(self):
        base = "1.10.1 ALL NORMAL\n1.10.2 ALL NORMAL\n"
        multi = "1.10.3 CN,TC NORMAL WITHDRAWN\n1.10.4 CN NORMAL\n1.10.5 CN NORMAL WITHDRAWN\n"
        universal = "1.10.3 ALL NORMAL WITHDRAWN\n"
        results = self.update_policies([
            ("1.10.6", base + history + f"1.10.6 {scope} NORMAL", False)
            for history, scope in ((multi, "CN"), (multi, "TC"), (multi, "CN,TC"), (multi, "ALL"),
                                   (universal, "CN,TC"), (universal, "ALL"))])
        self.assertIn("TC", results[0]["error"])
        self.assertIn("CN", results[1]["error"])
        self.assertEqual("1.10.6", results[2]["policy"]["CN"])
        self.assertEqual("1.10.6", results[2]["policy"]["TC"])
        self.assertEqual("1.10.6", results[3]["policy"]["all"])
        self.assertIn("ALL", results[4]["error"])
        self.assertEqual("1.10.6", results[5]["policy"]["all"])

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_regional_policy_requires_tagged_builds_and_excludes_withdrawn_targets(self):
        with tempfile.TemporaryDirectory(prefix="mr policy ") as directory:
            repository = self.make_repository(directory)
            path = repository / "scripts" / "release-update-policy.txt"
            path.parent.mkdir()
            ledger = path.with_name("released-versions.txt")

            def git(*args):
                return run_git(*args, cwd=path.parent)

            def check(history, current="TC NORMAL"):
                path.write_text(history + f"1.10.5 {current}\n", encoding="ascii")
                return self.run_helpers(
                    f"$ledger = Read-ReleasedVersionLedger -Path {ps_literal(ledger)}\n"
                    f"try {{ $tags = Read-TaggedUpdatePolicies -RepoRoot {ps_literal(repository)}"
                    " -Ledger $ledger -Version '1.10.5'\n"
                    f" Read-ReleaseUpdatePolicy -Path {ps_literal(path)}"
                    " -Version '1.10.5' -TaggedPolicies $tags | ConvertTo-Json"
                    " } catch { ConvertTo-Json $_.Exception.Message }")

            history = "1.10.1 ALL NORMAL\n"
            commits = {}
            for version, decision in (("1.10.2", "ALL SECURITY"), ("1.10.3", "CN NORMAL"), ("1.10.4", "GLOBAL NORMAL")):
                history += f"{version} {decision}\n"
                path.write_text(history, encoding="ascii")
                git("add", path.name)
                git("commit", "-q", "-m", "release " + version)
                commits[version] = git("rev-parse", "HEAD")
                if version != "1.10.4":
                    git("tag", "v" + version)
            ledger.write_text("".join(f"{v} {c}\n" for v, c in commits.items()), encoding="ascii")
            self.assertIn("缺少 v1.10.4 标签", check(history))
            self.assertIn("缺少已打包正式版 1.10.4", check(history.replace("1.10.4 GLOBAL NORMAL\n", "")))
            active = history.rstrip() + " UNPUBLISHED\n"
            self.assertEqual({"all": "1.10.2", "CN": "1.10.3", "TC": "1.10.5", "GLOBAL": "1.10.2",
                              "security": "1.10.2"}, check(active))
            withdrawn_cn = active.replace("CN NORMAL", "CN NORMAL WITHDRAWN")
            self.assertIn("CN", check(withdrawn_cn))
            self.assertEqual("1.10.5", check(withdrawn_cn, "CN,TC NORMAL")["CN"])
            self.assertEqual("1.10.5", check(withdrawn_cn, "ALL NORMAL")["CN"])
            withdrawn = active.replace("ALL SECURITY", "ALL SECURITY WITHDRAWN")
            self.assertIn("需要后续 ALL SECURITY", check(withdrawn))
            self.assertEqual("1.10.5", check(withdrawn, "ALL SECURITY")["security"])
            for replacement in ("", "1.10.2 ALL NORMAL\n", "1.10.2 ALL SECURITY UNPUBLISHED\n"):
                self.assertIn("与 v1.10.2 标签不一致", check(active.replace("1.10.2 ALL SECURITY\n", replacement)))
            ledger.write_text(ledger.read_text().replace(commits["1.10.3"], commits["1.10.4"]), encoding="ascii")
            self.assertIn("v1.10.3 与已用版本号清单", check(active))
            ledger.write_text(ledger.read_text().replace(f"1.10.3 {commits['1.10.4']}\n", ""), encoding="ascii")
            self.assertIn(f"并提交：1.10.3 {commits['1.10.3']}", check(active))

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_the_version_being_packaged_may_be_tagged_before_its_ledger_row(self):
        # Follow-up to review 2026-12-14 item 16. docs/release-checklist.md section 9.3 tags the
        # release commit after packaging, but a tag on that commit first is allowed
        # (Get-ReusedVersionRefusal), and the first package run is what appends the ledger row.
        with tempfile.TemporaryDirectory(prefix="mr policy ") as directory:
            repository = self.make_repository(directory)
            path = repository / "scripts" / "release-update-policy.txt"
            path.parent.mkdir()
            ledger = path.with_name("released-versions.txt")
            ledger.write_text("# no stable release after 1.10.1 packaged yet\n", encoding="ascii")
            path.write_text("1.10.1 ALL NORMAL\n1.10.2 ALL NORMAL\n", encoding="ascii")
            run_git("add", "scripts", cwd=repository)
            run_git("commit", "-q", "-m", "chore(release): 1.10.2", cwd=repository)
            run_git("tag", "v1.10.2", cwd=repository)

            def preflight(version):
                return self.run_helpers(
                    f"$ledger = Read-ReleasedVersionLedger -Path {ps_literal(ledger)}\n"
                    f"try {{ $tags = Read-TaggedUpdatePolicies -RepoRoot {ps_literal(repository)}"
                    f" -Ledger $ledger -Version {ps_literal(version)}\n"
                    f" Read-ReleaseUpdatePolicy -Path {ps_literal(path)} -Version {ps_literal(version)}"
                    " -TaggedPolicies $tags | ConvertTo-Json } catch { ConvertTo-Json $_.Exception.Message }")

            self.assertEqual("1.10.2", preflight("1.10.2")["all"])
            # Once the next version is packaged, the same tag is history and needs its ledger row.
            path.write_text("1.10.1 ALL NORMAL\n1.10.2 ALL NORMAL\n1.10.3 CN NORMAL\n", encoding="ascii")
            self.assertIn("没有登记正式版标签 v1.10.2", preflight("1.10.3"))

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_verified_package_takes_only_the_policy_its_source_commit_holds(self):
        # Review 2026-12-14 item 17: BUILD-METADATA.json writes update_policy beside source_commit.
        with tempfile.TemporaryDirectory(prefix="mr policy ") as directory:
            repository = self.make_repository(directory)
            initial = run_git("rev-parse", "HEAD", cwd=repository)
            path = repository / "scripts" / "release-update-policy.txt"
            path.parent.mkdir()
            committed = "1.10.1 ALL NORMAL\n1.10.2 ALL NORMAL\n"
            path.write_text(committed, encoding="ascii")

            def refusal(commit):
                return self.run_helpers(
                    f"ConvertTo-Json (Get-UncommittedUpdatePolicyRefusal -RepoRoot {ps_literal(repository)}"
                    f" -Commit {ps_literal(commit)})")

            self.assertIn("没有提交到源码提交", refusal(initial))
            run_git("add", "scripts", cwd=repository)
            run_git("commit", "-q", "-m", "policy", cwd=repository)
            head = run_git("rev-parse", "HEAD", cwd=repository)
            self.assertIsNone(refusal(head))
            # The lines are what the policy is read from; a checkout's line endings or a BOM do not change them.
            crlf = committed.replace("\n", "\r\n").encode("ascii")
            for label, data in (("CRLF", crlf), ("BOM", b"\xef\xbb\xbf" + committed.encode("ascii")),
                                ("BOM and CRLF", b"\xef\xbb\xbf" + crlf)):
                with self.subTest(working=label):
                    path.write_bytes(data)
                    self.assertIsNone(refusal(head))
            path.write_text(committed + "1.10.3 TC NORMAL\n", encoding="ascii")
            self.assertIn("有未提交的改动", refusal(head))
            path.unlink()
            self.assertIn("工作区中没有", refusal(head))
            for commit in ("", "unknown", head[:12]):
                with self.subTest(commit=commit):
                    self.assertIn("无法确定源码提交", refusal(commit))
            self.assertIn("无法读取源码提交", refusal("f" * 40))


if __name__ == "__main__":
    unittest.main()
