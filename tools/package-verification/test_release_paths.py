#!/usr/bin/env python3
"""Regression tests for release paths, the version-number preflight and the verifier's native argv boundary.

Execute the relevant expressions from the live PowerShell AST, without starting
builds, packaging, or Collector. Discovered by run-python-tool-tests.ps1.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]


def ps_literal(value: object) -> str:
    return "'" + str(value).replace("'", "''") + "'"


@unittest.skipUnless(os.name == "nt", "Windows release and verifier paths")
class ReleasePathTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.shell = shutil.which("pwsh")
        if not cls.shell:
            raise unittest.SkipTest("PowerShell 7 is required")

    def run_script(self, source: Path, body: str) -> object:
        script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
trap {{ [Console]::Error.WriteLine($_.Exception.Message + "`n" + $_.ScriptStackTrace); exit 1 }}
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$tokens = $null
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile({ps_literal(source)}, [ref]$tokens, [ref]$errors)
if ($errors.Count) {{ throw $errors[0] }}
function Get-Assignment([string]$Name) {{
    $nodes = @($ast.FindAll({{ param($node)
        $node -is [Management.Automation.Language.AssignmentStatementAst] -and
        $node.Left.Extent.Text -eq ('$' + $Name)
    }}, $true))
    if ($nodes.Count -ne 1) {{ throw "Expected one assignment for $Name, found $($nodes.Count)" }}
    $nodes[0].Extent.Text
}}
{body}
"""
        completed = subprocess.run(
            [self.shell, "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
        )
        self.assertEqual(0, completed.returncode, completed.stderr)
        return json.loads(completed.stdout)

    def test_checksum_manifest_resolves_normalized_relative_and_absolute_outputs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mr release 路径 ") as directory:
            root = Path(directory) / "仓库 with spaces"
            root.mkdir()
            cases = (
                r".\artifacts\发布 输出",
                r".\unused\..\artifacts\发布 输出",
                "artifacts\\发布 输出\\",
                str(root / "artifacts" / "." / "absolute 输出") + r"\..\absolute 输出",
            )
            expected = {
                "example.txt": b"release checksum fixture",
                "子目录 with spaces/中文.txt": "UTF-8 content 中文".encode("utf-8"),
            }
            for index, output in enumerate(cases):
                with self.subTest(output=output):
                    observed = self.run_script(REPO / "scripts/package.ps1", f"""
$RepoRoot = {ps_literal(root)}
$OutputDir = {ps_literal(output)}
$ArtifactName = 'stage-{index}'
Invoke-Expression (Get-Assignment 'OutputRoot')
Invoke-Expression (Get-Assignment 'StageDir')
$null = New-Item -ItemType Directory -Path (Join-Path $StageDir '子目录 with spaces') -Force
[IO.File]::WriteAllText((Join-Path $StageDir 'example.txt'), 'release checksum fixture', [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $StageDir '子目录 with spaces/中文.txt'), 'UTF-8 content 中文', [Text.UTF8Encoding]::new($false))
$lines = $ast.Find({{ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and
    $node.Name -eq 'Get-StageChecksumLines' }}, $true)
. ([scriptblock]::Create($lines.Extent.Text))
Invoke-Expression (Get-Assignment 'hashLines')
@{{ stage = $StageDir; lines = @($hashLines) }} | ConvertTo-Json -Depth 4 -Compress
""")
                    entries = dict(line.split("  ", 1)[::-1] for line in observed["lines"])
                    self.assertEqual(set(expected), set(entries), observed)
                    for relative, content in expected.items():
                        self.assertEqual(hashlib.sha256(content).hexdigest(), entries[relative])
                        self.assertEqual(content, (Path(observed["stage"]) / relative).read_bytes())

    def test_listener_arguments_reach_child_without_splitting_temp_paths(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mr-native-argv-") as directory:
            root = Path(directory)
            dumper = root / "argv dump.ps1"
            dumper.write_text(
                "$args | ConvertTo-Json -AsArray -Compress -EscapeHandling EscapeNonAscii\n",
                encoding="utf-8",
            )
            cases = ("simple", "temp with spaces 中文", "apostrophe's & (目录)")
            for folder in cases:
                with self.subTest(folder=folder):
                    database = root / folder / "mr-verify-probe.db"
                    observed = self.run_script(REPO / "scripts/verify.ps1", f"""
$probeDb = {ps_literal(database)}
$probeLogs = "$probeDb.logs"
$commands = @($ast.FindAll({{ param($node)
    $node -is [Management.Automation.Language.CommandAst] -and
    $node.GetCommandName() -eq 'Start-Process' -and
    $node.Extent.Text.Contains('$probeDb')
}}, $true))
if ($commands.Count -ne 1) {{ throw 'Expected exactly one listener process launch' }}
$arguments = @($commands[0].CommandElements | Where-Object {{ $_ -is [Management.Automation.Language.ArrayExpressionAst] }})
if ($arguments.Count -ne 1) {{ throw 'Expected the listener argument array' }}
$nativeArguments = @(& ([scriptblock]::Create($arguments[0].Extent.Text)))
$stdout = {ps_literal(root / 'stdout.json')}
$stderr = {ps_literal(root / 'stderr.txt')}
Start-Process -FilePath {ps_literal(self.shell)} -WindowStyle Hidden -Wait `
    -ArgumentList (@('-NoProfile', '-File', ('"{{0}}"' -f {ps_literal(dumper)})) + $nativeArguments) `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr
if ((Get-Item -LiteralPath $stderr).Length -ne 0) {{ throw "argv child failed: $(Get-Content -LiteralPath $stderr -Raw)" }}
Get-Content -LiteralPath $stdout -Raw
""")
                    self.assertEqual(
                        ["--serve", "--db", str(database), "--log-dir", str(database) + ".logs", "--json"],
                        observed,
                    )

    def test_listener_isolates_profile_and_database_roots_and_restores_the_caller(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mr caller data ") as directory:
            observed = self.run_script(REPO / "scripts/verify.ps1", f"""
$caller = {ps_literal(directory)}
$env:MR_DATA_DIR = $caller
$collectorExe = (Get-Command pwsh).Source
function Test-GateSkipped([string]$Name) {{ return $false }}
function Add-Failure([string]$Name, [string]$Detail) {{ $script:probe['failure'] = "$Name $Detail" }}
function Get-NetTCPConnection {{ param($OwningProcess, $ErrorAction) }}
function netstat {{
    $global:LASTEXITCODE = if ($scenario -eq 'netstatError') {{ 7 }} else {{ 0 }}
    if ($scenario -eq 'udp') {{ '  UDP    127.0.0.1:1234   *:*   123' }}
}}
function Start-Process {{
    param($FilePath, $ArgumentList, [switch]$PassThru, [switch]$NoNewWindow,
          $RedirectStandardOutput, $RedirectStandardError)
    $root = $env:MR_DATA_DIR
    $db = $ArgumentList[2].Trim('"')
    $logs = $ArgumentList[4].Trim('"')
    $script:probe = @{{
        root = $root; exists = [IO.Directory]::Exists($root)
        databaseParent = [IO.Path]::GetDirectoryName($db); logParent = [IO.Path]::GetDirectoryName($logs)
    }}
    if ($scenario -eq 'launchError') {{ throw 'fixture launch failure' }}
    [IO.File]::WriteAllText($RedirectStandardOutput, '{{"mode":"serve"}}')
    [pscustomobject]@{{ Id = 123; HasExited = $true }}
}}
$gate = $ast.EndBlock.Statements | Where-Object {{ $_.Extent.Text.StartsWith("if (Test-GateSkipped 'listener-check')") }}
if (@($gate).Count -ne 1) {{ throw 'Missing listener gate' }}
$run = [scriptblock]::Create($gate.Extent.Text)
$results = foreach ($scenario in @('ok', 'launchError', 'netstatError', 'udp')) {{
    try {{ . $run 6>$null }} catch {{ if ($scenario -ne 'launchError' -or $_.Exception.Message -ne 'fixture launch failure') {{ throw }} }}
    $script:probe['restored'] = $env:MR_DATA_DIR
    $script:probe['removed'] = -not (Test-Path -LiteralPath $script:probe.root)
    $script:probe
}}
$results | ConvertTo-Json -Compress
""")
            self.assertEqual(4, len(observed))
            self.assertNotIn("failure", observed[0])
            self.assertIn("7", observed[2]["failure"])
            self.assertIn("TCP/UDP", observed[3]["failure"])
            self.assertNotEqual(observed[0]["root"], observed[1]["root"])
            for probe in observed:
                self.assertNotEqual(directory, probe["root"])
                self.assertTrue(probe["exists"] and probe["removed"], probe)
                self.assertEqual(directory, probe["restored"])
                self.assertEqual(probe["root"], probe["databaseParent"])
                self.assertEqual(probe["root"], probe["logParent"])

    def test_capture_doctor_requires_a_complete_typed_report(self) -> None:
        status = "VERIFIED_POP_TO_EXIT"
        valid = {"live_capture_status": status, "boundary": {"monitor_type": "WinPCap", "injected_hook_enabled": False}}
        malformed = ["", "null", "false", "0", "[]", "{}", "not json", json.dumps([valid])]
        for boundary in (None, [], {}, {"monitor_type": "WinPCap"},
                         {"monitor_type": "WinPCap", "injected_hook_enabled": None},
                         {"monitor_type": "WinPCap", "injected_hook_enabled": 0},
                         {"monitor_type": "WinPCap", "injected_hook_enabled": True},
                         {"monitor_type": "other", "injected_hook_enabled": False}):
            malformed.append(json.dumps({"live_capture_status": status, "boundary": boundary}))
        malformed.append(json.dumps({"boundary": valid["boundary"]}))
        cases = [(0, report, False) for report in malformed]
        cases += [(0, json.dumps(valid), True), (1, json.dumps(valid), True), (2, json.dumps(valid), False)]
        records = [{"exit": code, "text": report, "timeout": False} for code, report, _ in cases]
        records.append({"exit": 0, "text": json.dumps(valid), "timeout": True})
        observed = self.run_script(REPO / "scripts/verify.ps1", f"""
$collectorExe = (Get-Command pwsh).Source
. {ps_literal(REPO / "scripts/package-runtime.ps1")}
function Test-GateSkipped([string]$Name) {{ return $false }}
function Invoke-PackageVerificationProcess($StartInfo, $TimeoutSeconds) {{
    if ($TimeoutSeconds -ne 60) {{ throw 'Unexpected timeout' }}
    return [pscustomobject]@{{ 'ExitCode' = $case.exit; 'Stdout' = $case.text; 'TimedOut' = $case.timeout }}
}}
$decision = $ast.EndBlock.Statements | Where-Object {{ $_.Extent.Text.StartsWith("if (Test-GateSkipped 'live-capture-status')") }}
if (@($decision).Count -ne 1) {{ throw 'Missing capture doctor decision' }}
$gateScript = [scriptblock]::Create($decision.Extent.Text)
function Add-Failure([string]$Name, [string]$Detail) {{
    if ($Name -ne 'live-capture-status') {{ throw "Unexpected gate $Name" }}
    $script:failed = $true
}}
$results = @()
foreach ($case in (ConvertFrom-Json {ps_literal(json.dumps(records))})) {{
    $script:failed = $false
    . $gateScript 6>$null
    $results += @(-not $script:failed)
}}
$results | ConvertTo-Json -Compress
""")
        self.assertEqual([passed for _, _, passed in cases] + [False], observed)

    # ------------- spent version numbers and released sections (M-1, M-3, M-7, audit 2026-12-02)

    def ledger_repository(self, directory: str, subject: str) -> tuple[Path, object]:
        repository = Path(directory) / "repo"
        repository.mkdir()

        def git(*arguments: str) -> str:
            return subprocess.run(
                ["git", "-c", "user.name=package test", "-c", "user.email=package-test@example.invalid",
                 "-c", "commit.gpgsign=false", *arguments],
                cwd=repository, check=True, capture_output=True, text=True).stdout.strip()

        git("init", "-q")
        if subject.startswith("chore(release): "):
            # A release commit writes its version's section (audit 2026-12-06, M-1).
            self.write_release_section(repository, subject.removeprefix("chore(release): "))
            git("add", "CHANGELOG.md")
        git("commit", "-q", "--allow-empty", "-m", subject)
        # The ledger stays out of the index, so the tree is clean and HEAD can be recorded in it.
        (repository / ".git" / "info").mkdir(exist_ok=True)
        (repository / ".git" / "info" / "exclude").write_text("scripts/\n", encoding="ascii")
        (repository / "scripts").mkdir()
        return repository, git

    @staticmethod
    def write_release_section(repository: Path, version: str) -> None:
        (repository / "CHANGELOG.md").write_text(
            f"# Changelog\n\n## [Unreleased]\n\n## [{version}] - 2026-12-05\n\n- released\n", encoding="utf-8")

    def package_statements(self, repository: Path, body: str) -> object:
        return self.run_script(REPO / "scripts/package.ps1", f"""
. {ps_literal(REPO / 'tools/package-verification/package-script-ast.ps1')}
$RepoRoot = {ps_literal(repository)}
$ChangelogPath = Join-Path $RepoRoot 'CHANGELOG.md'
$refusal = ''
{body}
ConvertTo-Json -Compress -InputObject ([string]$refusal)
""")

    def test_the_preflight_refuses_a_number_the_ledger_spent_and_an_unreleased_prerelease(self) -> None:
        # M-1: a number spent without a tag (a tester package, an untagged beta) could be issued again
        # for another tree, because the guard looked only at tags.
        if not shutil.which("git"):
            self.skipTest("git is required")
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository, git = self.ledger_repository(directory, "chore(release): 9.9.9-beta.3")
            head = git("rev-parse", "HEAD")
            cases = (("9.9.9-beta.3", f"9.9.9-beta.3 {head}\n", False, ""),
                     ("9.9.9-beta.3", f"9.9.9-beta.3 {head}+dirty\n", False, "released-versions.txt"),
                     ("9.9.9-beta.3", f"9.9.9-beta.3 {'b' * 40}\n", True, "released-versions.txt"),
                     ("9.9.9-beta.3", "# nothing spent\n", False, ""),
                     ("9.9.9-beta.4", "# nothing spent\n", False, "chore(release): 9.9.9-beta.4"),
                     ("9.9.9-beta.4", "# nothing spent\n", True, ""))
            for version, ledger, skip_verify, expected in cases:
                with self.subTest(version=version, ledger=ledger, skip_verify=skip_verify):
                    (repository / "scripts" / "released-versions.txt").write_text(ledger, encoding="utf-8")
                    refusal = self.package_statements(repository, f"""
$Version = {ps_literal(version)}
$SkipVerify = [switch]${str(skip_verify).lower()}
$AllowUnsuffixedVersion = [switch]$false
$AllowReusedVersion = [switch]$false
try {{ . ([scriptblock]::Create((Get-StatementRange '^\\$releaseCommit\\s*=' '^if \\(\\$reusedVersionRefusal\\)' -Inclusive))) 6>$null }}
catch {{ $refusal = $_.Exception.Message }}
""")
                    if expected:
                        self.assertIn(expected, refusal)
                    else:
                        self.assertEqual("", refusal)

    def test_the_preflight_refuses_a_number_the_clone_packaged_from_another_commit(self) -> None:
        # RV-T1 (audit 2026-12-06): the verified package's line in scripts/released-versions.txt was lost
        # before it was committed, the release commit was amended, and nothing stopped a second package of
        # the same number. The clone's own record (in .git) still names the first commit.
        if not shutil.which("git"):
            self.skipTest("git is required")
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository, git = self.ledger_repository(directory, "chore(release): 9.9.9-beta.3")
            head = git("rev-parse", "HEAD")
            (repository / "scripts" / "released-versions.txt").write_text("# nothing spent\n", encoding="utf-8")
            record = repository / ".git" / "mentor-recorder-released-versions.txt"
            for recorded, expected in ((head, ""), ("b" * 40, "mentor-recorder-released-versions.txt"),
                                       ("nonsense", "mentor-recorder-released-versions.txt")):
                with self.subTest(recorded=recorded):
                    record.write_text(f"# clone record\n9.9.9-beta.3 {recorded}\n", encoding="utf-8")
                    refusal = self.package_statements(repository, """
$Version = '9.9.9-beta.3'
$SkipVerify = [switch]$false
$AllowUnsuffixedVersion = [switch]$false
$AllowReusedVersion = [switch]$false
try { . ([scriptblock]::Create((Get-StatementRange '^\\$releaseCommit\\s*=' '^if \\(\\$reusedVersionRefusal\\)' -Inclusive))) 6>$null }
catch { $refusal = $_.Exception.Message }
""")
                    if expected:
                        self.assertIn(expected, refusal)
                        self.assertIn("-AllowReusedVersion", refusal)
                    else:
                        self.assertEqual("", refusal)

    def test_a_ledger_version_without_a_tag_keeps_its_released_section(self) -> None:
        # M-3: the beta tags vanished locally, and with them the protection of their sections.
        if not shutil.which("git"):
            self.skipTest("git is required")
        released = "# Changelog\n\n## [Unreleased]\n\n## [9.9.9-beta.1] - 2026-12-01\n\n- shipped\n"
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository, git = self.ledger_repository(directory, "initial")
            (repository / "CHANGELOG.md").write_text(released, encoding="utf-8")
            git("add", "CHANGELOG.md")
            git("commit", "-q", "-m", "chore(release): 9.9.9-beta.1")
            head = git("rev-parse", "HEAD")
            (repository / "scripts" / "released-changelog-sections.txt").write_text("# none frozen\n", encoding="utf-8")
            for recorded in (head, head + "+dirty", "unknown"):
                for working, expected in ((released, ""), (released.replace("- shipped", "- rewritten"), "9.9.9-beta.1")):
                    with self.subTest(recorded=recorded, changed=bool(expected)):
                        (repository / "scripts" / "released-versions.txt").write_text(
                            f"9.9.9-beta.1 {recorded}\n", encoding="utf-8")
                        (repository / "CHANGELOG.md").write_text(working, encoding="utf-8")
                        refusal = self.section_guard_refusal(repository)
                        if expected:
                            self.assertIn(expected, refusal)
                        else:
                            self.assertEqual("", refusal)

    GUARD = """
. ([scriptblock]::Create((Get-FunctionDefinitions @('Write-Head', 'Assert-ReleasedChangelogSectionsUnchanged'))))
try { Assert-ReleasedChangelogSectionsUnchanged 6>$null } catch { $refusal = $_.Exception.Message }
"""

    def section_guard_refusal(self, repository: Path) -> str:
        refusal = self.package_statements(repository, self.GUARD)
        assert isinstance(refusal, str)
        return refusal

    @staticmethod
    def fingerprint(heading: str, body: str) -> str:
        # Get-ChangelogSectionFingerprint: heading line and body, joined by LF, as UTF-8.
        return hashlib.sha256((heading + "\n" + body).encode("utf-8")).hexdigest()

    def test_a_section_released_before_the_ledger_was_seeded_keeps_its_text_of_that_day(self):
        # H-1: sections listed when the ledger was seeded had been edited after their recorded commit,
        # before any guard existed, so comparing them with that commit refused every package run.
        if not shutil.which("git"):
            self.skipTest("git is required")
        heading = "## [9.9.9-beta.1] - 2026-12-01"
        shipped = f"# Changelog\n\n## [Unreleased]\n\n{heading}\n\n- shipped\n"
        later = shipped.replace("- shipped", "- edited before the ledger existed")
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository, git = self.ledger_repository(directory, "initial")
            (repository / "CHANGELOG.md").write_text(shipped, encoding="utf-8")
            git("add", "CHANGELOG.md")
            git("commit", "-q", "-m", "chore(release): 9.9.9-beta.1")
            head = git("rev-parse", "HEAD")
            (repository / "scripts" / "released-versions.txt").write_text(f"9.9.9-beta.1 {head}\n", encoding="utf-8")
            frozen = repository / "scripts" / "released-changelog-sections.txt"
            cases = (
                (later, f"9.9.9-beta.1 {self.fingerprint(heading, '- edited before the ledger existed')}\n", ""),
                (later.replace("before the ledger", "after the ledger"),
                 f"9.9.9-beta.1 {self.fingerprint(heading, '- edited before the ledger existed')}\n",
                 "released-changelog-sections.txt"),
                (later.replace(heading, "## [9.9.9-beta.2] - 2026-12-01"),
                 f"9.9.9-beta.1 {self.fingerprint(heading, '- edited before the ledger existed')}\n",
                 "released-changelog-sections.txt"),
                (later.replace("\n", "\r\n"), f"9.9.9-beta.1 {self.fingerprint(heading, '- edited before the ledger existed')}\n", ""),
                (later, "9.9.9-beta.1 none\n", ""),
                # Not frozen: compared with its recorded commit, which still holds "- shipped".
                (later, "# none frozen\n", "9.9.9-beta.1"),
                (later, "9.9.9-beta.1 tampered\n", "released-changelog-sections.txt"),
            )
            for working, listed, expected in cases:
                with self.subTest(listed=listed, working=working):
                    (repository / "CHANGELOG.md").write_bytes(working.encode("utf-8"))
                    frozen.write_text(listed, encoding="utf-8")
                    refusal = self.section_guard_refusal(repository)
                    if expected:
                        self.assertIn(expected, refusal)
                    else:
                        self.assertEqual("", refusal)
            frozen.unlink()
            self.assertIn("released-changelog-sections.txt", self.section_guard_refusal(repository))

    def test_the_real_repository_passes_its_own_released_section_guard(self):
        # H-1: the guard is run, read-only, on this clone's CHANGELOG.md, ledger and frozen sections.
        # A failure names the released section that was edited; write new entries under
        # [Unreleased] or the next version instead.
        if not shutil.which("git"):
            self.skipTest("git is required")
        if not (REPO / ".git").exists():
            self.skipTest("not a git clone")
        self.assertEqual("", self.section_guard_refusal(REPO))

    def test_the_ledgers_own_uncommitted_line_does_not_make_the_release_commit_dirty(self):
        # M-2: each package appends its line to scripts/released-versions.txt (or a -SkipVerify run asks
        # for it). That uncommitted line made the release commit "dirty", so the same number could not
        # be packaged again from the same commit, nor a verified build follow a tester build.
        if not shutil.which("git"):
            self.skipTest("git is required")
        with tempfile.TemporaryDirectory(prefix="mr ledger ") as directory:
            repository, git = self.ledger_repository(directory, "initial")
            (repository / ".git" / "info" / "exclude").write_text("", encoding="ascii")
            ledger = repository / "scripts" / "released-versions.txt"
            ledger.write_text("# spent\n", encoding="utf-8")
            (repository / "notes.txt").write_text("committed\n", encoding="utf-8")
            self.write_release_section(repository, "9.9.9-beta.3")
            git("add", "scripts/released-versions.txt", "notes.txt", "CHANGELOG.md")
            git("commit", "-q", "-m", "chore(release): 9.9.9-beta.3")
            head = git("rev-parse", "HEAD")
            ledger.write_text(f"# spent\n9.9.9-beta.3 {head}\n", encoding="utf-8")
            for notes, expected in (("committed\n", ""), ("edited\n", "未提交改动")):
                with self.subTest(other_change=bool(expected)):
                    (repository / "notes.txt").write_text(notes, encoding="utf-8")
                    refusal = self.package_statements(repository, """
$Version = '9.9.9-beta.3'
$SkipVerify = [switch]$false
$AllowUnsuffixedVersion = [switch]$false
$AllowReusedVersion = [switch]$false
try { . ([scriptblock]::Create((Get-StatementRange '^\\$releaseCommit\\s*=' '^if \\(\\$reusedVersionRefusal\\)' -Inclusive))) 6>$null }
catch { $refusal = $_.Exception.Message }
""")
                    if expected:
                        self.assertIn(expected, refusal)
                    else:
                        self.assertEqual("", refusal)

    def test_package_success_records_the_number_and_a_dirty_skip_verify_build_warns(self) -> None:
        source = (REPO / "scripts/package.ps1").read_text(encoding="utf-8-sig")
        tail = source[source.index("if (-not $NoInstaller)"):]
        record = tail.index("Add-ReleasedVersionLedgerEntry")
        # Recording happens only in the branch where -SkipVerify was not given.
        skip_branch = tail.index("} elseif ($SkipVerify) {")
        self.assertLess(skip_branch, tail.index("} else {", skip_branch))
        self.assertLess(tail.index("} else {", skip_branch), record)
        # The package tests find the preflight verification call as the only '-not $SkipVerify' block.
        self.assertEqual(1, source.count("if (-not $SkipVerify)"))
        self.assertLess(record, tail.index('Write-Host ("发布目录: {0}"'))
        self.assertIn("$sourceState.Dirty -or $sourceState.Problem", tail)
        self.assertIn("已经用掉", tail)

    def test_the_fallback_document_list_equals_the_tracked_documents(self) -> None:
        # M-7: scripts/package-docs.txt is hand-kept; a new user document would drop out of
        # fallback packages without notice. Same pathspecs as Copy-TrackedDocumentation.
        if not shutil.which("git"):
            self.skipTest("git is required")
        pathspecs = ["docs/", ":(exclude,icase)docs/diagrams/**", ":(exclude,icase)docs/plans/**",
                     ":(exclude,icase)docs/reviews/**", ":(exclude,glob)docs/licenses/ocr/*.txt",
                     ":(exclude,glob)docs/licenses/ocr/*.md", ":(exclude,glob)docs/licenses/ocr/*.rst"]
        source = (REPO / "scripts/package.ps1").read_text(encoding="utf-8-sig")
        copier = source[source.index("function Copy-TrackedDocumentation"):]
        copier = copier[:copier.index("\nfunction ")]
        for pathspec in pathspecs:
            self.assertIn(f"'{pathspec}'" if pathspec != "docs/" else "-- docs/ ", copier)
        tracked = subprocess.run(["git", "-C", str(REPO), "ls-files", "-z", "--", *pathspecs],
                                 check=True, capture_output=True).stdout.decode("utf-8").split("\0")
        listed = (REPO / "scripts/package-docs.txt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(sorted(path for path in tracked if path), sorted(path for path in listed if path))

    def test_the_stale_tesseract_licence_texts_stay_in_the_repository_but_do_not_ship(self) -> None:
        # The licence texts directly in docs/licenses/ocr/ belong to the Tesseract OCR that 1.7.0-beta.3
        # replaced; no shipped component uses them. The pinned manifest beside them and local-ai/ still ship.
        ocr = REPO / "docs/licenses/ocr"
        stale = sorted(path.relative_to(REPO).as_posix() for path in ocr.iterdir()
                       if path.is_file() and path.name != "dependency-manifest.json")
        self.assertEqual(39, len(stale))
        listed = set((REPO / "scripts/package-docs.txt").read_text(encoding="utf-8").splitlines())
        self.assertEqual([], [path for path in stale if path in listed])
        self.assertIn("docs/licenses/ocr/dependency-manifest.json", listed)
        self.assertTrue(any(path.startswith("docs/licenses/ocr/local-ai/") for path in listed))


if __name__ == "__main__":
    unittest.main(verbosity=2)
