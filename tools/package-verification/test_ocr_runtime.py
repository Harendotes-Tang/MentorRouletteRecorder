#!/usr/bin/env python3
"""Exercise OCR deployment refusal boundaries with a tiny pinned local payload."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

REPO = Path(__file__).resolve().parents[2]
AST_FIXTURE = Path(__file__).with_name("package-script-ast.ps1").resolve()


def ps(value):
    return "'" + str(value).replace("'", "''") + "'"


@unittest.skipUnless(os.name == "nt", "Windows OCR deployment")
class OcrRuntimeTests(unittest.TestCase):
    def setUp(self):
        self.shell = shutil.which("pwsh")
        self.assertIsNotNone(self.shell, "PowerShell 7 is required")
        self.temp = tempfile.TemporaryDirectory(prefix="mr ocr staging ")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.repo = self.root / "repository"
        self.runtime = self.root / "source"
        self.manifest_path = self.repo / "docs/licenses/ocr/dependency-manifest.json"
        self.manifest_path.parent.mkdir(parents=True)
        files = []
        for name in ("local-ai-ocr.exe", "models/PP-OCRv6_det_small.onnx",
                     "models/PP-OCRv6_rec_small.onnx", "models/ch_ppocr_mobile_v2.0_cls_mobile.onnx",
                     "licenses/fixture.txt"):
            data = ("pinned " + name).encode()
            path = self.runtime / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            files.append(dict(path=name, bytes=len(data), sha256=hashlib.sha256(data).hexdigest(),
                              component="fixture", source="fixture-local-input"))
        self.manifest = dict(schema_version=2, cache_id="fixture-1", files=files,
                             runtime=dict(version="fixture", entry_point="local-ai-ocr.exe",
                                          model_directory="models"),
                             components=[dict(id="fixture", name="Fixture", licence="MIT",
                                              source="https://example.test/fixture", texts=["fixture.txt"],
                                              embedded_in=[])])
        self.write_manifest()

    def write_manifest(self):
        self.manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")

    def run_ps(self, body, expect_success=True):
        script = self.root / "probe.ps1"
        script.write_text(
            "$ErrorActionPreference='Stop'\nSet-StrictMode -Version Latest\n"
            "trap { [Console]::Error.WriteLine($_.Exception.Message); exit 1 }\n"
            f". {ps(REPO / 'scripts/ocr-runtime.ps1')}\n"
            f"$repo={ps(self.repo)}\n$source={ps(self.runtime)}\n" + body,
            encoding="utf-8-sig")
        run = subprocess.run([self.shell, "-NoProfile", "-NonInteractive", "-File", str(script)],
                             capture_output=True, timeout=30)
        output = (run.stdout + run.stderr).decode("utf-8", errors="replace")
        if expect_success:
            self.assertEqual(0, run.returncode, output)
        else:
            self.assertNotEqual(0, run.returncode, output)
        return output

    def test_install_copies_only_pinned_files_and_manifest(self):
        target = self.root / "desktop"
        self.run_ps(f"$env:MR_OCR_DIR=$source\nInstall-OcrRuntime -DestinationDirectory {ps(target)} -RepoRoot $repo")
        expected = {file["path"] for file in self.manifest["files"]} | {"OCR-DEPENDENCIES.json"}
        self.assertEqual(expected, {path.relative_to(target / "ocr").as_posix()
                                    for path in (target / "ocr").rglob("*") if path.is_file()})
        for file in self.manifest["files"]:
            self.assertEqual(file["sha256"], hashlib.sha256((target / "ocr" / file["path"]).read_bytes()).hexdigest())

    def test_component_archive_has_only_the_pinned_files_manifest_and_matching_checksum(self):
        archive = self.root / "MentorRecorder-9.9.9-ocr-win-x64.zip"
        package = f"""
. {ps(AST_FIXTURE)}
$env:MR_OCR_DIR = {ps(self.runtime)}
$RepoRoot = $repo
$OutputRoot = {ps(self.root)}
$Version = '9.9.9'
Invoke-Expression (Get-Assignments @('$OcrZipPath', '$OcrZipHashPath', '$ForbiddenMediaPatterns'))
Invoke-Expression (Get-FunctionDefinitions @('New-OcrComponentArchive', 'Get-ArtifactChecksumLine',
    'Assert-NoForbiddenPayload', 'Test-ForbiddenMediaFile', 'Assert-NoLocalPathLeak'))
