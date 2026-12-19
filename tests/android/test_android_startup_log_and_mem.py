"""Host checks for RFC-0017 §3 startup diagnostic logging, JNI memory hygiene, and zero-STL compliance."""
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

sys.path.insert(0, str(TESTS_ANDROID))
import game_smoke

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


def find_host_cpp_compiler():
    candidates = ("cl", "g++", "clang++") if os.name == "nt" else ("clang++", "g++", "cl")
    for candidate in candidates:
        found = shutil.which(candidate)
        if not found:
            continue
        if os.name == "nt" and candidate == "clang++" and "emsdk" in found.lower():
            continue
        return candidate, found
    return None, None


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

    def test_native_startup_diagnostics_cpp_suite(self):
        kind, compiler = find_host_cpp_compiler()
        if not compiler:
            self.skipTest("Host C++ compiler unavailable for startup_diagnostics C++ test")
        inc_game = str(GAME_SHELL)
        inc_vk = str(ROOT / "engine/rendering/rhi/backends/vulkan")
        srcs = [str(TESTS_ANDROID / "test_startup_diagnostics.cpp"), str(GAME_SHELL / "startup_diagnostics.cpp")]
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / ("test_startup_diagnostics.exe" if os.name == "nt" else "test_startup_diagnostics")
            if kind == "cl":
                cmd = [compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/EHsc-", "/GR-",
                       f"/I{inc_game}", f"/I{inc_vk}", *srcs, f"/Fe:{exe}"]
            else:
                cmd = [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                       f"-I{inc_game}", f"-I{inc_vk}", *srcs, "-o", str(exe)]
            subprocess.run(cmd, cwd=work, check=True)
            proc = subprocess.run([str(exe)], cwd=work, check=True, capture_output=True, text=True)
            out = proc.stdout
            self.assertIn("STARTUP_DIAGNOSTICS PASS", out)
            self.assertIn("heap_allocs=0", out)
            logged = [line.split(": ", 1)[1] for line in out.splitlines() if line.startswith("LOG_")]
            self.assertGreaterEqual(len(logged), 5)
            for line in logged:
                self.assertRegex(line, STARTUP_SCHEMA)

    def test_native_android_font_jni_ref_hygiene_cpp_suite(self):
        kind, compiler = find_host_cpp_compiler()
        java_home = os.environ.get("JAVA_HOME")
        if not compiler or not java_home:
            self.skipTest("Host C++ compiler or JAVA_HOME unavailable for AndroidFont JNI C++ test")
        jni_inc = Path(java_home) / "include"
        jni_plat = jni_inc / ("win32" if os.name == "nt" else "linux")
        if not (jni_inc / "jni.h").is_file() or not jni_plat.is_dir():
            self.skipTest("JDK JNI headers unavailable")
        includes = [
            str(GAME_SHELL),
            str(ROOT / "engine/ui"),
            str(ROOT / "engine/rendering/rhi"),
            str(ROOT / "engine/foundation"),
            str(jni_inc),
            str(jni_plat),
        ]
        srcs = [str(TESTS_ANDROID / "test_android_font_jni.cpp"), str(GAME_SHELL / "android_font.cpp")]
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / ("test_android_font_jni.exe" if os.name == "nt" else "test_android_font_jni")
            if kind == "cl":
                cmd = [compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/EHsc-", "/GR-",
                       *[f"/I{inc}" for inc in includes], *srcs, f"/Fe:{exe}"]
            else:
                cmd = [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                       *[f"-I{inc}" for inc in includes], *srcs, "-o", str(exe)]
            subprocess.run(cmd, cwd=work, check=True)
            proc = subprocess.run([str(exe)], cwd=work, check=True, capture_output=True, text=True)
            self.assertIn("ANDROID_FONT_JNI PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
