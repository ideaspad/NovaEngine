"""Windows-runnable portable C++20 & contract tests for Wave 13 Android Host
DisplayMetricsTransaction & Auto-Mute Haptics Parity.

Verifies on Windows host (without Android NDK or physical Android device):
  - Zero-STL compliance (ADR-0012) across Android display/haptics bridge, game_bridge.cpp, and tests.
  - GameActivity JNI symbol parity with templates/android/GameActivity.java.tmpl (no ABI drift).
  - CMake registration in shells/android/game/CMakeLists.txt and tests/android/CMakeLists.txt.
  - Live Wave 11 PAL DisplayMetricsTransaction (Android density/DPI, DisplayCutout + gesture
    navigation safe-area insets, orientation & foldable resize commit/rollback, NaN/Inf/negative/
    excessive inset fail-closed rejection) and PalHapticsController (VibratorManager / InputDevice
    dual-motor sink, [0, 1] / 5000 ms / < 4 slots bounds, mandatory auto-mute on OnPause,
    OnWindowFocusLost, OnStop, OnControllerDisconnected, and Shutdown).

Honest boundary:
  - Windows-host contract verification only. Real Android NDK APK linking and physical Android
    device SurfaceView / WindowInsets / VibratorManager hardware execution are NOT claimed here.
"""
from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[2]
GAME_SHELL = ROOT / "shells/android/game"
TESTS_ANDROID = ROOT / "tests/android"
PAL_CORE = ROOT / "engine/platform/core"
FOUNDATION = ROOT / "engine/foundation"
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

DIAGNOSTICS_LOG_SCHEMA = re.compile(
    r"^density=\d+\.\d{3} metricsGen=\d+ logical=\d+x\d+ physical=\d+x\d+ "
    r"orient=\d+ folded=(0|1) hapticsMuted=(0|1) muteMask=0x[0-9a-fA-F]+ "
    r"controllers=\d+ activeRumbles=\d+ pulses=\d+ clamped=\d+ "
    r"muteCancels=\d+ disconnectCancels=\d+$"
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
                capture_output=True, text=True, check=False, shell=False, timeout=30,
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
        subprocess.run(["cmd.exe", "/c", str(bat)], cwd=work_dir, check=True, shell=False, timeout=180)
    else:
        subprocess.run(cmd, cwd=work_dir, check=True, shell=False, timeout=180)


class AndroidDisplayHapticsParityTests(unittest.TestCase):
    def test_zero_stl_wiring_and_jni_parity(self):
        files = [
            GAME_SHELL / "android_display_haptics.hpp",
            GAME_SHELL / "android_display_haptics.cpp",
            GAME_SHELL / "game_bridge.cpp",
            TESTS_ANDROID / "test_android_display_haptics.cpp",
        ]
        for path in files:
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(STL_PATTERN.search(text), f"Forbidden STL construct in {path}")

        bridge = (GAME_SHELL / "game_bridge.cpp").read_text(encoding="utf-8")
        game_cmake = (GAME_SHELL / "CMakeLists.txt").read_text(encoding="utf-8")
        tests_cmake = (TESTS_ANDROID / "CMakeLists.txt").read_text(encoding="utf-8")
        java = JAVA_TEMPLATE.read_text(encoding="utf-8")

        for token in (
            '#include "android_display_haptics.hpp"',
            "AndroidVibratorHapticsSink hapticsSink",
            "AndroidDisplayHapticsBridge displayHaptics",
            "StageAndroidPhysicalInsets(",
            "CommitDisplayMetrics(",
            "RollbackDisplayMetrics(",
            "displayHaptics.OnPause(",
            "displayHaptics.OnWindowFocusLost(",
            "displayHaptics.OnStop(",
            "displayHaptics.OnSurfaceDestroyed(",
            "displayHaptics.OnSurfaceAttached(",
            "displayHaptics.Shutdown(",
            "TickDisplayHaptics(",
            "FormatAndroidDisplayHapticsDiagnostics(",
        ):
            self.assertIn(token, bridge, f"Missing expected display/haptics wiring token in game_bridge.cpp: {token}")

        self.assertIn("android_display_haptics.cpp", game_cmake)
        self.assertIn("nova_platform_core", game_cmake)
        self.assertIn("nova_android_display_haptics_tests", tests_cmake)
        self.assertIn("test_android_display_haptics.cpp", tests_cmake)

        self.assertEqual(
            set(re.findall(r"static native \w+ (\w+)\(", java)),
            set(re.findall(r"Java_com_novaengine_game_GameActivity_(\w+)\(", bridge)),
            "JNI method set drifted from GameActivity.java.tmpl",
        )

    def test_portable_cpp20_display_haptics_suite_out_of_tree(self):
        kind, compiler, vcvars = resolve_host_compiler()
        if not kind:
            self.skipTest("No host C++ compiler available")

        out_root = os.environ.get("NOVA_ANDROID_DISPLAY_HAPTICS_TEST_OUT")
        if out_root:
            work = Path(out_root)
            work.mkdir(parents=True, exist_ok=True)
            cleanup = None
        else:
            cleanup = tempfile.TemporaryDirectory(prefix="nova-swarm-w13-android-haptics-")
            work = Path(cleanup.name)

        try:
            exe = work / ("test_android_display_haptics.exe" if os.name == "nt" else "test_android_display_haptics")
            sources = [
                TESTS_ANDROID / "test_android_display_haptics.cpp",
                GAME_SHELL / "android_display_haptics.cpp",
                PAL_CORE / "display_metrics.cpp",
                PAL_CORE / "haptics.cpp",
                FOUNDATION / "nova_foundation.cpp",
            ]
            includes = [GAME_SHELL, PAL_CORE, FOUNDATION]

            if kind in ("cl", "msvc-vcvars"):
                cmd = [
                    "cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-",
                    *[f"/I{inc}" for inc in includes],
                    *[str(s) for s in sources],
                    f"/Fe:{exe}",
                ]
            else:
                cmd = [
                    compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                    *[f"-I{inc}" for inc in includes],
                    *[str(s) for s in sources],
                    "-o", str(exe),
                ]
            run_msvc_or_posix(work, kind, vcvars, "android_display_haptics", cmd)

            proc = subprocess.run(
                [str(exe)], cwd=work, check=True, capture_output=True, text=True, shell=False, timeout=60,
            )
            self.assertIn("ANDROID_DISPLAY_HAPTICS PASS", proc.stdout)
            self.assertIn("failures=0", proc.stdout)
            logged = [
                line.split(": ", 1)[1]
                for line in proc.stdout.splitlines()
                if line.startswith("LOG_ANDROID_DISPLAY_HAPTICS: ")
            ]
            self.assertEqual(len(logged), 1)
            self.assertRegex(logged[0], DIAGNOSTICS_LOG_SCHEMA)
        finally:
            if cleanup is not None:
                cleanup.cleanup()


if __name__ == "__main__":
    unittest.main()
