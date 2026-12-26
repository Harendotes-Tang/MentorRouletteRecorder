#!/usr/bin/env python3
"""Test scripts/verify.ps1 preflight and selected gates without a build or live probes.

Only package.ps1 assesses distribution readiness. The test parses verify.ps1, takes statements from the summary heading
to the end of the guarded block, and evaluates only those against chosen inputs - no build, no
test, no probe process runs. The same technique as test_package_build_directory.py.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]
VERIFY = REPO / "scripts" / "verify.ps1"
READY_LINE = "VERIFICATION_COMPLETE = true"


def ps_literal(value):
    return "'" + str(value).replace("'", "''") + "'"


VERIFY_GATES = f"""
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile({ps_literal(VERIFY)}, [ref]$tokens, [ref]$errors)
if ($errors.Count) {{ throw 'Cannot parse verify.ps1' }}
$guard = $ast.EndBlock.Statements[-1]
if ($guard -isnot [Management.Automation.Language.TryStatementAst] -or $null -eq $guard.Finally) {{
    throw 'Missing offline environment guard'
}}
$statements = @($guard.Body.Statements)
"""


@unittest.skipUnless(os.name == "nt", "Windows verification script")
class VerifySummaryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shell = shutil.which("pwsh")
        if not cls.shell:
            raise unittest.SkipTest("PowerShell 7 (pwsh) is required")

    def test_network_switches_are_scoped_to_each_in_process_run(self):
        # Stop both scripts before any real build, test or probe. The preflight sees
        # the switches while the calling process must get its original values back.
        script = f"""
$ErrorActionPreference = 'Stop'
$names = 'MR_DISABLE_SHARED_FETCH', 'MR_DISABLE_DUTY_COMMUNITY', 'MR_DISABLE_MENTOR_POOL',
         'MR_DISABLE_ONLINE_SPEECH', 'MR_DISABLE_UPDATE_CHECK'
