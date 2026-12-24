"""Exercise native Nano configuration errors without a platform SDK or VM."""
from __future__ import annotations

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")


CI_DIR = Path(__file__).resolve().parent
NANO_CMAKE_MODULE = CI_DIR.parent / "cmake/NovaDasNano.cmake"
LOCKED_PROTOCOL_SHA256 = "9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3"
CMAKE_TIMEOUT_S = 30.0


def _safe_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def _run_cmake(script: Path, defines: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["cmake", *defines, "-P", str(script)],
        cwd=cwd,
        shell=False,
        capture_output=True,
        text=True,
        timeout=CMAKE_TIMEOUT_S,
        env=_safe_env(),
        check=False,
    )


class NativeNanoTests(unittest.TestCase):
    def test_rejects_foreign_profiles_and_untrusted_manifest_before_loading_vendor_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "check.cmake"
            script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                "nova_add_das_nano()\n", encoding="utf-8")
            for header in ("nano/include/daScript/das_config.h", "include/daScript/daScript.h"):
                (root / header).parent.mkdir(parents=True)
                (root / header).touch()
            (root / "nano/sources.cmake").write_text(
                'message(FATAL_ERROR "executed untrusted manifest")\n', encoding="utf-8")
            for target, width, vm, checkout, diagnostic in (
                ("web", 8, "OFF", root, "native 64-bit"),
                ("android", 4, "OFF", root, "native 64-bit"),
                ("windows", 4, "OFF", root, "native 64-bit"),
                ("ios", 4, "OFF", root, "native 64-bit"),
                ("windows", 8, "ON", root, "without the daScript VM"),
                ("windows", 8, "OFF", root / "missing", "DASCRIPT_DIR"),
                ("ios", 8, "OFF", root, "Unexpected daScript nano/sources.cmake"),
            ):
                with self.subTest(target=target, width=width, vm=vm, checkout=checkout):
                    result = _run_cmake(
                        script,
                        [
                            f"-DNOVA_TARGET={target}",
                            f"-DCMAKE_SIZEOF_VOID_P={width}",
                            f"-DNOVA_BUILD_DASCRIPT={vm}",
                            f"-DDASCRIPT_DIR={checkout.as_posix()}",
                        ],
                        root,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(diagnostic, " ".join(result.stderr.split()))
                    self.assertNotIn("executed untrusted manifest", result.stderr)

            # Runtime-2D daScript flag and empty DASCRIPT_DIR also fail before vendor manifest.
            for label, defines, expected in (
                (
                    "runtime2d_vm_enabled",
                    ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8",
                     "-DNOVA_RUNTIME_2D_ENABLE_DASCRIPT=ON", f"-DDASCRIPT_DIR={root.as_posix()}"],
                    "without the daScript VM",
                ),
                (
                    "empty_dascript_dir",
                    ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DDASCRIPT_DIR="],
                    "DASCRIPT_DIR",
                ),
            ):
                with self.subTest(case=label):
                    result = _run_cmake(script, defines, root)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(expected, " ".join(result.stderr.split()))
                    self.assertNotIn("executed untrusted manifest", result.stderr)

    def test_rejects_contract_version_and_protocol_sha_tampering(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "contract_tamper.cmake"
            script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n',
                encoding="utf-8",
            )
            for label, define, diagnostic in (
                ("version_mismatch", "-DNOVA_DAS_NANO_CONTRACT_VERSION=9.9", "NOVA_DAS_NANO_CONTRACT_VERSION mismatch"),
                ("protocol_sha_mismatch", "-DNOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256=deadbeef",
                 "NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256 mismatch"),
            ):
                with self.subTest(case=label):
                    res = _run_cmake(script, [define], root)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn(diagnostic, " ".join(res.stderr.split()))

    def test_rejects_retired_targets_toolchains_and_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "resolve.cmake"
            script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                "nova_das_nano_resolve_compile_options(OUT_OPTS)\n",
                encoding="utf-8",
            )
            cases = (
                ("retired_ohos", ["-DNOVA_TARGET=ohos", "-DCMAKE_SIZEOF_VOID_P=8"], "Retired NOVA_TARGET"),
                ("retired_minigame_wx", ["-DNOVA_TARGET=minigame_wx", "-DCMAKE_SIZEOF_VOID_P=8"], "Retired NOVA_TARGET"),
                ("retired_windows_vulkan", ["-DNOVA_TARGET=windows_vulkan", "-DCMAKE_SIZEOF_VOID_P=8"], "Retired NOVA_TARGET"),
                ("retired_mingw_target", ["-DNOVA_TARGET=mingw", "-DCMAKE_SIZEOF_VOID_P=8"], "Retired NOVA_TARGET"),
                ("emscripten_marker", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DEMSCRIPTEN=1"], "native 64-bit"),
                ("mingw_marker", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DMINGW=1"], "Retired MinGW"),
                ("msys_marker", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DMSYS=1"], "Retired MinGW"),
                ("cygwin_marker", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DCYGWIN=1"], "Retired MinGW"),
                ("retired_minigame_profile",
                 ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DNOVA_PROFILE=release-2d-minigame-wx"],
                 "Retired NOVA_PROFILE"),
                ("windows_mobile_profile",
                 ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DNOVA_PROFILE=release-2d-mobile"],
                 "Unsupported NOVA_PROFILE"),
                ("android_windows_profile",
                 ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DNOVA_PROFILE=release-2d-windows-static"],
                 "Unsupported NOVA_PROFILE"),
            )
            for label, defines, expected in cases:
                with self.subTest(case=label):
                    res = _run_cmake(script, defines, root)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn(expected, " ".join(res.stderr.split()))

    def test_rejects_cross_platform_markers_wrong_compilers_and_flags(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "resolve.cmake"
            script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                "nova_das_nano_resolve_compile_options(OUT_OPTS)\n",
                encoding="utf-8",
            )
            cases = (
                ("win_with_android", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DANDROID=1"], "cannot mix"),
                ("win_wrong_arch", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DMSVC_CXX_ARCHITECTURE_ID=Win32"], "MSVC x64"),
                ("win_clang_sim", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_SIMULATE_ID=MSVC"], "simulation"),
                ("win_wrong_compiler", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=Clang"], "requires MSVC"),
                ("win_gnu_flag", ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=MSVC",
                                  "-DCMAKE_CXX_FLAGS=-fno-exceptions"], "Cross-toolchain flag"),
                ("android_with_msvc", ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DMSVC=1"], "cannot mix"),
                ("android_wrong_abi", ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_ANDROID_ARCH_ABI=armeabi-v7a"], "arm64-v8a"),
                ("android_wrong_compiler", ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=GNU"], "NDK Clang"),
                ("android_msvc_flag", ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=Clang",
                                       "-DCMAKE_CXX_FLAGS=/GR-"], "Cross-toolchain MSVC flag"),
                ("android_emscripten_flag", ["-DNOVA_TARGET=android", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=Clang",
                                             "-DCMAKE_CXX_FLAGS=-fwasm-exceptions"], "Cross-toolchain Emscripten flag"),
                ("ios_simulator_sdk", ["-DNOVA_TARGET=ios", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=AppleClang",
                                       "-DCMAKE_OSX_SYSROOT=iphonesimulator"], "iPhoneOS device SDK"),
                ("ios_multi_sdk", ["-DNOVA_TARGET=ios", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=AppleClang",
                                   "-DCMAKE_OSX_SYSROOT=iphoneos;iphonesimulator"], "iPhoneOS device SDK"),
                ("ios_wrong_arch", ["-DNOVA_TARGET=ios", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=AppleClang",
                                    "-DCMAKE_OSX_ARCHITECTURES=x86_64"], "requires arm64"),
                ("ios_elf_linker_flag", ["-DNOVA_TARGET=ios", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=AppleClang",
                                         "-DCMAKE_EXE_LINKER_FLAGS=-Wl,--gc-sections"], "Cross-toolchain ELF linker flag"),
            )
            for label, defines, expected in cases:
                with self.subTest(case=label):
                    res = _run_cmake(script, defines, root)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn(expected, " ".join(res.stderr.split()))

    def test_resolves_deterministic_compile_options_and_contract_info(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            opt_script = root / "opts.cmake"
            opt_script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                "nova_das_nano_resolve_compile_options(RESOLVED_OPTS)\n"
                'message(STATUS "OPTS=${RESOLVED_OPTS}")\n',
                encoding="utf-8",
            )
            for target, compiler, profile, expected_opts in (
                ("windows", "MSVC", "release-2d-windows-static",
                 "/bigobj;/GR-;/EHs-c-;/utf-8;/fp:precise;/Zc:__cplusplus;/wd4100;/wd4127"),
                ("android", "Clang", "release-2d-mobile",
                 "-fno-exceptions;-fno-rtti;-ffp-contract=off;-ffunction-sections;-fdata-sections"),
                ("ios", "AppleClang", "release-2d-mobile",
                 "-fno-exceptions;-fno-rtti;-ffp-contract=off"),
            ):
                with self.subTest(target=target):
                    res = _run_cmake(
                        opt_script,
                        [
                            f"-DNOVA_TARGET={target}",
                            "-DCMAKE_SIZEOF_VOID_P=8",
                            f"-DCMAKE_CXX_COMPILER_ID={compiler}",
                            f"-DNOVA_PROFILE={profile}",
                        ],
                        root,
                    )
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertIn(f"OPTS={expected_opts}", res.stdout)

            # Invalid output variable name rejected.
            bad_var_script = root / "bad_var.cmake"
            bad_var_script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                'nova_das_nano_resolve_compile_options("123bad")\n',
                encoding="utf-8",
            )
            bad_res = _run_cmake(
                bad_var_script,
                ["-DNOVA_TARGET=windows", "-DCMAKE_SIZEOF_VOID_P=8", "-DCMAKE_CXX_COMPILER_ID=MSVC"],
                root,
            )
            self.assertNotEqual(bad_res.returncode, 0)
            self.assertIn("valid output variable name", " ".join(bad_res.stderr.split()))

            # Contract info emits locked version, protocol SHA-256, and deterministic bundle SHA-256.
            info_script = root / "info.cmake"
            info_script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                "nova_das_nano_contract_info(CONTRACT)\n"
                'message(STATUS "VER=${CONTRACT_VERSION}")\n'
                'message(STATUS "PROTO=${CONTRACT_PROTOCOL_SHA256}")\n'
                'message(STATUS "BUNDLE=${CONTRACT_BRIDGE_BUNDLE_SHA256}")\n',
                encoding="utf-8",
            )
            r1 = _run_cmake(info_script, [], root)
            r2 = _run_cmake(info_script, [], root)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r1.stdout, r2.stdout)
            self.assertIn("VER=1.0", r1.stdout)
            self.assertIn(f"PROTO={LOCKED_PROTOCOL_SHA256}", r1.stdout)
            self.assertIsNotNone(re.search(r"BUNDLE=[0-9a-f]{64}", r1.stdout))

            bad_prefix_script = root / "bad_prefix.cmake"
            bad_prefix_script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{NANO_CMAKE_MODULE.as_posix()}")\n'
                'nova_das_nano_contract_info("bad-prefix")\n',
                encoding="utf-8",
            )
            bad_prefix = _run_cmake(bad_prefix_script, [], root)
            self.assertNotEqual(bad_prefix.returncode, 0)
            self.assertIn("valid output prefix", " ".join(bad_prefix.stderr.split()))

        self.assertFalse((CI_DIR / "__pycache__").exists())


if __name__ == "__main__":
    unittest.main()
