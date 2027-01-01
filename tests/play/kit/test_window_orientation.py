"""Compile the Windows template's initial client sizes without running a game."""
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
TOOLS = ("cmake", "ninja", "cl")


@unittest.skipUnless(sys.platform == "win32" and all(map(shutil.which, TOOLS)), "needs x64 MSVC, CMake and Ninja")
class WindowOrientation(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.root.is_relative_to(ROOT), "use an external temporary directory")
        self.host = self.root / "windows"
        self.host.mkdir()
        self.project = self.root / "project"
        shutil.copyfile(ROOT / "templates/library/windows/CMakeLists.txt", self.host / "CMakeLists.txt")
        shutil.copyfile(ROOT / "shells/windows_dx12/library/window.hpp", self.host / "window.hpp")
        for name in ("project/native.cpp", "coreclr/coreclr_launcher.cpp", "shared/application.cpp",
                     "shared/content.cpp", "shared/frame.cpp", "windows/main.cpp", "windows/window.cpp"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.touch()

        # Supply only the CMake package metadata. Compile both consumers of the real
        # header as objects so the test needs neither runtime archives nor a GPU.
        for package in ("NovaGraphics", "NovaLanguage", "NovaCoreClr"):
            (self.root / f"{package}ConfigVersion.cmake").write_text(
                'set(PACKAGE_VERSION "1.0.0")\nset(PACKAGE_VERSION_EXACT TRUE)\n', encoding="utf-8")
            (self.root / f"{package}Config.cmake").touch()
        (self.root / "NovaGraphicsConfig.cmake").write_text("""
set(NovaGraphics_BACKEND d3d12)
set(NovaGraphics_SHIPPING "${NOVA_SHIPPING}")
foreach(name Graphics WorldResources World Resources Runtime Halo Language CoreClr)
    add_library(Nova::${name} STATIC IMPORTED)
    set_target_properties(Nova::${name} PROPERTIES IMPORTED_LOCATION "${CMAKE_CURRENT_LIST_DIR}/${name}.lib")
endforeach()
set_property(TARGET Nova::Resources PROPERTY NOVA_RESOURCES_SHIPPING_STRIP "${NOVA_SHIPPING}")
target_include_directories(Nova::Graphics INTERFACE "${runtime_headers}")
""", encoding="utf-8")

    def configure(self, *, managed=True, development=False):
        return subprocess.run(
            ["cmake", "-S", self.host, "-B", "build", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_PREFIX_PATH={self.root}", f"-Druntime_headers={ROOT / 'engine/library/public'}",
             f"-DNOVA_LIBRARY_MANAGED={int(managed)}", f"-DNOVA_LIBRARY_DEVELOPMENT={int(development)}"],
            cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)

    def check_size(self, width, height, **options):
        for name in ("main.cpp", "window.cpp"):
            (self.host / name).write_text(
                '#include "window.hpp"\n'
                f'static_assert(nova::win32::kWidth == {width} && nova::win32::kHeight == {height});\n',
                encoding="utf-8")
        config = self.configure(**options)
        self.assertEqual(config.returncode, 0, config.stdout)
        result = subprocess.run(
            ["cmake", "--build", "build", "--target", "CMakeFiles/NovaGame.dir/main.cpp.obj",
             "CMakeFiles/NovaGame.dir/window.cpp.obj"], cwd=self.root, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_managed_portrait_in_both_profiles(self):
        (self.project / "Game.Portrait.cs").touch()
        for development in (True, False):
            with self.subTest(development=development):
                self.check_size(432, 720, development=development)

    def test_legacy_and_landscape_keep_the_original_size(self):
        self.check_size(640, 360)
        (self.project / "nested").mkdir()
        (self.project / "nested/Game.Portrait.cs").touch()
        (self.project / "Game.Portrait.cs").mkdir()
        (self.project / "Game.Landscape.cs").touch()
        self.check_size(640, 360)

    def test_native_ignores_managed_markers(self):
        (self.project / "Game.Portrait.cs").touch()
        self.check_size(640, 360, managed=False)

    def test_conflict_rejected_and_reconfiguration_recovers(self):
        portrait = self.project / "Game.Portrait.cs"
        portrait.touch()
        (self.project / "Game.Landscape.cs").touch()
        config = self.configure()
        self.assertNotEqual(config.returncode, 0)
        self.assertIn(b"Game.Landscape.cs and Game.Portrait.cs are mutually exclusive", config.stdout)
        portrait.unlink()
        self.check_size(640, 360)


if __name__ == "__main__":
    unittest.main()
