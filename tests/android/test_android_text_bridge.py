"""Host contract and JNI signature parity tests for Android StaticLayout complex text bridge."""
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
JAVA_TEMPLATE = ROOT / "templates/android/GameActivity.java.tmpl"

sys.path.insert(0, str(ROOT / "shells/android"))
import package_game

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

JAVA_TYPE_TO_JNI = {
    "void": "V",
    "boolean": "Z",
    "byte": "B",
    "char": "C",
    "short": "S",
    "int": "I",
    "long": "J",
    "float": "F",
    "double": "D",
    "ByteBuffer": "Ljava/nio/ByteBuffer;",
    "String": "Ljava/lang/String;",
}


def java_type_to_jni(type_name: str) -> str:
    type_name = type_name.strip()
    dims = 0
    while type_name.endswith("[]"):
        dims += 1
        type_name = type_name[:-2].strip()
    if type_name not in JAVA_TYPE_TO_JNI:
        raise ValueError(f"Unsupported Java JNI parameter/return type: {type_name!r}")
    return ("[" * dims) + JAVA_TYPE_TO_JNI[type_name]


def parse_java_private_static_methods(java_src: str) -> dict[str, str]:
    pattern = re.compile(
        r"private\s+static\s+([A-Za-z0-9_.\[\]]+)\s+([A-Za-z0-9_]+)\s*\(([^)]*)\)\s*\{",
        re.MULTILINE | re.DOTALL,
    )
    methods: dict[str, str] = {}
    for ret_type, name, params_blob in pattern.findall(java_src):
        params = [p.strip() for p in params_blob.split(",") if p.strip()]
        jni_params = []
        supported = True
        for p in params:
            parts = p.split()
            if len(parts) < 2:
                supported = False
                break
            p_type = " ".join(parts[:-1])
            try:
                jni_params.append(java_type_to_jni(p_type))
            except ValueError:
                supported = False
                break
        if not supported:
            continue
        try:
            jni_ret = java_type_to_jni(ret_type)
        except ValueError:
            continue
        methods[name] = "(" + "".join(jni_params) + ")" + jni_ret
    return methods


def parse_cpp_static_method_lookups(cpp_src: str) -> dict[str, str]:
    pattern = re.compile(r'GetStaticMethodID\s*\(\s*owner\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*\)')
    lookups: dict[str, str] = {}
    for name, sig in pattern.findall(cpp_src):
        if name in lookups and lookups[name] != sig:
            raise AssertionError(f"Conflicting JNI signatures for {name}: {lookups[name]} vs {sig}")
        lookups[name] = sig
    return lookups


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


def compile_and_run(work_dir: Path, exe_name: str, sources: list[Path], includes: list[Path],
                    defines: list[str] | None = None) -> str:
    kind, compiler, vcvars = resolve_host_compiler()
    if not kind:
        raise unittest.SkipTest("No host C++ compiler available")
    defines = defines or []
    exe = work_dir / (exe_name + (".exe" if os.name == "nt" else ""))
    if kind in ("cl", "msvc-vcvars"):
        args = [
            "cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHsc-", "/GR-",
            *[f"/D{d}" for d in defines],
            *[f"/I{inc}" for inc in includes],
            *[str(s) for s in sources],
            f"/Fe:{exe}",
        ]
        if kind == "msvc-vcvars":
            bat = work_dir / f"build_{exe_name}.cmd"
            bat.write_text(
                f'@echo off\r\ncall "{vcvars}" >nul || exit /b 1\r\n'
                + subprocess.list2cmdline(args)
                + "\r\n",
                encoding="utf-8",
            )
            subprocess.run(["cmd.exe", "/c", str(bat)], cwd=work_dir, check=True)
        else:
            subprocess.run(args, cwd=work_dir, check=True)
    else:
        args = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            *[f"-D{d}" for d in defines],
            *[f"-I{inc}" for inc in includes],
            *[str(s) for s in sources],
            "-o", str(exe),
        ]
        subprocess.run(args, cwd=work_dir, check=True)
    proc = subprocess.run([str(exe)], cwd=work_dir, check=True, capture_output=True, text=True)
    return proc.stdout


