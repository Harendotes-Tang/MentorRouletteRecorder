#!/usr/bin/env python3
"""Every package a workflow runs through npx names one exact version (audit 2026-10-20, M-4).

``npx --yes markdownlint-cli`` installed whatever release was newest on npm at every run, so a
compromised or breaking release ran in CI with the checkout's token and could flip the required
"Markdown lint" check. A version written as ``name@X.Y.Z`` changes only in a reviewed commit.

CI and local CTest runs share the same bounded scheduler and exclusive test policy.
"""

from __future__ import annotations

from pathlib import Path
import re
import unittest


REPO = Path(__file__).resolve().parents[2]
WORKFLOWS = REPO / ".github" / "workflows"
NPX = re.compile(r"(?<![\w-])npx(?![\w-])(?P<rest>[^\r\n#]*)")
EXACT = re.compile(r"^(?:@[a-z0-9][\w.-]*/)?[a-z0-9][\w.-]*@\d+\.\d+\.\d+$")


def npx_packages(text: str) -> list[str]:
    """The package argument of every npx call outside a comment line: its first non-option word."""
    packages = []
    for line in text.splitlines():
        if line.lstrip().startswith("#"):
            continue
        for match in NPX.finditer(line):
            words = [word.strip("'\"") for word in match.group("rest").split()]
            packages.append(next((word for word in words if not word.startswith("-")), ""))
    return packages


class WorkflowPinTests(unittest.TestCase):
    def test_the_parser_reads_the_package_argument(self):
        # Guards the check below: an unpinned call must be seen as one.
        self.assertEqual(["markdownlint-cli"], npx_packages("# npx would install anything\n"
                                                            "run: npx --yes markdownlint-cli 'README.md'"))
        self.assertFalse(EXACT.match("markdownlint-cli"))
        self.assertFalse(EXACT.match("markdownlint-cli@latest"))
        self.assertFalse(EXACT.match("markdownlint-cli@^0.49.1"))
        self.assertTrue(EXACT.match("markdownlint-cli@0.49.1"))

    def test_every_npx_package_names_an_exact_version(self):
        workflows = sorted(WORKFLOWS.glob("*.yml")) + sorted(WORKFLOWS.glob("*.yaml"))
        self.assertTrue(workflows, f"no workflow found under {WORKFLOWS}")
        found = 0
        for workflow in workflows:
            for package in npx_packages(workflow.read_text(encoding="utf-8")):
                found += 1
                with self.subTest(workflow=workflow.name, package=package):
                    self.assertRegex(package, EXACT)
        self.assertGreater(found, 0, "the markdownlint step no longer runs through npx; update this test")

    def test_ctest_has_a_shared_cap_and_exclusive_defaults(self):
        script = (REPO / "scripts" / "test.ps1").read_text(encoding="utf-8-sig")
        call = script[script.index("$ctestOutput = & $CTestExe"):]
        self.assertIn("--parallel $desktopJobs", call[:call.index("2>&1")])
        self.assertIn("$desktopJobs = [Math]::Min(4, [Environment]::ProcessorCount)", script)
        self.assertIn("MR_TEST_SERIAL", script)
        cmake = (REPO / "tests/Desktop.Tests/CMakeLists.txt").read_text(encoding="utf-8-sig")
        self.assertIn("MR_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/data/${mr_test}", cmake)
        self.assertIn("MR_TEST_SETTINGS_SCOPE=ctest-${mr_test}", cmake)
        self.assertIn("set_tests_properties(${MR_ALL_DESKTOP_TESTS} PROPERTIES RUN_SERIAL TRUE)", cmake)
        isolated = cmake.split("set(MR_ISOLATED_SUITES", 1)[1].split(")", 1)[0].split()
        for name in ("IpcIntegration", "IpcClient", "CollectorLease", "Lifecycle", "Motion",
                     "NavigationTraditionalDpi", "RecordingWarningWindow", "RecoveryUi",
                     "HistoryColumns", "OverlayRunRows", "DisplayTimeZone", "DutyCommunityLibrary",
                     "DutyCommunitySubmission", "EvidenceCandidateRound"):
            self.assertNotIn(name, isolated)
        self.assertIn("RUN_SERIAL FALSE LABELS mr-isolated", cmake)
        self.assertIn("${MR_NATIVE_DESKTOP_TESTS} PROPERTIES RUN_SERIAL TRUE", cmake)
        for workflow in sorted(WORKFLOWS.glob("*.yml")):
            with self.subTest(workflow=workflow.name):
                self.assertNotIn("CTEST_PARALLEL_LEVEL:", workflow.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
