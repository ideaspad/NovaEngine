"""Unit, negative mutation, and live-repo tests for SPEC-010 LIB CMake export & DAG auditor."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_cmake_exports as auditor


REAL_REPO_ROOT = auditor.default_repo_root()

# All CMake files belonging to the 9 canonical SPEC-010 LIB packages.
CLONE_FILES: tuple[str, ...] = (
    "cmake/NovaMsvcIncludes.cmake",
    "cmake/library/CMakeLists.txt",
    "cmake/library/NovaWindowsCompiler.cmake",
    "cmake/library/nova_runtime.cmake",
    "cmake/library/NovaRuntimeConfig.cmake.in",
    "engine/extension/package/CMakeLists.txt",
    "engine/extension/package/NovaModulesConfig.cmake.in",
    "engine/reflection/package/CMakeLists.txt",
    "engine/reflection/package/NovaMetadataConfig.cmake.in",
    "engine/scene/library/CMakeLists.txt",
    "engine/scene/library/NovaWorldConfig.cmake.in",
    "engine/asset/library/CMakeLists.txt",
    "engine/asset/library/NovaResourcesConfig.cmake.in",
    "engine/rendering/library/CMakeLists.txt",
    "engine/rendering/library/NovaGraphicsConfig.cmake.in",
    "engine/scripting/language/CMakeLists.txt",
    "engine/scripting/language/NovaLanguageConfig.cmake.in",
    "engine/modules/coreclr/CMakeLists.txt",
    "engine/modules/coreclr/NovaCoreClrConfig.cmake.in",
    "engine/bridges/trace/CMakeLists.txt",
    "engine/bridges/trace/NovaTraceConfig.cmake.in",
)


class CMakeExportsAuditTests(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        for rel in CLONE_FILES:
            src = REAL_REPO_ROOT / rel
            dst = self.root / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)

    def _read(self, rel: str) -> str:
        return (self.root / rel).read_text(encoding="utf-8")

    def _write(self, rel: str, content: str) -> None:
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")

    def _replace(self, rel: str, old: str, new: str) -> None:
        body = self._read(rel)
        self.assertIn(old, body, f"expected snippet not found in {rel}")
        self._write(rel, body.replace(old, new, 1))

    def _rules(self, report: auditor.AuditReport) -> set[str]:
        return {f.rule for f in report.findings}

    # ------------------------------------------------------------------
    # Positive / baseline tests
    # ------------------------------------------------------------------

    def test_cloned_canonical_packages_pass_cleanly(self) -> None:
        report = auditor.audit_cmake_exports(self.root)
        self.assertTrue(report.passed, report.to_text())
        self.assertEqual(len(report.packages), 9)
        self.assertEqual(sum(len(p.targets) for p in report.packages), 11)
        # Verify topological ordering places base targets before consumers.
        order = list(report.topological_target_order)
        self.assertLess(order.index("Nova::Runtime"), order.index("Nova::World"))
        self.assertLess(order.index("Nova::Runtime"), order.index("Nova::Resources"))
        self.assertLess(order.index("Nova::World"), order.index("Nova::WorldResources"))
        self.assertLess(order.index("Nova::Resources"), order.index("Nova::WorldResources"))
        self.assertLess(order.index("Nova::WorldResources"), order.index("Nova::Graphics"))
        self.assertLess(order.index("Nova::Graphics"), order.index("Nova::Trace"))
        self.assertLess(order.index("Nova::Runtime"), order.index("Nova::Language"))
        self.assertLess(order.index("Nova::Language"), order.index("Nova::CoreClr"))

    def test_parser_handles_comments_bracket_args_and_quotes(self) -> None:
        text = """\
