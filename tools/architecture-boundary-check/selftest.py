#!/usr/bin/env python3
"""Positive and negative fixture tests for architecture-boundary-check."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


CHECKER = Path(__file__).with_name("check.py")


class Fixture:
    def __init__(self, root: Path) -> None:
        self.root = root
        self.write("src/Collector/Collector.csproj", "<Project><ItemGroup /></Project>\n")
        self.write(
            "src/Collector/Domain/Good.cs",
            "using System;\nusing MentorRecorder.Collector.Domain.Time;\n"
            "namespace MentorRecorder.Collector.Domain;\n"
            "public sealed class Good { public string Text => \"Ipc.ErrorCodes\"; }\n",
        )
        self.write(
            "src/Collector/Ipc/ErrorCodes.cs",
            "namespace MentorRecorder.Collector.Ipc; public static class ErrorCodes {}\n",
        )
        self.write(
            "src/Collector/Storage/Good.cs",
            "using MentorRecorder.Collector.Ipc;\n"
            "namespace MentorRecorder.Collector.Storage;\n"
            "class Good { object Value => EnumWire.ToWire(0); }\n",
        )
        self.write("src/Desktop/qml/pages/HistoryPage.qml", "import QtQuick\nItem {}\n")
        self.write("src/Desktop/qml/pages/DashboardPage.qml", "import QtQuick\nItem {}\n")
        self.write(
            "src/Desktop/cpp/WorkflowHelper.h",
            "#pragma once\n// class AppController;\nconst char *description = \"TtsService HistoryPage\";\n",
        )
        for controller in ("HistoryController", "StatisticsController"):
            self.write(
                f"src/Desktop/cpp/{controller}.h",
                f"#pragma once\n#include \"WorkflowHelper.h\"\nnamespace mr {{ class {controller} {{}}; }}\n",
            )
            self.write(
                f"src/Desktop/cpp/{controller}.cpp",
                f"#include \"{controller}.h\"\n// AppController must remain absent.\n",
            )
        self.write(
            "src/Desktop/cpp/workflows/RunCompletionCoordinator.h",
            "#pragma once\n#include <QObject>\nclass RunCompletionCoordinator {};\n",
        )
        self.write(
            "src/Desktop/cpp/workflows/RunCompletionCoordinator.cpp",
            '#include "RunCompletionCoordinator.h"\n',
        )
        for controller in ("workflows/DailyBackupScheduler",
                           "workflows/HistoryImageCleanupController",
                           "ImportPreviewClient", "ScreenshotImportStaging"):
            name = Path(controller).name
            self.write(f"src/Desktop/cpp/{controller}.h", f"#pragma once\nclass {name} {{}};\n")
            self.write(f"src/Desktop/cpp/{controller}.cpp", f'#include "{name}.h"\n')

    def write(self, relative: str, content: str | bytes) -> Path:
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(content, bytes):
            path.write_bytes(content)
        else:
            path.write_text(content, encoding="utf-8")
        return path

    def run(self) -> tuple[int, dict[str, object], str]:
        result = subprocess.run(
            [sys.executable, "-B", str(CHECKER), "--root", str(self.root), "--json"],
            text=True,
            encoding="utf-8",
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env={**os.environ, "PYTHONIOENCODING": "utf-8", "PYTHONUTF8": "1"},
            check=False,
        )
        try:
            report = json.loads(result.stdout)
        except json.JSONDecodeError as exc:
            raise AssertionError(f"checker did not emit JSON: {result.stdout!r} {result.stderr!r}") from exc
        return result.returncode, report, result.stderr


class BoundaryCheckerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mr-architecture-boundary-")
        self.fixture = Fixture(Path(self.temporary.name))

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_extracted_helpers_cannot_depend_on_application_facade(self) -> None:
        for helper in ("workflows/DailyBackupScheduler",
                       "workflows/HistoryImageCleanupController",
                       "ImportPreviewClient", "ScreenshotImportStaging"):
            with self.subTest(helper=helper):
                path = self.fixture.write(
                    f"src/Desktop/cpp/{helper}.h",
                    "#pragma once\nclass AppController;\n",
                )
                try:
                    self.assert_violation("workflow-forbidden-reference", "AppController", line=2)
                finally:
                    path.write_text("#pragma once\n", encoding="utf-8")

    def test_extracted_helper_scope_cannot_silently_disappear(self) -> None:
        path = self.fixture.root / "src/Desktop/cpp/ImportPreviewClient.cpp"
        path.unlink()
        code, report, stderr = self.fixture.run()
        self.assertEqual(2, code, (report, stderr))
        self.assertTrue(any("ImportPreviewClient.cpp" in item for item in report["errors"]), report)

    def assert_violation(self, rule: str, dependency: str, *, line: int | None = None,
                         column: int | None = None) -> dict[str, object]:
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        matches = [item for item in report["violations"]
                   if item["rule"] == rule and dependency in item["dependency"]]
        self.assertTrue(matches, report)
        item = matches[0]
        if line is not None:
            self.assertEqual(line, item["line"], item)
        if column is not None:
            self.assertEqual(column, item["column"], item)
        return item

    def test_clean_fixture_ignores_comments_strings_and_qml_macro(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/WorkflowHelper.h",
            "#pragma once\n#define QML_ELEMENT\n// CollectorProcess DashboardPage\n"
            "const char *text = \"AppController and HistoryPage\";\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))
        self.assertTrue(report["ok"])
        self.assertGreaterEqual(report["scanned_counts"]["workflow_files"], 5)

    def test_checkout_ancestors_do_not_hide_sources_or_violations(self) -> None:
        for index, ancestor in enumerate(("artifacts", "build", "bin", "obj", "BUILD")):
            with self.subTest(ancestor=ancestor):
                fixture = Fixture(Path(self.temporary.name) / str(index) / ancestor / "中文 repo with spaces")
                code, report, stderr = fixture.run()
                self.assertEqual(0, code, (report, stderr))
                self.assertGreater(report["scanned_counts"]["domain_files"], 0)
                fixture.write(
                    "src/Collector/Domain/Bad.cs",
                    "using MentorRecorder.Collector.Ipc;\nnamespace MentorRecorder.Collector.Domain;\n",
                )
                code, report, stderr = fixture.run()
                self.assertEqual(1, code, (report, stderr))
                self.assertTrue(any(item["rule"] == "domain-using"
                                    for item in report["violations"]), report)

    def test_only_project_level_sdk_outputs_are_excluded(self) -> None:
        for generated in ("bin", "obj", ".git"):
            self.fixture.write(
                f"src/Collector/{generated}/Bad.cs",
                "using MentorRecorder.Collector.Ipc;\nnamespace MentorRecorder.Collector.Domain;\n",
            )
            self.fixture.write(
                f"src/Collector/{generated}/GlobalUsings.cs",
                "global using MentorRecorder.Collector.Ipc;\n",
            )
            self.fixture.write(f"src/Collector/{generated}/Broken.csproj", "<not-xml")
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))
        self.assertEqual(1, report["scanned_counts"]["domain_files"])
        self.assertEqual(3, report["scanned_counts"]["collector_csharp_files"])

    def test_output_like_source_folders_cannot_hide_dependencies(self) -> None:
        for folder in ("artifacts", "build", "bin", "obj", "BUILD", "__pycache__"):
            with self.subTest(folder=folder):
                relative = f"src/Collector/Domain/{folder}/Bad.cs"
                path = self.fixture.write(
                    relative,
                    "using MentorRecorder.Collector.Ipc;\nnamespace MentorRecorder.Collector.Domain;\n",
                )
                self.assert_violation("domain-using", "MentorRecorder.Collector.Ipc")
                path.unlink()

    def test_output_like_collector_folders_cannot_hide_global_imports(self) -> None:
        for folder in ("artifacts", "build", "__pycache__"):
            with self.subTest(folder=folder):
                path = self.fixture.write(
                    f"src/Collector/{folder}/GlobalUsings.cs",
                    "global using MentorRecorder.Collector.Ipc;\n",
                )
                self.assert_violation("domain-global-using", "MentorRecorder.Collector.Ipc")
                path.unlink()

    def test_nested_project_file_cannot_hide_root_project_compile_inputs(self) -> None:
        self.fixture.write("src/Collector/Domain/Nested.csproj", "<Project/>\n")
        for folder in ("bin", "obj"):
            with self.subTest(folder=folder):
                path = self.fixture.write(
                    f"src/Collector/Domain/{folder}/Bad.cs",
                    "using MentorRecorder.Collector.Ipc;\nnamespace MentorRecorder.Collector.Domain;\n",
                )
                self.assert_violation("domain-using", "MentorRecorder.Collector.Ipc")
                path.unlink()

    def test_domain_ordinary_static_and_alias_imports(self) -> None:
        cases = (
            "using MentorRecorder.Collector.Ipc;",
            "using static MentorRecorder.Collector.Ipc.ErrorCodes;",
            "using Errors = MentorRecorder.Collector.Ipc.ErrorCodes;",
        )
        for statement in cases:
            with self.subTest(statement=statement):
                self.fixture.write(
                    "src/Collector/Domain/Bad.cs",
                    statement + "\nnamespace MentorRecorder.Collector.Domain;\nclass Bad {}\n",
                )
                item = self.assert_violation("domain-using", "MentorRecorder.Collector.Ipc", line=1)
                self.assertEqual(statement.index("MentorRecorder") + 1, item["column"])

    def test_domain_imports_inside_block_namespace_and_on_same_line(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "using System; using MentorRecorder.Collector.Ipc;\n"
            "namespace MentorRecorder.Collector.Domain {\n"
            "  using Alias = MentorRecorder.Collector.Ipc.ErrorCodes;\nclass Bad {}\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        imports = [item for item in report["violations"] if item["rule"] == "domain-using"]
        self.assertEqual([1, 3], sorted(item["line"] for item in imports), report)

    def test_external_global_using_injects_dependency(self) -> None:
        self.fixture.write(
            "src/Collector/GlobalUsings.cs",
            "global using Alias = MentorRecorder.Collector.Ipc.ErrorCodes;\n",
        )
        self.assert_violation("domain-global-using", "MentorRecorder.Collector.Ipc", line=1)

    def test_full_relative_and_interpolated_qualified_references(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Bad {\n"
            "  object A = MentorRecorder.Collector.Ipc.ErrorCodes.X;\n"
            "  object B = Ipc.ErrorCodes.X;\n"
            "  string C = $\"value={MentorRecorder.Collector.Ipc.ErrorCodes.X}\";\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        matches = [item for item in report["violations"]
                   if item["rule"] == "domain-qualified-reference"]
        self.assertEqual([3, 4, 5], sorted({item["line"] for item in matches}), report)

    def test_root_namespace_types_are_non_domain_dependencies(self) -> None:
        # MentorRecorder.Collector encloses Domain's own namespace, so its types need neither a
        # using nor a qualifier in Domain code (audit 2026-10-03, ON2-9).
        self.fixture.write(
            "src/Collector/CommandLineOptions.cs",
            "namespace MentorRecorder.Collector;\n"
            "public enum CollectorMode { Serve }\n"
            "public sealed record CommandLineOptions(string Db);\n",
        )
        self.fixture.write(
            "src/Collector/Program.cs",
            "namespace MentorRecorder.Collector\n{\n"
            "    public static class Program { internal enum PipePresence { Absent } }\n}\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Bad {\n"
            "  CommandLineOptions? Options;\n"
            "  object Mode = CollectorMode.Serve;\n"
            "  MentorRecorder.Collector.CommandLineOptions? Fully;\n"
            "  object Relative = Collector.CollectorMode.Serve;\n"
            "  string Name = nameof(Program);\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        found = {(item["line"], item["dependency"]) for item in report["violations"]
                 if item["rule"] == "domain-root-namespace-reference"}
        self.assertEqual(
            {(3, "CommandLineOptions"), (4, "CollectorMode"),
             (5, "MentorRecorder.Collector.CommandLineOptions"),
             (6, "Collector.CollectorMode"), (7, "Program")},
            found,
            report,
        )

    def test_global_and_parent_namespace_types_are_non_domain_dependencies(self) -> None:
        for relative, source in (
            ("src/Collector/Legacy.cs", "public static class Shared { }\n"),
            ("src/Collector/Parent.cs", "namespace MentorRecorder { public static class Shared { } }\n"),
        ):
            with self.subTest(relative=relative):
                self.fixture.write(relative, source)
                self.fixture.write(
                    "src/Collector/Domain/Bad.cs",
                    "namespace MentorRecorder.Collector.Domain;\nclass Bad { object A = Shared.X; }\n",
                )
                self.assert_violation("domain-root-namespace-reference", "Shared", line=2)
                self.fixture.root.joinpath(relative).unlink()

    def test_nested_and_shadowed_root_names_are_not_dependencies(self) -> None:
        # A type nested in a root type is reachable only through it, and a Domain type of the same
        # name as a root type shadows it inside Domain.
        self.fixture.write(
            "src/Collector/Program.cs",
            "namespace MentorRecorder.Collector;\n"
            "public static class Program { private sealed class Helper { } }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Program.cs",
            "namespace MentorRecorder.Collector.Domain;\ninternal static class Program { }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Uses.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class Uses { string Name = nameof(Program); object Helper = null; }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_a_nested_domain_type_does_not_shadow_a_root_type(self) -> None:
        # Only a namespace-level Domain type shadows an enclosing one; a type nested in a Domain
        # class is reachable only through that class (audit 2026-10-03, R2T-8).
        self.fixture.write(
            "src/Collector/Options.cs",
            "namespace MentorRecorder.Collector;\npublic sealed class Options { }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Holder.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Holder { class Options { } }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Uses.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Uses { Options? Value; }\n",
        )
        self.assert_violation("domain-root-namespace-reference", "Options", line=2)

    def test_a_domain_type_shadows_only_in_its_own_namespace_and_below(self) -> None:
        self.fixture.write(
            "src/Collector/Options.cs",
            "namespace MentorRecorder.Collector;\npublic sealed class Options { }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Time/Options.cs",
            "namespace MentorRecorder.Collector.Domain.Time;\npublic sealed class Options { }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Time/Below/Uses.cs",
            "namespace MentorRecorder.Collector.Domain.Time.Below;\nclass Below { Options? Value; }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

        self.fixture.write(
            "src/Collector/Domain/Events/Uses.cs",
            "namespace MentorRecorder.Collector.Domain.Events;\nclass Sibling { Options? Value; }\n",
        )
        item = self.assert_violation("domain-root-namespace-reference", "Options", line=2)
        self.assertEqual("src/Collector/Domain/Events/Uses.cs", item["file"])

    def test_root_namespace_delegates_are_non_domain_dependencies(self) -> None:
        # A namespace-level delegate is a type like any other (R2T-9).
        self.fixture.write(
            "src/Collector/Transports.cs",
            "namespace MentorRecorder.Collector;\n"
            "public delegate System.Threading.Tasks.Task<int> FetchTransport(System.Uri uri);\n"
            "public delegate void Generic<T>(T value);\n"
            "public delegate (int A, int B) Pair();\n"
            "public static class Holder { public static System.Func<int, int> F = delegate (int x) "
            "{ return x; }; }\n",
        )
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Bad {\n"
            "  FetchTransport? A;\n  Generic<int>? B;\n  Pair? C;\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        found = {(item["line"], item["dependency"]) for item in report["violations"]
                 if item["rule"] == "domain-root-namespace-reference"}
        self.assertEqual({(3, "FetchTransport"), (4, "Generic"), (5, "Pair")}, found, report)

    def test_a_type_declared_in_a_domain_namespace_outside_domain_is_reported(self) -> None:
        # Domain code names such a type with neither a using nor a qualifier (R2T-10).
        for source in (
            "namespace MentorRecorder.Collector.Domain;\npublic static class Sneaky { }\n",
            "namespace MentorRecorder.Collector.Domain.Time\n{\n    public static class Sneaky { }\n}\n",
            "namespace MentorRecorder.Collector\n{\n    namespace Domain { public static class Sneaky { } }\n}\n",
        ):
            with self.subTest(source=source):
                self.fixture.write("src/Collector/Capture/Sneaky.cs", source)
                item = self.assert_violation("domain-namespace-outside-domain", "Sneaky")
                self.assertEqual("src/Collector/Capture/Sneaky.cs", item["file"])

    def test_a_root_attribute_named_by_its_short_name_is_a_dependency(self) -> None:
        # [RootMarker] names RootMarkerAttribute (R2T-11).
        self.fixture.write(
            "src/Collector/RootMarkerAttribute.cs",
            "namespace MentorRecorder.Collector;\n"
            "public sealed class RootMarkerAttribute : System.Attribute { }\n",
        )
        for usage in ("[RootMarker] class Bad { }", "[System.Serializable, RootMarker()] class Bad { }",
                      "class Bad { [return: RootMarker] int M() => 0; }"):
            with self.subTest(usage=usage):
                self.fixture.write(
                    "src/Collector/Domain/Bad.cs",
                    "namespace MentorRecorder.Collector.Domain;\n" + usage + "\n",
                )
                self.assert_violation("domain-root-namespace-reference", "RootMarker", line=2)

    def test_braces_split_by_conditional_compilation_fail_closed(self) -> None:
        # A namespace or type opened differently in two #if branches cannot be followed (R2T-11).
        self.fixture.write(
            "src/Collector/Split.cs",
            "#if FEATURE\nnamespace MentorRecorder.Collector.Capture {\n#else\n"
            "namespace MentorRecorder.Collector {\n#endif\n    public static class Shared { }\n}\n",
        )
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("Split.cs" in error and "brace" in error for error in report["errors"]),
                        report)

    def test_unbalanced_braces_fail_closed(self) -> None:
        self.fixture.write(
            "src/Collector/Unbalanced.cs",
            "namespace MentorRecorder.Collector\n{\n    public static class Shared { }\n",
        )
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("Unbalanced.cs" in error for error in report["errors"]), report)

    def test_balanced_conditional_compilation_is_followed(self) -> None:
        self.fixture.write(
            "src/Collector/Conditional.cs",
            "namespace MentorRecorder.Collector;\npublic static class Conditional\n{\n"
            "#if DEBUG\n    public static void Trace() { }\n#else\n    public static void Trace() { }\n"
            "#endif\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_qualified_references_allow_whitespace_and_comments(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "namespace MentorRecorder.Collector.Domain;\nclass Bad {\n"
            "  object A = MentorRecorder.Collector.Ipc /* gap */ .ErrorCodes.X;\n"
            "  object B = Ipc /* gap */ . ErrorCodes.X;\n}\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        lines = {item["line"] for item in report["violations"]
                 if item["rule"] == "domain-qualified-reference"}
        self.assertEqual({3, 4}, lines, report)

    def test_interpolation_format_text_is_not_code(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Format.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class Format { string Value = $\"{1:Ipc.ErrorCodes}\"; }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_interpolation_alignment_expression_remains_code(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Alignment.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class Alignment { string Value = "
            "$\"{1,MentorRecorder.Collector.Ipc.ErrorCodes.Width}\"; }\n",
        )
        self.assert_violation(
            "domain-qualified-reference", "MentorRecorder.Collector.Ipc", line=2
        )

    def test_known_external_package_qualified_reference_is_forbidden(self) -> None:
        self.fixture.write(
            "src/Collector/Collector.csproj",
            '<Project><ItemGroup><PackageReference Include="Microsoft.Data.Sqlite" '
            'Version="8.0.11" /></ItemGroup></Project>\n',
        )
        self.fixture.write(
            "src/Collector/Domain/External.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class External { Microsoft.Data.Sqlite.SqliteConnection Value = new(); }\n",
        )
        self.assert_violation(
            "domain-external-qualified-reference", "Microsoft.Data.Sqlite.SqliteConnection",
            line=2,
        )

    def test_packages_of_directory_props_and_imports_are_external_namespaces(self) -> None:
        # Review 2026-12-16 (section 4.4): only .csproj files were read for packages, so a package
        # every project received from a Directory.*.props, or from a file one imports, was missed.
        sources = (
            ("Directory.Build.props",
             '<Project><ItemGroup><PackageReference Include="Newtonsoft.Json" Version="13.0.3" />'
             "</ItemGroup></Project>\n", "Newtonsoft.Json.Linq.JObject"),
            ("src/Directory.Packages.props",
             '<Project><ItemGroup><GlobalPackageReference Include="Serilog" Version="4.0.0" />'
             "</ItemGroup></Project>\n", "Serilog.Log.Logger"),
            ("src/Collector/Directory.Build.targets",
             '<Project><Import Project="../../Shared.props" /></Project>\n', "Polly.Policy"),
        )
        self.fixture.write(
            "Shared.props",
            '<Project><ItemGroup><PackageReference Include="Polly" Version="8.0.0" /></ItemGroup></Project>\n',
        )
        for relative, project, dependency in sources:
            with self.subTest(project=relative):
                written = self.fixture.write(relative, project)
                self.fixture.write(
                    "src/Collector/Domain/External.cs",
                    f"namespace MentorRecorder.Collector.Domain;\nclass External {{ object Value => {dependency}; }}\n",
                )
                self.assert_violation("domain-external-qualified-reference", dependency, line=2)
                written.unlink()

    def test_existing_collector_import_identifies_external_namespace(self) -> None:
        self.fixture.write(
            "src/Collector/Storage/ExternalUse.cs",
            "using Microsoft.Data.Sqlite;\n"
            "namespace MentorRecorder.Collector.Storage; class ExternalUse {}\n",
        )
        self.fixture.write(
            "src/Collector/Domain/External.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class External { Microsoft.Data.Sqlite.SqliteConnection Value = new(); }\n",
        )
        self.assert_violation(
            "domain-external-qualified-reference", "Microsoft.Data.Sqlite.SqliteConnection",
            line=2,
        )

    def test_global_qualified_runtime_and_project_imports_do_not_pollute_external_prefixes(self) -> None:
        self.fixture.write(
            "src/Collector/Storage/GlobalQualifiedUsings.cs",
            "using global::System;\n"
            "using global::MentorRecorder.Collector.Domain;\n"
            "namespace MentorRecorder.Collector.Storage; class GlobalQualifiedUsings {}\n",
        )
        self.fixture.write(
            "src/Collector/Domain/RuntimeUse.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "class RuntimeUse { System.DateTime Value { get; set; } }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_runtime_named_packages_do_not_pollute_external_prefixes(self) -> None:
        # N2-8 (audit 2026-10-20): a package whose name starts with a base-runtime namespace
        # (System.Security.Cryptography.Xml in the Collector project) must not turn every
        # System.* or Microsoft.Win32.* qualified name in Domain into an external reference.
        self.fixture.write(
            "src/Collector/Collector.csproj",
            '<Project><ItemGroup><PackageReference Include="System.Security.Cryptography.Xml" '
            'Version="8.0.2" /><PackageReference Include="Microsoft.Win32.Registry" '
            'Version="5.0.0" /></ItemGroup></Project>\n',
        )
        self.fixture.write(
            "src/Collector/Domain/RuntimeUse.cs",
            "namespace MentorRecorder.Collector.Domain;\n"
            "[System.Diagnostics.CodeAnalysis.SuppressMessage(\"Style\", \"IDE0001\")]\n"
            "class RuntimeUse { int Value => System.Math.Max(1, 2); "
            "Microsoft.Win32.RegistryHive Hive => default; }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_msbuild_using_is_checked_at_its_position(self) -> None:
        self.fixture.write(
            "src/Collector/Collector.csproj",
            "<Project>\n  <ItemGroup>\n    <Using Include=\"MentorRecorder.Collector.Ipc\" />\n"
            "  </ItemGroup>\n</Project>\n",
        )
        self.assert_violation("domain-msbuild-using", "MentorRecorder.Collector.Ipc", line=3,
                              column=21)

    def test_msbuild_comment_is_not_a_dependency(self) -> None:
        self.fixture.write(
            "src/Collector/Collector.csproj",
            "<Project>\n  <!-- <Using Include=\"MentorRecorder.Collector.Ipc\" /> -->\n"
            "  <ItemGroup />\n</Project>\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_static_msbuild_import_is_followed(self) -> None:
        self.fixture.write(
            "src/Collector/Collector.csproj",
            '<Project><Import Project="../../Shared.props" /></Project>\n',
        )
        self.fixture.write(
            "Shared.props",
            '<Project><ItemGroup><Using Include="MentorRecorder.Collector.Ipc" />'
            '</ItemGroup></Project>\n',
        )
        self.assert_violation("domain-msbuild-using", "MentorRecorder.Collector.Ipc", line=1)

    def test_dynamic_or_missing_msbuild_import_fails_closed(self) -> None:
        for imported in ("$(SharedProps)", "../../Missing.props"):
            with self.subTest(imported=imported):
                self.fixture.write(
                    "src/Collector/Collector.csproj",
                    f'<Project><Import Project="{imported}" /></Project>\n',
                )
                code, report, _ = self.fixture.run()
                self.assertEqual(2, code, report)
                self.assertTrue(any("MSBuild Import" in error for error in report["errors"]))

    def test_direct_and_transitive_forbidden_includes(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/HistoryController.cpp",
            '#include "HistoryController.h"\n#include "AppController.h"\n',
        )
        self.assert_violation("workflow-forbidden-include", "AppController.h", line=2,
                              column=11)

        self.fixture.write("src/Desktop/cpp/HistoryController.cpp", '#include "HistoryController.h"\n')
        self.fixture.write(
            "src/Desktop/cpp/WorkflowHelper.h",
            '#pragma once\n#include "TtsService.h"\n',
        )
        self.assert_violation("workflow-forbidden-include", "TtsService.h", line=2, column=11)

    def test_coordinator_forbids_direct_and_transitive_dependencies(self) -> None:
        for forbidden in ("AppController", "CollectorProcess", "TtsService", "HistoryPage"):
            with self.subTest(forbidden=forbidden):
                self.fixture.write(
                    "src/Desktop/cpp/workflows/RunCompletionCoordinator.cpp",
                    f'#include "RunCompletionCoordinator.h"\nclass {forbidden};\n',
                )
                self.assert_violation("workflow-forbidden-reference", forbidden, line=2)
        self.fixture.write(
            "src/Desktop/cpp/workflows/RunCompletionCoordinator.cpp",
            '#include "RunCompletionCoordinator.h"\n#include "CompletionHelper.h"\n',
        )
        self.fixture.write(
            "src/Desktop/cpp/workflows/CompletionHelper.h", '#include "AppController.h"\n',
        )
        self.assert_violation("workflow-forbidden-include", "AppController.h", line=1)

    def test_transport_and_workflow_include_directories_are_followed(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/HistoryController.cpp", '#include "IBackend.h"\n',
        )
        self.fixture.write(
            "src/Desktop/cpp/transport/IBackend.h", '#include "../WorkflowHelper.h"\n',
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))
        self.fixture.write(
            "src/Desktop/cpp/WorkflowHelper.h", '#include <CompletionHelper.h>\n',
        )
        self.fixture.write(
            "src/Desktop/cpp/workflows/CompletionHelper.h", "class AppController;\n",
        )
        item = self.assert_violation("workflow-forbidden-reference", "AppController", line=1)
        self.assertEqual("src/Desktop/cpp/workflows/CompletionHelper.h", item["file"])

    def test_storage_rejects_wire_import_alias_and_qualified_references(self) -> None:
        sources = (
            "using MentorRecorder.Collector.Ipc;\nclass Bad { object O = Wire.JsonOptions; }\n",
            "namespace MentorRecorder.Collector.Storage { using Ipc;\n"
            "class Bad { object O = Wire.JsonOptions; } }\n",
            "using W = MentorRecorder.Collector.Ipc.Wire;\nclass Bad { object O = W.JsonOptions; }\n",
            "using static global::MentorRecorder.Collector.Ipc.Wire;\nclass Bad {}\n",
            "using I = MentorRecorder.Collector.Ipc;\nclass Bad { object O = I.Wire.JsonOptions; }\n",
            "class Bad { object O = MentorRecorder.Collector.Ipc.Wire.JsonOptions; }\n",
            "class Bad { object O = Ipc.Wire.JsonOptions; }\n",
        )
        for source in sources:
            with self.subTest(source=source):
                self.fixture.write("src/Collector/Storage/Bad.cs", source)
                self.assert_violation("storage-ipc-wire", "Wire")

    def test_storage_rejects_namespace_alias_qualifier(self) -> None:
        for prefix in ("", "global::"):
            with self.subTest(prefix=prefix):
                self.fixture.write(
                    "src/Collector/Storage/Bad.cs",
                    f"using I = {prefix}MentorRecorder.Collector.Ipc;\n"
                    "class Bad { object O = I::Wire.JsonOptions; }\n",
                )
                self.assert_violation("storage-ipc-wire", "I::Wire", line=2)

    def test_storage_allows_enum_wire_and_its_own_serializer_options(self) -> None:
        self.fixture.write(
            "src/Collector/Storage/Good.cs",
            "using MentorRecorder.Collector.Ipc;\nusing E = MentorRecorder.Collector.Ipc.EnumWire;\n"
            "using I = global::MentorRecorder.Collector.Ipc;\n"
            "namespace MentorRecorder.Collector.Storage;\n"
            "class Good { object A = EnumWire.ToWire(0); object B = E.ToWire(0);\n"
            "object C = I::EnumWire.ToWire(0);\n"
            'string Text = "Wire.JsonOptions Ipc.Wire"; /* Ipc.Wire */\n'
            "System.Text.Json.JsonSerializerOptions Options = new(); }\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_every_source_under_workflows_is_a_root(self) -> None:
        # N2-3 (audit 2026-11-26): workflows/DisplayTimeZoneSync was included by no root, so a
        # forbidden dependency added to it was never read.
        for relative, content, rule, dependency in (
            ("src/Desktop/cpp/workflows/NewWorkflow.cpp",
             '#include "NewWorkflow.h"\n#include "AppController.h"\n',
             "workflow-forbidden-include", "AppController.h"),
            ("src/Desktop/cpp/workflows/nested/NestedWorkflow.h",
             "#pragma once\nclass TtsService;\n",
             "workflow-forbidden-reference", "TtsService"),
        ):
            with self.subTest(file=relative):
                self.fixture.write("src/Desktop/cpp/workflows/NewWorkflow.h", "#pragma once\n")
                path = self.fixture.write(relative, content)
                try:
                    item = self.assert_violation(rule, dependency, line=2)
                    self.assertEqual(relative, item["file"])
                finally:
                    path.unlink()

    def test_missing_workflows_directory_fails_closed(self) -> None:
        workflows = self.fixture.root / "src/Desktop/cpp/workflows"
        for path in sorted(workflows.rglob("*"), reverse=True):
            path.unlink() if path.is_file() else path.rmdir()
        workflows.rmdir()
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertIn("required scope is missing: src/Desktop/cpp/workflows", report["errors"])

    def test_missing_coordinator_fails_closed(self) -> None:
        self.fixture.root.joinpath("src/Desktop/cpp/workflows/RunCompletionCoordinator.h").unlink()
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("RunCompletionCoordinator.h" in error for error in report["errors"]))

    def test_local_angle_include_is_followed(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/HistoryController.cpp",
            "#include <PrivateHelper.h>\n#include \"HistoryController.h\"\n",
        )
        self.fixture.write("src/Desktop/cpp/PrivateHelper.h", "class AppController;\n")
        self.assert_violation("workflow-forbidden-reference", "AppController", line=1)

    def test_missing_quoted_include_fails_closed(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/HistoryController.cpp",
            '#include "MissingHelper.h"\n#include "HistoryController.h"\n',
        )
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("quoted local include is missing" in error
                            for error in report["errors"]))

    def test_cpp_raw_string_include_text_is_ignored(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/WorkflowHelper.h",
            'const char *text = R"tag(\n#include "AppController.h"\n)tag";\n',
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(0, code, (report, stderr))

    def test_forward_declaration_qualified_type_and_qml_page(self) -> None:
        self.fixture.write(
            "src/Desktop/cpp/WorkflowHelper.h",
            "namespace mr { class CollectorProcess; AppController *owner; }\n"
            "mr::TtsService *tts;\nHistoryPage *page;\n",
        )
        code, report, stderr = self.fixture.run()
        self.assertEqual(1, code, (report, stderr))
        dependencies = {item["dependency"] for item in report["violations"]}
        self.assertTrue({"CollectorProcess", "AppController", "TtsService", "HistoryPage"}
                        <= dependencies, report)

    def test_inline_waiver_comment_does_not_bypass_rule(self) -> None:
        self.fixture.write(
            "src/Collector/Domain/Bad.cs",
            "// BOUNDARY-ALLOW\nusing MentorRecorder.Collector.Ipc;\n"
            "namespace MentorRecorder.Collector.Domain;\n",
        )
        self.assert_violation("domain-using", "MentorRecorder.Collector.Ipc", line=2)

    def test_missing_and_empty_required_scopes_exit_two(self) -> None:
        self.fixture.root.joinpath("src/Collector/Domain/Good.cs").unlink()
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("scope is empty" in error for error in report["errors"]))

        self.fixture.write("src/Collector/Domain/Good.cs", "namespace MentorRecorder.Collector.Domain;\n")
        self.fixture.root.joinpath("src/Desktop/cpp/StatisticsController.h").unlink()
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("required controller source is missing" in error
                            for error in report["errors"]))

    def test_unreadable_or_unparseable_input_exits_two(self) -> None:
        self.fixture.write("src/Collector/Domain/Binary.cs", b"\xff\xfe\x00")
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("cannot read" in error for error in report["errors"]))

        self.fixture.root.joinpath("src/Collector/Domain/Binary.cs").unlink()
        self.fixture.write("src/Collector/Domain/Broken.cs", "/* unterminated")
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("cannot tokenize" in error for error in report["errors"]))

    def test_dynamic_msbuild_using_fails_closed(self) -> None:
        self.fixture.write(
            "src/Collector/Collector.csproj",
            '<Project><ItemGroup><Using Include="$(InjectedNamespace)" /></ItemGroup></Project>\n',
        )
        code, report, _ = self.fixture.run()
        self.assertEqual(2, code, report)
        self.assertTrue(any("cannot resolve dynamic MSBuild Using" in error
                            for error in report["errors"]))


if __name__ == "__main__":
    unittest.main(verbosity=2)
