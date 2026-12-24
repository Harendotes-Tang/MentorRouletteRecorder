"""Exercise the real test-report readers with valid and adversarial reports."""

from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET


REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "test.ps1"
TRX_NAMESPACE = "http://microsoft.com/schemas/VisualStudio/TeamTest/2010"


def ps_literal(value: str | Path) -> str:
    return "'" + str(value).replace("'", "''") + "'"


def report_bytes(outcomes: list[str], *, overrides: dict[str, str] | None = None,
                 omit: str | None = None, duplicate_execution: bool = False) -> bytes:
    """Create VSTest's report shape, including its legacy notExecuted=0 behavior."""
    ET.register_namespace("", TRX_NAMESPACE)

    def child(parent: ET.Element, tag: str, attributes: dict[str, str]) -> ET.Element:
        return ET.SubElement(parent, "{" + TRX_NAMESPACE + "}" + tag, attributes)

    root = ET.Element("{" + TRX_NAMESPACE + "}TestRun")
    results = child(root, "Results", {})
    for index, outcome in enumerate(outcomes):
        child(results, "UnitTestResult", {
            "executionId": "same" if duplicate_execution else str(index),
            "testId": str(index), "outcome": outcome,
        })
    summary = child(root, "ResultSummary", {"outcome": "Completed"})
    counters = {
        "total": str(len(outcomes)), "executed": str(len(outcomes) - outcomes.count("NotExecuted")),
        "passed": str(outcomes.count("Passed")), "failed": str(outcomes.count("Failed")),
        "error": str(outcomes.count("Error")), "timeout": str(outcomes.count("Timeout")),
        "aborted": str(outcomes.count("Aborted")), "notExecuted": "0",
    }
    counters.update(overrides or {})
    if omit is not None:
        counters.pop(omit)
    child(summary, "Counters", counters)
    return ET.tostring(root, encoding="utf-8", xml_declaration=True)


