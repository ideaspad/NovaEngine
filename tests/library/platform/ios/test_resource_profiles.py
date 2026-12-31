"""Exercise the actual iOS template's installed SDK selection without Apple tools.

CMake resolves test-only imported targets and writes packages.txt. No archives
are compiled or linked. Real package selection is checked by platform_ios.
"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_ios_matrix

sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder import platform_ios

BUILD_ID = "3" * 64


def _target(sdk, prefix, role, archive):
    path = sdk / prefix / "lib" / f"libnova_{archive}.a"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.touch()
    return (f"add_library(Nova::{role} STATIC IMPORTED)\n"
            f'set_target_properties(Nova::{role} PROPERTIES IMPORTED_LOCATION "{path.as_posix()}")\n')


def _config(sdk, prefix, role, code=""):
    folder = sdk / prefix / "lib/cmake" / f"Nova{role}"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"Nova{role}Config.cmake").write_text(code, encoding="utf-8")
    (folder / f"Nova{role}ConfigVersion.cmake").write_text(
        "set(PACKAGE_VERSION 1.0.0)\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\nset(PACKAGE_VERSION_EXACT TRUE)\n",
        encoding="utf-8",
    )


def _resources(sdk, prefix, stripped):
    code = _target(sdk, prefix, "Resources", "resources") + _target(sdk, prefix, "WorldResources", "world_resources")
    if stripped is not None:
        code += f"set_property(TARGET Nova::Resources PROPERTY NOVA_RESOURCES_SHIPPING_STRIP {stripped})\n"
    _config(sdk, prefix, "Resources", code)


@unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "CMake and Ninja required")
class IosResourceProfileTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="iosres-")
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.sdk = root / "sdk"
        self.source = root / "source"
        self.source.mkdir()
        # Use the actual selection and package manifest code. Keep the
        # iPhoneOS toolchain guard and Objective-C++ compilation out of scope.
        text = (ROOT / "templates/library/ios/CMakeLists.txt").read_text("utf-8")
        fragment = text[text.index("if(NOVA_LIBRARY_DEVELOPMENT)"):text.index("configure_file(")]
        (self.source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.24)\nproject(SelectSdk NONE)\n" + fragment, encoding="utf-8",
        )
        language = f'set(NovaLanguage_BUILD_ID "{BUILD_ID}")\n'
        for prefix, role in (("language", "Language"), ("ship", "Halo"), ("world", "World"), ("runtime", "Runtime")):
            language += _target(self.sdk, prefix, role, role.lower())
            if role != "Language":
                _config(self.sdk, prefix, role)
        _config(self.sdk, "language", "Language", language)
        for profile, shipping in (("dev", "OFF"), ("ship", "ON")):
            prefix = f"graphics/metal/{profile}"
            graphics = ("find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED NO_DEFAULT_PATH)\n"
                        "set(NovaGraphics_BACKEND metal)\n"
                        f"set(NovaGraphics_SHIPPING {shipping})\n")
            _config(self.sdk, prefix, "Graphics", graphics + _target(self.sdk, prefix, "Graphics", "graphics"))
        self.count = 0

    def _configure(self, development, expected_error=None):
        self.count += 1
        build = self.source.parent / f"b{self.count}"
        # Pass the same explicit -D as platform_ios.build for valid SDKs.
        prefix = self.sdk / "resources"
        if not development and (prefix / "ship").exists():
            prefix = prefix / "ship"
        settings = [
            f"-DNOVA_LIBRARY_SDK={self.sdk.as_posix()}",
            f"-DNOVA_LIBRARY_DEVELOPMENT={'ON' if development else 'OFF'}",
            "-DNOVA_IOS_BACKEND=metal",
            f"-DNovaResources_DIR={prefix.as_posix()}/lib/cmake/NovaResources",
        ]
        proc = subprocess.run(
            ["cmake", "-S", str(self.source), "-B", str(build), "-G", "Ninja", *settings],
            capture_output=True, text=True, errors="replace", timeout=90,
        )
        output = proc.stdout + proc.stderr
        if expected_error:
            self.assertNotEqual(proc.returncode, 0, output)
            self.assertIn(expected_error, output)
            return
        self.assertEqual(proc.returncode, 0, output)
        selected = platform_ios._packages(self.sdk, build, {"buildId": BUILD_ID}, development)
        installed = {"sdk/" + p.relative_to(self.sdk).as_posix(): platform_ios._sha_file(p)
                     for p in self.sdk.rglob("*.a")}
        for language in ("native", "managed"):
            check_ios_matrix.check_libraries(
                "development" if development else "shipping", language, selected, installed
            )
        root = prefix.relative_to(self.sdk).as_posix()
        for archive in ("resources", "world_resources"):
            self.assertIn(f"{root}/lib/libnova_{archive}.a", selected)

    def test_split_packages_match_the_builder(self):
        _resources(self.sdk, "resources", "OFF")
        _resources(self.sdk, "resources/ship", "ON")
        self._configure(True)
        self._configure(False)

    def test_single_prefix_without_metadata_and_mismatched_strip(self):
        _resources(self.sdk, "resources", None)
        self._configure(True)
        self._configure(False)
        _resources(self.sdk, "resources", "OFF")
        self._configure(False, "Expected a matching iOS resources SDK")
        _resources(self.sdk, "resources", "ON")
        self._configure(True, "Expected a matching iOS resources SDK")
        self._configure(False)

    def test_split_rejects_unstripped_and_missing_metadata(self):
        _resources(self.sdk, "resources", "OFF")
        for prop in ("OFF", None):
            with self.subTest(strip=prop):
                _resources(self.sdk, "resources/ship", prop)
                self._configure(False, "Expected a matching iOS resources SDK")
        _resources(self.sdk, "resources/ship", "ON")
        _resources(self.sdk, "resources", None)
        self._configure(True, "Expected a matching iOS resources SDK")

    def test_partial_shipping_prefix_cannot_fall_back(self):
        _resources(self.sdk, "resources", None)
        ship = self.sdk / "resources/ship"
        ship.mkdir()
        self._configure(False, "Missing or invalid iOS resource archive")
        for archive in ("resources", "world_resources"):
            _resources(self.sdk, "resources/ship", "ON")
            (ship / "lib" / f"libnova_{archive}.a").unlink()
            self._configure(False, "Missing or invalid iOS resource archive")
        _resources(self.sdk, "resources/ship", "ON")
        (ship / "lib/cmake/NovaResources/NovaResourcesConfig.cmake").unlink()
        self._configure(False, "Missing")
        _resources(self.sdk, "resources/ship", "ON")
        self._configure(False)

    def test_shipping_prefix_is_a_file(self):
        _resources(self.sdk, "resources", None)
        (self.sdk / "resources/ship").touch()
        self._configure(False, "Missing or invalid iOS resource archive")

    def test_shipping_directory_link_is_rejected(self):
        _resources(self.sdk, "resources", "OFF")
        _resources(self.sdk, "other", "ON")
        link = self.sdk / "resources/ship"
        target = self.sdk / "other"
        try:
            link.symlink_to(target, target_is_directory=True)
        except OSError as error:
            # The Windows test host may allow junctions but not symlinks.
            if getattr(error, "winerror", None) != 1314 or not shutil.which("powershell.exe"):
                raise
            subprocess.run(
                ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                 "New-Item -ItemType Junction -Path $env:IOS_LINK -Target $env:IOS_TARGET -ErrorAction Stop"],
                check=True, capture_output=True, timeout=60,
                env=dict(os.environ, IOS_LINK=str(link), IOS_TARGET=str(target)),
            )
        self.assertEqual(link.resolve(strict=True), target)
        self._configure(False, "Invalid iOS shipping resources prefix")


if __name__ == "__main__":
    unittest.main()
