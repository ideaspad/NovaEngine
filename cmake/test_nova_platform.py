"""Exercise target selection and NanoAOT config with CMake itself, without probing any platform SDK."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


MODULE = Path(__file__).resolve().with_name("NovaPlatform.cmake")
DAS_NANO_MODULE = Path(__file__).resolve().with_name("NovaDasNano.cmake")
CMAKE = shutil.which("cmake") or "cmake"
TOOLCHAINS = {
    "web": dict(CMAKE_SYSTEM_NAME="Emscripten", EMSCRIPTEN="ON",
                CMAKE_CXX_COMPILER_ID="Clang", CMAKE_SIZEOF_VOID_P=4),
    "android": dict(CMAKE_SYSTEM_NAME="Android", ANDROID="ON",
                    CMAKE_CXX_COMPILER_ID="Clang", CMAKE_ANDROID_ARCH_ABI="arm64-v8a"),
    "windows": dict(CMAKE_SYSTEM_NAME="Windows", MSVC="ON",
                    CMAKE_CXX_COMPILER_ID="MSVC", MSVC_CXX_ARCHITECTURE_ID="x64"),
    "ios": dict(CMAKE_SYSTEM_NAME="iOS", CMAKE_CXX_COMPILER_ID="AppleClang",
                CMAKE_OSX_ARCHITECTURES="arm64", CMAKE_OSX_SYSROOT="iPhoneOS"),
}


def _run_cmake_script(script_text, flags):
    with tempfile.TemporaryDirectory(prefix="nova-n00-") as tmp:
        root = Path(tmp)
        script = root / "check.cmake"
        script.write_text(script_text, encoding="utf-8")
        return subprocess.run(
            [CMAKE, *(f"-D{k}={v}" for k, v in flags.items()), "-P", str(script)],
            cwd=root, shell=False, text=True, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, errors="replace", timeout=30,
        )


def _run_parallel(jobs):
    if len(jobs) <= 1:
        return [_run_cmake_script(script, flags) for script, flags in jobs]
    with ThreadPoolExecutor(max_workers=min(8, len(jobs))) as pool:
        return list(pool.map(lambda job: _run_cmake_script(*job), jobs))


class PlatformSelection(unittest.TestCase):
    def _build_job(self, toolchain, *, extra_script="", **overrides):
        flags = {"CMAKE_SIZEOF_VOID_P": 8, **TOOLCHAINS[toolchain], **overrides}
        for key in [k for k, v in flags.items() if v is None]:
            del flags[key]
        script_text = (
            'cmake_minimum_required(VERSION 3.22)\n'
            f'include("{MODULE.as_posix()}")\n'
            'message(STATUS "selection=${NOVA_TARGET}/${NOVA_BACKEND} '
            '${NOVA_RHI_TARGET} ${NOVA_BACKEND_DEFINE} ${NOVA_TARGET_PLATFORM}")\n'
            'message(STATUS "family=${NOVA_PLATFORM_TOOLCHAIN_FAMILY}")\n'
            'message(STATUS "cxx_flags=${NOVA_PLATFORM_CXX_FLAGS}")\n'
            'message(STATUS "link_flags=${NOVA_PLATFORM_LINKER_FLAGS}")\n'
            f'{extra_script}'
        )
        return script_text, flags

    def _assert_result(self, result, error):
        if error is None:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn(error, " ".join(result.stdout.split()))
        return result.stdout

    def configure(self, toolchain, *, error=None, extra_script="", **overrides):
        result = _run_cmake_script(*self._build_job(toolchain, extra_script=extra_script, **overrides))
        return self._assert_result(result, error)

    def _assert_batch(self, cases):
        jobs = [self._build_job(tc, extra_script=extra, **flags) for _, tc, _, extra, flags in cases]
        results = _run_parallel(jobs)
        outputs = []
        for (label, _, error, _, _), result in zip(cases, results):
            with self.subTest(**label):
                outputs.append(self._assert_result(result, error))
        return outputs

    def test_target_and_backend_identity(self):
        matrix = [
            ("web", "WebGL2", "wasm32-emscripten"),
            ("windows", "D3D12", "windows-x64-msvc"),
            ("android", "Vulkan", "android-arm64-v8a"),
            ("android", "GLES3", "android-arm64-v8a"),
            ("ios", "Metal", "ios-arm64"),
        ]
        cases = []
        for platform, backend, label in matrix:
            flags = dict(NOVA_TARGET=platform)
            if platform == "android":
                flags["NOVA_BACKEND"] = backend
            cases.append((dict(platform=platform, backend=backend), platform, None, "", flags))
        outputs = self._assert_batch(cases)
        for (platform, backend, label), out in zip(matrix, outputs):
            with self.subTest(platform=platform, backend=backend):
                expected = (f"selection={platform}/{backend} nova_rhi_{backend.lower()} "
                            f"NOVA_BACKEND_{backend.upper()} {label}")
                self.assertIn(expected, out)

    def test_library_only_config_has_no_driver_selection(self):
        platforms = ("web", "android", "windows")
        outputs = self._assert_batch([(dict(platform=p), p, None, "", {}) for p in platforms])
        for platform, out in zip(platforms, outputs):
            with self.subTest(platform=platform):
                self.assertIn("selection=/   ", out)

    def test_no_silent_substitution(self):
        raw = [
            ("android", "explicit NOVA_BACKEND", dict(NOVA_TARGET="android")),
            ("android", "explicit NOVA_BACKEND", dict(NOVA_BUILD_RHI_BACKENDS="ON")),
            ("android", "require arm64-v8a", dict(NOVA_BACKEND="Vulkan", CMAKE_ANDROID_ARCH_ABI="x86_64")),
            ("android", "Unsupported NOVA_BACKEND", dict(NOVA_BACKEND="GLES3;Vulkan")),
            ("windows", "Unsupported NOVA_BACKEND", dict(NOVA_BACKEND="Vulkan")),
            ("windows", "requires MSVC x64", dict(CMAKE_CXX_COMPILER_ID="GNU")),
            ("windows", "requires MSVC x64", dict(MSVC_CXX_ARCHITECTURE_ID="ARM64")),
            ("web", "requires wasm32", dict(CMAKE_SIZEOF_VOID_P=8)),
            ("web", "conflicts with", dict(NOVA_TARGET="windows")),
            ("web", "Unsupported NOVA_BACKEND", dict(NOVA_BACKEND="webgl2")),
            ("web", "requires NOVA_BUILD_RHI_BACKENDS", dict(NOVA_TARGET="web", NOVA_BUILD_RHI_BACKENDS="OFF")),
            ("ios", "device SDK", dict(CMAKE_OSX_SYSROOT="/SDKs/iPhoneSimulator18.0.sdk")),
            ("ios", "device SDK", dict(CMAKE_OSX_ARCHITECTURES="arm64;x86_64")),
            ("ios", "Unsupported NOVA_BACKEND", dict(NOVA_BACKEND="GLES3")),
        ]
        self._assert_batch([
            (dict(platform=p, flags=f), p, err, "", f) for p, err, f in raw
        ])

    def test_retired_platforms_toolchains_backends_and_profiles_rejected(self):
        cases = []
        for retired_target in (
            "ohos", "OHOS", "harmonyos", "minigame_wx", "MiniGame_WX",
            "minigame_tt", "wechat", "douyin", "minigame", "windows_vulkan", "mingw",
        ):
            cases.append((dict(retired_target=retired_target), "windows", "Retired NOVA_TARGET", "",
                          dict(NOVA_TARGET=retired_target)))
        for retired_sys in ("OHOS", "HarmonyOS"):
            cases.append((dict(retired_sys=retired_sys), "windows", "Retired target system", "",
                          dict(CMAKE_SYSTEM_NAME=retired_sys)))
        for posix_win in ("MINGW", "MSYS", "CYGWIN"):
            cases.append((dict(posix_win=posix_win), "windows", "Retired MinGW", "", {posix_win: "ON"}))
        for platform, backend in (
            ("windows", "WARP"), ("windows", "warp"), ("windows", "Null"),
            ("windows", "D3D11"), ("ios", "MoltenVK"), ("web", "Auto"), ("android", "OpenGL"),
        ):
            cases.append((dict(platform=platform, retired_backend=backend), platform,
                          "retired/disallowed backend", "", dict(NOVA_BACKEND=backend)))
        for retired_profile in (
            "release-2d-minigame-static", "release-2d-minigame-source", "release-2d-minigame-custom",
        ):
            cases.append((dict(retired_profile=retired_profile), "web", "Retired NOVA_PROFILE", "",
                          dict(NOVA_PROFILE=retired_profile)))
        self._assert_batch(cases)

    def test_strict_compiler_identity_and_cross_platform_isolation(self):
        raw = [
            ("web", "Emscripten Clang", dict(CMAKE_CXX_COMPILER_ID=None)),
            ("web", "Emscripten Clang", dict(CMAKE_CXX_COMPILER_ID="MSVC")),
            ("web", "Emscripten Clang", dict(CMAKE_CXX_COMPILER_ID="GNU")),
            ("web", "matching Clang C compiler", dict(CMAKE_C_COMPILER_ID="MSVC")),
            ("web", "Inconsistent Emscripten", dict(EMSCRIPTEN="OFF")),
            ("web", "cannot mix", dict(MSVC="ON")),
            ("web", "cannot mix", dict(ANDROID="ON")),
            ("android", "NDK Clang", dict(CMAKE_CXX_COMPILER_ID=None)),
            ("android", "NDK Clang", dict(CMAKE_CXX_COMPILER_ID="MSVC")),
            ("android", "NDK Clang", dict(CMAKE_CXX_COMPILER_ID="GNU")),
            ("android", "matching Clang C compiler", dict(CMAKE_C_COMPILER_ID="GNU")),
            ("android", "Inconsistent Android", dict(ANDROID="OFF")),
            ("android", "cannot mix", dict(MSVC="ON")),
            ("android", "cannot mix", dict(EMSCRIPTEN="ON")),
            ("android", "CMAKE_ANDROID_ARCH_ABI", dict(CMAKE_ANDROID_ARCH_ABI="")),
            ("android", "CMAKE_ANDROID_ARCH_ABI", dict(CMAKE_ANDROID_ARCH_ABI="arm64-v8a;armeabi-v7a")),
            ("android", "CMAKE_ANDROID_ARCH_ABI", dict(CMAKE_ANDROID_ARCH_ABI="mips64")),
            ("android", "pointer width", dict(CMAKE_ANDROID_ARCH_ABI="arm64-v8a", CMAKE_SIZEOF_VOID_P=4)),
            ("android", "pointer width", dict(CMAKE_ANDROID_ARCH_ABI="armeabi-v7a", CMAKE_SIZEOF_VOID_P=8)),
            ("android", "explicit NOVA_BACKEND", dict(NOVA_TARGET="android", NOVA_BACKEND="")),
            ("windows", "cannot mix", dict(ANDROID="ON")),
            ("windows", "cannot mix", dict(EMSCRIPTEN="ON")),
            ("windows", "requires MSVC x64", dict(MSVC="OFF")),
            ("windows", "requires MSVC x64", dict(CMAKE_CXX_SIMULATE_ID="Clang")),
            ("windows", "matching MSVC C compiler", dict(CMAKE_C_COMPILER_ID="Clang")),
            ("ios", "cannot mix", dict(MSVC="ON")),
            ("ios", "cannot mix", dict(ANDROID="ON")),
            ("ios", "matching AppleClang C compiler", dict(CMAKE_C_COMPILER_ID="Clang")),
            ("ios", "device SDK", dict(CMAKE_OSX_SYSROOT="iphonesimulator/iphoneos")),
            ("ios", "device SDK", dict(CMAKE_OSX_SYSROOT="iPhoneOS;iPhoneSimulator")),
            ("ios", "ADR-0031", dict(CMAKE_OSX_DEPLOYMENT_TARGET="14.5")),
            ("ios", "ADR-0031", dict(CMAKE_OSX_DEPLOYMENT_TARGET="bad")),
            ("ios", None, dict(NOVA_TARGET="ios", CMAKE_OSX_DEPLOYMENT_TARGET="15.0")),
            ("ios", None, dict(NOVA_TARGET="ios", CMAKE_OSX_DEPLOYMENT_TARGET="17.4")),
        ]
        self._assert_batch([(dict(platform=p, flags=f), p, err, "", f) for p, err, f in raw])

    def test_compiler_and_linker_flag_isolation(self):
        cases = []
        for platform, var, bad_flags in [
            ("windows", "CMAKE_CXX_FLAGS", "-fno-exceptions -fno-rtti"),
            ("windows", "CMAKE_CXX_FLAGS", "-Wall -Wextra -Werror"),
            ("windows", "CMAKE_CXX_FLAGS_RELEASE", "-ffp-contract=off"),
            ("windows", "CMAKE_C_FLAGS", "-ffunction-sections -fdata-sections"),
            ("windows", "CMAKE_EXE_LINKER_FLAGS", "-Wl,--gc-sections"),
            ("windows", "CMAKE_EXE_LINKER_FLAGS_RELEASE", "-sENVIRONMENT=web"),
            ("windows", "CMAKE_SHARED_LINKER_FLAGS", "-fwasm-exceptions --no-entry"),
            ("windows", "CMAKE_CXX_FLAGS", "-fobjc-arc"),
            ("web", "CMAKE_CXX_FLAGS", "/W4 /WX"),
            ("web", "CMAKE_CXX_FLAGS", "/GR- /EHs-c-"),
            ("web", "CMAKE_CXX_FLAGS_RELEASE", "/permissive- /utf-8 /bigobj"),
            ("web", "CMAKE_C_FLAGS", "/Zc:__cplusplus /fp:precise /wd4100"),
            ("web", "CMAKE_EXE_LINKER_FLAGS", "/OPT:REF /MAP:out.map"),
            ("web", "CMAKE_SHARED_LINKER_FLAGS", "/SUBSYSTEM:WINDOWS"),
            ("web", "CMAKE_CXX_FLAGS", "-fobjc-arc"),
            ("web", "CMAKE_EXE_LINKER_FLAGS", "-Wl,-dead_strip"),
            ("android", "CMAKE_CXX_FLAGS", "/W4 /EHs-c-"),
            ("android", "CMAKE_EXE_LINKER_FLAGS", "/OPT:REF"),
            ("android", "CMAKE_CXX_FLAGS", "-fwasm-exceptions -msimd128"),
            ("android", "CMAKE_EXE_LINKER_FLAGS", "-sENVIRONMENT=node --no-entry"),
            ("android", "CMAKE_CXX_FLAGS", "-fobjc-arc"),
            ("android", "CMAKE_EXE_LINKER_FLAGS", "-Wl,-dead_strip"),
            ("ios", "CMAKE_CXX_FLAGS", "/GR- /bigobj"),
            ("ios", "CMAKE_EXE_LINKER_FLAGS", "/OPT:REF"),
            ("ios", "CMAKE_CXX_FLAGS", "-fwasm-exceptions"),
            ("ios", "CMAKE_EXE_LINKER_FLAGS", "-sALLOW_MEMORY_GROWTH=1"),
            ("ios", "CMAKE_EXE_LINKER_FLAGS", "-Wl,--gc-sections"),
            ("ios", "CMAKE_SHARED_LINKER_FLAGS", "-Wl,--no-undefined -Wl,-Map=out.map"),
        ]:
            cases.append((dict(platform=platform, var=var, bad_flags=bad_flags),
                          platform, "Cross-toolchain", "", {var: bad_flags}))

        # Valid platform-native flags and POSIX paths must never false-positive.
        cases.extend([
            (dict(valid="windows"), "windows", None, "", dict(
                CMAKE_CXX_FLAGS="/DWIN32 /D_WINDOWS /EHsc",
                CMAKE_CXX_FLAGS_RELEASE="/O2 /Ob2 /DNDEBUG",
                CMAKE_EXE_LINKER_FLAGS="/machine:x64",
                CMAKE_EXE_LINKER_FLAGS_RELEASE="/INCREMENTAL:NO",
            )),
            (dict(valid="web"), "web", None, "", dict(
                CMAKE_CXX_FLAGS="-O2 -DNDEBUG -I/usr/include/nova",
                CMAKE_EXE_LINKER_FLAGS="-sALLOW_MEMORY_GROWTH=1 -Wl,-Map=/tmp/app.map",
            )),
            (dict(valid="android"), "android", None, "", dict(
                CMAKE_CXX_FLAGS="-O2 -I/opt/ndk/sysroot/usr/include -ffp-contract=off",
                CMAKE_EXE_LINKER_FLAGS="-Wl,--gc-sections -Wl,--no-undefined",
            )),
            (dict(valid="ios"), "ios", None, "", dict(
                CMAKE_CXX_FLAGS="-O2 -isysroot /Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS.sdk -fobjc-arc",
                CMAKE_EXE_LINKER_FLAGS="-Wl,-dead_strip -Wl,-map,/tmp/ios.map",
            )),
        ])
        self._assert_batch(cases)

    def test_fail_closed_profile_build_type_and_derived_var_spoofing(self):
        cases = []
        for bad_type in ("release", "Shipping", "Fast", "Debug;Release"):
            cases.append((dict(bad_type=bad_type), "windows", "Unsupported CMAKE_BUILD_TYPE", "",
                          dict(CMAKE_BUILD_TYPE=bad_type)))
        for good_type in ("Debug", "Release", "RelWithDebInfo", "MinSizeRel"):
            cases.append((dict(good_type=good_type), "windows", None, "", dict(CMAKE_BUILD_TYPE=good_type)))
        for bad_diag in ("", "shipping", "BOGUS", "DEBUG;SHIPPING"):
            cases.append((dict(bad_diag=bad_diag), "web", "Unsupported NOVA_DIAG_PROFILE_MODE", "",
                          dict(NOVA_DIAG_PROFILE_MODE=bad_diag)))
        for good_diag in ("DEBUG", "DEVELOPMENT", "SHIPPING"):
            cases.append((dict(good_diag=good_diag), "web", None, "", dict(NOVA_DIAG_PROFILE_MODE=good_diag)))
        for platform, bad_profile in (
            ("web", ""), ("web", "unknown-profile"), ("web", "release-2d-windows-static"),
            ("web", "release-2d-mobile"), ("windows", "release-2d-web-static"),
            ("windows", "release-2d-mobile"), ("android", "release-2d-windows-static"),
            ("android", "release-2d-web-static"), ("ios", "release-2d-windows-static"),
        ):
            cases.append((dict(platform=platform, bad_profile=bad_profile), platform,
                          "Unsupported NOVA_PROFILE", "", dict(NOVA_PROFILE=bad_profile)))
        for platform, good_profile in (
            ("web", "release-2d-web-static"), ("web", "release-2d-web-source"),
            ("windows", "release-2d-windows-static"), ("android", "release-2d-mobile"),
            ("ios", "release-2d-mobile"),
        ):
            cases.append((dict(platform=platform, good_profile=good_profile), platform, None, "",
                          dict(NOVA_PROFILE=good_profile)))
        cases.append((dict(spoof="NOVA_BACKEND_DEFINE"), "windows", "cannot be injected", "",
                      dict(NOVA_BACKEND_DEFINE="NOVA_BACKEND_VULKAN")))
        cases.append((dict(spoof="NOVA_RHI_TARGET"), "web", "cannot be injected", "",
                      dict(NOVA_RHI_TARGET="nova_rhi_d3d12")))
        self._assert_batch(cases)

    def test_deterministic_platform_options_exported(self):
        matrix = [
            ("windows", "msvc", "/GR-;/EHs-c-;/utf-8;/fp:precise;/Zc:__cplusplus;/permissive-", "/OPT:REF;/OPT:ICF"),
            ("web", "emscripten", "-fno-exceptions;-fno-rtti;-ffp-contract=off;-ffunction-sections;-fdata-sections", "-Wl,--gc-sections"),
            ("android", "clang", "-fno-exceptions;-fno-rtti;-ffp-contract=off;-ffunction-sections;-fdata-sections", "-Wl,--gc-sections"),
            ("ios", "appleclang", "-fno-exceptions;-fno-rtti;-ffp-contract=off", "-Wl,-dead_strip"),
        ]
        outputs = self._assert_batch([(dict(platform=p), p, None, "", {}) for p, _, _, _ in matrix])
        for (platform, family, expected_cxx, expected_link), out in zip(matrix, outputs):
            with self.subTest(platform=platform):
                self.assertIn(f"family={family}", out)
                self.assertIn(f"cxx_flags={expected_cxx}", out)
                self.assertIn(f"link_flags={expected_link}", out)
                tokens = expected_cxx.split(";") + expected_link.split(";")
                if family == "msvc":
                    self.assertTrue(all(t.startswith("/") for t in tokens))
                else:
                    self.assertTrue(all(t.startswith("-") for t in tokens))

    def test_add_platform_module_fail_closed(self):
        cases = [
            (dict(case="unconfigured"), "windows", "requires configured NOVA_TARGET",
             'nova_add_platform_module("engine/rendering/rhi/backends/d3d12" nova_rhi_d3d12)\n', {}),
            (dict(case="traversal"), "windows", "relative path",
             'nova_add_platform_module("../outside" nova_rhi_d3d12)\n', dict(NOVA_TARGET="windows")),
            (dict(case="absolute"), "windows", "relative path",
             'nova_add_platform_module("C:/abs/dir" nova_rhi_d3d12)\n', dict(NOVA_TARGET="windows")),
            (dict(case="empty_dir"), "windows", "relative path",
             'nova_add_platform_module("" nova_rhi_d3d12)\n', dict(NOVA_TARGET="windows")),
            (dict(case="empty_target"), "windows", "valid target name",
             'nova_add_platform_module("shells/windows_dx12" "")\n', dict(NOVA_TARGET="windows")),
        ]
        self._assert_batch(cases)


class DasNanoConfig(unittest.TestCase):
    def _nano_script(self, body):
        return (
            'cmake_minimum_required(VERSION 3.22)\n'
            f'include("{DAS_NANO_MODULE.as_posix()}")\n'
            f'{body}\n'
        )

    def _assert_nano_batch(self, cases):
        jobs = [(self._nano_script(body), flags) for _, body, _, flags in cases]
        results = _run_parallel(jobs)
        outputs = []
        for (label, _, error, _), result in zip(cases, results):
            with self.subTest(**label):
                if error is None:
                    self.assertEqual(result.returncode, 0, result.stdout)
                else:
                    self.assertNotEqual(result.returncode, 0, result.stdout)
                    self.assertIn(error, " ".join(result.stdout.split()))
                outputs.append(result.stdout)
        return outputs

    def test_das_nano_rejects_retired_vm_and_invalid_targets(self):
        with tempfile.TemporaryDirectory(prefix="nova-nano-") as tmp:
            root = Path(tmp)
            for header in ("nano/include/daScript/das_config.h", "include/daScript/daScript.h"):
                (root / header).parent.mkdir(parents=True)
                (root / header).touch()
            (root / "nano/sources.cmake").write_text(
                'message(FATAL_ERROR "executed untrusted manifest")\n', encoding="utf-8"
            )
            base = dict(CMAKE_SIZEOF_VOID_P=8, DASCRIPT_DIR=root.as_posix())
            raw = [
                ("Retired NOVA_TARGET", dict(NOVA_TARGET="ohos", **base)),
                ("Retired NOVA_TARGET", dict(NOVA_TARGET="harmonyos", **base)),
                ("Retired NOVA_TARGET", dict(NOVA_TARGET="minigame_wx", **base)),
                ("Retired NOVA_TARGET", dict(NOVA_TARGET="windows_vulkan", **base)),
                ("native 64-bit", dict(NOVA_TARGET="windows", EMSCRIPTEN="ON", **base)),
                ("Retired MinGW", dict(NOVA_TARGET="windows", MINGW="ON", **base)),
                ("without the daScript VM", dict(NOVA_TARGET="windows", NOVA_RUNTIME_2D_ENABLE_DASCRIPT="ON", **base)),
                ("Retired NOVA_PROFILE", dict(NOVA_TARGET="windows", NOVA_PROFILE="release-2d-minigame-static", **base)),
                ("Unsupported NOVA_PROFILE", dict(NOVA_TARGET="windows", NOVA_PROFILE="dev-desktop", **base)),
                ("Unsupported NOVA_PROFILE", dict(NOVA_TARGET="android", NOVA_PROFILE="release-2d-windows-static", **base)),
                ("conflicts with NOVA_TARGET", dict(NOVA_TARGET="windows", CMAKE_SYSTEM_NAME="Android", **base)),
                ("cannot mix", dict(NOVA_TARGET="windows", ANDROID="ON", **base)),
                ("cannot mix", dict(NOVA_TARGET="android", MSVC="ON", **base)),
                ("requires MSVC x64", dict(NOVA_TARGET="windows", MSVC_CXX_ARCHITECTURE_ID="ARM64", **base)),
                ("arm64-v8a", dict(NOVA_TARGET="android", CMAKE_ANDROID_ARCH_ABI="x86_64", **base)),
                ("device SDK", dict(NOVA_TARGET="ios", CMAKE_OSX_SYSROOT="/SDKs/iPhoneSimulator18.0.sdk", **base)),
                ("arm64", dict(NOVA_TARGET="ios", CMAKE_OSX_ARCHITECTURES="x86_64", **base)),
                ("DASCRIPT_DIR", dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, DASCRIPT_DIR="")),
            ]
            outputs = self._assert_nano_batch([
                (dict(flags=flags), "nova_add_das_nano()", error, flags) for error, flags in raw
            ])
            for (_, flags), out in zip(raw, outputs):
                with self.subTest(untrusted_guard=flags):
                    self.assertNotIn("executed untrusted manifest", out)

    def test_das_nano_strict_compiler_and_flag_isolation(self):
        body = (
            "nova_das_nano_resolve_compile_options(_opts)\n"
            'message(STATUS "nano_opts=${_opts}")\n'
        )
        pos_cases = [
            (dict(target="windows"), body, None, dict(
                NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, CMAKE_SYSTEM_NAME="Windows",
                MSVC="ON", CMAKE_CXX_COMPILER_ID="MSVC", MSVC_CXX_ARCHITECTURE_ID="x64",
            )),
            (dict(target="android"), body, None, dict(
                NOVA_TARGET="android", CMAKE_SIZEOF_VOID_P=8, CMAKE_SYSTEM_NAME="Android",
                ANDROID="ON", CMAKE_CXX_COMPILER_ID="Clang", CMAKE_ANDROID_ARCH_ABI="arm64-v8a",
            )),
            (dict(target="ios"), body, None, dict(
                NOVA_TARGET="ios", CMAKE_SIZEOF_VOID_P=8, CMAKE_SYSTEM_NAME="iOS",
                CMAKE_CXX_COMPILER_ID="AppleClang", CMAKE_OSX_ARCHITECTURES="arm64",
                CMAKE_OSX_SYSROOT="iPhoneOS",
            )),
        ]
        win_out, and_out, ios_out = self._assert_nano_batch(pos_cases)
        self.assertIn(
            "nano_opts=/bigobj;/GR-;/EHs-c-;/utf-8;/fp:precise;/Zc:__cplusplus;/wd4100;/wd4127",
            win_out,
        )
        self.assertIn(
            "nano_opts=-fno-exceptions;-fno-rtti;-ffp-contract=off;-ffunction-sections;-fdata-sections",
            and_out,
        )
        self.assertIn("nano_opts=-fno-exceptions;-fno-rtti;-ffp-contract=off", ios_out)
        self.assertNotIn("-ffunction-sections", ios_out)

        neg_cases = [
            ("requires MSVC", body, dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="Clang")),
            ("requires MSVC", body, dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="")),
            ("requires MSVC", body, dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="MSVC", CMAKE_CXX_SIMULATE_ID="Clang")),
            ("requires NDK Clang", body, dict(NOVA_TARGET="android", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="MSVC")),
            ("requires NDK Clang", body, dict(NOVA_TARGET="android", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="GNU")),
            ("requires AppleClang", body, dict(NOVA_TARGET="ios", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="Clang")),
            ("requires AppleClang", body, dict(NOVA_TARGET="ios", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="MSVC")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, MSVC="ON", CMAKE_CXX_COMPILER_ID="MSVC", CMAKE_CXX_FLAGS="-fno-exceptions")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, MSVC="ON", CMAKE_CXX_COMPILER_ID="MSVC", CMAKE_EXE_LINKER_FLAGS="-Wl,--gc-sections")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="android", CMAKE_SIZEOF_VOID_P=8, ANDROID="ON", CMAKE_CXX_COMPILER_ID="Clang", CMAKE_CXX_FLAGS="/GR- /EHs-c-")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="android", CMAKE_SIZEOF_VOID_P=8, ANDROID="ON", CMAKE_CXX_COMPILER_ID="Clang", CMAKE_CXX_FLAGS="-fwasm-exceptions")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="ios", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="AppleClang", CMAKE_CXX_FLAGS="/bigobj")),
            ("Cross-toolchain", body, dict(NOVA_TARGET="ios", CMAKE_SIZEOF_VOID_P=8, CMAKE_CXX_COMPILER_ID="AppleClang", CMAKE_EXE_LINKER_FLAGS="-Wl,--gc-sections")),
            ("valid output variable", 'nova_das_nano_resolve_compile_options("")', dict(NOVA_TARGET="windows", CMAKE_SIZEOF_VOID_P=8, MSVC="ON", CMAKE_CXX_COMPILER_ID="MSVC")),
        ]
        self._assert_nano_batch([
            (dict(flags=flags, body=b.strip()), b, err, flags) for err, b, flags in neg_cases
        ])

    def test_das_nano_contract_info_caller_dir_and_tamper_guards(self):
        body = (
            "nova_das_nano_contract_info(P21)\n"
            'message(STATUS "ver=${P21_VERSION} proto=${P21_PROTOCOL_SHA256} bundle=${P21_BRIDGE_BUNDLE_SHA256}")\n'
        )
        cases = [
            (dict(case="run1"), body, None, {}),
            (dict(case="run2"), body, None, {}),
            (dict(case="tamper_proto"), body, "NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256 mismatch",
             dict(NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256="deadbeef")),
            (dict(case="tamper_ver"), body, "NOVA_DAS_NANO_CONTRACT_VERSION mismatch",
             dict(NOVA_DAS_NANO_CONTRACT_VERSION="9.9")),
            (dict(case="empty_prefix"), 'nova_das_nano_contract_info("")', "valid output prefix", {}),
            (dict(case="bad_prefix"), 'nova_das_nano_contract_info("1bad")', "valid output prefix", {}),
        ]
        outputs = self._assert_nano_batch(cases)
        m1 = re.search(r"ver=1\.0 proto=([0-9a-f]{64}) bundle=([0-9a-f]{64})", outputs[0])
        m2 = re.search(r"ver=1\.0 proto=([0-9a-f]{64}) bundle=([0-9a-f]{64})", outputs[1])
        self.assertIsNotNone(m1, outputs[0])
        self.assertIsNotNone(m2, outputs[1])
        self.assertEqual(m1.group(1), "9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3")
        self.assertEqual(m1.group(2), m2.group(2))


if __name__ == "__main__":
    unittest.main()
