"""Unit and positive/negative mutation tests for check_deterministic_builds.py (SPEC-010 LBAUDIT-01)."""
from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

AUDIT_DIR = Path(__file__).resolve().parent
REPO_ROOT = AUDIT_DIR.parents[2]
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_deterministic_builds as auditor


class DeterministicBuildsTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.scratch = Path(self._tmp.name).resolve()

    def _clone_audited_tree(self, name: str = "repo") -> Path:
        """Copy all audited template, managed .csproj, and builder files into a scratch root."""
        dst = self.scratch / name
        shutil.copytree(REPO_ROOT / "templates/library", dst / "templates/library")
        for rel in (
            *auditor.PLATFORM_CSPROJ_FILES.values(),
            *auditor.PLATFORM_BUILDER_FILES.values(),
            *auditor.SHARED_BUILDER_FILES,
        ):
            target = dst / rel
            if not target.exists():
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO_ROOT / rel, target)
        return dst

    def _mutate_and_verify(
        self,
        repo: Path,
        rel: str,
        mutator,
        expected_rule_id: str,
        expected_category: str | None = None,
    ) -> None:
        """Mutate one file, assert expected ruleId fires, restore it, and assert clean recovery."""
        path = repo / rel
        original = path.read_text(encoding="utf-8")
        try:
            mutated = mutator(original)
            self.assertNotEqual(mutated, original, f"mutator did not change {rel}")
            path.write_text(mutated, encoding="utf-8")
            report = auditor.audit_repo(repo)
            self.assertEqual(report["status"], "FAILED", f"expected failure for {expected_rule_id} in {rel}")
            matching = [f for f in report["findings"] if f["ruleId"] == expected_rule_id]
            self.assertTrue(
                matching,
                f"expected ruleId={expected_rule_id} in {rel}, got {[f['ruleId'] for f in report['findings']]}",
            )
            if expected_category is not None:
                self.assertTrue(any(f["category"] == expected_category for f in matching))
        finally:
            path.write_text(original, encoding="utf-8")
        restored = auditor.audit_repo(repo)
        self.assertEqual(restored["status"], "PASSED", f"restored repo should pass: {restored['findings']}")

    # 1. Live repository audit
    def test_01_live_repo_passes_with_zero_findings(self) -> None:
        report = auditor.audit_repo(REPO_ROOT)
        self.assertEqual(report["schema"], auditor.SCHEMA_VERSION)
        self.assertEqual(report["status"], "PASSED", msg=json.dumps(report["findings"], indent=2))
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["platforms"], ["windows", "web", "android", "ios"])
        self.assertGreaterEqual(report["checkedFileCount"], 20)

    # 2. Hardcoded workspace paths in CMake vs comments
    def test_02_rejects_hardcoded_workspace_paths_in_cmake_and_ignores_comments(self) -> None:
        repo = self._clone_audited_tree("cmake_paths")
        # Comments containing local paths must NOT trigger false positives
        win_cmake = repo / auditor.PLATFORM_CMAKE_FILES["windows"]
        orig = win_cmake.read_text(encoding="utf-8")
        win_cmake.write_text(orig + "\n# Example: F:/NovaEngine/build C:/Users/dev/sdk\n", encoding="utf-8")
        self.assertEqual(auditor.audit_repo(repo)["status"], "PASSED")
        win_cmake.write_text(orig, encoding="utf-8")

        # Active CMake lines containing hardcoded paths MUST fail
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_CMAKE_FILES["windows"],
            lambda s: s + '\nset(LEAK_SDK "F:/NovaEngine/sdk/windows")\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_CMAKE_FILES["android"],
            lambda s: s + '\ninclude_directories("C:\\\\Users\\\\admin\\\\android_sdk")\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_CMAKE_FILES["ios"],
            lambda s: s + '\nset(IOS_DEV "/Users/alice/NovaEngine/ios")\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )

    # 3. Hardcoded workspace paths in Python builders vs docstrings
    def test_03_rejects_hardcoded_workspace_paths_in_python_builders(self) -> None:
        repo = self._clone_audited_tree("py_paths")
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_BUILDER_FILES["web"],
            lambda s: s + '\n_LEAK = "F:/NovaEngine/out/web"\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_BUILDER_FILES["ios"],
            lambda s: s + '\n_LEAK_MAC = "/Users/dev/NovaEngine/sdk"\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_BUILDER_FILES["windows"],
            lambda s: s + '\n_LEAK_WIN = r"C:\\Users\\builder\\dotnet"\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )

    # 4. Hardcoded workspace paths in .csproj and templates/library/shared
    def test_04_rejects_hardcoded_paths_in_csproj_and_shared_templates(self) -> None:
        repo = self._clone_audited_tree("xml_cpp_paths")
        self._mutate_and_verify(
            repo,
            auditor.PLATFORM_CSPROJ_FILES["windows"],
            lambda s: s.replace("</PropertyGroup>", "  <HintPath>C:\\Users\\admin\\sdk\\foo.dll</HintPath>\n  </PropertyGroup>", 1),
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )
        self._mutate_and_verify(
            repo,
            "templates/library/shared/application.cpp",
            lambda s: s + '\nstatic const char* kLeak = "F:/NovaEngine/engine/library";\n',
            "HARDCODED_WORKSPACE_PATH",
            "hardcoded_workspace_path",
        )

    # 5. Windows CMake shipping & reproducibility checks
    def test_05_windows_cmake_rejects_debug_flags_and_dev_options(self) -> None:
        repo = self._clone_audited_tree("win_cmake")
        rel = auditor.PLATFORM_CMAKE_FILES["windows"]
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("/W4", "/W4 /Zi"), "SHIPPING_DEBUG_FLAG_PRESENT", "shipping_debug_strip"
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("/MAP:NovaGame.map", "/DEBUG /MAP:NovaGame.map"),
            "SHIPPING_DEBUG_FLAG_PRESENT", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("set(NOVA_GRAPHICS_TRACE OFF)", "set(NOVA_GRAPHICS_TRACE ON)"),
            "DEV_OPTION_FORCED_ON", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace('option(NOVA_LIBRARY_DEVELOPMENT "Use development graphics and content" OFF)',
                                           'option(NOVA_LIBRARY_DEVELOPMENT "Use development graphics and content" ON)'),
            "DEV_OPTION_DEFAULT_NOT_OFF", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)\n", ""),
            "PACKAGE_REGISTRY_NOT_DISABLED", "prefix_map_and_reproducibility",
        )

    # 6. Windows runtime producer & Game.csproj checks
    def test_06_windows_runtime_producer_and_csproj_reproducibility(self) -> None:
        repo = self._clone_audited_tree("win_prod")
        self._mutate_and_verify(
            repo, "tools/project_builder/nova_builder/library_runtime.cmake",
            lambda s: s.replace("/experimental:deterministic", ""),
            "MISSING_MSVC_DETERMINISTIC", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, "tools/project_builder/nova_builder/library_runtime.cmake",
            lambda s: s.replace("/pathmap:", "/nopath:"),
            "MISSING_MSVC_PATHMAP", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["windows"],
            lambda s: s.replace("<DebugType>none</DebugType>", "<DebugType>portable</DebugType>"),
            "CSPROJ_DEBUG_TYPE_LEAK", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["windows"],
            lambda s: s.replace("<Deterministic>true</Deterministic>", "<Deterministic>false</Deterministic>"),
            "CSPROJ_MISSING_DETERMINISTIC", "prefix_map_and_reproducibility",
        )

    # 7. Web CMake shipping & isolation checks
    def test_07_web_cmake_rejects_debug_flags_trace_and_unisolated_sdk(self) -> None:
        repo = self._clone_audited_tree("web_cmake")
        rel = auditor.PLATFORM_CMAKE_FILES["web"]
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-Werror", "-Werror -gsource-map"),
            "SHIPPING_DEBUG_FLAG_PRESENT", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("NO_DEFAULT_PATH", ""),
            "SDK_SEARCH_NOT_ISOLATED", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s + "\nfind_package(NovaTrace 1.0.0 CONFIG REQUIRED)\n",
            "FORBIDDEN_TRACE_IN_TEMPLATE", "dev_flags_in_shipping",
        )

    # 8. Web .csproj & platform_web.py checks
    def test_08_web_csproj_and_builder_checks(self) -> None:
        repo = self._clone_audited_tree("web_proj")
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["web"],
            lambda s: s.replace("<WasmNativeDebugSymbols>false</WasmNativeDebugSymbols>",
                                "<WasmNativeDebugSymbols>true</WasmNativeDebugSymbols>"),
            "CSPROJ_WASM_DEBUG_SYMBOLS_NOT_DISABLED", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["web"],
            lambda s: s.replace("-ffile-prefix-map=$(NetCoreRoot)=/_sdk/", ""),
            "CSPROJ_MISSING_EMCC_PREFIX_MAP", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_BUILDER_FILES["web"],
            lambda s: s.replace("-O2 -DNDEBUG", "-O2"),
            "MISSING_WEB_NDEBUG", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_BUILDER_FILES["web"],
            lambda s: s.replace('"CXXFLAGS", ', ""),
            "MISSING_ENV_SCRUB", "prefix_map_and_reproducibility",
        )

    # 9. Android CMake prefix-map, strip-debug, and build-id checks
    def test_09_android_cmake_rejects_missing_prefix_map_and_strip_debug(self) -> None:
        repo = self._clone_audited_tree("android_cmake")
        rel = auditor.PLATFORM_CMAKE_FILES["android"]
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=nova/android", ""),
            "MISSING_PREFIX_MAP", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-Wl,--strip-debug", ""),
            "MISSING_SHIPPING_STRIP_DEBUG", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-Wl,--build-id=none", ""),
            "MISSING_BUILD_ID_NONE", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-Werror", "-Werror -g3"),
            "SHIPPING_DEBUG_FLAG_PRESENT", "shipping_debug_strip",
        )

    # 10. Android manifest, csproj, and builder checks
    def test_10_android_manifest_csproj_and_builder_checks(self) -> None:
        repo = self._clone_audited_tree("android_extras")
        self._mutate_and_verify(
            repo, "templates/library/android/AndroidManifest.xml",
            lambda s: s.replace('android:hasCode="false"', 'android:hasCode="false" android:debuggable="true"'),
            "ANDROID_MANIFEST_DEBUGGABLE", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["android"],
            lambda s: s.replace("<ContinuousIntegrationBuild>true</ContinuousIntegrationBuild>", ""),
            "CSPROJ_MISSING_CI_BUILD", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_BUILDER_FILES["android"],
            lambda s: s.replace('"-c", "Release"', '"-c", "Debug"'),
            "DEBUG_DOTNET_CONFIG_IN_BUILDER", "dev_flags_in_shipping",
        )

    # 11. iOS CMake prefix-map, debug strip, and static-only policy checks
    def test_11_ios_cmake_rejects_missing_prefix_map_strip_and_static_policy(self) -> None:
        repo = self._clone_audited_tree("ios_cmake")
        rel = auditor.PLATFORM_CMAKE_FILES["ios"]
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-fdebug-prefix-map=${NOVA_LIBRARY_SDK}=nova/sdk", ""),
            "MISSING_PREFIX_MAP", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-Wl,-S", ""),
            "MISSING_SHIPPING_STRIP_DEBUG", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("-g0", ""),
            "MISSING_SHIPPING_G0", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES",
                                           "XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT NO"),
            "MISSING_XCODE_STRIP_PRODUCT", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, rel, lambda s: s.replace("NOVA_ENABLE_DYNAMIC_PLUGINS=0", "NOVA_ENABLE_DYNAMIC_PLUGINS=1"),
            "IOS_DYNAMIC_PLUGINS_NOT_DISABLED", "dev_flags_in_shipping",
        )

    # 12. iOS csproj, Info.plist.in, and platform_ios.py checks
    def test_12_ios_csproj_plist_and_builder_checks(self) -> None:
        repo = self._clone_audited_tree("ios_extras")
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["ios"],
            lambda s: s.replace("<DebugSymbols>false</DebugSymbols>", "<DebugSymbols>true</DebugSymbols>"),
            "CSPROJ_DEBUG_SYMBOLS_ENABLED", "shipping_debug_strip",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["ios"],
            lambda s: s.replace("<PathMap>$(MSBuildProjectDirectory)=nova/ios</PathMap>", ""),
            "CSPROJ_MISSING_PATHMAP", "prefix_map_and_reproducibility",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CSPROJ_FILES["ios"],
            lambda s: s.replace("<Nullable>enable</Nullable>",
                                "<Nullable>enable</Nullable>\n    <DefineConstants>NOVA_LIBRARY_DEVELOPMENT</DefineConstants>"),
            "UNCONDITIONAL_DEV_DEFINE_CSPROJ", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, "templates/library/ios/Info.plist.in",
            lambda s: s.replace("</dict>", "  <key>get-task-allow</key>\n  <true/>\n</dict>"),
            "IOS_PLIST_GET_TASK_ALLOW", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_BUILDER_FILES["ios"],
            lambda s: s.replace('"-DCMAKE_BUILD_TYPE=Release"', '"-DCMAKE_BUILD_TYPE=Debug"'),
            "DEBUG_BUILD_TYPE_IN_BUILDER", "dev_flags_in_shipping",
        )

    # 13. Shared platform.py driver & inverted NOVA_SHIPPING branch
    def test_13_shared_driver_and_inverted_shipping_branch(self) -> None:
        repo = self._clone_audited_tree("shared_driver")
        self._mutate_and_verify(
            repo, "tools/project_builder/nova_builder/platform.py",
            lambda s: s.replace('"sourceMap" not in delivery', 'True'),
            "MISSING_SHIPPING_SOURCEMAP_REJECTION", "dev_flags_in_shipping",
        )
        self._mutate_and_verify(
            repo, auditor.PLATFORM_CMAKE_FILES["web"],
            lambda s: s.replace("if(NOVA_LIBRARY_DEVELOPMENT)\n    set(NOVA_PROFILE dev)\n    set(NOVA_SHIPPING OFF)",
                                "if(NOVA_LIBRARY_DEVELOPMENT)\n    set(NOVA_PROFILE dev)\n    set(NOVA_SHIPPING ON)"),
            "INVERTED_SHIPPING_BRANCH", "dev_flags_in_shipping",
        )

    # 14. Corrupt XML / corrupt Python / missing files / symlinks rejected cleanly
    def test_14_rejects_missing_files_corrupt_inputs_and_symlinks(self) -> None:
        with self.assertRaises(auditor.AuditInputError):
            auditor.audit_repo(self.scratch / "missing_root")

        repo_xml = self._clone_audited_tree("bad_xml")
        (repo_xml / auditor.PLATFORM_CSPROJ_FILES["windows"]).write_text("<Project><unclosed>", encoding="utf-8")
        with self.assertRaisesRegex(auditor.AuditInputError, "invalid XML"):
            auditor.audit_repo(repo_xml)

        repo_py = self._clone_audited_tree("bad_py")
        (repo_py / auditor.PLATFORM_BUILDER_FILES["web"]).write_text("def broken(:\n", encoding="utf-8")
        with self.assertRaisesRegex(auditor.AuditInputError, "invalid Python syntax"):
            auditor.audit_repo(repo_py)

        repo_link = self._clone_audited_tree("bad_link")
        outside = self.scratch / "outside.txt"
        outside.write_text("outside", encoding="utf-8")
        try:
            os.symlink(outside, repo_link / "templates/library/shared/linked.txt")
        except OSError:
            pass
        else:
            with self.assertRaisesRegex(auditor.AuditInputError, "symlink"):
                auditor.audit_repo(repo_link)

    # 15. CLI exit codes, JSON mode, and --out file generation
    def test_15_cli_exit_codes_json_and_out_report(self) -> None:
        out_json = self.scratch / "reports/det.json"
        stdout_buf = io.StringIO()
        with contextlib.redirect_stdout(stdout_buf):
            rc = auditor.main(["--repo-root", str(REPO_ROOT), "--json", "--out", str(out_json)])
        self.assertEqual(rc, 0)
        parsed_stdout = json.loads(stdout_buf.getvalue())
        parsed_file = json.loads(out_json.read_text(encoding="utf-8"))
        self.assertEqual(parsed_stdout, parsed_file)
        self.assertEqual(parsed_file["status"], "PASSED")

        bad_repo = self._clone_audited_tree("cli_bad")
        (bad_repo / auditor.PLATFORM_CMAKE_FILES["android"]).write_text(
            (bad_repo / auditor.PLATFORM_CMAKE_FILES["android"]).read_text(encoding="utf-8")
            + '\nset(LEAK "F:/NovaEngine/bad")\n',
            encoding="utf-8",
        )
        rc_fail = auditor.main(["--repo-root", str(bad_repo), "--quiet"])
        self.assertEqual(rc_fail, 1)

        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            rc_err = auditor.main(["--repo-root", str(self.scratch / "no_such_repo"), "--quiet"])
        self.assertEqual(rc_err, 2)
        self.assertIn("missing repo root", stderr_buf.getvalue())


if __name__ == "__main__":
    unittest.main()
