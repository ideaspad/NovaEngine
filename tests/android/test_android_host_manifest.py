"""Windows/POSIX host-runnable portable C++20 & contract tests for Wave 5 Android Native Host Manifest Parity.

Verifies on host (without Android NDK or physical Android hardware):
  - runtime.workerThreads (0..8 or "auto"), ui.defaultTheme, and plugins[] (strict relative .so paths,
    optional symbol, SHA-256 preflight digest) parsing and fail-closed rejection.
  - Live Wave 3 nova_extension_loader.h integration (NovaDynamicPlugin_LoadIntoHost, SHA-256 preflight
    before OS library load, mid-batch rollback, strict reverse-order LIFO unload, 0 leaked handles).
  - Structured HostManifest diagnostic formatting and RFC-0017 §3 StartupDiagnosticRecord backward parity.
  - Zero-STL compliance (ADR-0012) and GameActivity JNI export parity.

Honest host-only boundary:
  - POSIX dlopen/dlsym/dlclose on Android arm64-v8a NDK and live JNI/GPU execution on physical Android
    hardware remain unverified on host and await an Android NDK toolchain / physical device.
"""
from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GAME_SHELL = ROOT / "shells/android/game"
TESTS_ANDROID = ROOT / "tests/android"
EXT_DIR = ROOT / "engine/extension"
JAVA_TEMPLATE = ROOT / "templates/android/GameActivity.java.tmpl"

VSWHERE_TIMEOUT_SEC = 15
COMPILE_TIMEOUT_SEC = 120
RUN_TIMEOUT_SEC = 60

FORBIDDEN_STL = (
    r"(?:vector|array|deque|(?:forward_)?list|(?:unordered_)?(?:multi)?(?:map|set)|"
    r"(?:priority_)?queue|stack|span|basic_string(?:_view)?|string(?:_view)?|tuple|pair|"
    r"unique_ptr|shared_ptr|weak_ptr|function|optional|variant|bitset|allocator|any|expected)"
)
STL_PATTERN = re.compile(
    r"#\s*include\s*[<\"](?:" + FORBIDDEN_STL +
    r"|algorithm|iterator|memory|ranges|functional|iostream|utility)[>\"]|"
    r"\busing\s+namespace\s+std\b|\bstd\s*::\s*(?!move\b)\w"
)

HOST_MANIFEST_LOG_SCHEMA = re.compile(
    r"^HostManifest parsed=(0|1) workerPolicy=(auto|[0-8]) activeWorkers=(\d+) hwConcurrency=(\d+) "
    r"workerSource=(manifest|default) workerClamped=(0|1) uiTheme=([A-Za-z0-9._-]+) "
    r"uiThemeConfigured=(0|1) uiThemeMounted=(0|1) pluginsDeclared=(\d+) pluginsLoaded=(\d+) "
    r"pluginsUnloaded=(\d+) pluginStatus=(-?\d+)$"
)

EXPECTED_MANIFEST_PARSE_STATUSES = (
    ("Ok", "ok"),
    ("MalformedJson", "malformed_json"),
    ("InvalidWorkerThreads", "invalid_worker_threads"),
    ("InvalidThemeId", "invalid_theme_id"),
    ("InvalidThemesJsonPath", "invalid_themes_json_path"),
    ("ConflictingThemesJsonPath", "conflicting_themes_json_path"),
    ("InvalidPluginsArray", "invalid_plugins_array"),
    ("TooManyPlugins", "too_many_plugins"),
    ("InvalidPluginId", "invalid_plugin_id"),
    ("DuplicatePluginId", "duplicate_plugin_id"),
    ("UnsafePluginPath", "unsafe_plugin_path"),
    ("InvalidPluginSymbol", "invalid_plugin_symbol"),
    ("InvalidPluginSha256", "invalid_plugin_sha256"),
    ("InvalidPluginCapabilities", "invalid_plugin_capabilities"),
    ("ManifestMismatch", "manifest_mismatch"),
)


def resolve_work_dir(env_var: str, prefix: str) -> tuple[Path, tempfile.TemporaryDirectory[str] | None]:
    out_root = os.environ.get(env_var, "").strip()
    if out_root:
        work = Path(out_root).resolve()
        if work.is_relative_to(ROOT.resolve()):
            raise ValueError(f"{env_var} must point outside repository root {ROOT}: {work}")
        work.mkdir(parents=True, exist_ok=True)
        return work, None
    cleanup = tempfile.TemporaryDirectory(prefix=prefix)
    return Path(cleanup.name), cleanup


