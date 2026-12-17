#!/usr/bin/env python3
"""Self-test for the pure version helpers scripts/package.ps1 packages a release with.

`scripts/package-version.ps1` is dot-sourced by `scripts/package.ps1`; it holds the
functions that decide what a version *is* (three numbers plus an optional prerelease
label), what the artifacts are called, what `BUILD-METADATA.json` records, and which
CHANGELOG heading has to sit on top. Those rules decide whether a test build can be told
apart from a release, and neither `dotnet test` nor `ctest` reaches PowerShell, so they
are exercised here - the same way tools/package-verification/test_package_environment.py
exercises scripts/package-runtime.ps1.

Discovered and run by scripts/run-python-tool-tests.ps1, which verify.ps1 calls.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]
HELPERS = REPO / "scripts" / "package-version.ps1"


def ps_literal(value):
    return "'" + str(value).replace("'", "''") + "'"


def find_shell():
    for name in ("pwsh", "powershell"):
        found = shutil.which(name)
        if found:
            return found
    return None


@unittest.skipUnless(os.name == "nt", "Windows packaging helpers")
class PackageHelperTestCase(unittest.TestCase):
    """Drives the helpers through one PowerShell process and reads back JSON.

    Holds no tests; test_release_update_policy.py shares it."""

    @classmethod
    def setUpClass(cls):
        cls.shell = find_shell()
        if not cls.shell:
            raise unittest.SkipTest("a PowerShell runtime is required")

    def run_helpers(self, body):
        script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
trap {{ [Console]::Error.WriteLine($_.Exception.Message + "`n" + $_.ScriptStackTrace); exit 1 }}
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
. {ps_literal(HELPERS)}
{body}
"""
        # errors="replace": a refusal is written by the shell itself, in the console code
        # page (GBK on a Chinese Windows), and a decoding failure would hide the message
        # this assertion is supposed to show.
        completed = subprocess.run(
            [self.shell, "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
        self.assertEqual(0, completed.returncode, completed.stderr)
        return json.loads(completed.stdout)

    def make_repository(self, directory):
        repository = Path(directory) / "repo"
        repository.mkdir()
        for arguments in (["init", "-q"], ["commit", "-q", "--allow-empty", "-m", "initial"]):
            subprocess.run(
                ["git", "-c", "user.name=package test", "-c",
                 "user.email=package-test@example.invalid", "-c", "commit.gpgsign=false",
                 *arguments], cwd=repository, check=True, capture_output=True)
        return repository


class PackageVersionHelperTests(PackageHelperTestCase):
    """Version, CHANGELOG, tag, ledger and source-tree helpers."""

    # ------------------------------------------------------------------ props

    def write_props(self, directory, prefix, suffix):
        element = f"    <VersionSuffix>{suffix}</VersionSuffix>\n" if suffix is not None else ""
        path = Path(directory) / "Directory.Build.props"
        path.write_text(
            "<Project>\n  <PropertyGroup>\n"
            f"    <VersionPrefix>{prefix}</VersionPrefix>\n{element}"
            "  </PropertyGroup>\n</Project>\n",
            encoding="utf-8")
        return path

    def read_props(self, prefix, suffix):
        with tempfile.TemporaryDirectory(prefix="mr props ") as directory:
            path = self.write_props(directory, prefix, suffix)
            return self.run_helpers(
                f"Read-ProductVersion -PropsPath {ps_literal(path)} | ConvertTo-Json -Compress")

    def test_an_empty_suffix_is_a_release(self):
        for suffix in (None, "", "   "):
            with self.subTest(suffix=suffix):
                version = self.read_props("1.4.0", suffix)
                self.assertEqual("1.4.0", version["Full"])
                self.assertEqual("1.4.0", version["Prefix"])
                self.assertEqual("", version["Suffix"])
                self.assertFalse(version["Prerelease"])

    def test_a_suffix_makes_a_prerelease(self):
        version = self.read_props("1.4.0", "beta.1")
        self.assertEqual("1.4.0-beta.1", version["Full"])
        self.assertEqual("1.4.0", version["Prefix"])
        self.assertEqual("beta.1", version["Suffix"])
        self.assertTrue(version["Prerelease"])

    def test_a_malformed_version_is_refused(self):
        with tempfile.TemporaryDirectory(prefix="mr props ") as directory:
            for prefix, suffix in (("1.4", None), ("1.4.0.1", None), ("v1.4.0", None),
                                   ("1.4.0", "beta 1"), ("1.4.0", "-beta.1")):
                with self.subTest(prefix=prefix, suffix=suffix):
                    path = self.write_props(directory, prefix, suffix)
                    completed = subprocess.run(
                        [self.shell, "-NoProfile", "-NonInteractive", "-Command",
                         f". {ps_literal(HELPERS)}; "
                         f"Read-ProductVersion -PropsPath {ps_literal(path)}"],
                        capture_output=True, text=True, encoding="utf-8",
                        errors="replace", timeout=120)
                    self.assertNotEqual(0, completed.returncode, completed.stdout)

    # ------------------------------------------------------ version shapes

    def test_the_numeric_part_is_what_a_version_resource_can_hold(self):
        observed = self.run_helpers(
            "@('1.4.0', '1.4.0-beta.1', '1.4.0.0', ' 1.4.0.0 ', '1.4.0-beta.1+2f3a', 'x', '') |"
            " ForEach-Object { Get-NormalizedVersion $_ } | ConvertTo-Json -Compress")
        self.assertEqual(["1.4.0", "1.4.0", "1.4.0", "1.4.0", "1.4.0", None, None], observed)

    def test_the_full_version_keeps_its_prerelease_label_only(self):
        observed = self.run_helpers(
            "@('1.4.0', '1.4.0-beta.1', '1.4.0-beta.1+2f3a4b5', ' 1.4.0-beta.10 ',"
            " '1.4.0.0', '1.4', 'beta.1', '') |"
            " ForEach-Object { Get-FullVersion $_ } | ConvertTo-Json -Compress")
        self.assertEqual(
            ["1.4.0", "1.4.0-beta.1", "1.4.0-beta.1", "1.4.0-beta.10", None, None, None, None],
            observed)

    # ----------------------------------------------------------- changelog

    def changelog(self, directory, heading):
        path = Path(directory) / "CHANGELOG.md"
        path.write_text(
            "# 变更记录 / Changelog\n\n"
            f"## [{heading}]\n\n### 修复\n- something\n\n"
            "## [1.3.1] - 2026-09-19\n\n### 变更\n- older\n",
            encoding="utf-8")
        return path

    def test_the_top_heading_is_read_whatever_it_says(self):
        with tempfile.TemporaryDirectory(prefix="mr changelog ") as directory:
            for heading in ("Unreleased", "1.4.0"):
                path = self.changelog(directory, heading)
                observed = self.run_helpers(
                    f"Get-TopChangelogHeading {ps_literal(path)} | ConvertTo-Json -Compress")
                self.assertEqual(heading, observed)

    def test_a_prerelease_requires_unreleased_on_top(self):
        # A beta is cut from work that is not released yet, so the entries it carries must
        # still be under [Unreleased]; a numbered heading would claim the release happened.
        observed = self.run_helpers(
            "@(@{h='Unreleased';v='1.4.0-beta.1'}, @{h='1.4.0';v='1.4.0-beta.1'},"
            "  @{h='1.4.0';v='1.4.0'}, @{h='Unreleased';v='1.4.0'},"
            "  @{h='1.3.1';v='1.4.0'}, @{h=$null;v='1.4.0'}) |"
            " ForEach-Object { [bool](Test-ChangelogTopIsCorrect -Heading $_.h -Version $_.v) } |"
            " ConvertTo-Json -Compress")
        self.assertEqual([True, False, True, False, False, False], observed)

    def test_the_refusal_names_what_was_expected(self):
        observed = self.run_helpers(
            "@((Get-ChangelogTopRefusal -Heading '1.4.0' -Version '1.4.0-beta.1'),"
            "  (Get-ChangelogTopRefusal -Heading 'Unreleased' -Version '1.4.0')) |"
            " ConvertTo-Json -Compress")
        self.assertIn("Unreleased", observed[0])
        self.assertIn("1.4.0", observed[1])

    # ------------------------------------------------- released sections

    RELEASED = (
        "# 变更记录 / Changelog\n\n"
        "## [1.5.0] - 2026-10-03\n\n### 修复\n- 新条目\n\n"
        "## [1.4.0] - 2026-09-21\n\n### 新增\n- 备注图片\n- 自动更新检查\n\n"
        "## [1.3.1] - 2026-09-19\n\n### 变更\n- older\n"
    )

    def released_change(self, tagged, working, version="1.4.0"):
        # The texts travel through files so CR and LF reach PowerShell byte for byte: the
        # tagged blob arrives LF-only from git, the working copy is CRLF.
        with tempfile.TemporaryDirectory(prefix="mr changelog ") as directory:
            tagged_path = Path(directory) / "tagged.md"
            working_path = Path(directory) / "working.md"
            tagged_path.write_bytes(tagged.encode("utf-8"))
            working_path.write_bytes(working.encode("utf-8"))
            return self.run_helpers(
                f"$tagged = [IO.File]::ReadAllText({ps_literal(tagged_path)}, [Text.Encoding]::UTF8)\n"
                f"$working = [IO.File]::ReadAllText({ps_literal(working_path)}, [Text.Encoding]::UTF8)\n"
                f"ConvertTo-Json -Compress -InputObject (Get-ReleasedChangelogSectionChange "
                f"-Tagged $tagged -Working $working -Version {ps_literal(version)})")

    def test_an_unchanged_released_section_passes_across_line_endings(self):
        working = self.RELEASED.replace("\n", "\r\n")
        self.assertIsNone(self.released_change(self.RELEASED, working))
        # PowerShell splits git's output on a lone CR as well; a lone CR in the working copy
        # must therefore read the same as a line break.
        self.assertIsNone(self.released_change(
            self.RELEASED, working.replace("- 备注图片\r\n", "- 备注图片\r")))

    def test_a_changed_released_body_is_refused(self):
        working = self.RELEASED.replace("- 自动更新检查", "- 自动更新检查（补写）")
        self.assertIsNotNone(self.released_change(self.RELEASED, working))

    def test_a_changed_released_heading_is_refused(self):
        working = self.RELEASED.replace("## [1.4.0] - 2026-09-21", "## [1.4.0] - 2026-09-22")
        self.assertIsNotNone(self.released_change(self.RELEASED, working))

    def test_a_deleted_or_renamed_released_section_is_refused(self):
        start = self.RELEASED.index("## [1.4.0]")
        end = self.RELEASED.index("## [1.3.1]")
        for working in (self.RELEASED[:start] + self.RELEASED[end:],
                        self.RELEASED.replace("## [1.4.0]", "## [1.4.1]")):
            with self.subTest(working=working[start:start + 30]):
                self.assertIsNotNone(self.released_change(self.RELEASED, working))

    def test_a_tag_without_that_section_has_nothing_to_protect(self):
        start = self.RELEASED.index("## [1.4.0]")
        end = self.RELEASED.index("## [1.3.1]")
        tagged = self.RELEASED[:start] + self.RELEASED[end:]
        self.assertIsNone(self.released_change(tagged, self.RELEASED))

    def test_formal_and_prerelease_tags_both_protect_their_section(self):
        # N2-3 (audit 2026-11-20): a beta is published as its own section, so its tag protects it too.
        observed = self.run_helpers(
            "@('v1.9.0', 'v1.9.1-beta.1', ' v1.9.1-beta.10 ', '1.9.0', 'v1.9', 'v1.9.0-', 'v1.9.0.1', 'x', '') |"
            " ForEach-Object { Get-ReleasedChangelogTagVersion $_ } | ConvertTo-Json -Compress")
        self.assertEqual(["1.9.0", "1.9.1-beta.1", "1.9.1-beta.10", None, None, None, None, None, None], observed)

    PUBLISHED_BETA = (
        "# 变更记录 / Changelog\n\n"
        "## [Unreleased]\n\n"
        "## [1.4.0-beta.1] - 2026-09-15\n\n### 新增\n- 备注图片\n\n"
        "## [1.3.1] - 2026-09-19\n\n### 变更\n- older\n"
    )

    def test_a_published_beta_section_changed_after_its_tag_is_refused(self):
        working = self.PUBLISHED_BETA.replace("\n", "\r\n")
        self.assertIsNone(self.released_change(self.PUBLISHED_BETA, working, version="1.4.0-beta.1"))
        changed = working.replace("- 备注图片", "- 备注图片（补写）")
        self.assertIsNotNone(self.released_change(self.PUBLISHED_BETA, changed, version="1.4.0-beta.1"))
        # Entries added above it, under [Unreleased] or a later beta's section, change nothing.
        added = working.replace("## [Unreleased]\r\n", "## [Unreleased]\r\n\r\n## [1.4.0-beta.2] - 2026-09-20\r\n\r\n- 新条目\r\n")
        self.assertIsNone(self.released_change(self.PUBLISHED_BETA, added, version="1.4.0-beta.1"))

    # ------------------------------------------- an unsuffixed (formal) version

    @staticmethod
    def release_state(subject, changes=True, earlier=None, problem=None):
        """A Get-ReleaseCommitState result as a PowerShell literal; None is $null."""
        def literal(value):
            return "$null" if value is None else ps_literal(value)
        return (f"@{{Subject={literal(subject)}; ChangesSection=${str(changes).lower()};"
                f" EarlierCommit={literal(earlier)}; Problem={literal(problem)}}}")

    def source_refusals(self, function, rows):
        """[string] refusals of Get-UnsuffixedVersionRefusal or Get-PrereleaseSourceRefusal, one per row."""
        cases = ",".join(f"@{{v={ps_literal(version)}; s=${str(skip).lower()}; r={state or '$null'}}}"
                         for version, skip, state in rows)
        return self.run_helpers(
            f"ConvertTo-Json -Compress -InputObject @(@({cases}) | ForEach-Object {{ [string]"
            f"({function} -Version $_.v -SkipVerify:($_.s) -ReleaseCommit $_.r) }})")

    def test_an_unsuffixed_version_is_packaged_only_from_its_release_commit_with_verification(self):
        # M-2 (audit 2026-11-20): seven local test installers built with -SkipVerify spent the number 1.9.1.
        state = self.release_state
        rows = [("1.4.0", False, state("chore(release): 1.4.0")),
                ("1.4.0", True, state("chore(release): 1.4.0")),
                ("1.4.0", False, state("feat(desktop): include feedback in the 1.4.0 test build")),
                ("1.4.0", False, None),
                ("1.4.0", False, state("chore(release): 1.4.0-beta.1")),
                ("1.4.0", False, state("Chore(Release): 1.4.0")),
                # M-1 (audit 2026-12-06): the subject alone is not the release commit.
                ("1.4.0", False, state("chore(release): 1.4.0", changes=False)),
                ("1.4.0", False, state("chore(release): 1.4.0", earlier="e" * 40)),
                ("1.4.0", False, state(None, problem="找不到 git")),
                ("1.4.0-beta.1", True, state("wip")),
                ("1.4.0-beta.1", False, None)]
        observed = self.source_refusals("Get-UnsuffixedVersionRefusal", rows)
        self.assertEqual([False, True, True, True, True, True, True, False, True, False, False],
                         [bool(message) for message in observed])

    def test_the_unsuffixed_refusal_names_the_release_commit_and_the_override(self):
        observed = self.run_helpers(
            f"@((Get-UnsuffixedVersionRefusal -Version '1.4.0' -ReleaseCommit {self.release_state('fix: something')}),"
            "  (Get-UnsuffixedVersionRefusal -Version '1.4.0' -SkipVerify"
            f" -ReleaseCommit {self.release_state('chore(release): 1.4.0')})) |"
            " ConvertTo-Json -Compress")
        self.assertIn("chore(release): 1.4.0", observed[0])
        self.assertIn("fix: something", observed[0])
        self.assertIn("-SkipVerify", observed[1])
        for message in observed:
            self.assertIn("-AllowUnsuffixedVersion", message)
            self.assertIn("VersionSuffix", message)

    # --------------------------------------- a published number is never reissued

    def test_a_version_whose_tag_points_elsewhere_is_refused(self):
        # M-2 (audit 2026-11-26): 1.10.0-beta.2 and 1.9.1 were each issued twice with other trees.
        head = "a" * 40
        other = "b" * 40
        observed = self.run_helpers(
            f"@(@{{t=$null; h='{head}'; p=$null}},"
            f"  @{{t='{head}'; h='{head}'; p=$null}},"
            f"  @{{t='{other}'; h='{head}'; p=$null}},"
            f"  @{{t=$null; h=$null; p='找不到 git'}}) |"
            " ForEach-Object { [bool](Get-ReusedVersionRefusal -Version '1.4.0-beta.2'"
            " -TagCommit $_.t -HeadCommit $_.h -Problem $_.p) } | ConvertTo-Json -Compress")
        self.assertEqual([False, False, True, True], observed)
        message = self.run_helpers(
            f"ConvertTo-Json -Compress -InputObject (Get-ReusedVersionRefusal -Version '1.4.0-beta.2'"
            f" -TagCommit '{other}' -HeadCommit '{head}')")
        self.assertIn("v1.4.0-beta.2", message)
        self.assertIn(other[:12], message)
        self.assertIn("-AllowReusedVersion", message)

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_the_version_tag_state_reads_the_tag_and_head_commits(self):
        with tempfile.TemporaryDirectory(prefix="mr source ") as directory:
            repository = self.make_repository(directory)

            def state(version):
                return self.run_helpers(
                    f"Get-VersionTagState -RepoRoot {ps_literal(repository)} -Version {ps_literal(version)}"
                    " | ConvertTo-Json -Compress")

            untagged = state("1.4.0-beta.2")
            self.assertEqual("v1.4.0-beta.2", untagged["Tag"])
            self.assertIsNone(untagged["TagCommit"])
            self.assertRegex(untagged["HeadCommit"], r"^[0-9a-f]{40}$")
            self.assertIsNone(untagged["Problem"])

            git_config = ["git", "-c", "user.name=package test", "-c",
                          "user.email=package-test@example.invalid", "-c", "commit.gpgsign=false",
                          "-c", "tag.gpgsign=false"]
            subprocess.run([*git_config, "tag", "-a", "-m", "beta", "v1.4.0-beta.2"],
                           cwd=repository, check=True, capture_output=True)
            tagged = state("1.4.0-beta.2")
            self.assertEqual(tagged["HeadCommit"], tagged["TagCommit"])

            subprocess.run([*git_config, "commit", "-q", "--allow-empty", "-m", "rebuilt"],
                           cwd=repository, check=True, capture_output=True)
            moved = state("1.4.0-beta.2")
            self.assertEqual(tagged["TagCommit"], moved["TagCommit"])
            self.assertNotEqual(moved["TagCommit"], moved["HeadCommit"])
            # A tag whose name only starts like this version is another version.
            self.assertIsNone(state("1.4.0-beta")["TagCommit"])

    # ----------------------- the ledger of spent numbers (M-1 and M-3, audit 2026-12-02)

    LEDGER = (
        "# comment\r\n\r\n"
        "1.4.0 " + "c" * 40 + "\r\n"
        "1.4.1-beta.1 cccccccccccc\r\n"
        "1.4.1-beta.2 " + "d" * 40 + "+dirty\r\n"
        "  0.9.0   unknown  \r\n"
    )

    def read_ledger(self, text):
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            path = Path(directory) / "released-versions.txt"
            if text is not None:
                path.write_bytes(text.encode("utf-8"))
            return self.run_helpers(
                f"Read-ReleasedVersionLedger -Path {ps_literal(path)} | ConvertTo-Json -Compress")

    def test_the_ledger_reads_one_commit_per_version_and_fails_closed(self):
        ledger = self.read_ledger(self.LEDGER)
        self.assertIsNone(ledger["Problem"])
        self.assertEqual({"1.4.0": "c" * 40, "1.4.1-beta.1": "cccccccccccc",
                          "1.4.1-beta.2": "d" * 40 + "+dirty", "0.9.0": "unknown"}, ledger["Entries"])
        for text in (None, self.LEDGER + "1.4.0 " + "e" * 40 + "\r\n", "v1.4.0 " + "c" * 40,
                     "1.4.0", "1.4.0 HEAD", "1.4.0 " + "c" * 40 + " extra", "1.4.0 abc"):
            with self.subTest(text=text):
                self.assertTrue(self.read_ledger(text)["Problem"])

    def ledger_refusals(self, rows, text=None):
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            path = Path(directory) / "released-versions.txt"
            path.write_bytes((self.LEDGER if text is None else text).encode("utf-8"))
            cases = ",".join(
                f"@{{v={ps_literal(v)}; h={ps_literal(h) if h else '$null'}; d=${str(d).lower()};"
                f" p={ps_literal(p) if p else '$null'}}}" for v, h, d, p in rows)
            return self.run_helpers(
                f"$ledger = Read-ReleasedVersionLedger -Path {ps_literal(path)}\n"
                f"ConvertTo-Json -Compress -InputObject @(@({cases}) | ForEach-Object {{ [string]"
                "(Get-LedgerReuseRefusal -Version $_.v -Ledger $ledger -HeadCommit $_.h -Dirty $_.d -Problem $_.p) })")

    def test_a_listed_version_is_packaged_again_only_from_its_recorded_clean_commit(self):
        # M-1: a -SkipVerify package of a dirty tree spends its number although no tag records it.
        same, other = "c" * 40, "a" * 40
        rows = [("1.5.0", other, False, None),            # not listed
                ("1.4.0", same, False, None),             # its own commit, clean
                ("1.4.1-beta.1", same, False, None),      # a short recorded commit
                ("1.4.0", other, False, None),            # another commit
                ("1.4.0", same, True, None),              # its commit, but a dirty tree
                ("1.4.1-beta.2", "d" * 40, False, None),  # spent by a dirty tree: never again
                ("0.9.0", same, False, None),             # commit unknown: never again
                ("1.4.0", None, False, "找不到 git")]      # HEAD unknown
        observed = self.ledger_refusals(rows)
        self.assertEqual([False, False, False, True, True, True, True, True], [bool(m) for m in observed])
        for message in observed[3:]:
            self.assertIn("-AllowReusedVersion", message)
        self.assertIn("released-versions.txt", observed[3])
        broken = self.ledger_refusals([("1.5.0", other, False, None)], text="1.5.0 nonsense\r\n")
        self.assertIn("-AllowReusedVersion", broken[0])

    def test_a_ledger_commit_renamed_by_the_history_rewrite_is_matched_through_the_map(self):
        # M-3 and P-2 (audit 2026-12-06): the 2026-12-04 rewrite gave every commit a new id with the same
        # tree. The ledger still names the old ids, so packaging v1.10.1-beta.2 again at its own tag was
        # refused as "another commit".
        old, new, old2, new2, other = "a" * 40, "b" * 40, "c" * 40, "d" * 40, "e" * 40
        with tempfile.TemporaryDirectory(prefix="mr rewrite ") as directory:
            ledger = Path(directory) / "released-versions.txt"
            ledger.write_bytes(f"1.4.0 {old}\r\n1.4.1 {old2[:12]}\r\n".encode("ascii"))
            maps = {"map": f"# renamed\r\n{old} {new}\r\n{old2} {new2}\r\n", "broken": f"{old} {new[:12]}\r\n"}
            for name, text in maps.items():
                (Path(directory) / f"{name}.txt").write_bytes(text.encode("ascii"))
            rows = [("map", "1.4.0", new), ("map", "1.4.0", old), ("map", "1.4.0", other), ("map", "1.4.1", new2),
                    ("missing", "1.4.0", new), ("broken", "1.4.0", new)]
            cases = ",".join(f"@{{m={ps_literal(Path(directory) / (m + '.txt'))}; v={ps_literal(v)}; h={ps_literal(h)}}}"
                             for m, v, h in rows)
            observed = self.run_helpers(
                f"$ledger = Read-ReleasedVersionLedger -Path {ps_literal(ledger)}\n"
                f"ConvertTo-Json -Compress -InputObject @(@({cases}) | ForEach-Object {{ [string]"
                "(Get-LedgerReuseRefusal -Version $_.v -Ledger $ledger -HeadCommit $_.h"
                " -Rewritten (Read-RewrittenCommitMap -Path $_.m)) })")
        self.assertEqual(["", "", True, "", True, True], [m if not m else True for m in observed])
        for message in observed[4:]:
            self.assertIn("对照表", message)

    def test_the_committed_rewrite_map_names_every_commit_the_ledger_recorded_before_the_rewrite(self):
        # P-2 (audit 2026-12-06): 60 of the 61 ledger commits and the source_commit of the formal 1.10.0
        # package are pre-rewrite ids; each must resolve to the commit that now holds its tree.
        text = (REPO / "scripts" / "rewritten-commits.txt").read_text(encoding="ascii")
        pairs = [line.split() for line in text.splitlines() if line.strip() and not line.startswith("#")]
        self.assertEqual(424, len(pairs))
        old, new = {pair[0] for pair in pairs}, {pair[1] for pair in pairs}
        self.assertEqual((424, 424), (len(old), len(new)), "one new commit per old commit")
        self.assertFalse(old & new, "no commit is both renamed and a rename")
        observed = self.run_helpers(
            f"$map = Read-RewrittenCommitMap -Path {ps_literal(REPO / 'scripts' / 'rewritten-commits.txt')}\n"
            f"$ledger = Read-ReleasedVersionLedger -Path {ps_literal(REPO / 'scripts' / 'released-versions.txt')}\n"
            f"$frozen = Read-ReleasedChangelogFingerprints -Path {ps_literal(REPO / 'scripts' / 'released-changelog-sections.txt')}\n"
            "[ordered]@{ problem = $map.Problem; formal = (Resolve-RewrittenCommit -Commit 'a30feacc' -Map $map);"
            " unresolved = @(foreach ($version in $frozen.Entries.Keys) {"
            "   $recorded = [string]$ledger.Entries[$version];"
            "   if ($recorded -match '^[0-9a-f]{7,40}$' -and -not (Resolve-RewrittenCommit -Commit $recorded -Map $map)) { $version } }) }"
            " | ConvertTo-Json -Compress")
        self.assertIsNone(observed["problem"])
        # Tag v1.10.0 and origin/main name 3d46bd12; the published package names a30feacc (same tree e054eb26).
        self.assertEqual("3d46bd12e227abb65c18d7dfcf6ed92d21eb4d3e", observed["formal"])
        self.assertEqual([], observed["unresolved"])

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_committed_ledger_line_may_not_vanish_from_the_working_copy(self):
        # M-1 (audit 2026-12-06): the line the verified 1.10.1-beta.3 package of 1cbf77ea wrote was gone
        # before the second package of that number, and nothing noticed: changes to the ledger alone do
        # not make the tree dirty.
        committed = "# spent\r\n1.4.0 " + "c" * 40 + "\r\n1.4.1-beta.1 " + "d" * 40 + "\r\n"
        variants = [committed,                                                    # unchanged
                    committed + "1.4.2 " + "e" * 40 + "\r\n",                     # a line appended
                    committed.replace("# spent", "# spent numbers"),              # a comment edited
                    committed.replace("\r\n", "\n"),                              # line endings
                    committed.replace("1.4.1-beta.1 " + "d" * 40 + "\r\n", ""),   # a line deleted
                    committed.replace("d" * 40, "e" * 40)]                        # a line changed
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository = self.make_repository(directory)
            ledger = repository / "scripts" / "released-versions.txt"
            ledger.parent.mkdir()

            def refusals(texts, path_only=None):
                path = f"$env:PATH = {ps_literal(path_only)}\n" if path_only is not None else ""
                return self.run_helpers(
                    f"$texts = ConvertFrom-Json {ps_literal(json.dumps(texts))}\n"
                    f"$path = {ps_literal(ledger)}\n"
                    "$results = foreach ($text in $texts) {\n"
                    "  [IO.File]::WriteAllText($path, $text, (New-Object Text.UTF8Encoding $false))\n"
                    + path +
                    f"  [string](Get-LedgerRemovalRefusal -Ledger (Read-ReleasedVersionLedger -Path $path)"
                    f" -Committed (Read-CommittedReleasedVersionLedger -RepoRoot {ps_literal(repository)})) }}\n"
                    "ConvertTo-Json -Compress -InputObject @($results)")

            # HEAD holds no ledger yet: there is no committed line to keep.
            self.assertEqual([""], refusals([variants[4]]))
            ledger.write_bytes(committed.encode("ascii"))
            subprocess.run(["git", "add", "scripts/released-versions.txt"], cwd=repository, check=True)
            subprocess.run(["git", "-c", "user.name=package test", "-c", "user.email=package-test@example.invalid",
                            "-c", "commit.gpgsign=false", "commit", "-q", "-m", "ledger"],
                           cwd=repository, check=True, capture_output=True)
            observed = refusals(variants)
            self.assertEqual(["", "", "", "", True, True], [m if not m else True for m in observed])
            for message in observed[4:]:
                self.assertIn("1.4.1-beta.1", message)
                self.assertIn("-AllowReusedVersion", message)
            empty = Path(directory) / "no-git"
            empty.mkdir()
            self.assertIn("HEAD:scripts/released-versions.txt", refusals([committed], path_only=empty)[0])

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_public_release_is_also_recorded_where_a_lost_ledger_line_cannot_erase_it(self):
        # RV-T1 (audit 2026-12-06): the line a verified package appends to scripts/released-versions.txt
        # protects nothing until it is committed. Lost by a checkout, stash or reset, it let the release
        # commit be amended and the same number packaged again from other content. The clone's git
        # directory keeps a second record, shared by its worktrees; the path here is not ASCII, like the
        # repository's own.
        with tempfile.TemporaryDirectory(prefix="mr 本机记录 ") as directory:
            repository = self.make_repository(directory)
            head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=repository, check=True,
                                  capture_output=True, text=True).stdout.strip()
            worktree = Path(directory) / "工作树"
            subprocess.run(["git", "worktree", "add", "-q", "--detach", str(worktree)], cwd=repository,
                           check=True, capture_output=True)
            working = Path(directory) / "released-versions.txt"
            working.write_bytes(b"# spent\r\n")
            other = "a" * 40
            refusal = "[string](Get-LedgerReuseRefusal -Version '1.4.1-beta.1' -Ledger $local -HeadCommit '{0}'{1})"
            observed = self.run_helpers(
                f"$repo = {ps_literal(repository)}; $tree = {ps_literal(worktree)}\n"
                "$before = Read-LocalReleasedVersionLedger -RepoRoot $repo\n"
                f"$added = @([string](Add-LocalReleasedVersionLedgerEntry -RepoRoot $tree -Version '1.4.1-beta.1' -Commit '{head}'),"
                f" [string](Add-LocalReleasedVersionLedgerEntry -RepoRoot $repo -Version '1.4.1-beta.1' -Commit '{head}'),"
                f" [string](Add-LocalReleasedVersionLedgerEntry -RepoRoot $repo -Version '1.4.1-beta.1' -Commit '{other}'))\n"
                "$local = Read-LocalReleasedVersionLedger -RepoRoot $repo\n"
                f"$working = Read-ReleasedVersionLedger -Path {ps_literal(working)}\n"
                "[ordered]@{ before = $before; added = $added; local = $local;"
                " fromTree = (Read-LocalReleasedVersionLedger -RepoRoot $tree).Path;"
                f" same = {refusal.format(head, '')}; amended = {refusal.format(other, '')};"
                f" dirty = {refusal.format(head, ' -Dirty $true')};"
                " missing = @(Get-LocalLedgerLinesMissingFromWorkingLedger -Local $local -Ledger $working) }"
                " | ConvertTo-Json -Compress -Depth 4")
            self.assertIsNone(observed["before"]["Problem"], "no record yet is not an error")
            self.assertEqual({}, observed["before"]["Entries"])
            record = Path(observed["local"]["Path"])
            self.assertTrue(os.path.samefile(repository / ".git" / "mentor-recorder-released-versions.txt", record))
            self.assertTrue(os.path.samefile(record, observed["fromTree"]), "worktrees share one record")
            self.assertEqual(["", "", True], [m if not m else True for m in observed["added"]])
            self.assertIsNone(observed["local"]["Problem"])
            self.assertEqual({"1.4.1-beta.1": head}, observed["local"]["Entries"])
            self.assertEqual("", observed["same"])
            for key in ("amended", "dirty"):
                self.assertIn("-AllowReusedVersion", observed[key])
            self.assertIn("mentor-recorder-released-versions.txt", observed["amended"])
            self.assertEqual([f"1.4.1-beta.1 {head}"], observed["missing"])
            text = record.read_bytes()
            self.assertTrue(text.startswith(b"# Mentor Recorder"))
            self.assertTrue(text.endswith(f"1.4.1-beta.1 {head}\r\n".encode("ascii")))
            status = subprocess.run(["git", "status", "--porcelain"], cwd=repository, check=True,
                                    capture_output=True, text=True).stdout
            self.assertEqual("", status, "the record is not part of the working tree")

            # Fails closed: git missing, or a line that is not "<version> <commit>".
            empty = Path(directory) / "no-git"
            empty.mkdir()
            failing = self.run_helpers(
                f"$env:PATH = {ps_literal(empty)}\n"
                f"$local = Read-LocalReleasedVersionLedger -RepoRoot {ps_literal(repository)}\n"
                f"[ordered]@{{ problem = $local.Problem; refusal = {refusal.format(head, '')};"
                f" add = [string](Add-LocalReleasedVersionLedgerEntry -RepoRoot {ps_literal(repository)}"
                f" -Version '1.5.0' -Commit '{head}') }} | ConvertTo-Json -Compress")
            self.assertTrue(failing["problem"])
            self.assertIn("-AllowReusedVersion", failing["refusal"])
            self.assertTrue(failing["add"])
            record.write_bytes(text + b"1.5.0 nonsense\r\n")
            broken = self.run_helpers(
                f"$local = Read-LocalReleasedVersionLedger -RepoRoot {ps_literal(repository)}\n"
                f"[ordered]@{{ problem = $local.Problem; refusal = {refusal.format(head, '')} }} | ConvertTo-Json -Compress")
            self.assertTrue(broken["problem"])
            self.assertIn("-AllowReusedVersion", broken["refusal"])

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_the_committed_ledger_lists_every_number_the_committed_changelog_dates(self):
        # M-1 (audit 2026-12-06): this read the working copy, where a line that was never committed passes.
        def committed(path):
            return subprocess.run(["git", "-C", str(REPO), "show", f"HEAD:{path}"], check=True,
                                  capture_output=True).stdout.decode("utf-8")

        ledger = self.read_ledger(committed("scripts/released-versions.txt"))
        self.assertIsNone(ledger["Problem"])
        entries = ledger["Entries"]
        # The version in the source tree may be dated in CHANGELOG.md before anyone receives a package.
        props = committed("Directory.Build.props")
        prefix = re.search(r"<VersionPrefix>([^<]+)</VersionPrefix>", props).group(1)
        suffix = re.search(r"<VersionSuffix>([^<]*)</VersionSuffix>", props).group(1)
        current = f"{prefix}-{suffix}" if suffix else prefix
        changelog = committed("CHANGELOG.md")
        dated = re.findall(r"(?m)^## \[(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)\] - \d{4}-\d{2}-\d{2}", changelog)
        for version in dated:
            if version == current:
                continue
            with self.subTest(version=version):
                self.assertIn(version, entries)

    def test_a_prerelease_is_verified_only_on_its_release_commit_and_skip_verify_is_free(self):
        state = self.release_state
        rows = [("1.4.0-beta.2", False, state("chore(release): 1.4.0-beta.2")),
                ("1.4.0-beta.2", False, state("Expand recorder workflows")),
                ("1.4.0-beta.2", False, state("chore(release): 1.4.0-beta.1")),
                ("1.4.0-beta.2", False, None),
                # Empty commits still fail. Earlier candidates alone do not establish publication.
                ("1.4.0-beta.2", False, state("chore(release): 1.4.0-beta.2", changes=False)),
                ("1.4.0-beta.2", False, state("chore(release): 1.4.0-beta.2", earlier="e" * 40)),
                ("1.4.0-beta.2", True, state("wip")),
                ("1.4.0", False, state("wip"))]
        observed = self.source_refusals("Get-PrereleaseSourceRefusal", rows)
        self.assertEqual([False, True, True, True, True, False, False, False], [bool(m) for m in observed])
        self.assertIn("chore(release): 1.4.0-beta.2", observed[1])
        self.assertIn("Expand recorder workflows", observed[1])
        self.assertIn("-SkipVerify", observed[1])
        self.assertIn("## [1.4.0-beta.2]", observed[4])
        self.assertEqual("", observed[5])

    def release_commit(self, repository, version="1.4.0-beta.1", path_only=None):
        path = f"$env:PATH = {ps_literal(path_only)}\n" if path_only is not None else ""
        return self.run_helpers(
            path + f"$state = Get-ReleaseCommitState -RepoRoot {ps_literal(repository)} -Version {ps_literal(version)}\n"
            f"[ordered]@{{ state = $state; refusal = [string](Get-PrereleaseSourceRefusal"
            f" -Version {ps_literal(version)} -ReleaseCommit $state) }} | ConvertTo-Json -Compress -Depth 4")

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_recut_requires_a_changed_section_even_with_an_earlier_candidate(self):
        # M-1 (audit 2026-12-06): after a CI fix, an empty "chore(release): 1.10.1-beta.3" passed for the
        # release commit, although the release commit that wrote the section (and had a verified package)
        # sat below it.
        with tempfile.TemporaryDirectory(prefix="mr release ") as directory:
            repository = Path(directory) / "repo"
            repository.mkdir()

            def git(*arguments):
                return subprocess.run(["git", "-c", "user.name=package test", "-c",
                                       "user.email=package-test@example.invalid", "-c", "commit.gpgsign=false",
                                       *arguments], cwd=repository, check=True, capture_output=True,
                                      text=True).stdout.strip()

            git("init", "-q")
            changelog = repository / "CHANGELOG.md"
            section = "# 变更记录\n\n## [Unreleased]\n\n## [1.4.0-beta.1] - 2026-12-05\n\n### 修复\n- 新条目\n"
            changelog.write_text(section, encoding="utf-8")
            git("add", "CHANGELOG.md")
            git("commit", "-q", "-m", "chore(release): 1.4.0-beta.1")
            released = git("rev-parse", "HEAD")
            first = self.release_commit(repository)
            self.assertEqual({"Subject": "chore(release): 1.4.0-beta.1", "ChangesSection": True,
                              "EarlierCommit": None, "Problem": None}, first["state"])
            self.assertEqual("", first["refusal"])

            git("commit", "-q", "--allow-empty", "-m", "ci: give verification enough time")
            self.assertIn("ci: give verification enough time", self.release_commit(repository)["refusal"])

            git("commit", "-q", "--allow-empty", "-m", "chore(release): 1.4.0-beta.1")
            empty = self.release_commit(repository)
            self.assertFalse(empty["state"]["ChangesSection"])
            self.assertEqual(released, empty["state"]["EarlierCommit"])
            self.assertIn("## [1.4.0-beta.1]", empty["refusal"])

            changelog.write_text(section.replace("2026-12-05", "2026-12-06"), encoding="utf-8")
            git("commit", "-q", "-am", "chore(release): 1.4.0-beta.1")
            recut = self.release_commit(repository)
            self.assertTrue(recut["state"]["ChangesSection"])
            self.assertEqual(released, recut["state"]["EarlierCommit"])
            self.assertEqual("", recut["refusal"])

            empty_path = Path(directory) / "no-git"
            empty_path.mkdir()
            missing = self.release_commit(repository, path_only=empty_path)
            self.assertTrue(missing["state"]["Problem"])
            self.assertIn("chore(release): 1.4.0-beta.1", missing["refusal"])

    def test_only_public_release_with_matching_remote_tag_can_be_recorded(self):
        with tempfile.TemporaryDirectory(prefix="mr public ") as directory:
            root = self.make_repository(directory)
            scripts = root / "scripts"
            scripts.mkdir()
            register = scripts / "record-published-version.ps1"
            for path in (HELPERS, HELPERS.parent / register.name):
                shutil.copy2(path, scripts)
            ledger = scripts / "released-versions.txt"
            ledger.write_text("# public\n", encoding="ascii")
            (root / "Directory.Build.props").write_text(
                "<Project><PropertyGroup><VersionPrefix>1.2.3</VersionPrefix>"
                "<VersionSuffix>beta.1</VersionSuffix></PropertyGroup></Project>", encoding="ascii")
            results = self.run_helpers(f"""
$root = {ps_literal(root)}
$sha = git -C $root rev-parse HEAD
function Invoke-RestMethod($Uri) {{
    $base = 'https://api.github.com/repos/Harendotes-Tang/MentorRouletteRecorder'
    if ($Uri -ceq "$base/releases/tags/v1.2.3-beta.1") {{
        return @{{tag_name='v1.2.3-beta.1';draft=($case -eq 'draft');prerelease=$true;published_at='2026-01-01'}}
    }}
    if ($Uri -ceq "$base/git/tags/$sha" -and $case -eq 'annotated') {{
        return @{{object=@{{type='commit';sha=$sha}}}}
    }}
    if ($Uri -cne "$base/git/ref/tags/v1.2.3-beta.1") {{ throw 'unexpected URL' }}
    if ($case -eq 'missing') {{ throw 'missing tag' }}
    if ($case -eq 'annotated') {{ return @{{object=@{{type='tag';sha=$sha}}}} }}
    return @{{object=@{{type='commit';sha=$(if ($case -eq 'other') {{ 'f'*40 }} else {{ $sha }})}}}}
}}
$results = foreach ($case in 'draft','missing','other','ok','annotated') {{
    $failed = $false
    try {{ & {ps_literal(register)} 6>$null }} catch {{ $failed = $true }}
    $failed
    foreach ($table in (Read-LocalReleasedVersionLedger -RepoRoot $root),
                       (Read-ReleasedVersionLedger -Path {ps_literal(ledger)})) {{
        if ($table.Entries.Count -and $table.Entries['1.2.3-beta.1'] -cne $sha) {{ throw 'wrong binding' }}
        $table.Entries.Count
    }}
}}
ConvertTo-Json -InputObject $results
""")
            self.assertEqual([True, 0, 0] * 3 + [False, 1, 1] * 2, results)

    def test_the_first_earlier_commit_of_the_same_number_is_found_with_no_exemption(self):
        # 1.10.2-beta.1 skipped its two undistributed candidates (d71cf2f9, b490450f) until it shipped
        # from 491b92a1 on 2026-12-16; with the number spent, no commit is exempt any more (review
        # 2026-12-16, section 4.4).
        old = "d71cf2f982f7ae197303b8635bdcac509b8fe7aa"
        stopped = "b490450f09af3a225dc1b95827fda0740358f61e"
        issued = "a" * 40
        other = "1.10.2-beta.2"
        version = "1.10.2-beta.1"
        prior = f"{old}\tchore(release): {version}"
        candidate = f"{stopped}\tchore(release): {version}"
        actual = f"{issued}\tchore(release): {version}"
        different = f"{old}\tchore(release): {other}"
        result = self.run_helpers(f"""
[ordered]@{{
    first = Find-PreviousReleaseCommit -Version '{version}' -History @('{prior}', '{candidate}')
    stopped = Find-PreviousReleaseCommit -Version '{version}' -History @('{candidate}', '{actual}')
    other = Find-PreviousReleaseCommit -Version '{other}' -History @('{different}')
    elsewhere = Find-PreviousReleaseCommit -Version '{other}' -History @('{prior}')
    unrelated = Find-PreviousReleaseCommit -Version '{version}' -History @('{actual}')
}} | ConvertTo-Json -Compress
""")
        self.assertEqual({"first": old, "stopped": stopped, "other": old, "elsewhere": None,
                          "unrelated": issued}, result)
        self.assertNotIn(old, (REPO / "scripts/package-version.ps1").read_text(encoding="utf-8-sig"))

    def test_a_package_appends_its_line_once_keeping_the_line_endings(self):
        commit = "f" * 40
        for initial, newline in (("# spent\r\n1.4.0 " + "c" * 40 + "\r\n", "\r\n"),
                                 ("# spent\n1.4.0 " + "c" * 40, "\n")):
            with self.subTest(newline=repr(newline)), tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
                path = Path(directory) / "released-versions.txt"
                path.write_bytes(initial.encode("utf-8"))
                observed = self.run_helpers(
                    f"$p = {ps_literal(path)}\n"
                    f"@([string](Add-ReleasedVersionLedgerEntry -Path $p -Version '1.4.1-beta.1' -Commit '{commit}'),"
                    f"  [string](Add-ReleasedVersionLedgerEntry -Path $p -Version '1.4.1-beta.1' -Commit '{commit}'),"
                    f"  [string](Add-ReleasedVersionLedgerEntry -Path $p -Version '1.4.0' -Commit '{commit}'),"
                    f"  [string](Add-ReleasedVersionLedgerEntry -Path $p -Version '1.4.2' -Commit $null),"
                    f"  [string](Add-ReleasedVersionLedgerEntry -Path $p -Version '1.4.3' -Commit '{commit}' -Dirty $true))"
                    " | ConvertTo-Json -Compress")
                self.assertEqual(["", "", True, "", ""], [m if not m else True for m in observed])
                expected = initial.rstrip("\r\n") + newline + newline.join(
                    [f"1.4.1-beta.1 {commit}", "1.4.2 unknown", f"1.4.3 {commit}+dirty"]) + newline
                self.assertEqual(expected.encode("utf-8"), path.read_bytes())

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_ledger_section_is_frozen_at_its_packaged_commit_or_where_it_was_first_written(self):
        # M-3: the beta tags vanished locally, so the ledger must name what each section is compared with.
        with tempfile.TemporaryDirectory(prefix="mr source ") as directory:
            repository = self.make_repository(directory)

            def commit(text, message):
                (repository / "CHANGELOG.md").write_text(text, encoding="utf-8")
                for arguments in (["add", "CHANGELOG.md"], ["commit", "-q", "-m", message]):
                    subprocess.run(["git", "-c", "user.name=package test", "-c",
                                    "user.email=package-test@example.invalid", "-c", "commit.gpgsign=false",
                                    *arguments], cwd=repository, check=True, capture_output=True)
                return subprocess.run(["git", "rev-parse", "HEAD"], cwd=repository, check=True,
                                      capture_output=True, text=True).stdout.strip()

            commit("# Changelog\n", "no sections yet")
            first = commit("# Changelog\n\n## [Unreleased]\n\n## [1.4.0-beta.1] - 2026-09-15\n\n- a\n", "beta.1 section")
            second = commit("# Changelog\n\n## [Unreleased]\n\n## [1.4.0-beta.1] - 2026-09-15\n\n- b\n", "edited")

            def base(version, recorded):
                return self.run_helpers(
                    f"Get-LedgerChangelogBaseCommit -RepoRoot {ps_literal(repository)} -Version {ps_literal(version)}"
                    f" -Recorded {ps_literal(recorded)} | ConvertTo-Json -Compress")

            self.assertEqual(second, base("1.4.0-beta.1", second)["Commit"])
            self.assertEqual(second, base("1.4.0-beta.1", second[:12])["Commit"])
            for recorded in (second + "+dirty", "unknown", "e" * 40):
                with self.subTest(recorded=recorded):
                    self.assertEqual(first, base("1.4.0-beta.1", recorded)["Commit"])
            never = base("1.4.0-beta.2", "unknown")
            self.assertIsNone(never["Commit"])
            self.assertIsNone(never["Problem"])

    # ------------------------------------------------- frozen sections (H-1)

    def read_fingerprints(self, text):
        with tempfile.TemporaryDirectory(prefix="mr frozen ") as directory:
            path = Path(directory) / "released-changelog-sections.txt"
            if text is not None:
                path.write_bytes(text.encode("utf-8"))
            return self.run_helpers(
                f"Read-ReleasedChangelogFingerprints -Path {ps_literal(path)} | ConvertTo-Json -Compress")

    def test_the_frozen_section_list_reads_one_fingerprint_per_version_and_fails_closed(self):
        digest = "0123456789abcdef" * 4
        frozen = self.read_fingerprints(f"# frozen\r\n1.4.0 {digest}\r\n\r\n  1.4.0-beta.1   none  \r\n")
        self.assertIsNone(frozen["Problem"])
        self.assertEqual({"1.4.0": digest, "1.4.0-beta.1": "none"}, frozen["Entries"])
        for text in (None, f"1.4.0 {digest}\n1.4.0 none\n", f"1.4.0 {digest[:-1]}\n", f"1.4.0 {digest.upper()}\n",
                     "1.4.0 unknown\n", "1.4.0\n", f"v1.4.0 {digest}\n", f"1.4.0 {digest} extra\n"):
            with self.subTest(text=text):
                self.assertTrue(self.read_fingerprints(text)["Problem"])

    def test_a_section_fingerprint_ignores_line_endings_and_sees_any_edit(self):
        heading = "## [1.4.0] - 2026-09-20"
        text = f"# Changelog\n\n## [Unreleased]\n\n{heading}\n\n### 修复\n\n- 一条  \n\n## [1.3.0] - 2026-09-01\n\n- old\n"
        variants = [text, text.replace("\n", "\r\n"), text.replace("- 一条", "- 改过"),
                    text.replace("2026-09-20", "2026-09-21"), text.replace(heading, "## [1.4.1] - 2026-09-20")]
        observed = self.run_helpers(
            "ConvertTo-Json -Compress -InputObject @(" + ",".join(
                f"(Get-ChangelogSectionFingerprint -Text {ps_literal(variant)} -Version '1.4.0')"
                for variant in variants) + ")")
        expected = hashlib.sha256((heading + "\n### 修复\n\n- 一条").encode("utf-8")).hexdigest()
        self.assertEqual(expected, observed[0])
        self.assertEqual(expected, observed[1])
        self.assertNotIn(expected, observed[2:4])
        self.assertEqual("none", observed[4])
        changes = self.run_helpers(
            "ConvertTo-Json -Compress -InputObject @(" + ",".join(
                f"[string](Get-FrozenChangelogSectionChange -Working {ps_literal(variant)} -Version '1.4.0'"
                f" -Fingerprint {ps_literal(fingerprint)})"
                for variant, fingerprint in ((variants[1], expected), (variants[2], expected),
                                             (variants[4], expected), (variants[2], "none"))) + ")")
        self.assertEqual("", changes[0])
        self.assertIn("1.4.0", changes[1])
        self.assertIn("没有 ## [1.4.0] 段落", changes[2])
        self.assertEqual("", changes[3])

    def test_the_frozen_sections_are_exactly_the_versions_the_ledger_listed_when_it_was_seeded(self):
        ledger = self.read_ledger((REPO / "scripts" / "released-versions.txt").read_text(encoding="utf-8"))
        frozen = self.read_fingerprints(
            (REPO / "scripts" / "released-changelog-sections.txt").read_text(encoding="utf-8"))
        self.assertIsNone(frozen["Problem"])
        listed, seeded = list(ledger["Entries"]), list(frozen["Entries"])
        # Versions are appended to the ledger, so the ones frozen at seeding are its first lines.
        self.assertEqual(listed[:len(seeded)], seeded)
        self.assertIn("1.10.1-beta.2", seeded)

    # ------------------------------------------------------ source tree

    def source_state(self, repository, path_prefix=None, path_only=None):
        if path_only is not None:
            path = f"$env:PATH = {ps_literal(path_only)}\n"
        elif path_prefix is not None:
            path = f"$env:PATH = {ps_literal(path_prefix)} + ';' + $env:PATH\n"
        else:
            path = ""
        return self.run_helpers(
            path + f"Get-SourceTreeState -RepoRoot {ps_literal(repository)} | ConvertTo-Json -Compress")

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_committed_tree_reports_its_commit_and_cleanliness(self):
        with tempfile.TemporaryDirectory(prefix="mr source ") as directory:
            repository = self.make_repository(directory)
            clean = self.source_state(repository)
            self.assertRegex(clean["Commit"], r"^[0-9a-f]{40}$")
            self.assertIs(False, clean["Dirty"])
            self.assertIsNone(clean["Problem"])
            (repository / "untracked.txt").write_text("x", encoding="utf-8")
            self.assertIs(True, self.source_state(repository)["Dirty"])

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_change_to_the_ledger_alone_leaves_the_tree_clean(self):
        # M-2: every package appends its own line to scripts/released-versions.txt, which is not
        # packaged; counting it as a change made the same commit impossible to package again.
        with tempfile.TemporaryDirectory(prefix="mr source ") as directory:
            repository = self.make_repository(directory)
            ledger = repository / "scripts" / "released-versions.txt"
            ledger.parent.mkdir()
            ledger.write_text("# spent\n", encoding="utf-8")
            self.assertIs(False, self.source_state(repository)["Dirty"], "an untracked ledger")
            subprocess.run(["git", "add", "scripts/released-versions.txt"], cwd=repository, check=True)
            subprocess.run(["git", "-c", "user.name=package test", "-c", "user.email=package-test@example.invalid",
                            "-c", "commit.gpgsign=false", "commit", "-q", "-m", "ledger"],
                           cwd=repository, check=True, capture_output=True)
            ledger.write_text("# spent\n1.4.0 " + "c" * 40 + "\n", encoding="utf-8")
            self.assertIs(False, self.source_state(repository)["Dirty"], "a line appended to the ledger")
            for other in ("scripts/other.txt", "nested/scripts/released-versions.txt", "released-versions.txt"):
                with self.subTest(other=other):
                    path = repository / other
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text("x", encoding="utf-8")
                    self.assertIs(True, self.source_state(repository)["Dirty"])
                    path.unlink()

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_a_failing_or_missing_git_is_a_problem_not_a_clean_tree(self):
        with tempfile.TemporaryDirectory(prefix="mr source ") as directory:
            repository = self.make_repository(directory)
            shim = Path(directory) / "failing-git"
            shim.mkdir()
            # "dubious ownership" and "not a git repository" both look like this.
            (shim / "git.cmd").write_bytes(
                b"@echo off\r\necho fatal: detected dubious ownership 1>&2\r\nexit /b 128\r\n")
            empty = Path(directory) / "no-git"
            empty.mkdir()
            for label, state in (("exit 128", self.source_state(repository, path_prefix=shim)),
                                 ("missing", self.source_state(repository, path_only=empty))):
                with self.subTest(git=label):
                    self.assertIsNone(state["Commit"])
                    self.assertIsNone(state["Dirty"])
                    self.assertTrue(state["Problem"])


if __name__ == "__main__":
    unittest.main()
