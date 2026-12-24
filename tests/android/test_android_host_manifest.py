"""Windows-runnable portable C++20 & contract tests for Wave 5 Android Native Host Manifest Parity.

Verifies on Windows host (without Android NDK):
  - runtime.workerThreads (0..8 or "auto"), ui.defaultTheme, and plugins[] (strict relative .so paths,
    optional symbol, SHA-256 preflight digest) parsing and fail-closed rejection.
  - Live Wave 3 nova_extension_loader.h integration (NovaDynamicPlugin_LoadIntoHost, SHA-256 preflight
    before OS library load, mid-batch rollback, strict reverse-order LIFO unload, 0 leaked handles).
  - Structured HostManifest diagnostic formatting and RFC-0017 §3 StartupDiagnosticRecord backward parity.
  - Zero-STL compliance (ADR-0012) and GameActivity JNI export parity.

Honest boundary:
  - POSIX dlopen/dlsym/dlclose on Android arm64-v8a NDK and live JNI/GPU execution on physical Android
    hardware remain unverified on Windows host and await an Android NDK toolchain / physical device.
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


def resolve_host_compiler():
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
                capture_output=True, text=True, check=False,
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
        subprocess.run(["cmd.exe", "/c", str(bat)], cwd=work_dir, check=True)
    else:
        subprocess.run(cmd, cwd=work_dir, check=True)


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

    def test_portable_cpp20_manifest_and_wave3_plugin_loader_out_of_tree(self):
        kind, compiler, vcvars = resolve_host_compiler()
        if not kind:
            self.skipTest("No host C++ compiler available")

        out_root = os.environ.get("NOVA_ANDROID_HOST_TEST_OUT")
        if out_root:
            work = Path(out_root)
            work.mkdir(parents=True, exist_ok=True)
            cleanup = None
        else:
            cleanup = tempfile.TemporaryDirectory(prefix="nova-swarm-w5-android-host-")
            work = Path(cleanup.name)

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

            proc = subprocess.run([str(exe), str(work)], cwd=work, check=True, capture_output=True, text=True)
            self.assertIn("ANDROID_HOST_MANIFEST PASS", proc.stdout)
            self.assertIn("active_handles=0", proc.stdout)
            logged = [line.split(": ", 1)[1] for line in proc.stdout.splitlines() if line.startswith("LOG_HOST_MANIFEST: ")]
            self.assertEqual(len(logged), 1)
            self.assertRegex(logged[0], HOST_MANIFEST_LOG_SCHEMA)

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
            diag_proc = subprocess.run([str(diag_exe)], cwd=work, check=True, capture_output=True, text=True)
            self.assertIn("STARTUP_DIAGNOSTICS PASS", diag_proc.stdout)
            self.assertIn("heap_allocs=0", diag_proc.stdout)
        finally:
            if cleanup is not None:
                cleanup.cleanup()


if __name__ == "__main__":
    unittest.main()