def resolve_host_compiler() -> tuple[str | None, str | None, str | None]:
    for candidate in (("cl", "g++", "clang++") if os.name == "nt" else ("clang++", "g++", "cl")):
        found = shutil.which(candidate)
        if not found:
            continue
        if os.name == "nt" and candidate == "clang++" and "emsdk" in found.lower():
            continue
        return candidate, found, None
    if os.name == "nt":
        vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
        if vswhere.is_file():
            proc = subprocess.run(
                [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                check=False,
                shell=False,
                timeout=VSWHERE_TIMEOUT_SEC,
            )
            for line in proc.stdout.splitlines():
                vcvars = Path(line.strip()) / "VC/Auxiliary/Build/vcvars64.bat"
                if vcvars.is_file():
                    return "msvc-vcvars", "cl", str(vcvars)
    return None, None, None


def run_msvc_or_posix(work_dir: Path, kind: str, vcvars: str | None, tag: str, cmd: list[str]) -> None:
    if kind == "msvc-vcvars":
        bat = work_dir / f"build_{tag}.cmd"
        bat.write_text(
            f'@echo off\r\ncall "{vcvars}" >nul || exit /b 1\r\n'
            + subprocess.list2cmdline(cmd)
            + "\r\n",
            encoding="utf-8",
        )
        run_cmd = ["cmd.exe", "/c", str(bat)]
    else:
        run_cmd = cmd
    proc = subprocess.run(
        run_cmd,
        cwd=work_dir,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        shell=False,
        timeout=COMPILE_TIMEOUT_SEC,
    )
    if proc.returncode != 0:
        detail = (proc.stdout + "\n" + proc.stderr).strip()[-2000:]
        raise AssertionError(f"Host compile command failed ({tag}, rc={proc.returncode}): {detail}")


def build_shared_plugin_so(work_dir: Path, kind: str, compiler: str, vcvars: str | None,
                           src_c: Path, out_so: Path, tag: str) -> None:
    out_so.parent.mkdir(parents=True, exist_ok=True)
    if kind in ("cl", "msvc-vcvars"):
        obj = work_dir / f"{tag}.obj"
        cmd = [
            "cl", "/nologo", "/utf-8", "/TC", "/std:c11", "/W4", "/WX", "/LD",
            f"/I{EXT_DIR}",
            str(src_c),
            f"/Fo:{obj}",
            f"/Fe:{out_so}",
        ]
    else:
        c_compiler = "gcc" if compiler == "g++" else "clang"
        cmd = [
            c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared",
            f"-I{EXT_DIR}",
            str(src_c),
            "-o", str(out_so),
        ]
    run_msvc_or_posix(work_dir, kind, vcvars, f"plugin_{tag}", cmd)
    if not out_so.is_file():
        raise AssertionError(f"Expected shared plugin artifact missing: {out_so}")


class AndroidHostManifestParityTests(unittest.TestCase):
    def test_zero_stl_and_jni_parity_for_android_host_manifest_wiring(self):
        files = [
            GAME_SHELL / "startup_diagnostics.hpp",
            GAME_SHELL / "startup_diagnostics.cpp",
            GAME_SHELL / "game_bridge.cpp",
            GAME_SHELL / "game_device.hpp",
            GAME_SHELL / "game_device.cpp",
            TESTS_ANDROID / "test_android_host_manifest.cpp",
        ]
        for path in files:
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(STL_PATTERN.search(text), f"Forbidden STL construct in {path}")

        # Verify game_bridge.cpp wires manifest workerThreads, ui.defaultTheme, and LIFO plugin lifecycle
        # without altering the frozen GameActivity JNI surface.
        bridge = (GAME_SHELL / "game_bridge.cpp").read_text(encoding="utf-8")
        device_cpp = (GAME_SHELL / "game_device.cpp").read_text(encoding="utf-8")
        java = JAVA_TEMPLATE.read_text(encoding="utf-8")

        for token in (
            "ParseAndroidHostManifest(",
            "ReconfigureWorkerThreads(",
            "MountRuntimeUiThemeConfigJson(",
            "SwitchRuntimeUiTheme(",
            "LoadAndroidPluginSession(",
            "UnloadAndroidPluginSession(",
            "ApplyHostManifestPostStart(",
            "UnloadHostPlugins(",
            "LogHostManifestDiagnostics(",
        ):
            self.assertIn(token, bridge, f"Missing expected host manifest wiring token in game_bridge.cpp: {token}")

        self.assertIn("FormatHostManifestDiagnosticLine(", device_cpp)
        self.assertEqual(
            set(re.findall(r"static native \w+ (\w+)\(", java)),
            set(re.findall(r"Java_com_novaengine_game_GameActivity_(\w+)\(", bridge)),
            "JNI method set drifted from GameActivity.java.tmpl",
        )

    def test_host_manifest_log_schema_accepts_valid_and_rejects_malformed_lines(self):
        valid_lines = (
            "HostManifest parsed=1 workerPolicy=auto activeWorkers=4 hwConcurrency=8 "
            "workerSource=manifest workerClamped=0 uiTheme=nova-dark uiThemeConfigured=1 "
            "uiThemeMounted=1 pluginsDeclared=2 pluginsLoaded=2 pluginsUnloaded=0 pluginStatus=0",
            "HostManifest parsed=0 workerPolicy=0 activeWorkers=0 hwConcurrency=1 "
            "workerSource=default workerClamped=1 uiTheme=none uiThemeConfigured=0 "
            "uiThemeMounted=0 pluginsDeclared=0 pluginsLoaded=0 pluginsUnloaded=0 pluginStatus=-3",
            "HostManifest parsed=1 workerPolicy=8 activeWorkers=8 hwConcurrency=16 "
            "workerSource=manifest workerClamped=0 uiTheme=amber_rpg.v2 uiThemeConfigured=1 "
            "uiThemeMounted=1 pluginsDeclared=16 pluginsLoaded=16 pluginsUnloaded=16 pluginStatus=0",
        )
        for line in valid_lines:
            with self.subTest(valid=line):
                self.assertRegex(line, HOST_MANIFEST_LOG_SCHEMA)

        base = (
            "HostManifest parsed=1 workerPolicy=2 activeWorkers=2 hwConcurrency=8 "
            "workerSource=manifest workerClamped=0 uiTheme=nova-dark uiThemeConfigured=1 "
            "uiThemeMounted=1 pluginsDeclared=1 pluginsLoaded=1 pluginsUnloaded=0 pluginStatus=0"
        )
        malformed_cases = (
            ("policy_above_max", base.replace("workerPolicy=2", "workerPolicy=9")),
            ("policy_raw_auto_sentinel", base.replace("workerPolicy=2", "workerPolicy=-1")),
            ("policy_wrong_case", base.replace("workerPolicy=2", "workerPolicy=AUTO")),
            ("invalid_parsed_flag", base.replace("parsed=1", "parsed=2")),
            ("invalid_worker_source", base.replace("workerSource=manifest", "workerSource=env")),
            ("invalid_clamped_flag", base.replace("workerClamped=0", "workerClamped=2")),
            ("unsafe_theme_traversal", base.replace("uiTheme=nova-dark", "uiTheme=../evil")),
            ("empty_theme", base.replace("uiTheme=nova-dark", "uiTheme=")),
            ("negative_plugins_loaded", base.replace("pluginsLoaded=1", "pluginsLoaded=-1")),
            ("missing_plugin_status", base.rsplit(" ", 1)[0]),
            ("trailing_garbage", base + " extra=1"),
            ("multiline_injection", base + "\nHostManifest parsed=0"),
        )
        for label, line in malformed_cases:
            with self.subTest(malformed=label):
                self.assertNotRegex(line, HOST_MANIFEST_LOG_SCHEMA)

    def test_stl_pattern_detects_forbidden_constructs_and_allows_std_move(self):
        forbidden_samples = (
            "#include <vector>",
            '#include "string"',
            "#include <string_view>",
            "#include <memory>",
            "#include <optional>",
            "#include <algorithm>",
            "#include <iostream>",
            "using namespace std;",
            "std::vector<int> xs;",
            "std::string s;",
            "std::unique_ptr<int> p;",
        )
        for sample in forbidden_samples:
            with self.subTest(forbidden=sample):
                self.assertIsNotNone(STL_PATTERN.search(sample))

        allowed_samples = (
            "#include <stdint.h>",
            "#include <stddef.h>",
            "#include <string.h>",
            "auto next = std::move(current);",
        )
        for sample in allowed_samples:
            with self.subTest(allowed=sample):
                self.assertIsNone(STL_PATTERN.search(sample))

    def test_host_manifest_constants_status_enum_and_fail_closed_bridge_contract(self):
        hpp = (GAME_SHELL / "startup_diagnostics.hpp").read_text(encoding="utf-8")
        cpp = (GAME_SHELL / "startup_diagnostics.cpp").read_text(encoding="utf-8")
        bridge = (GAME_SHELL / "game_bridge.cpp").read_text(encoding="utf-8")

        for const_decl in (
            "kAndroidWorkerPolicyAuto = -1;",
            "kAndroidWorkerPolicyInlineZero = 0;",
            "kAndroidMaxWorkerThreads = 8;",
            "kAndroidDefaultWorkerThreads = 2;",
            "kMaxAndroidManifestPlugins = 16u;",
            "kAndroidPluginSha256Bytes = 32u;",
            "kAndroidPluginSha256HexLen = 64u;",
        ):
            self.assertIn(const_decl, hpp, f"Missing expected bound constant in startup_diagnostics.hpp: {const_decl}")

        for enum_name, expected_label in EXPECTED_MANIFEST_PARSE_STATUSES:
            self.assertRegex(
                hpp,
                rf"\b{enum_name}\s*=\s*\d+,",
                f"Missing ManifestParseStatus::{enum_name} in startup_diagnostics.hpp",
            )
            self.assertIn(
                f'case ManifestParseStatus::{enum_name}: return "{expected_label}";',
                cpp,
                f"Missing ManifestParseStatusName mapping for {enum_name}",
            )

        # Ensure game_bridge.cpp fails closed on parse errors and unloads plugins in Session destructor.
        self.assertIn("if (!parsed.IsOk()) {", bridge)
        self.assertIn("UnloadHostPlugins();", bridge)
        self.assertIn("AndroidPluginSha256PreflightValidator", hpp)

    def test_jni_exports_forbid_legacy_symbols_and_reject_in_tree_output_override(self):
        bridge = (GAME_SHELL / "game_bridge.cpp").read_text(encoding="utf-8")
        exported = set(re.findall(r"Java_com_novaengine_game_GameActivity_(\w+)\(", bridge))
        for legacy in ("attach", "editing", "text"):
            self.assertNotIn(legacy, exported, f"Legacy JNI symbol must not be exported: {legacy}")

        prev = os.environ.get("NOVA_ANDROID_HOST_TEST_OUT")
        try:
            os.environ["NOVA_ANDROID_HOST_TEST_OUT"] = str(ROOT / "tests/android/in_tree_forbidden")
            with self.assertRaises(ValueError):
                resolve_work_dir("NOVA_ANDROID_HOST_TEST_OUT", "nova-test-")
        finally:
            if prev is None:
                os.environ.pop("NOVA_ANDROID_HOST_TEST_OUT", None)
            else:
                os.environ["NOVA_ANDROID_HOST_TEST_OUT"] = prev

    def test_portable_cpp20_manifest_and_wave3_plugin_loader_out_of_tree(self):
        kind, compiler, vcvars = resolve_host_compiler()
        if not kind or not compiler:
            self.skipTest(
                "Host-only skip: no host C++ compiler available "
                "(Android NDK arm64-v8a cross-compile is not exercised by this host test)"
            )

        work, cleanup = resolve_work_dir("NOVA_ANDROID_HOST_TEST_OUT", "nova-swarm-w5-android-host-")

        try:
            # 1. Build two real compiled shared plugin binaries with `.so` relative filenames.
            plugins_dir = work / "plugins"
            build_shared_plugin_so(
                work, kind, compiler, vcvars,
                EXT_DIR / "tests/test_plugin_v1.c",
                plugins_dir / "libalpha_v1.so",
                "alpha_v1",
            )
            build_shared_plugin_so(
                work, kind, compiler, vcvars,
                EXT_DIR / "tests/test_plugin_v2.c",
                plugins_dir / "libbeta_v2.so",
                "beta_v2",
            )

            # 2. Compile & run Wave 5 Android host manifest + live Wave 3 extension loader suite
            # strictly with /std:c++20 /W4 /WX /EHs-c- /GR- (zero STL, zero warnings).
            exe = work / ("test_android_host_manifest.exe" if os.name == "nt" else "test_android_host_manifest")
            if kind in ("cl", "msvc-vcvars"):
                c_ext_obj = work / "nova_extension.obj"
                c_ldr_obj = work / "nova_extension_loader.obj"
                run_msvc_or_posix(
                    work, kind, vcvars, "c_ext",
                    ["cl", "/nologo", "/utf-8", "/TC", "/std:c11", "/W4", "/WX", "/c",
                     f"/I{EXT_DIR}", str(EXT_DIR / "nova_extension.c"), f"/Fo:{c_ext_obj}"],
                )
                run_msvc_or_posix(
                    work, kind, vcvars, "c_ldr",
                    ["cl", "/nologo", "/utf-8", "/TC", "/std:c11", "/W4", "/WX", "/c",
                     f"/I{EXT_DIR}", str(EXT_DIR / "nova_extension_loader.c"), f"/Fo:{c_ldr_obj}"],
                )
                run_msvc_or_posix(
                    work, kind, vcvars, "cpp_manifest",
                    ["cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-",
                     f"/I{GAME_SHELL}", f"/I{EXT_DIR}",
                     str(TESTS_ANDROID / "test_android_host_manifest.cpp"),
                     str(GAME_SHELL / "startup_diagnostics.cpp"),
                     str(c_ext_obj), str(c_ldr_obj),
                     f"/Fe:{exe}"],
                )
            else:
                c_compiler = "gcc" if compiler == "g++" else "clang"
                c_ext_obj = work / "nova_extension.o"
                c_ldr_obj = work / "nova_extension_loader.o"
                run_msvc_or_posix(
                    work, kind, vcvars, "c_ext",
                    [c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-c",
                     f"-I{EXT_DIR}", str(EXT_DIR / "nova_extension.c"), "-o", str(c_ext_obj)],
                )
                run_msvc_or_posix(
                    work, kind, vcvars, "c_ldr",
                    [c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-c",
                     f"-I{EXT_DIR}", str(EXT_DIR / "nova_extension_loader.c"), "-o", str(c_ldr_obj)],
                )
                extra_libs = ["-ldl"] if os.name != "nt" else []
                run_msvc_or_posix(
                    work, kind, vcvars, "cpp_manifest",
                    [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                     f"-I{GAME_SHELL}", f"-I{EXT_DIR}",
                     str(TESTS_ANDROID / "test_android_host_manifest.cpp"),
                     str(GAME_SHELL / "startup_diagnostics.cpp"),
                     str(c_ext_obj), str(c_ldr_obj), *extra_libs,
                     "-o", str(exe)],
                )

            proc = subprocess.run(
                [str(exe), str(work)],
                cwd=work,
                check=True,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                shell=False,
                timeout=RUN_TIMEOUT_SEC,
            )
            self.assertIn("ANDROID_HOST_MANIFEST PASS", proc.stdout)
            self.assertIn("failures=0", proc.stdout)
            self.assertIn("active_handles=0", proc.stdout)
            logged = [line.split(": ", 1)[1] for line in proc.stdout.splitlines() if line.startswith("LOG_HOST_MANIFEST: ")]
            self.assertEqual(len(logged), 1)
            self.assertRegex(logged[0], HOST_MANIFEST_LOG_SCHEMA)

            # Negative CLI invocation: missing plugin root argument must fail closed with zero leaked handles.
            neg_proc = subprocess.run(
                [str(exe)],
                cwd=work,
                check=False,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                shell=False,
                timeout=RUN_TIMEOUT_SEC,
            )
            self.assertNotEqual(neg_proc.returncode, 0)
            self.assertIn("ANDROID_HOST_MANIFEST FAIL", neg_proc.stdout)
            self.assertIn("active_handles=0", neg_proc.stdout)

            # 3. Also verify standalone test_startup_diagnostics.cpp compiles WITHOUT linking nova_extension
            # (proves RFC-0017 §3 diagnostics remain zero-dependency and backward-compatible).
            diag_exe = work / ("test_startup_diagnostics.exe" if os.name == "nt" else "test_startup_diagnostics")
            inc_vk = ROOT / "engine/rendering/rhi/backends/vulkan"
            if kind in ("cl", "msvc-vcvars"):
                run_msvc_or_posix(
                    work, kind, vcvars, "cpp_diag",
                    ["cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-",
                     f"/I{GAME_SHELL}", f"/I{inc_vk}",
                     str(TESTS_ANDROID / "test_startup_diagnostics.cpp"),
                     str(GAME_SHELL / "startup_diagnostics.cpp"),
                     f"/Fe:{diag_exe}"],
                )
            else:
                run_msvc_or_posix(
                    work, kind, vcvars, "cpp_diag",
                    [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                     f"-I{GAME_SHELL}", f"-I{inc_vk}",
                     str(TESTS_ANDROID / "test_startup_diagnostics.cpp"),
                     str(GAME_SHELL / "startup_diagnostics.cpp"),
                     "-o", str(diag_exe)],
                )
            diag_proc = subprocess.run(
                [str(diag_exe)],
                cwd=work,
                check=True,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                shell=False,
                timeout=RUN_TIMEOUT_SEC,
            )
            self.assertIn("STARTUP_DIAGNOSTICS PASS", diag_proc.stdout)
            self.assertIn("heap_allocs=0", diag_proc.stdout)
        finally:
            if cleanup is not None:
                cleanup.cleanup()


if __name__ == "__main__":
    unittest.main()
