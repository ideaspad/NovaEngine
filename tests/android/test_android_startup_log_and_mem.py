"""Host-only checks for RFC-0017 §3 startup diagnostic logging, JNI memory hygiene, and zero-STL compliance.

Honest host-only boundary:
  - Runs static contract checks, `game_smoke` log parser checks, and portable host C++20 builds on
    Windows/POSIX without an Android NDK or physical Android hardware.
  - Real JDK `jni.h` verification requires `JAVA_HOME`; Android arm64-v8a NDK compilation and live
    device logcat/swapchain validation require an Android NDK toolchain and authorized Android device.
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

ROOT = Path(__file__).resolve().parents[2]
GAME_SHELL = ROOT / "shells/android/game"
TESTS_ANDROID = ROOT / "tests/android"

if str(TESTS_ANDROID) not in sys.path:
    sys.path.insert(0, str(TESTS_ANDROID))
import game_smoke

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

STARTUP_SCHEMA = re.compile(
    r"^Startup run=(\d+) gen=(\d+) backend=(GLES3|Vulkan) size=(\d+)x(\d+) "
    r"raw=([A-Za-z0-9_:,]+) candidate=(none|gles3|classic|modern|enhanced) "
    r"restrictions=([a-z0-9_,]+) enabled=([a-z0-9_+]+) "
    r"policy=(unready|gles3|classic|modern|enhanced) "
    r"firstFailedStage=(none|window|profile|loader|instance|validation|surface|adapters|"
    r"logical_device|dispatch|allocator|gles3_device|swapchain) "
    r"outcome=(ready|retry_surface|failed)$"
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


def find_host_cpp_compiler() -> tuple[str | None, str | None, str | None]:
    candidates = ("cl", "g++", "clang++") if os.name == "nt" else ("clang++", "g++", "cl")
    for candidate in candidates:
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


def compile_and_run_host_cpp(work_dir: Path, kind: str, compiler: str, vcvars: str | None,
                             exe_name: str, sources: list[str], includes: list[str]) -> str:
    exe = work_dir / (exe_name + (".exe" if os.name == "nt" else ""))
    if kind in ("cl", "msvc-vcvars"):
        cmd = [
            "cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-",
            *[f"/I{inc}" for inc in includes],
            *sources,
            f"/Fe:{exe}",
        ]
        if kind == "msvc-vcvars":
            bat = work_dir / f"build_{exe_name}.cmd"
            bat.write_text(
                f'@echo off\r\ncall "{vcvars}" >nul || exit /b 1\r\n'
                + subprocess.list2cmdline(cmd)
                + "\r\n",
                encoding="utf-8",
            )
            compile_cmd = ["cmd.exe", "/c", str(bat)]
        else:
            compile_cmd = cmd
    else:
        compile_cmd = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            *[f"-I{inc}" for inc in includes],
            *sources,
            "-o", str(exe),
        ]
    build_proc = subprocess.run(
        compile_cmd,
        cwd=work_dir,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        shell=False,
        timeout=COMPILE_TIMEOUT_SEC,
    )
    if build_proc.returncode != 0:
        detail = (build_proc.stdout + "\n" + build_proc.stderr).strip()[-2000:]
        raise AssertionError(f"Host compile failed ({exe_name}, rc={build_proc.returncode}): {detail}")

    run_proc = subprocess.run(
        [str(exe)],
        cwd=work_dir,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
        shell=False,
        timeout=RUN_TIMEOUT_SEC,
    )
    return run_proc.stdout


class AndroidStartupLogAndMemoryTests(unittest.TestCase):
    def test_zero_stl_in_game_shell_and_diagnostics_tests(self):
        checked = 0
        for folder in (GAME_SHELL, TESTS_ANDROID):
            for path in sorted(folder.rglob("*")):
                if not path.is_file() or path.suffix not in {".hpp", ".cpp", ".h", ".cc", ".cxx", ".inl"}:
                    continue
                checked += 1
                text = path.read_text(encoding="utf-8")
                self.assertIsNone(STL_PATTERN.search(text), f"forbidden STL construct in {path}")
        self.assertGreaterEqual(checked, 8)

    def test_jni_and_memory_hygiene_in_game_shell(self):
        font_cpp = (GAME_SHELL / "android_font.cpp").read_text(encoding="utf-8")
        font_hpp = (GAME_SHELL / "android_font.hpp").read_text(encoding="utf-8")
        bridge_cpp = (GAME_SHELL / "game_bridge.cpp").read_text(encoding="utf-8")
        device_cpp = (GAME_SHELL / "game_device.cpp").read_text(encoding="utf-8")

        # AndroidFont caches reusable global refs to prevent per-call Java float[6] and family byte[] churn.
        self.assertIn("metricsArray", font_hpp)
        self.assertIn("cachedFamilyArray", font_hpp)
        self.assertIn("Unbind()", font_cpp)
        self.assertIn("DeleteGlobalRef(cachedFamilyArray)", font_cpp)
        self.assertIn("DeleteGlobalRef(metricsArray)", font_cpp)
        self.assertIn("DeleteGlobalRef(owner)", font_cpp)
        self.assertIn("PushLocalFrame(", font_cpp)
        self.assertIn("PopLocalFrame(nullptr)", font_cpp)
        self.assertIn("!pixels.IsEmpty()", font_cpp)

        # game_bridge.cpp must clean up on Start/UpdateSurface failure and clear JNI exceptions.
        self.assertGreaterEqual(bridge_cpp.count("ExceptionClear()"), 2)
        self.assertIn("ReleaseByteArrayElements(bytes, data, JNI_ABORT)", bridge_cpp)
        self.assertIn("static_cast<uint64_t>(id)", bridge_cpp)
        self.assertIn("if (!current->Start(heap.Context(), w, h, density)) {\n        current->Detach();",
                      bridge_cpp.replace("\r\n", "\n"))
        self.assertIn("if (!Check(current->app.UpdateSurface(w, h, density, insets))) {\n        current->Detach();",
                      bridge_cpp.replace("\r\n", "\n"))

        # game_device.cpp tracks monotonic deviceGeneration and logs RFC-0017 §3 structured startup record.
        self.assertIn("++deviceGeneration;", device_cpp)
        self.assertIn("FormatStartupDiagnosticLine(", device_cpp)
        self.assertIn("BuildVulkanStartupRecord(", device_cpp)
        self.assertIn("BuildGles3StartupRecord(", device_cpp)

    def test_structured_startup_logs_compatible_with_game_smoke(self):
        vk_report = {"backend": "Vulkan", "nativePackageSha256": "b" * 64, "buildId": "nova-5678"}
        gles_report = {"backend": "GLES3", "nativePackageSha256": "b" * 64, "buildId": "nova-5678"}
        identity = "Native package SHA256=" + "b" * 64 + "\n"
        presented = "12-19 10:00:00.200 1000 1000 I NovaGame: Presented nova-5678\n"

        vk11_startup = (
            "Startup run=777 gen=1 backend=Vulkan size=2340x1080 "
            "raw=l11:S,l13:U,surf:S,asurf:S,sc2:U,sm1:U,d11:S,d13:U,swp:S,swm1:U,dr:Q,s2:Q,tl:Q,pf:Q,gp:S,sc:S,fmt:S "
            "candidate=classic restrictions=loader_below_1_3,missing_surface_caps2,missing_surface_maint1,"
            "device_below_1_3,missing_swapchain_maint1 enabled=vk11+swapchain policy=classic "
            "firstFailedStage=none outcome=ready"
        )
        gles_startup = (
            "Startup run=9001 gen=1 backend=GLES3 size=2340x1080 "
            "raw=win:S,egl:S,gles3:S,swp:S candidate=gles3 restrictions=none "
            "enabled=egl+gles3+rgba8_swapchain policy=gles3 firstFailedStage=none outcome=ready"
        )
        pre11_startup = (
            "Startup run=500 gen=1 backend=Vulkan size=1280x720 "
            "raw=l11:U,l13:U,surf:Q,asurf:Q,sc2:Q,sm1:Q,d11:Q,d13:Q,swp:Q,swm1:Q,dr:Q,s2:Q,tl:Q,pf:Q,gp:Q,sc:Q,fmt:Q "
            "candidate=none restrictions=loader_below_1_1 enabled=none policy=unready "
            "firstFailedStage=loader outcome=failed"
        )
        for line in (vk11_startup, gles_startup, pre11_startup):
            self.assertRegex(line, STARTUP_SCHEMA)

        vk_logs = (
            identity
            + "12-19 10:00:00.100 1000 1000 I NovaGame: Vulkan stage=8 loader=401080 instanceMissing=0 "
              "instance=401000 selected=0 deviceAPI=401080 enabled=401000 path=classic driver=1 vendor=5143 "
              "device=6040001 gpu=Adreno\n"
            + "12-19 10:00:00.105 1000 1000 I NovaGame: " + vk11_startup + "\n"
            + "12-19 10:00:00.110 1000 1000 I NovaGame: swapchain 2340x1080 density 2.75\n"
            + presented
        )
        game_smoke.check_launch(vk_report, vk_logs)

        gles_logs = (
            identity
            + "12-19 10:00:00.105 1000 1000 I NovaGame: " + gles_startup + "\n"
            + "12-19 10:00:00.110 1000 1000 I NovaGame: swapchain 2340x1080 density 2.75\n"
            + presented
        )
        game_smoke.check_launch(gles_report, gles_logs)

        pre11_logs = (
            identity
            + "12-19 10:00:00.100 1000 1000 E NovaGame: Vulkan stage=0 loader=400fff instanceMissing=20000 "
              "instance=0 selected=4294967295 deviceAPI=0 enabled=0 path=none driver=0 vendor=0 device=0 gpu=none\n"
            + "12-19 10:00:00.101 1000 1000 E NovaGame: RHI.Vulkan [1] Android requires Vulkan loader 1.1 or newer at 0\n"
            + "12-19 10:00:00.102 1000 1000 E NovaGame: " + pre11_startup + "\n"
        )
        self.assertEqual(game_smoke.check_launch(vk_report, pre11_logs, expect_old_vulkan_loader=True), "400fff")

    def test_startup_schema_rejects_malformed_and_invalid_enum_lines(self):
        base = (
            "Startup run=888 gen=1 backend=Vulkan size=1920x1080 "
            "raw=l11:S,l13:S,surf:S,asurf:S candidate=enhanced restrictions=none "
            "enabled=vk13+swapchain+swapchain_maint1+dynamic_rendering+sync2+timeline+present_fences "
            "policy=enhanced firstFailedStage=none outcome=ready"
        )
        self.assertRegex(base, STARTUP_SCHEMA)
        self.assertRegex(
            base.replace("policy=enhanced firstFailedStage=none outcome=ready",
                         "policy=unready firstFailedStage=swapchain outcome=retry_surface"),
            STARTUP_SCHEMA,
        )

        malformed = (
            ("unknown_backend", base.replace("backend=Vulkan", "backend=DX12")),
            ("missing_height", base.replace("size=1920x1080", "size=1920x")),
            ("negative_run", base.replace("run=888", "run=-1")),
            ("invalid_candidate", base.replace("candidate=enhanced", "candidate=unready")),
            ("invalid_policy", base.replace("policy=enhanced", "policy=none")),
            ("unknown_stage", base.replace("firstFailedStage=none", "firstFailedStage=unknown")),
            ("unknown_outcome", base.replace("outcome=ready", "outcome=ok")),
            ("trailing_token", base + " extra=1"),
            ("multiline_injection", base + "\nStartup run=1"),
        )
        for label, line in malformed:
            with self.subTest(malformed=label):
                self.assertNotRegex(line, STARTUP_SCHEMA)

    def test_game_smoke_check_launch_negative_cases(self):
        vk_report = {"backend": "Vulkan", "nativePackageSha256": "a" * 64, "buildId": "nova-9999"}
        gles_report = {"backend": "GLES3", "nativePackageSha256": "a" * 64, "buildId": "nova-9999"}
        identity = "Native package SHA256=" + "a" * 64 + "\n"
        vk_ready = (
            "12-19 10:00:00.100 1000 1000 I NovaGame: Vulkan stage=8 loader=403000 instanceMissing=0 "
            "instance=403000 selected=0 deviceAPI=403000 enabled=403000 path=modern driver=1 vendor=5143 "
            "device=6040001 gpu=Adreno\n"
        )
        swapchain = "12-19 10:00:00.110 1000 1000 I NovaGame: swapchain 2340x1080 density 2.75\n"
        presented = "12-19 10:00:00.200 1000 1000 I NovaGame: Presented nova-9999\n"
        valid_vk = identity + vk_ready + swapchain + presented
        game_smoke.check_launch(vk_report, valid_vk)

        cases = (
            ("wrong_package_sha", vk_report, valid_vk.replace("a" * 64, "c" * 64), False),
            ("duplicate_package_identity", vk_report, valid_vk + identity, False),
            ("missing_presented", vk_report, identity + vk_ready + swapchain, False),
            ("duplicate_presented", vk_report, valid_vk + presented, False),
            ("error_log_line", vk_report, valid_vk + "12-19 10:00:00.300 1000 1000 E NovaGame: frame failed\n", False),
            ("rhi_error_log", vk_report, valid_vk + "12-19 10:00:00.300 1000 1000 I NovaGame: RHI.Vulkan [2] lost\n", False),
            ("gles_with_vulkan_stage", gles_report, valid_vk, False),
            ("classic_with_vk13_enabled", vk_report, valid_vk.replace("path=modern", "path=classic"), False),
            ("modern_with_vk11_enabled", vk_report, valid_vk.replace("enabled=403000", "enabled=401000"), False),
            ("old_loader_on_gles_report", gles_report, identity + "Vulkan stage=0 loader=400fff instanceMissing=20000\n"
                                                       "Android requires Vulkan loader 1.1\n", True),
            ("old_loader_but_actually_1_1", vk_report, identity + "Vulkan stage=0 loader=401000 instanceMissing=20000\n"
                                                       "Android requires Vulkan loader 1.1\n", True),
            ("old_loader_with_illegal_present", vk_report, identity + "Vulkan stage=0 loader=400fff instanceMissing=20000\n"
                                                           "Android requires Vulkan loader 1.1\n" + presented, True),
        )
        for label, report, logs, expect_old in cases:
            with self.subTest(case=label):
                with self.assertRaises(RuntimeError):
                    game_smoke.check_launch(report, logs, expect_old_vulkan_loader=expect_old)

    def test_game_smoke_resize_recovery_and_vfx_dispatch_edges(self):
        vk_report = {"backend": "Vulkan", "nativePackageSha256": "d" * 64, "buildId": "nova-2026"}
        gles_report = {"backend": "GLES3", "nativePackageSha256": "d" * 64, "buildId": "nova-2026"}
        identity = "Native package SHA256=" + "d" * 64 + "\n"
        swapchain = "12-19 10:00:00.110 1000 1000 I NovaGame: swapchain 1080x2340 density 2.75\n"
        presented = "12-19 10:00:00.500 1000 1000 I NovaGame: Presented nova-2026\n"

        # Resize positive & negative edge cases.
        good_resize = (
            identity
            + swapchain
            + "12-19 10:00:00.300 1000 1000 I NovaGame: surface_resize generation=1 size=2340x1080\n"
            + presented
        )
        self.assertEqual(
            game_smoke.check_resize(vk_report, good_resize, landscape=True),
            {"generation": 1, "width": 2340, "height": 1080},
        )
        for label, bad_logs, landscape in (
            ("wrong_orientation", good_resize, False),
            ("generation_changed", good_resize.replace("generation=1", "generation=2"), True),
            ("square_dimensions", good_resize.replace("2340x1080", "1080x1080"), True),
            ("missing_present_after_resize", identity + swapchain + "surface_resize generation=1 size=2340x1080\n", True),
            ("error_during_resize", good_resize + "12-19 10:00:00.600 1000 1000 E NovaGame: failed\n", True),
        ):
            with self.subTest(resize=label):
                with self.assertRaises(RuntimeError):
                    game_smoke.check_resize(vk_report, bad_logs, landscape=landscape)

        # Recovery positive & negative edge cases.
        good_recovery = (
            identity
            + "12-19 10:00:00.050 1000 1000 I NovaGame: Runtime2D initialized\n"
            + "12-19 10:00:00.100 1000 1000 I NovaGame: Startup run=42 gen=1 backend=Vulkan outcome=ready\n"
            + presented
            + "12-19 10:00:01.100 1000 1000 I NovaGame: Startup run=42 gen=2 backend=Vulkan outcome=ready\n"
            + presented
        )
        game_smoke.check_recovery(vk_report, good_recovery)
        for label, bad_logs in (
            ("mismatched_run_id", good_recovery.replace("Startup run=42 gen=2", "Startup run=99 gen=2")),
            ("wrong_generation_sequence", good_recovery.replace("gen=2", "gen=1")),
            ("duplicate_runtime_init", good_recovery + "Runtime2D initialized\n"),
            ("no_present_after_recovery", good_recovery.rsplit("Presented nova-2026", 1)[0]),
        ):
            with self.subTest(recovery=label):
                with self.assertRaises(RuntimeError):
                    game_smoke.check_recovery(vk_report, bad_logs)

        # VFX dispatch positive & negative edge cases.
        good_vfx = "I NovaGame: vfx_dispatch_draw generation=1 particles=64 side=128 step=3 first=1 history=16\n"
        self.assertEqual(
            game_smoke.check_vfx_dispatch(vk_report, good_vfx, generation=1, history=16),
            {"generation": 1, "particles": 64, "textureSide": 128, "step": 3, "firstStep": 1, "historyCapacity": 16},
        )
        for label, report, logs, gen, hist in (
            ("gles_rejected", gles_report, good_vfx, 1, 16),
            ("zero_particles", vk_report, good_vfx.replace("particles=64", "particles=0"), 1, 16),
            ("generation_mismatch", vk_report, good_vfx, 2, 16),
            ("history_mismatch", vk_report, good_vfx, 1, 32),
            ("duplicate_dispatch", vk_report, good_vfx + good_vfx, 1, 16),
        ):
            with self.subTest(vfx=label):
                with self.assertRaises(RuntimeError):
                    game_smoke.check_vfx_dispatch(report, logs, generation=gen, history=hist)

    def test_resolve_work_dir_rejects_in_tree_override_and_stl_scanner_accuracy(self):
        prev = os.environ.get("NOVA_ANDROID_STARTUP_TEST_OUT")
        try:
            os.environ["NOVA_ANDROID_STARTUP_TEST_OUT"] = str(ROOT / "tests/android/in_tree_forbidden")
            with self.assertRaises(ValueError):
                resolve_work_dir("NOVA_ANDROID_STARTUP_TEST_OUT", "nova-startup-")
        finally:
            if prev is None:
                os.environ.pop("NOVA_ANDROID_STARTUP_TEST_OUT", None)
            else:
                os.environ["NOVA_ANDROID_STARTUP_TEST_OUT"] = prev

        self.assertIsNotNone(STL_PATTERN.search("#include <vector>"))
        self.assertIsNotNone(STL_PATTERN.search("std::string x;"))
        self.assertIsNone(STL_PATTERN.search("auto y = std::move(x);"))

    def test_native_startup_diagnostics_cpp_suite(self):
        kind, compiler, vcvars = find_host_cpp_compiler()
        if not kind or not compiler:
            self.skipTest(
                "Host-only skip: host C++ compiler unavailable for startup_diagnostics C++ test "
                "(Android NDK cross-compile is not exercised here)"
            )
        inc_game = str(GAME_SHELL)
        inc_vk = str(ROOT / "engine/rendering/rhi/backends/vulkan")
        srcs = [str(TESTS_ANDROID / "test_startup_diagnostics.cpp"), str(GAME_SHELL / "startup_diagnostics.cpp")]
        work, cleanup = resolve_work_dir("NOVA_ANDROID_STARTUP_TEST_OUT", "nova-startup-diag-")
        try:
            out = compile_and_run_host_cpp(
                work, kind, compiler, vcvars, "test_startup_diagnostics", srcs, [inc_game, inc_vk]
            )
            self.assertIn("STARTUP_DIAGNOSTICS PASS", out)
            self.assertIn("heap_allocs=0", out)
            logged = [line.split(": ", 1)[1] for line in out.splitlines() if line.startswith("LOG_")]
            self.assertGreaterEqual(len(logged), 5)
            for line in logged:
                self.assertRegex(line, STARTUP_SCHEMA)
        finally:
            if cleanup is not None:
                cleanup.cleanup()

    def test_native_android_font_jni_ref_hygiene_cpp_suite(self):
        kind, compiler, vcvars = find_host_cpp_compiler()
        if not kind or not compiler:
            self.skipTest(
                "Host-only skip: host C++ compiler unavailable for AndroidFont JDK JNI C++ test"
            )
        java_home = os.environ.get("JAVA_HOME", "").strip()
        if not java_home:
            self.skipTest(
                "Host-only skip: JAVA_HOME is not set on this host "
                "(mock-JNI coverage runs in test_android_text_bridge.py; real Android NDK JNI awaits Android NDK)"
            )
        jni_inc = Path(java_home) / "include"
        plat_subdir = "win32" if os.name == "nt" else ("darwin" if sys.platform == "darwin" else "linux")
        jni_plat = jni_inc / plat_subdir
        if not (jni_inc / "jni.h").is_file() or not jni_plat.is_dir():
            self.skipTest(
                f"Host-only skip: JDK JNI headers unavailable under JAVA_HOME={java_home}"
            )
        includes = [
            str(GAME_SHELL),
            str(ROOT / "engine/ui"),
            str(ROOT / "engine/rendering/rhi"),
            str(ROOT / "engine/foundation"),
            str(jni_inc),
            str(jni_plat),
        ]
        srcs = [str(TESTS_ANDROID / "test_android_font_jni.cpp"), str(GAME_SHELL / "android_font.cpp")]
        work, cleanup = resolve_work_dir("NOVA_ANDROID_STARTUP_TEST_OUT", "nova-android-font-jni-")
        try:
            out = compile_and_run_host_cpp(
                work, kind, compiler, vcvars, "test_android_font_jni", srcs, includes
            )
            self.assertIn("ANDROID_FONT_JNI PASS", out)
        finally:
            if cleanup is not None:
                cleanup.cleanup()


if __name__ == "__main__":
    unittest.main()