New-OcrComponentArchive $OcrZipPath
Get-ArtifactChecksumLine $OcrZipPath | Set-Content -LiteralPath $OcrZipHashPath -Encoding ascii
"""
        self.run_ps(package)
        expected = {"ocr/" + f["path"]: (self.runtime / f["path"]).read_bytes() for f in self.manifest["files"]}
        expected["ocr/OCR-DEPENDENCIES.json"] = self.manifest_path.read_bytes()
        with zipfile.ZipFile(archive) as z:
            self.assertCountEqual(z.namelist(), expected)
            for name, data in expected.items():
                self.assertEqual(z.read(name), data)
        checksum = archive.with_name(archive.name + ".sha256")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.assertEqual(checksum.read_text().strip(), f"{digest}  {archive.name}")
        archive.unlink()
        (self.runtime / "local-ai-ocr.exe").write_bytes(b"changed")
        self.assertIn("固定清单不一致", self.run_ps(package, expect_success=False))
        self.assertFalse(archive.exists())

    def test_base_package_refuses_a_bundled_runtime(self):
        stage = self.root / "stage"
        for name in (
            "MentorRecorder.Collector.exe", "MentorRecorder.Desktop.exe", "Qt6Multimedia.dll",
            "multimedia/windowsmediaplugin.dll", "LICENSE", "THIRD_PARTY_NOTICES.md",
            "README.md", "README.zh-TW.md", "README.en.md", "README.ja.md", "CHANGELOG.md",
            "SOURCE_CODE.md", "BUILD-METADATA.json", "SHA256SUMS.txt", "docs/privacy-boundary.md",
            "docs/release-checklist.md", "docs/third-party-licenses.md",
        ):
            file = stage / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.touch()
        check = f"""
