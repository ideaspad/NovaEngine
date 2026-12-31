"""Evaluate the real producer and import guards with cmake -P, without an SDK."""

from pathlib import Path
import subprocess
import tempfile
import unittest


LIBRARY = Path(__file__).resolve().parents[3] / "engine/library"


class DesktopTargets(unittest.TestCase):
    def check_guard(self, folder, package, producer, diagnostic):
        source = LIBRARY / folder / ("CMakeLists.txt" if producer else f"{package}Config.cmake.in")
        text = source.read_text(encoding="utf-8")
        # Run the platform gate before any dependency resolution or imported targets.
        start = text.index("option(NOVA_SHIPPING" if producer else f"unset({package}_NOT_FOUND_MESSAGE)")
        guard = text[start:text.index("endif()", start) + len("endif()")]
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "guard.cmake").write_text(guard + '\nmessage(STATUS "accepted")\n', encoding="utf-8")
            (root / "run.cmake").write_text(f"""cmake_minimum_required(VERSION 3.23)
set(WIN32 ON)
set(MSVC ON)
set(CMAKE_SYSTEM_NAME Windows)
set(MSVC_CXX_ARCHITECTURE_ID x64)
set({package}_FOUND TRUE)
set(${{field}} ${{value}})
include(guard.cmake)
if(NOT {package}_FOUND)
    message(FATAL_ERROR "${{{package}_NOT_FOUND_MESSAGE}}")
endif()
""", encoding="utf-8")
            for field, value, accepted in (
                ("CMAKE_SYSTEM_NAME", "Windows", True),  # default profile
                ("CMAKE_SYSTEM_NAME", "WindowsStore", False),  # WIN32 is also true here
                ("WIN32", "OFF", False),
                ("MSVC", "OFF", False),
                ("MSVC_CXX_ARCHITECTURE_ID", "X86", False),
                ("NOVA_SHIPPING", "ON", True),
                ("NOVA_SHIPPING", "OFF", not producer and package == "NovaDirectPreview"),
            ):
                with self.subTest(package=package, producer=producer, field=field, value=value):
                    result = subprocess.run(
                        ["cmake", f"-Dfield={field}", f"-Dvalue={value}", "-P", "run.cmake"],
                        cwd=root, capture_output=True, encoding="utf-8", errors="replace", check=False,
                    )
                    self.assertEqual(result.returncode == 0, accepted, result.stderr)
                    self.assertEqual("accepted" in result.stdout, accepted)
                    if not accepted:
                        self.assertIn(diagnostic, " ".join(result.stderr.split()))

    def test_direct(self):
        self.check_guard("direct", "NovaDirect", True, "NovaDirect requires Windows x64, MSVC and NOVA_SHIPPING=ON")
        self.check_guard("direct", "NovaDirect", False, "NovaDirect requires Windows x64, MSVC and the shipping profile")

    def test_preview(self):
        self.check_guard("direct_preview", "NovaDirectPreview", True,
                         "NovaDirectPreview requires the Windows x64 MSVC stripped Direct backend")
        self.check_guard("direct_preview", "NovaDirectPreview", False, "NovaDirectPreview requires Windows x64 and MSVC")


if __name__ == "__main__":
    unittest.main()