# target_link_libraries(nova_world PUBLIC nova_runtime_2d)
#[[
  find_package(NovaGraphics REQUIRED)
  target_link_libraries(nova_world PUBLIC Nova::Graphics)
]]
#[=[
  install(EXPORT FakeTargets)
]=]
set(msg "hello \\"Nova::Trace\\" world")
install(CODE [=[
    # bracket arg body is literal, not a nested CMake command
    message(STATUS "ok")
]=])
"""
        cmds = auditor.parse_cmake_commands(text, "sample/CMakeLists.txt")
        self.assertEqual([c.name for c in cmds], ["set", "install"])
        self.assertEqual(cmds[0].line, 9)
        self.assertEqual(cmds[1].line, 10)

    def test_cli_json_and_out_file_determinism(self) -> None:
        out_path = self.root / "out" / "report.json"
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = auditor.main(["--repo-root", str(self.root), "--json", "--out", str(out_path)])
        self.assertEqual(rc, 0)
        payload = json.loads(buf.getvalue())
        self.assertTrue(payload["passed"])
        self.assertEqual(payload["schema"], auditor.SCHEMA_VERSION)
        self.assertEqual(payload["package_count"], 9)
        self.assertEqual(payload["target_count"], 11)
        self.assertEqual(payload["finding_count"], 0)
        self.assertEqual(out_path.read_text(encoding="utf-8"), buf.getvalue())

    # ------------------------------------------------------------------
    # Negative tests: DAG cycles, upward dependencies, unauthorized deps
    # ------------------------------------------------------------------

    def test_cycle_in_target_and_package_dag_detected(self) -> None:
        # Introduce a cycle: NovaWorld -> NovaResources -> NovaWorld
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)\n"
            "find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED)",
        )
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime)",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime Nova::Resources)",
        )
        self._replace(
            "engine/scene/library/NovaWorldConfig.cmake.in",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG QUIET)",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG QUIET)\n"
            "find_package(NovaResources 1.0.0 EXACT CONFIG QUIET)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("package_dependency_cycle", rules)
        self.assertIn("upward_target_dependency", rules)

    def test_direct_target_cycle_world_and_world_resources_detected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime)",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime Nova::WorldResources)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("target_dependency_cycle", rules)
        self.assertIn("upward_target_dependency", rules)

    def test_upward_dependency_runtime_to_world_rejected(self) -> None:
        self._replace(
            "cmake/library/nova_runtime.cmake",
            "target_compile_features(nova_runtime PUBLIC cxx_std_20)",
            "target_compile_features(nova_runtime PUBLIC cxx_std_20)\n"
            "target_link_libraries(nova_runtime PUBLIC Nova::World)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("upward_target_dependency", self._rules(report))

    def test_upward_package_find_without_link_rejected(self) -> None:
        # Even find_package(NovaGraphics) inside NovaWorld without linking must fail.
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)\n"
            "find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("upward_package_dependency", self._rules(report))

    def test_unauthorized_lateral_dependency_graphics_to_language_rejected(self) -> None:
        self._replace(
            "engine/rendering/library/CMakeLists.txt",
            "target_link_libraries(nova_graphics PUBLIC Nova::WorldResources)",
            "target_link_libraries(nova_graphics PUBLIC Nova::WorldResources Nova::Language)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("unauthorized_target_dependency", self._rules(report))

    def test_shipping_package_depending_on_dev_only_trace_rejected(self) -> None:
        self._replace(
            "engine/rendering/library/CMakeLists.txt",
            "target_link_libraries(nova_graphics PUBLIC Nova::WorldResources)",
            "target_link_libraries(nova_graphics PUBLIC Nova::WorldResources Nova::Trace)",
        )
        self._replace(
            "engine/rendering/library/CMakeLists.txt",
            "find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS WorldResources)",
            "find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS WorldResources)\n"
            "find_package(NovaTrace 1.0.0 EXACT CONFIG REQUIRED)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("shipping_links_dev_target", rules)
        self.assertIn("shipping_finds_dev_package", rules)

    def test_dev_only_trace_missing_shipping_guard_rejected(self) -> None:
        self._replace(
            "engine/bridges/trace/CMakeLists.txt",
            'if(NOVA_SHIPPING OR NOT NOVA_GRAPHICS_TRACE)\n    message(FATAL_ERROR "NovaTrace requires explicit development graphics")\nendif()',
            "# guard removed",
        )
        self._replace(
            "engine/bridges/trace/NovaTraceConfig.cmake.in",
            "if(NOT DEFINED NOVA_SHIPPING OR NOVA_SHIPPING OR NOT NOVA_GRAPHICS_TRACE OR",
            "if(NOT NOVA_GRAPHICS_TRACE OR",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("missing_cmake_shipping_guard", rules)
        self.assertIn("missing_config_shipping_guard", rules)

    # ------------------------------------------------------------------
    # Negative tests: legacy links, legacy paths, hardcoded paths
    # ------------------------------------------------------------------

    def test_unauthorized_links_to_legacy_targets_rejected(self) -> None:
        for legacy_target in (
            "nova_runtime_2d",
            "Nova::Runtime2D",
            "dascript",
            "RmlUi",
            "spine_2d",
            "nova_ui",
            "nova_ai_probe",
        ):
            with self.subTest(legacy_target=legacy_target):
                orig = self._read("engine/scene/library/CMakeLists.txt")
                self._write(
                    "engine/scene/library/CMakeLists.txt",
                    orig.replace(
                        "target_link_libraries(nova_world PUBLIC Nova::Runtime)",
                        f"target_link_libraries(nova_world PUBLIC Nova::Runtime {legacy_target})",
                    ),
                )
                report = auditor.audit_cmake_exports(self.root)
                self.assertFalse(report.passed)
                self.assertIn("legacy_target_link", self._rules(report))
                self._write("engine/scene/library/CMakeLists.txt", orig)

    def test_legacy_source_path_and_hardcoded_workspace_path_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "target_include_directories(nova_world PRIVATE src ../../foundation)",
            "target_include_directories(nova_world PRIVATE src ../../runtime_2d F:/NovaEngine/engine/foundation)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("legacy_path_reference", rules)
        self.assertIn("hardcoded_workspace_path", rules)

    # ------------------------------------------------------------------
    # Negative tests: install(EXPORT) & Nova*Config.cmake.in conventions
    # ------------------------------------------------------------------

    def test_missing_namespace_nova_in_install_export_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            'install(EXPORT NovaWorldTargets NAMESPACE Nova:: DESTINATION "${_config_dir}")',
            'install(EXPORT NovaWorldTargets DESTINATION "${_config_dir}")',
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("invalid_export_namespace", self._rules(report))

    def test_missing_alias_or_export_name_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "add_library(Nova::World ALIAS nova_world)",
            "# alias removed",
        )
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "EXPORT_NAME World ",
            "",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("missing_nova_alias", rules)
        self.assertIn("missing_export_name", rules)

    def test_config_template_missing_targets_include_or_package_init_rejected(self) -> None:
        self._replace(
            "engine/scene/library/NovaWorldConfig.cmake.in",
            "@PACKAGE_INIT@",
            "# missing package init",
        )
        self._replace(
            "engine/scene/library/NovaWorldConfig.cmake.in",
            'include("${CMAKE_CURRENT_LIST_DIR}/NovaWorldTargets.cmake")',
            "# missing targets include",
        )
        self._replace(
            "engine/scene/library/NovaWorldConfig.cmake.in",
            "check_required_components(NovaWorld)",
            "# missing check_required_components",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        rules = self._rules(report)
        self.assertIn("missing_package_init", rules)
        self.assertIn("missing_targets_include", rules)
        self.assertIn("missing_check_required_components", rules)

    def test_config_template_missing_upstream_dependency_redeclaration_rejected(self) -> None:
        self._replace(
            "engine/scene/library/NovaWorldConfig.cmake.in",
            "find_package(NovaRuntime 1.0.0 EXACT CONFIG QUIET)",
            "# forgot find_package(NovaRuntime)",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("missing_config_dependency", self._rules(report))

    def test_non_exact_version_compatibility_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "COMPATIBILITY ExactVersion",
            "COMPATIBILITY AnyNewerVersion",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("missing_exact_version_file", self._rules(report))

    def test_missing_canonical_package_fails_closed(self) -> None:
        (self.root / "engine/scene/library/CMakeLists.txt").unlink()
        report = auditor.audit_cmake_exports(self.root, require_all_canonical=True)
        self.assertFalse(report.passed)
        self.assertIn("missing_canonical_package", self._rules(report))

    def test_build_tree_leak_in_install_interface_rejected(self) -> None:
        self._replace(
            "engine/scripting/language/CMakeLists.txt",
            '"$<INSTALL_INTERFACE:include>"',
            '"$<INSTALL_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/public>"',
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("build_tree_install_interface_leak", self._rules(report))

    def test_static_library_missing_no_rtti_or_exceptions_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "-fno-exceptions -fno-rtti",
            "-fexceptions",
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("missing_posix_no_exceptions_rtti", self._rules(report))

    def test_corrupt_utf8_cmake_file_fails_closed(self) -> None:
        (self.root / "engine/scene/library/CMakeLists.txt").write_bytes(b"\xff\xfe\x00bad")
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("unreadable_file", self._rules(report))

    def test_export_destination_mismatch_rejected(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            'install(EXPORT NovaWorldTargets NAMESPACE Nova:: DESTINATION "${_config_dir}")',
            'install(EXPORT NovaWorldTargets NAMESPACE Nova:: DESTINATION "lib/cmake/OtherPlace")',
        )
        report = auditor.audit_cmake_exports(self.root)
        self.assertFalse(report.passed)
        self.assertIn("export_destination_mismatch", self._rules(report))

    def test_escaping_package_path_rejected(self) -> None:
        report = auditor.audit_cmake_exports(
            self.root,
            package_files=["../outside/CMakeLists.txt"],
            require_all_canonical=False,
        )
        self.assertFalse(report.passed)
        self.assertIn("unsafe_path", self._rules(report))

    def test_cli_returns_nonzero_on_violation(self) -> None:
        self._replace(
            "engine/scene/library/CMakeLists.txt",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime)",
            "target_link_libraries(nova_world PUBLIC Nova::Runtime nova_runtime_2d)",
        )
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = auditor.main(["--repo-root", str(self.root), "--json"])
        self.assertEqual(rc, 1)
        payload = json.loads(buf.getvalue())
        self.assertFalse(payload["passed"])
        self.assertGreater(payload["finding_count"], 0)


class LiveRepoCMakeExportsTests(unittest.TestCase):
    """Run the CMake exports & DAG auditor against the live NovaEngine repository."""

    def test_live_repo_cmake_exports_pass_with_zero_findings(self) -> None:
        report = auditor.audit_cmake_exports(REAL_REPO_ROOT, require_all_canonical=True)
        self.assertTrue(report.passed, report.to_text(verbose=True))
        self.assertEqual(len(report.findings), 0)
        # The live checkout also ships the SPEC-011 effects and UI exports.
        # Keep the isolated SPEC-010 fixture above pinned to its original set.
        expected = {
            "NovaMetadata": ["Metadata"],
            "NovaModules": ["Modules", "Services"],
            "NovaRuntime": ["Runtime"],
            "NovaResources": ["Resources", "WorldResources"],
            "NovaWorld": ["World"],
            "NovaLanguage": ["Language"],
            "NovaCoreClr": ["CoreClr"],
            "NovaGraphics": ["Graphics"],
            "NovaTrace": ["Trace"],
            "NovaEffects": ["Effects"],
            "NovaUiLayout": ["UiBinding", "UiControls", "UiImeWin32", "UiLayout", "UiTextWin32"],
        }
        self.assertCountEqual([p.name for p in report.packages], list(expected))
        for package in report.packages:
            with self.subTest(package=package.name):
                self.assertCountEqual([t.export_name for t in package.targets], expected[package.name])


if __name__ == "__main__":
    unittest.main()