. {ps(AST_FIXTURE)}
$stage = {ps(stage)}
Invoke-Expression (Get-Assignments @('$PackagedRootDocs'))
Invoke-Expression (Get-FunctionDefinitions @('Assert-RequiredContent'))
Assert-RequiredContent $stage
"""
        self.run_ps(check)
        (stage / "ocr").mkdir()
        self.assertIn("OCR", self.run_ps(check, expect_success=False))

    def test_manifest_rejects_pillow_math_even_if_pinned(self):
        entry = dict(self.manifest["files"][0], path="_internal/PIL/_imaging.cp312-win_amd64.pyd")
        self.manifest["files"].append(entry)
        self.write_manifest()
        check = "Read-OcrDependencyManifest -RepoRoot $repo | Out-Null"
        self.run_ps(check)
        for name in ("_imagingmath.cp312-win_amd64.pyd", "_IMAGINGMATH.PYD", "ImageMath.pyc"):
            with self.subTest(name=name):
                entry["path"] = "_internal/PIL/" + name
                self.write_manifest()
                self.assertIn("PIL.ImageMath", self.run_ps(check, expect_success=False))

    def test_ocr_probe_uses_the_bounded_process_and_rejects_partial_output(self):
        output = self.run_ps(
            "function Invoke-PackageVerificationProcess($StartInfo, $TimeoutSeconds) {\n"
            "  if ($TimeoutSeconds -ne 30 -or $StartInfo.Environment.ContainsKey('PYTHONPATH')) { throw 'bad probe' }\n"
            "  [pscustomobject]@{TimedOut=$true; ExitCode=0; Stdout='partial'; Stderr=''}\n"
            "}\n"
            "$env:PYTHONPATH='untrusted'\n"
            "Invoke-OcrRuntimeProcess -RuntimeDirectory $source -Arguments @('--version')\n",
            expect_success=False)
        self.assertIn("30 秒", output)
        self.assertNotIn("partial", output)

    def test_helper_launch_preserves_extended_local_and_unc_paths(self):
        # Intercept at the process factory: the tiny deployment fixture is not
        # executable and no network share or external process is accessed.
        for runtime, expected in (
            (r"C:\owned runtime\中文", r"\\?\C:\owned runtime\中文\local-ai-ocr.exe"),
            (r"\\server\share\owned runtime", r"\\?\UNC\server\share\owned runtime\local-ai-ocr.exe"),
            (r"\\?\C:\owned runtime", r"\\?\C:\owned runtime\local-ai-ocr.exe"),
            (r"\\?\UNC\server\share\owned runtime", r"\\?\UNC\server\share\owned runtime\local-ai-ocr.exe"),
        ):
            with self.subTest(runtime=runtime):
                captured = self.root / "captured-program.json"
                self.run_ps(
                    "$script:observedProgram=$null\n"
                    "function New-IsolatedPackageStartInfo {\n"
                    "  param($Executable,$WorkingDirectory,$Arguments)\n"
                    "  $script:observedProgram=$Executable\n"
                    "  throw 'CapturedOwnedOcrInvocation'\n"
                    "}\n"
                    "try {\n"
                    f"  Invoke-OcrRuntimeProcess -RuntimeDirectory {ps(runtime)} -Arguments @('--version')\n"
                    "  throw 'Expected process-factory interception'\n"
                    "} catch {\n"
                    "  if ($_.Exception.Message -ne 'CapturedOwnedOcrInvocation') { throw }\n"
                    "}\n"
                    f"$script:observedProgram | ConvertTo-Json -Compress | Set-Content -LiteralPath {ps(captured)} -Encoding utf8\n")
                self.assertEqual(expected, json.loads(captured.read_text(encoding="utf-8-sig")))

    def test_registered_legacy_runtime_is_replaced_without_bundling_old_engine(self):
        target = self.root / "desktop"
        self.run_ps(f"$env:MR_OCR_DIR=$source\nInstall-OcrRuntime -DestinationDirectory {ps(target)} -RepoRoot $repo")
        old = json.loads(json.dumps(self.manifest))
        old["schema_version"] = 1
        old["runtime"]["version"] = "legacy-tesseract"
        old["files"].append(dict(path="tesseract.exe"))
        (target / "ocr/tesseract.exe").write_bytes(b"old engine")
        (target / "ocr/OCR-DEPENDENCIES.json").write_text(json.dumps(old), encoding="utf-8")
        self.run_ps(f"$env:MR_OCR_DIR=$source\nInstall-OcrRuntime -DestinationDirectory {ps(target)} -RepoRoot $repo")
        self.assertFalse((target / "ocr/tesseract.exe").exists())
        self.assertTrue((target / "ocr/local-ai-ocr.exe").is_file())

    def test_tampered_missing_and_extra_files_are_rejected_before_destination_changes(self):
        # N2-7 (audit 2026-11-03): the target does not exist yet, so nothing about it can refuse the
        # copy; each refusal must be the source check's own, named by its message. (A target holding
        # an unregistered file is refused for that alone: test_valid_source_does_not_erase_...)
        destination = self.root / "destination"
        body = ("[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)\n"
                f"Copy-PinnedOcrRuntime -SourceDirectory $source -TargetDirectory {ps(destination)} -RepoRoot $repo")
        victim = self.runtime / "local-ai-ocr.exe"
        original = victim.read_bytes()
        victim.write_bytes(bytes(byte ^ 1 for byte in original))  # same size: only the SHA-256 differs
        self.assertIn("离线 OCR 文件与固定清单不一致，拒绝使用: local-ai-ocr.exe", self.run_ps(body, False))
        self.assertFalse(destination.exists())
        victim.unlink()
        self.assertIn("离线 OCR 缺少 local-ai-ocr.exe", self.run_ps(body, False))
        self.assertFalse(destination.exists())
        victim.write_bytes(original)
        (self.runtime / "undeclared.dll").write_bytes(b"extra")
        self.assertIn("离线 OCR 目录含有清单之外的文件，拒绝部署: undeclared.dll", self.run_ps(body, False))
        self.assertFalse(destination.exists())
        # Guards the harness: the same copy of the intact source succeeds.
        (self.runtime / "undeclared.dll").unlink()
        self.run_ps(body)
        self.assertTrue((destination / "local-ai-ocr.exe").is_file())

    def test_bad_manifest_paths_and_uncovered_components_are_rejected(self):
        original = json.loads(json.dumps(self.manifest))
        for path in ("../escape.dll", "models/../escape.dll", "C:/escape.dll", "models/./x", "models\\x"):
            with self.subTest(path=path):
                self.manifest = json.loads(json.dumps(original))
                self.manifest["files"][0]["path"] = path
                self.write_manifest()
                self.run_ps("Read-OcrDependencyManifest -RepoRoot $repo | Out-Null", False)
        self.manifest = json.loads(json.dumps(original))
        self.manifest["files"][0]["component"] = "unlicensed"
        self.write_manifest()
        self.run_ps("Read-OcrDependencyManifest -RepoRoot $repo | Out-Null", False)
        self.manifest = json.loads(json.dumps(original))
        self.manifest["components"][0]["texts"] = ["missing.txt"]
        self.write_manifest()
        self.run_ps("Read-OcrDependencyManifest -RepoRoot $repo | Out-Null", False)

    def test_source_target_overlap_is_rejected_without_removal(self):
        for target in (self.runtime, self.runtime / "child", self.root):
            with self.subTest(target=target):
                self.run_ps(f"Copy-PinnedOcrRuntime -SourceDirectory $source -TargetDirectory {ps(target)} -RepoRoot $repo", False)
                self.assertTrue((self.runtime / "local-ai-ocr.exe").is_file())

    def test_links_in_source_or_target_are_rejected_without_touching_referent(self):
        outside = self.root / "outside"
        outside.mkdir()
        sentinel = outside / "preserved.txt"
        sentinel.write_text("outside data")
        target = self.root / "target"
        output = self.run_ps(
            f"New-Item -ItemType Junction -Path {ps(target)} -Target {ps(outside)} | Out-Null\n"
            f"Copy-PinnedOcrRuntime -SourceDirectory $source -TargetDirectory {ps(target)} -RepoRoot $repo", False)
        self.assertIn("OCR", output)
        self.assertEqual("outside data", sentinel.read_text())
        self.run_ps(
            f"New-Item -ItemType Junction -Path (Join-Path $source 'linked') -Target {ps(outside)} | Out-Null\n"
            "Assert-OcrRuntime -RuntimeDirectory $source -RepoRoot $repo | Out-Null", False)
        self.assertEqual("outside data", sentinel.read_text())

    def test_deployed_manifest_tamper_is_rejected(self):
        deployed = self.runtime / "OCR-DEPENDENCIES.json"
        deployed.write_text("{}", encoding="utf-8")
        self.run_ps("Assert-OcrRuntime -RuntimeDirectory $source -RepoRoot $repo | Out-Null", False)

    def test_valid_source_does_not_erase_unregistered_target_files(self):
        target = self.root / "configured-existing-folder"
        target.mkdir()
        sentinel = target / "user-file.txt"
        sentinel.write_text("preserve")
        self.run_ps(f"Copy-PinnedOcrRuntime -SourceDirectory $source -TargetDirectory {ps(target)} -RepoRoot $repo", False)
        self.assertEqual("preserve", sentinel.read_text())
        # An otherwise valid deployment marker cannot claim an extra local file.
        target = self.root / "desktop"
        self.run_ps(f"$env:MR_OCR_DIR=$source\nInstall-OcrRuntime -DestinationDirectory {ps(target)} -RepoRoot $repo")
        sentinel = target / "ocr/user-file.txt"
        sentinel.write_text("preserve")
        self.run_ps(f"$env:MR_OCR_DIR=$source\nInstall-OcrRuntime -DestinationDirectory {ps(target)} -RepoRoot $repo", False)
        self.assertEqual("preserve", sentinel.read_text())

    def test_cache_id_cannot_escape_and_relative_environment_override_is_resolved(self):
        self.run_ps(
            "$env:MR_OCR_DIR='relative/runtime'\n"
            "$actual=Get-OcrRuntimeDirectory -RepoRoot $repo\n"
            "if (-not [IO.Path]::IsPathRooted($actual)) { throw 'relative override is not absolute' }\n"
            f"$expected=[IO.Path]::GetFullPath({ps(self.repo / 'relative' / 'runtime')})\n"
            "if ($actual -ne $expected) { throw \"relative override failed: actual=$actual; expected=$expected\" }")
        self.manifest["cache_id"] = "../escape"
        self.write_manifest()
        self.run_ps("Read-OcrDependencyManifest -RepoRoot $repo | Out-Null", False)


if __name__ == "__main__":
    unittest.main(verbosity=2)