class AndroidTextBridgeContractTests(unittest.TestCase):
    def test_jni_method_signature_parity_between_java_template_and_cpp(self):
        java_src = JAVA_TEMPLATE.read_text(encoding="utf-8")
        cpp_src = (GAME_SHELL / "android_font.cpp").read_text(encoding="utf-8")

        # Existing native activity ABI must remain untouched.
        package_game.validate_activity(java_src.encode("utf-8"))

        java_methods = parse_java_private_static_methods(java_src)
        cpp_lookups = parse_cpp_static_method_lookups(cpp_src)

        expected_methods = {
            "glyph",
            "glyphRun",
            "spacedGlyphRun",
            "layoutAnalyze",
            "layoutHitTest",
            "layoutCaretForOffset",
            "hasColorEmoji",
        }
        self.assertEqual(set(cpp_lookups.keys()), expected_methods)
        for name, cpp_sig in cpp_lookups.items():
            self.assertIn(name, java_methods, f"Missing Java helper {name} in GameActivity.java.tmpl")
            self.assertEqual(
                java_methods[name], cpp_sig,
                f"JNI descriptor mismatch for {name}: Java={java_methods[name]} vs C++={cpp_sig}",
            )

    def test_static_layout_apis_flag_constants_and_glyph_whitespace_intact(self):
        java_src = JAVA_TEMPLATE.read_text(encoding="utf-8")
        hpp_src = (GAME_SHELL / "android_font.hpp").read_text(encoding="utf-8")

        for api_call in (
            "StaticLayout.Builder.obtain(",
            "layout.getLineCount()",
            "layout.getParagraphDirection(",
            "layout.getPrimaryHorizontal(",
            "layout.getSecondaryHorizontal(",
            "layout.getLineForVertical(",
            "layout.getOffsetForHorizontal(",
            "layout.getLineForOffset(",
            "layout.isRtlCharAt(",
            "Bitmap.Config.ARGB_8888",
            "if (!paint.hasGlyph(s) && !Character.isWhitespace(cp)) return 0;",
            "if (bounds.isEmpty()) return 2;",
        ):
            self.assertIn(api_call, java_src, f"Expected StaticLayout/glyph contract token missing: {api_call}")

        # Bitmask constant parity between Java and C++ headers.
        flag_pairs = (
            ("CHAR_FLAG_RTL", "kAndroidCharFlagRtl", 1),
            ("CHAR_FLAG_COLOR_EMOJI", "kAndroidCharFlagColorEmoji", 2),
            ("CHAR_FLAG_PARAGRAPH_RTL", "kAndroidCharFlagParagraphRtl", 4),
            ("HIT_FLAG_Y_CLAMPED", "kAndroidHitFlagYClamped", 8),
            ("HIT_FLAG_X_CLAMPED", "kAndroidHitFlagXClamped", 16),
            ("HIT_FLAG_OFFSET_CLAMPED", "kAndroidHitFlagOffsetClamped", 32),
        )
        for java_const, cpp_const, expected_val in flag_pairs:
            jm = re.search(rf"\b{java_const}\s*=\s*(\d+)\s*;", java_src)
            self.assertIsNotNone(jm, f"Missing Java flag constant {java_const}")
            self.assertEqual(int(jm.group(1)), expected_val)
            cm = re.search(rf"\b{cpp_const}\s*=\s*1u\s*<<\s*(\d+)u\s*;", hpp_src)
            self.assertIsNotNone(cm, f"Missing C++ flag constant {cpp_const}")
            self.assertEqual(1 << int(cm.group(1)), expected_val)

    def test_zero_stl_in_android_font_and_tests(self):
        files = [
            GAME_SHELL / "android_font.hpp",
            GAME_SHELL / "android_font.cpp",
            TESTS_ANDROID / "test_android_text_layout.cpp",
            TESTS_ANDROID / "test_android_text_bridge_jni.cpp",
            TESTS_ANDROID / "mock_jni/jni.h",
        ]
        for path in files:
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(STL_PATTERN.search(text), f"Forbidden STL construct in {path}")

    def test_cpp_portable_and_jni_mock_suites_out_of_tree(self):
        out_root = os.environ.get("NOVA_ANDROID_TEXT_TEST_OUT")
        if out_root:
            work = Path(out_root)
            work.mkdir(parents=True, exist_ok=True)
            cleanup = None
        else:
            cleanup = tempfile.TemporaryDirectory(prefix="nova-android-text-")
            work = Path(cleanup.name)
        try:
            # 1. Portable header-only C++ test WITHOUT jni.h (proves Windows/Linux build without NDK/JDK).
            out_portable = compile_and_run(
                work,
                "test_android_text_layout",
                [TESTS_ANDROID / "test_android_text_layout.cpp"],
                [GAME_SHELL, ROOT / "engine/foundation"],
                defines=["NOVA_ANDROID_FONT_HAS_JNI=0"],
            )
            self.assertIn("ANDROID_TEXT_LAYOUT PASS", out_portable)

            # 2. Existing JNI ref-hygiene + zero-init + whitespace regression test using host mock jni.h.
            jni_includes = [
                GAME_SHELL,
                ROOT / "engine/ui",
                ROOT / "engine/rendering/rhi",
                ROOT / "engine/foundation",
                TESTS_ANDROID / "mock_jni",
            ]
            out_existing_jni = compile_and_run(
                work,
                "test_android_font_jni",
                [TESTS_ANDROID / "test_android_font_jni.cpp", GAME_SHELL / "android_font.cpp"],
                jni_includes,
                defines=["NOVA_ANDROID_FONT_HAS_JNI=1"],
            )
            self.assertIn("ANDROID_FONT_JNI PASS", out_existing_jni)

            # 3. New StaticLayout JNI bridge roundtrip test using host mock jni.h.
            out_bridge_jni = compile_and_run(
                work,
                "test_android_text_bridge_jni",
                [TESTS_ANDROID / "test_android_text_bridge_jni.cpp", GAME_SHELL / "android_font.cpp"],
                jni_includes,
                defines=["NOVA_ANDROID_FONT_HAS_JNI=1"],
            )
            self.assertIn("ANDROID_TEXT_BRIDGE_JNI PASS", out_bridge_jni)
        finally:
            if cleanup is not None:
                cleanup.cleanup()


if __name__ == "__main__":
    unittest.main()