$env:MR_BUILD_DIR = 'build'
function Assert-Offline {{
    foreach ($key in $names) {{
        if ([Environment]::GetEnvironmentVariable($key) -ne '1') {{ throw "Not disabled: $key" }}
    }}
}}
function Get-Process {{
    Assert-Offline
    if ($scenario -eq 'throw') {{ throw 'preflight error' }}
    [pscustomobject]@{{ ProcessName = 'MentorRecorderFixture'; Id = 123 }}
}}
function Get-ChildItem {{ Assert-Offline; throw 'discovery error' }}
foreach ($initial in @($null, '0', '1')) {{
    foreach ($scenario in 'directory', 'throw', 'exit', 'test') {{
        foreach ($key in $names) {{ Set-Item -LiteralPath "Env:\\$key" -Value $initial }}
        $failure = ''
        try {{
            if ($scenario -eq 'test') {{ & {ps_literal(VERIFY.with_name('test.ps1'))} -NoBuild 6>$null }}
            else {{ & {ps_literal(VERIFY)} -Distribution:($scenario -eq 'directory') 6>$null }}
        }}
        catch {{ $failure = $_.Exception.Message }}
        switch ($scenario) {{
            'directory' {{ if ($failure -notlike 'MR_BUILD_DIR *') {{ throw "Expected directory refusal: $failure" }} }}
            'throw' {{ if ($failure -ne 'preflight error') {{ throw "Expected preflight error: $failure" }} }}
            'exit' {{ if ($failure -or $LASTEXITCODE -ne 1) {{ throw "Expected preflight exit 1: $failure" }} }}
            'test' {{ if ($failure -ne 'discovery error') {{ throw "Expected discovery error: $failure" }} }}
        }}
        foreach ($key in $names) {{
            $actual = [Environment]::GetEnvironmentVariable($key)
            if ($initial -ne $actual) {{ throw "$scenario leaked $key, expected '$initial', got '$actual'" }}
        }}
    }}
}}
Write-Output 'restored'
"""
        completed = subprocess.run(
            [self.shell, "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30)
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertEqual("restored", completed.stdout.strip())

    def run_summary(self, *, no_build=False, test_filter="", skipped=(), failures=()):
        script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
{VERIFY_GATES}
$start = -1
for ($i = 0; $i -lt $statements.Count; $i++) {{
    if ($statements[$i].Extent.Text -match '^Write-Head\\s+''结论') {{ $start = $i; break }}
}}
if ($start -lt 0) {{ throw 'The summary block of verify.ps1 was not found' }}
function Write-Head([string]$Text) {{ Write-Host "== $Text" }}
$failures = New-Object System.Collections.Generic.List[string]
foreach ($name in @({", ".join(ps_literal(f) for f in failures)})) {{ $failures.Add($name) }}
$skipped = New-Object System.Collections.Generic.List[string]
foreach ($name in @({", ".join(ps_literal(s) for s in skipped)})) {{ $skipped.Add($name) }}
$TestFilter = {ps_literal(test_filter)}
$NoBuild = [switch]${"true" if no_build else "false"}
$Result = $null
$summary = ($statements[$start..($statements.Count - 1)] | ForEach-Object {{ $_.Extent.Text }}) -join "`n"
. ([scriptblock]::Create($summary))
"""
        with tempfile.TemporaryDirectory(prefix="mr verify summary ") as directory:
            path = Path(directory) / "summary.ps1"
            path.write_text(script, encoding="utf-8-sig")
            completed = subprocess.run(
                [self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                 "-File", str(path)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
        return completed

    def test_a_complete_run_only_states_verification_completeness(self):
        # Guards the harness itself: without it the assertions below could pass because
        # nothing was printed at all.
        completed = self.run_summary()
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertIn(READY_LINE, completed.stdout)
        self.assertNotIn("PUBLIC_DISTRIBUTION_READY", completed.stdout)

    def test_a_run_without_a_fresh_build_is_partial(self):
        # -NoBuild tests whatever binaries are already on disk, which may predate the
        # source being verified; it did not make the observation the claim rests on.
        completed = self.run_summary(no_build=True)
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertNotIn(READY_LINE, completed.stdout)
        self.assertIn("-NoBuild", completed.stdout)

    def test_skipped_gates_and_filters_stay_partial(self):
        for arguments in ({"skipped": ("listener-check",)}, {"test_filter": "Category!=Soak"}):
            with self.subTest(**arguments):
                completed = self.run_summary(**arguments)
                self.assertEqual(0, completed.returncode, completed.stderr)
                self.assertNotIn(READY_LINE, completed.stdout)

    def test_a_failed_run_exits_non_zero(self):
        completed = self.run_summary(failures=("build-and-test",))
        self.assertEqual(1, completed.returncode, completed.stdout)
        self.assertNotIn(READY_LINE, completed.stdout)

    def test_the_capture_status_line_is_printed_only_when_its_gate_ran(self):
        # M-5 (audit 2026-12-06): with -SkipGate live-capture-status the summary still printed
        # LIVE_CAPTURE_STATUS = VERIFIED_POP_TO_EXIT in green, although nothing had asserted it.
        status = "LIVE_CAPTURE_STATUS       = VERIFIED_POP_TO_EXIT"
        self.assertIn(status, self.run_summary().stdout)
        self.assertIn(status, self.run_summary(skipped=("listener-check",)).stdout)
        completed = self.run_summary(skipped=("live-capture-status",))
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertNotIn("VERIFIED_POP_TO_EXIT", completed.stdout)
        self.assertIn("live-capture-status", completed.stdout)


@unittest.skipUnless(os.name == "nt", "Windows verification script")
class VerifyStaticAnalysisStepTests(unittest.TestCase):
    """The C++ static-analysis step of verify.ps1, run alone against a stand-in analyzer.

    static-analysis.ps1 throws when it cannot run at all (no compile_commands.json, a failed
    configure). Under ErrorActionPreference Stop that used to end verify.ps1 on the spot, so the
    listener, doctor, payload and licence gates and the summary never ran (audit 2026-10-20, M-5).
    """

    @classmethod
    def setUpClass(cls):
        shell = shutil.which("pwsh")
        if shell is None:
            raise unittest.SkipTest("PowerShell 7 (pwsh) is required")
        cls.shell = shell

    def run_step(self, analyzer_body, *, strict=False):
        with tempfile.TemporaryDirectory(prefix="mr verify analysis ") as directory:
            analyzer = Path(directory) / "static-analysis.ps1"
            analyzer.write_text("param([string]$Tool, [int]$Jobs, [switch]$Strict)\n" + analyzer_body + "\n",
                                encoding="utf-8-sig")
            script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
{VERIFY_GATES}
$start = -1
for ($i = 0; $i -lt $statements.Count; $i++) {{
    if ($statements[$i].Extent.Text -match '^Write-Head\\s+''C\\+\\+ ') {{ $start = $i; break }}
}}
if ($start -lt 0) {{ throw 'The static-analysis step of verify.ps1 was not found' }}
$end = $start + 1
while ($end -lt $statements.Count -and $statements[$end].Extent.Text -notmatch '^Write-Head\\s') {{ $end++ }}
function Write-Head([string]$Text) {{ Write-Host "== $Text" }}
function Add-Failure([string]$Name, [string]$Detail) {{ Write-Host "  $Detail"; $failures.Add($Name) }}
$failures = New-Object System.Collections.Generic.List[string]
$StaticAnalysisScript = {ps_literal(analyzer)}
$StrictCppcheck = ${str(strict).lower()}
$BuildDir = 'X:\\verify build dir'
$env:MR_BUILD_DIR = $null
$step = ($statements[$start..($end - 1)] | ForEach-Object {{ $_.Extent.Text }}) -join "`n"
. ([scriptblock]::Create($step))
Write-Host ("AFTER-STEP failures=" + ($failures -join ','))
Write-Host ("AFTER-STEP env=" + [string]$env:MR_BUILD_DIR + "|")
"""
            path = Path(directory) / "step.ps1"
            path.write_text(script, encoding="utf-8-sig")
            return subprocess.run(
                [self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                 "-File", str(path)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)

    def test_only_ci_promotes_cppcheck_style_findings(self):
        for strict in (False, True):
            with self.subTest(strict=strict):
                result = self.run_step('Write-Host "TOOL=$Tool STRICT=$Strict"; exit 0', strict=strict)
                self.assertEqual(0, result.returncode, result.stderr)
                self.assertIn(f"TOOL=cppcheck STRICT={strict}", result.stdout)

    def test_ci_enforces_three_analyzers_even_after_a_failed_check(self):
        import yaml

        workflow = yaml.safe_load((REPO / ".github/workflows/ci.yml").read_text(encoding="utf-8"))
        steps = workflow["jobs"]["verify"]["steps"]
        verify = next(step for step in steps if step.get("id") == "verify")
        self.assertFalse(verify.get("continue-on-error"))
        calls = [line for line in verify["run"].splitlines()
                 if line.strip().startswith("pwsh -File scripts/verify.ps1 ")]
        self.assertEqual(2, len(calls))  # Manual Soak and regular verification.
        for call in calls:
            self.assertIn("-StrictCppcheck", call.split())
        upload = next(step for step in steps if "artifacts/static-analysis/" in
                      step.get("with", {}).get("path", ""))
        self.assertEqual("always()", upload["if"])
        for tool in ("clang-tidy", "clazy"):
            command = f"pwsh -File scripts/static-analysis.ps1 -Tool {tool} "
            matches = [step for step in steps if step.get("run", "").startswith(command)]
            self.assertEqual(1, len(matches))
            step = matches[0]
            self.assertGreater(steps.index(step), steps.index(verify))
            self.assertLess(steps.index(step), steps.index(upload))
            self.assertIn("-Strict", step["run"].split())
            self.assertEqual("${{ !cancelled() && steps.verify.outcome != 'skipped' }}", step["if"])
            self.assertFalse(step.get("continue-on-error"))

    def test_the_analyzer_reads_verifys_own_build_directory(self):
        # RV5-2: static-analysis.ps1 reads only MR_BUILD_DIR. Under -Distribution with the variable
        # unset, verify.ps1 builds in build-distribution\, so it hands the analyzer that directory
        # for the call and leaves the caller's environment as it was.
        completed = self.run_step('Write-Host ("ANALYZER-SAW=" + $env:MR_BUILD_DIR); exit 0')
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertIn("ANALYZER-SAW=X:\\verify build dir", completed.stdout)
        self.assertIn("AFTER-STEP env=|", completed.stdout)

    def test_a_passing_analyzer_records_no_failure(self):
        # Guards the harness: the step ran and the script went on past it.
        completed = self.run_step("exit 0")
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertIn("AFTER-STEP failures=\n", completed.stdout + "\n")

    def test_a_failing_analyzer_is_recorded(self):
        completed = self.run_step("exit 3")
        self.assertEqual(0, completed.returncode, completed.stderr)
        self.assertIn("AFTER-STEP failures=cpp-static-analysis", completed.stdout)

    def test_an_analyzer_that_throws_is_recorded_and_verify_goes_on(self):
        completed = self.run_step("throw 'compile_commands.json is missing from the build directory'")
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("AFTER-STEP failures=cpp-static-analysis", completed.stdout)
        self.assertIn("compile_commands.json is missing", completed.stdout)


@unittest.skipUnless(os.name == "nt", "Windows verification script")
class VerifyToolSelfTestStepTests(unittest.TestCase):
    """Exercise the real tool runner, its verify caller and the final readiness decision."""

    def run_tool_step(self, *, skip=False, runner_body=None):
        shell = shutil.which("pwsh")
        if not shell:
            self.fail("PowerShell 7 is required")
        with tempfile.TemporaryDirectory(prefix="mr verify tools ") as directory:
            root = Path(directory)
            (root / "scripts").mkdir()
            (root / "tools").mkdir()
            runner = root / "scripts/run-python-tool-tests.ps1"
            if runner_body is None:
                shutil.copy2(REPO / "scripts/run-python-tool-tests.ps1", runner)
            else:
                runner.write_text(runner_body, encoding="utf-8-sig")
            (root / "tools/requirements-ci.txt").write_text("", encoding="utf-8")
            (root / "tools/test_sample.py").write_text(
                "import unittest\nclass Sample(unittest.TestCase):\n"
                + ("    @unittest.skip('local prerequisite absent')\n" if skip else "")
                + "    def test_sample(self): pass\nif __name__ == '__main__': unittest.main()\n",
                encoding="utf-8")
            script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
{VERIFY_GATES}
$start = -1; $summaryStart = -1
for ($i = 0; $i -lt $statements.Count; $i++) {{
    if ($statements[$i].Extent.Text -match '^Write-Head\\s+''工具自测') {{ $start = $i }}
    if ($statements[$i].Extent.Text -match '^Write-Head\\s+''结论') {{ $summaryStart = $i }}
}}
if ($start -lt 0 -or $summaryStart -lt 0) {{ throw 'Missing tool step or summary' }}
$end = $start + 1
while ($end -lt $statements.Count -and $statements[$end].Extent.Text -notmatch '^Write-Head\\s') {{ $end++ }}
function Write-Head([string]$Text) {{ Write-Host $Text }}
function Test-GateSkipped([string]$Name) {{ return $false }}
function Add-Failure([string]$Name, [string]$Detail) {{ Write-Host $Detail; $failures.Add($Name) }}
$failures = New-Object System.Collections.Generic.List[string]
$skipped = New-Object System.Collections.Generic.List[string]
$ToolTests = {ps_literal(runner)}
$TestFilter = ''; $NoBuild = $false
$verification = $null; $Result = [ref]$verification
$step = ($statements[$start..($end - 1)] | ForEach-Object {{ $_.Extent.Text }}) -join "`n"
. ([scriptblock]::Create($step))
Write-Host ('RECORDED-SKIPS=' + ($skipped -join ','))
$summary = ($statements[$summaryStart..($statements.Count - 1)] | ForEach-Object {{ $_.Extent.Text }}) -join "`n"
# A script file provides an exit boundary; a scriptblock alone would end this harness.
$summaryPath = {ps_literal(root / "summary.ps1")}
[IO.File]::WriteAllText($summaryPath, $summary)
& $summaryPath
$summaryExit = $LASTEXITCODE
Write-Host ('VERIFICATION-RESULT=' + ($verification | ConvertTo-Json -Compress))
exit $summaryExit
"""
            path = root / "step.ps1"
            path.write_text(script, encoding="utf-8-sig")
            return subprocess.run([shell, "-NoProfile", "-File", str(path)], capture_output=True,
                                  text=True, encoding="utf-8", errors="replace", timeout=120,
                                  env={**os.environ, "MR_PYTHON_EXE": sys.executable})

    def test_complete_tools_keep_verification_complete(self):
        completed = self.run_tool_step()
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn(READY_LINE, completed.stdout)
        self.assertNotIn("PUBLIC_DISTRIBUTION_READY", completed.stdout)
        self.assertIn('"Complete":true', completed.stdout)

    def test_skipped_tool_test_marks_verification_partial_without_failing(self):
        completed = self.run_tool_step(skip=True)
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("RECORDED-SKIPS=tool-selftests", completed.stdout)
        self.assertNotIn(READY_LINE, completed.stdout)
        self.assertIn('"Complete":false', completed.stdout)

    def test_success_exit_without_structured_result_is_not_a_pass(self):
        completed = self.run_tool_step(runner_body="param([ref]$Result)\nexit 0\n")
        self.assertEqual(1, completed.returncode, completed.stdout + completed.stderr)
        self.assertNotIn(READY_LINE, completed.stdout)


@unittest.skipUnless(os.name == "nt", "Windows verification script")
class VerifyImportTemplateStepTests(unittest.TestCase):
    """The import-template step of verify.ps1, run alone against a stand-in generator.

    The Desktop embeds the templates under src/Desktop/resources/import-templates/, which
    scripts/generate-import-templates.py renders; its --check mode fails when a checked-in file
    differs from what it renders. The gate must run it, isolated, and fail when it fails.
    """

    @classmethod
    def setUpClass(cls):
        shell = shutil.which("pwsh")
        if shell is None:
            raise unittest.SkipTest("PowerShell 7 (pwsh) is required")
        cls.shell = shell

    def run_step(self, exit_code):
        with tempfile.TemporaryDirectory(prefix="mr verify templates ") as directory:
            record = Path(directory) / "invocation.json"
            generator = Path(directory) / "generate-import-templates.py"
            generator.write_text(
                "import json, sys\n"
                f"with open({str(record)!r}, 'w', encoding='utf-8') as handle:\n"
                "    json.dump({'arguments': sys.argv[1:], 'isolated': sys.flags.isolated}, handle)\n"
                f"sys.exit({exit_code})\n", encoding="utf-8")
            script = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
{VERIFY_GATES}
$start = -1
for ($i = 0; $i -lt $statements.Count; $i++) {{
    if ($statements[$i].Extent.Text -match '^Write-Head\\s+''导入模板') {{ $start = $i; break }}
}}
if ($start -lt 0) {{ throw 'The import-template step of verify.ps1 was not found' }}
$end = $start + 1
while ($end -lt $statements.Count -and $statements[$end].Extent.Text -notmatch '^Write-Head\\s') {{ $end++ }}
function Write-Head([string]$Text) {{ Write-Host "== $Text" }}
function Add-Failure([string]$Name, [string]$Detail) {{ Write-Host "  $Detail"; $failures.Add($Name) }}
$failures = New-Object System.Collections.Generic.List[string]
$python = [pscustomobject]@{{ Source = {ps_literal(sys.executable)} }}
$ImportTemplateGenerator = {ps_literal(generator)}
$step = ($statements[$start..($end - 1)] | ForEach-Object {{ $_.Extent.Text }}) -join "`n"
. ([scriptblock]::Create($step))
Write-Host ("AFTER-STEP failures=" + ($failures -join ','))
"""
            path = Path(directory) / "step.ps1"
            path.write_text(script, encoding="utf-8-sig")
            completed = subprocess.run(
                [self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                 "-File", str(path)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
            invocation = json.loads(record.read_text(encoding="utf-8")) if record.is_file() else None
            return completed, invocation

    def test_the_gate_runs_the_generator_check_in_isolated_mode(self):
        completed, invocation = self.run_step(0)
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual({"arguments": ["--check"], "isolated": 1}, invocation)
        self.assertIn("AFTER-STEP failures=\n", completed.stdout + "\n")

    def test_stale_templates_fail_the_gate(self):
        completed, invocation = self.run_step(1)
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(["--check"], invocation["arguments"])
        self.assertIn("AFTER-STEP failures=import-templates", completed.stdout)

    def test_the_checked_in_templates_are_current(self):
        # What the gate checks, against the real generator and the real templates.
        completed = subprocess.run(
            [sys.executable, "-I", str(REPO / "scripts" / "generate-import-templates.py"), "--check"],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
        self.assertEqual(0, completed.returncode, completed.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
