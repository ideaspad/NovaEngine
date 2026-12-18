"""Exercise target selection with CMake itself, without probing any platform SDK."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


MODULE = Path(__file__).resolve().with_name("NovaPlatform.cmake")
TOOLCHAINS = {
    "web": dict(CMAKE_SYSTEM_NAME="Emscripten", EMSCRIPTEN="ON", CMAKE_SIZEOF_VOID_P=4),
    "android": dict(CMAKE_SYSTEM_NAME="Android", ANDROID="ON", CMAKE_ANDROID_ARCH_ABI="arm64-v8a"),
    "windows": dict(CMAKE_SYSTEM_NAME="Windows", CMAKE_CXX_COMPILER_ID="MSVC",
                    MSVC_CXX_ARCHITECTURE_ID="x64"),
    "ios": dict(CMAKE_SYSTEM_NAME="iOS", CMAKE_CXX_COMPILER_ID="AppleClang",
                CMAKE_OSX_ARCHITECTURES="arm64", CMAKE_OSX_SYSROOT="iPhoneOS"),
}


class PlatformSelection(unittest.TestCase):
    def configure(self, toolchain, *, error=None, **overrides):
        flags = {"CMAKE_SIZEOF_VOID_P": 8, **TOOLCHAINS[toolchain], **overrides}
        with tempfile.TemporaryDirectory(prefix="nova-n00-") as tmp:
            script = Path(tmp) / "platform.cmake"
            script.write_text(
                'cmake_minimum_required(VERSION 3.22)\n'
                f'include("{MODULE.as_posix()}")\n'
                'message(STATUS "selection=${NOVA_TARGET}/${NOVA_BACKEND} '
                '${NOVA_RHI_TARGET} ${NOVA_BACKEND_DEFINE} ${NOVA_TARGET_PLATFORM}")\n',
                encoding="utf-8",
            )
            result = subprocess.run(
                [shutil.which("cmake") or "cmake", *(f"-D{k}={v}" for k, v in flags.items()),
                 "-P", str(script)], cwd=tmp, text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, errors="replace", timeout=30)
        if error is None:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn(error, " ".join(result.stdout.split()))
        return result.stdout

    def test_target_and_backend_identity(self):
        for platform, backend, label in [
            ("web", "WebGL2", "wasm32-emscripten"),
            ("windows", "D3D12", "windows-x64-msvc"),
            ("android", "Vulkan", "android-arm64-v8a"),
            ("android", "GLES3", "android-arm64-v8a"),
            ("ios", "Metal", "ios-arm64"),
        ]:
            with self.subTest(platform=platform, backend=backend):
                flags = dict(NOVA_TARGET=platform)
                if platform == "android":
                    flags["NOVA_BACKEND"] = backend
                expected = (f"selection={platform}/{backend} nova_rhi_{backend.lower()} "
                            f"NOVA_BACKEND_{backend.upper()} {label}")
                self.assertIn(expected, self.configure(platform, **flags))

    def test_library_only_config_has_no_driver_selection(self):
        for platform in ("web", "android", "windows"):
            self.assertIn("selection=/   ", self.configure(platform))

    def test_no_silent_substitution(self):
        for platform, error, flags in [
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
        ]:
            with self.subTest(platform=platform, flags=flags):
                self.configure(platform, error=error, **flags)


if __name__ == "__main__":
    unittest.main()