@unittest.skipUnless(os.name == "nt", "Windows verification script")
class TestResultIntegrityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.shell = shutil.which("pwsh")
        if cls.shell is None:
            raise unittest.SkipTest("PowerShell 7 (pwsh) is required")

    def run_reader(self, function: str, argument: str | Path) -> subprocess.CompletedProcess[str]:
        code = f"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$source = [IO.File]::ReadAllText({ps_literal(SCRIPT)}, [Text.Encoding]::UTF8)
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseInput($source, [ref]$tokens, [ref]$errors)
if ($errors.Count) {{ throw 'Cannot parse test.ps1' }}
$functions = @($ast.FindAll({{ param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and
    $node.Name -in @('Read-TrxCounters', 'Read-RequiredQtTestTotals')
}}, $true))
if ($functions.Count -ne 2) {{ throw 'Missing report reader functions' }}
foreach ($definition in $functions) {{ . ([scriptblock]::Create($definition.Extent.Text)) }}
& {function} {ps_literal(argument)} | ConvertTo-Json -Compress
"""
        with tempfile.TemporaryDirectory(prefix="mr result reader ") as directory:
            path = Path(directory) / "reader.ps1"
            path.write_text(code, encoding="utf-8-sig")
            return subprocess.run(
                [self.shell, "-NoProfile", "-NonInteractive", "-File", str(path)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
            )

    def read_trx(self, content: bytes) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory(prefix="mr trx fixture ") as directory:
            path = Path(directory) / "result.trx"
            path.write_bytes(content)
            return self.run_reader("Read-TrxCounters", path)

    def test_completed_results_and_explicit_environment_skips_are_counted(self) -> None:
        result = self.read_trx(report_bytes(["Passed", "Passed", "NotExecuted"]))
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual({"Total": 3, "Executed": 2, "Passed": 2, "Failed": 0,
                          "Errors": 0, "Timeout": 0, "Aborted": 0, "NotRun": 0},
                         json.loads(result.stdout))

    def test_all_skipped_or_empty_reports_are_not_execution(self) -> None:
        for outcomes in ([], ["NotExecuted"], ["NotExecuted", "NotExecuted"]):
            with self.subTest(outcomes=outcomes):
                result = self.read_trx(report_bytes(outcomes))
                self.assertNotEqual(0, result.returncode, result.stdout)

    def test_each_required_counter_must_be_present(self) -> None:
        for name in ("total", "executed", "passed", "failed", "error", "timeout", "aborted", "notExecuted"):
            with self.subTest(counter=name):
                result = self.read_trx(report_bytes(["Passed"], omit=name))
                self.assertNotEqual(0, result.returncode, result.stdout)

    def test_counters_must_match_the_actual_result_rows(self) -> None:
        for override in ({"total": "2"}, {"executed": "2"}, {"passed": "0"},
                         {"failed": "1"}, {"passed": "-1"}, {"passed": "invalid"},
                         {"notExecuted": "1"}):
            with self.subTest(override=override):
                result = self.read_trx(report_bytes(["Passed"], overrides=override))
                self.assertNotEqual(0, result.returncode, result.stdout)

    def test_duplicate_execution_and_unknown_outcomes_fail_closed(self) -> None:
        for content in (report_bytes(["Passed", "Passed"], duplicate_execution=True),
                        report_bytes(["Passed", "Inconclusive"]), b"<broken"):
            with self.subTest(content=content):
                result = self.read_trx(content)
                self.assertNotEqual(0, result.returncode, result.stdout)

    def foreground_cmake(self):
        """Use the configured CMake, falling back to the build script's example installation."""
        cmake = os.environ.get("MR_CMAKE_EXE") or shutil.which("cmake")
        if not cmake:
            build = (REPO / "scripts/build.ps1").read_text(encoding="utf-8-sig")
            cmake = build.split("Get-ToolchainPath 'MR_CMAKE_EXE'", 1)[1].split("'")[1]
        self.assertTrue(Path(cmake).is_file(), "CMake is required for native test dispatch")
        return cmake, REPO / "tests/Desktop.Tests/support/run_foreground_test.cmake"

    def test_foreground_guard_only_launches_on_dedicated_windows(self):
        cmake, guard = self.foreground_cmake()
        with tempfile.TemporaryDirectory(prefix="mr foreground ") as folder:
            # A harmless stand-in records the exact forwarded arguments. No windows are opened.
            probe = Path(folder) / "probe.py"
            probe.write_text("import json, pathlib, sys\n"
                             "pathlib.Path('called.json').write_text(json.dumps(sys.argv[1:]))\n"
                             "sys.exit(int(sys.argv[1]))\n", encoding="utf-8")
            marker = Path(folder) / "called.json"
            host = "fixture-worker"
            log = Path(folder) / "original log.txt"
            hosted = {"GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "github-hosted", "RUNNER_OS": "Windows"}
            for env, launch, code in (
                ({}, False, 0),
                ({"MR_FOREGROUND_TEST_MACHINE": host}, False, 0),
                ({"MR_FOREGROUND_TEST_SHARE": folder}, False, 0),
                (dict(hosted, RUNNER_ENVIRONMENT="self-hosted"), False, 0),
                (hosted, True, 0),
                (hosted, True, 7),
                (dict(hosted, MR_FOREGROUND_TEST_MACHINE=host), False, 0),
            ):
                with self.subTest(env=env):
                    marker.unlink(missing_ok=True)
                    clean = {k: v for k, v in os.environ.items()
                             if k not in {*hosted, "MR_FOREGROUND_TEST_MACHINE",
                                          "MR_FOREGROUND_TEST_SHARE"}}
                    result = subprocess.run(
                        [cmake, f"-DMR_COMMAND={sys.executable}", f"-DMR_SUITE={probe}",
                         f"-DMR_CASE={code}", f"-DMR_LOG={log}", "-P", str(guard)],
                        cwd=folder, env={**clean, **env, "MR_PYTHON_EXE": sys.executable}, capture_output=True, timeout=20)
                    self.assertEqual(launch, marker.exists(), result.stderr)
                    self.assertEqual(launch and code == 0, result.returncode == 0, result.stderr)
                    if launch:
                        self.assertEqual([str(code), "-o", f"{log},txt"], json.loads(marker.read_text()))
                    else:
                        self.assertIn(b"FOREGROUND_TEST_INCOMPLETE", result.stderr)

    def test_foreground_cmake_round_trip_preserves_failure_and_log(self):
        # Exercise the real CMake -> isolated Python client interface. Only the reply is simulated.
        cmake, guard = self.foreground_cmake()
        slot = "automaticNativeWindowDoesNotStealForeground"
        with tempfile.TemporaryDirectory(prefix="mr foreground client ") as folder:
            queue = Path(folder)
            binary = queue / "fixture.bin"
            binary.write_bytes(b"not executable")
            log = queue / "received log.txt"
            env = dict(os.environ, MR_PYTHON_EXE=sys.executable, MR_FOREGROUND_TEST_MACHINE="Fixture-Worker",
                       MR_FOREGROUND_TEST_SHARE=folder)
            command = [cmake, f"-DMR_COMMAND={binary}", "-DMR_SUITE=RecoveryUi", f"-DMR_CASE={slot}",
                       f"-DMR_LOG={log}", "-P", str(guard)]
            for success in (True, False):
                with self.subTest(success=success), subprocess.Popen(
                        command, cwd=folder, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as client:
                    deadline = time.monotonic() + 10
                    while client.poll() is None and time.monotonic() < deadline:
                        request = next(queue.glob("*.request"), None)
                        if request:
                            break
                        time.sleep(0.05)
                    else:
                        self.fail(f"No request from the CMake client (exit {client.poll()})")
                    job = json.loads(request.read_bytes())
                    self.assertEqual(job["test"], "MentorRecorderRecoveryUiNative_" + slot)
                    self.assertEqual(job["machine"], "fixture-worker")
                    rows = ["initTestCase()", slot + "()", "cleanupTestCase()"]
                    output = "".join(f"PASS   : RecoveryUiTests::{row}\n" for row in rows)
                    output += "Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 1ms\n"
                    if not success:
                        output = "FAIL!  : RecoveryUiTests::" + slot + "()"
                    message = {"job": job, "worker": job["machine"], "log": output,
                               "status": "passed" if success else "failed"}
                    temp = request.with_suffix(".tmp")
                    temp.write_text(json.dumps(message), encoding="utf-8")
                    temp.rename(request.with_suffix(".result"))
                    _, err = client.communicate(timeout=15)
                    self.assertEqual(client.returncode == 0, success, err)
                    self.assertEqual(log.read_text(encoding="utf-8"), output)
                    if not success:
                        self.assertIn(b"FOREGROUND_TEST_FAILED", err)
                        self.assertNotIn(b"FOREGROUND_TEST_INCOMPLETE", err)

    def test_foreground_exchange_checks_job_identity_inputs_and_all_qt_rows(self):
        spec = importlib.util.spec_from_file_location("foreground_tests", REPO / "scripts/foreground-tests.py")
        relay = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(relay)
        with tempfile.TemporaryDirectory(prefix="mr foreground pair ") as folder:
            # Match the worker's canonical queue path even when TEMP uses an 8.3 alias.
            root = Path(folder).resolve()
            share = root / "queue"
            share.mkdir()
            directory = root / "tests/Desktop.Tests"
            directory.mkdir(parents=True)
            binary = directory / "MentorRecorderDesktopShellTests.exe"
            binary.write_bytes(b"provisioned binary")
            qml = root / "src/Desktop/qml/Main.qml"
            qml.parent.mkdir(parents=True)
            qml.write_text("// provisioned")
            sdk = root / "sdk"
            for relative in ("bin/Qt6Core.dll", "plugins/platforms/qwindows.dll",
                             "qml/QtQuick/qmldir", "mingw/libstdc++-6.dll"):
                dll = sdk / relative
                dll.parent.mkdir(parents=True, exist_ok=True)
                dll.touch()
            self.enterContext(patch.dict(os.environ, MR_QT_PREFIX=str(sdk), MR_MINGW_BIN=str(sdk / "mingw")))
            relay.configure_runtime(share)
            for overlapping in (share, share / "binary", share.parent):
                with self.assertRaises(ValueError):
                    relay.check_local_input(overlapping, share)
            relay.ROOT = root
            relay.HOST = "client"
            log = root / "result.txt"
            warning, recovery = relay.CASES
            recorded = {
                warning: ["visible-behind-game", "hidden", "minimized"],
                recovery: [""],
            }

            def simulate(case, fault):
                suite, slot = case.removeprefix("MentorRecorder").split("Native_")
                rows = ["initTestCase()", *(f"{slot}({tag})" for tag in recorded[case]), "cleanupTestCase()"]
                lines = [f"PASS   : {suite}Tests::{row}" for row in rows]
                lines.append(f"Totals: {len(rows)} passed, 0 failed, 0 skipped, 0 blacklisted, 10ms")
                if fault == "row":
                    lines[1] = lines[2]
                if fault == "skip":
                    lines[-1] = lines[-1].replace("0 skipped", "1 skipped")

                def fake_qt(command, **kwargs):
                    self.assertEqual(command[:4], [str(binary), suite, slot, "-o"])
                    self.assertEqual(kwargs["env"]["QT_QPA_PLATFORM"], "windows")
                    self.assertEqual(kwargs["env"]["PATH"].split(os.pathsep)[:2],
                                     [str(sdk / "mingw"), str(sdk / "bin")])
                    self.assertEqual(kwargs["env"]["QT_PLUGIN_PATH"], str(sdk / "plugins"))
                    self.assertEqual(kwargs["env"]["QML_IMPORT_PATH"], str(sdk / "qml"))
                    self.assertEqual(kwargs["timeout"], 120)
                    self.assertEqual(kwargs["cwd"], directory)
                    if fault == "timeout":
                        raise subprocess.TimeoutExpired(command, 120)
                    relative_log = Path(command[4].removesuffix(",txt"))
                    self.assertFalse(relative_log.is_absolute())
                    self.assertTrue(str(relative_log).isascii())
                    (directory / relative_log).write_text("\n".join(lines), encoding="utf-8")
                    if fault == "changed-during-run":
                        qml.write_text("// replaced during execution " + case)
                    return subprocess.CompletedProcess(command, 8 if fault == "exit" else 0)

                def dispatch(_):
                    request, = share.glob("*.request")
                    if fault in ("binary", "qml"):
                        path = binary if fault == "binary" else qml
                        path.write_bytes(path.read_bytes() + b"changed")
                    with patch.object(relay, "HOST", "guest"), patch.object(subprocess, "run", fake_qt):
                        relay.run_request(request, root)
                    if fault == "changed-during-run":
                        reply = json.loads(request.with_suffix(".result").read_bytes())
                        self.assertEqual(reply["status"], "incomplete")
                        self.assertIn("Worker test input changed", reply["reason"])
                    if fault in ("id", "machine", "test", "fingerprint", "worker"):
                        result = request.with_suffix(".result")
                        reply = json.loads(result.read_bytes())
                        if fault == "worker":
                            reply["worker"] = "other"
                        else:
                            reply["job"][fault] = "other"
                        result.write_text(json.dumps(reply), encoding="utf-8")

                with patch.object(relay.time, "sleep", dispatch), patch("builtins.print"):
                    relay.submit(share, "guest", case, binary, log)
                self.assertEqual(log.read_text().splitlines(), lines)

            for test in (warning, recovery):
                simulate(test, None)
                for fault in ("row", "skip", "exit", "timeout"):
                    with self.subTest(test=test, fault=fault), self.assertRaises(relay.NativeFailure):
                        simulate(test, fault)
                for fault in ("id", "machine", "worker", "test", "fingerprint", "binary", "qml",
                              "changed-during-run"):
                    with self.subTest(test=test, fault=fault), self.assertRaises(ValueError) as error:
                        simulate(test, fault)
                    self.assertNotIsInstance(error.exception, relay.NativeFailure)
                self.assertEqual([], list(share.iterdir()))
            request = share / ("a" * 32 + ".request")
            valid = {"version": 1, "id": request.stem, "test": warning, "client": "other",
                     "machine": relay.HOST, "fingerprint": relay.fingerprint(binary)}
            with patch.object(subprocess, "run") as run:
                for bad in ({"test": "other"}, {"machine": "wrong"}, {"command": "other"},
                            {"client": "CLIENT"}, {"id": "wrong"}, {}):
                    request.write_text(json.dumps({**valid, **bad}), encoding="utf-8")
                    if not bad:
                        os.utime(request, (1, 1))
                    relay.run_request(request, root)
                    self.assertTrue(request.exists())
                    run.assert_not_called()
                request.unlink()

            with self.assertRaises(ValueError):
                relay.submit(share, "client", warning, binary, log)
            with patch.object(relay.time, "monotonic", side_effect=[0, 11]), self.assertRaises(TimeoutError):
                relay.submit(share, "guest", warning, binary, log)
            self.assertEqual([], list(share.iterdir()))

            def claim_without_reply(_):
                for pending in share.glob("*.request"):
                    pending.unlink()

            # A worker may have claimed the job while its result is not yet visible over SMB.
            with patch.object(relay.time, "monotonic", side_effect=[0, 1, 11, 145]), \
                    patch.object(relay.time, "sleep", side_effect=claim_without_reply) as wait, \
                    self.assertRaises(TimeoutError):
                relay.submit(share, "guest", warning, binary, log)
            self.assertEqual(wait.call_count, 2)

    def test_qt_completion_requires_actual_positive_footer(self) -> None:
        result = self.run_reader("Read-RequiredQtTestTotals", "Totals: 42 passed, 0 failed, 0 skipped, 123ms")
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual({"Passed": 42, "Failed": 0, "Skipped": 0}, json.loads(result.stdout))

    def test_native_traditional_dpi_must_report_a_completed_qt_log(self) -> None:
        # Execute only the required-case checks, with CTest's empty GUI stdout and a real Qt log.
        name = "MentorRecorderNavigationTraditionalDpi"
        with tempfile.TemporaryDirectory(prefix="mr dpi result ") as folder:
            log = Path(folder) / "tests/Desktop.Tests" / (name + ".qtlog.txt")
            log.parent.mkdir(parents=True)
            code = f"""
$ErrorActionPreference = 'Stop'
$BuildDir = {ps_literal(folder)}
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile({ps_literal(SCRIPT)}, [ref]$tokens, [ref]$errors)
foreach ($stmt in $ast.EndBlock.Statements) {{
    if (($stmt -is [Management.Automation.Language.AssignmentStatementAst] -and
         $stmt.Left.Extent.Text -in '$ForegroundCTests', '$NoSkipCTests') -or
        ($stmt -is [Management.Automation.Language.FunctionDefinitionAst] -and
         $stmt.Name -in 'Read-RequiredQtTestTotals', 'Get-QtTestLogPaths')) {{
        . ([scriptblock]::Create($stmt.Extent.Text))
    }}
}}
$checks = @($ast.FindAll({{ param($node)
    $node -is [Management.Automation.Language.ForEachStatementAst] -and
    $node.Condition.Extent.Text -eq '$NoSkipCTests' -and $node.Body.Extent.Text.Contains('Read-RequiredQtTestTotals')
}}, $true))
if ($checks.Count -ne 1) {{ throw 'Missing required-case checks' }}
if ('{name}' -notin $NoSkipCTests) {{ throw 'Missing native DPI gate' }}
$NoSkipCTests = @('{name}')
$cases = @([pscustomobject]@{{ name = '{name}'; 'system-out' = '' }})
$code = 0
. ([scriptblock]::Create($checks[0].Extent.Text))
exit $code
"""
            for skipped in (None, 1, 0):
                if skipped is not None:
                    log.write_text(f"Totals: {3 - skipped} passed, 0 failed, {skipped} skipped, 2ms\n")
                with self.subTest(skipped=skipped):
                    result = subprocess.run([self.shell, "-NoProfile", "-NonInteractive", "-Command", code],
                                            capture_output=True, timeout=30)
                    self.assertEqual(0 if skipped == 0 else 1, result.returncode, result.stderr)
                    self.assertIn(name.encode(), result.stdout)

    def test_qt_absent_skipped_failed_or_ambiguous_completion_is_rejected(self) -> None:
        for output in ("", "Collector.exe exists", "Totals: 0 passed, 0 failed, 1 skipped",
                       "Totals: 1 passed, 1 failed, 0 skipped", "Totals: 2 passed, 0 failed, 1 skipped",
                       "Totals: 1 passed, 0 failed, 0 skipped\nTotals: 2 passed, 0 failed, 0 skipped"):
            with self.subTest(output=output):
                result = self.run_reader("Read-RequiredQtTestTotals", output)
                self.assertNotEqual(0, result.returncode, result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
