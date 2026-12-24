"""Host-only contract, JNI signature parity, and mock-JNI tests for Android StaticLayout complex text bridge.

Honest host-only boundary:
  - Compiles and runs portable C++20 layout algorithms (without jni.h) and host mock-JNI roundtrips on
    Windows/POSIX without Android NDK or JDK.
  - Real Android `android.text.StaticLayout` / `Paint` / `Canvas` shaping and arm64-v8a NDK linking
    are not exercised on host and require an Android NDK toolchain and physical Android hardware.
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
JAVA_TEMPLATE = ROOT / "templates/android/GameActivity.java.tmpl"

if str(ROOT / "shells/android") not in sys.path:
    sys.path.insert(0, str(ROOT / "shells/android"))
import package_game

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


def compile_and_run(work_dir: Path, exe_name: str, sources: list[Path], includes: list[Path],
                    defines: list[str] | None = None) -> str:
    kind, compiler, vcvars = resolve_host_compiler()
    if not kind or not compiler:
        raise unittest.SkipTest(
            "Host-only skip: no host C++ compiler available "
            "(Android NDK arm64-v8a cross-compile is not exercised here)"
        )
    defines = defines or []
    exe = work_dir / (exe_name + (".exe" if os.name == "nt" else ""))
    if kind in ("cl", "msvc-vcvars"):
        args = [
            "cl", "/nologo", "/utf-8", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-",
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
            compile_cmd = ["cmd.exe", "/c", str(bat)]
        else:
            compile_cmd = args
    else:
        compile_cmd = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            *[f"-D{d}" for d in defines],
            *[f"-I{inc}" for inc in includes],
            *[str(s) for s in sources],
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

    proc = subprocess.run(
        [str(exe)],
        cwd=work_dir,
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        shell=False,
        timeout=RUN_TIMEOUT_SEC,
    )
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

    def test_java_type_to_jni_positive_and_negative_cases(self):
        valid_pairs = (
            ("void", "V"),
            ("boolean", "Z"),
            ("byte", "B"),
            ("char", "C"),
            ("short", "S"),
            ("int", "I"),
            ("long", "J"),
            ("float", "F"),
            ("double", "D"),
            ("String", "Ljava/lang/String;"),
            ("ByteBuffer", "Ljava/nio/ByteBuffer;"),
            ("byte[]", "[B"),
            ("float[]", "[F"),
            ("int[][]", "[[I"),
            ("  String [] ", "[Ljava/lang/String;"),
        )
        for java_ty, expected_jni in valid_pairs:
            with self.subTest(java_type=java_ty):
                self.assertEqual(java_type_to_jni(java_ty), expected_jni)

        for unsupported in ("", "[]", "Object", "Canvas", "Bitmap", "java.lang.String"):
            with self.subTest(unsupported=unsupported):
                with self.assertRaises(ValueError):
                    java_type_to_jni(unsupported)

    def test_jni_parsers_handle_multiline_and_reject_conflicting_signatures(self):
        sample_java = (
            "private static int sampleHelper(\n"
            "    byte[] family,\n"
            "    float[] outMetrics,\n"
            "    ByteBuffer pixels\n"
            ") { return 0; }\n"
            "private static Bitmap unsupportedHelper(Canvas c) { return null; }\n"
        )
        parsed_java = parse_java_private_static_methods(sample_java)
        self.assertEqual(parsed_java, {"sampleHelper": "([B[FLjava/nio/ByteBuffer;)I"})

        same_sig_cpp = (
            'env->GetStaticMethodID(owner, "glyph", "([BIFLjava/nio/ByteBuffer;[F)I");\n'
            'env->GetStaticMethodID(owner, "glyph", "([BIFLjava/nio/ByteBuffer;[F)I");\n'
        )
        self.assertEqual(
            parse_cpp_static_method_lookups(same_sig_cpp),
            {"glyph": "([BIFLjava/nio/ByteBuffer;[F)I"},
        )

        conflicting_cpp = (
            'env->GetStaticMethodID(owner, "glyph", "([BIFLjava/nio/ByteBuffer;[F)I");\n'
            'env->GetStaticMethodID(owner, "glyph", "([BII)V");\n'
        )
        with self.assertRaises(AssertionError):
            parse_cpp_static_method_lookups(conflicting_cpp)

    def test_validate_activity_rejects_drifted_or_duplicate_jni_declarations(self):
        java_src = JAVA_TEMPLATE.read_text(encoding="utf-8")
        mutations = (
            ("renamed_boot", java_src.replace("boolean boot(", "boolean bootV2(", 1)),
            ("altered_param_type", java_src.replace("void shutdown(long id);", "void shutdown(int id);", 1)),
            ("extra_native_method", java_src.replace(
                "private static native boolean back(long id);",
                "private static native boolean back(long id);\n    private static native void extraHook(long id);",
                1,
            )),
            ("duplicate_native_method", java_src.replace(
                "private static native boolean back(long id);",
                "private static native boolean back(long id);\n    private static native boolean back(long id);",
                1,
            )),
        )
        for label, mutated in mutations:
            with self.subTest(mutation=label):
                with self.assertRaises(ValueError):
                    package_game.validate_activity(mutated.encode("utf-8"))

    def test_android_font_layout_bounds_cleanup_and_out_dir_guard(self):
        hpp_src = (GAME_SHELL / "android_font.hpp").read_text(encoding="utf-8")
        cpp_src = (GAME_SHELL / "android_font.cpp").read_text(encoding="utf-8")

        for token in (
            "kAndroidTextMaxRunUtf8Bytes = 4096u;",
            "kAndroidTextMaxUtf16Units = 4096u;",
            "kAndroidTextMaxLines = 128u;",
            "kAndroidTextMaxClusters = 512u;",
            "kAndroidLayoutHeaderIntCount = 6u;",
            "kAndroidHitTestIntCount = 4u;",
            "kAndroidHitTestFloatCount = 6u;",
            "static_assert(__is_trivially_copyable(AndroidTextRunInfo));",
            "static_assert(__is_trivially_copyable(AndroidTextClusterInfo));",
            "static_assert(__is_trivially_copyable(AndroidTextLineMetrics));",
        ):
            self.assertIn(token, hpp_src, f"Missing Android text layout contract token: {token}")

        self.assertGreaterEqual(cpp_src.count("PushLocalFrame("), 1)
        self.assertGreaterEqual(cpp_src.count("PopLocalFrame("), cpp_src.count("PushLocalFrame("))
        self.assertIn("ExceptionCheck()", cpp_src)
        self.assertIn("ExceptionClear()", cpp_src)

        prev = os.environ.get("NOVA_ANDROID_TEXT_TEST_OUT")
        try:
            os.environ["NOVA_ANDROID_TEXT_TEST_OUT"] = str(ROOT / "tests/android/in_tree_forbidden")
            with self.assertRaises(ValueError):
                resolve_work_dir("NOVA_ANDROID_TEXT_TEST_OUT", "nova-android-text-")
        finally:
            if prev is None:
                os.environ.pop("NOVA_ANDROID_TEXT_TEST_OUT", None)
            else:
                os.environ["NOVA_ANDROID_TEXT_TEST_OUT"] = prev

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
        work, cleanup = resolve_work_dir("NOVA_ANDROID_TEXT_TEST_OUT", "nova-android-text-")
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
