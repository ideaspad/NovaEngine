"""Exercise native Nano configuration errors without a platform SDK or VM."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class NativeNanoTests(unittest.TestCase):
    def test_rejects_foreign_profiles_and_untrusted_manifest_before_loading_vendor_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            module = Path(__file__).resolve().parents[1] / "cmake/NovaDasNano.cmake"
            script = root / "check.cmake"
            script.write_text(
                f'cmake_minimum_required(VERSION 3.22)\ninclude("{module.as_posix()}")\n'
                "nova_add_das_nano()\n", encoding="utf-8")
            for header in ("nano/include/daScript/das_config.h", "include/daScript/daScript.h"):
                (root / header).parent.mkdir(parents=True)
                (root / header).touch()
            (root / "nano/sources.cmake").write_text(
                'message(FATAL_ERROR "executed untrusted manifest")\n', encoding="utf-8")
            for target, width, vm, checkout, diagnostic in (
                ("web", 8, "OFF", root, "native 64-bit"),
                ("android", 4, "OFF", root, "native 64-bit"),
                ("windows", 8, "ON", root, "without the daScript VM"),
                ("windows", 8, "OFF", root / "missing", "DASCRIPT_DIR"),
                ("ios", 8, "OFF", root, "Unexpected daScript nano/sources.cmake"),
            ):
                with self.subTest(target=target, width=width, vm=vm, checkout=checkout):
                    result = subprocess.run(
                        ["cmake", f"-DNOVA_TARGET={target}", f"-DCMAKE_SIZEOF_VOID_P={width}",
                         f"-DNOVA_BUILD_DASCRIPT={vm}", f"-DDASCRIPT_DIR={checkout.as_posix()}",
                         "-P", str(script)], cwd=root, capture_output=True, text=True, timeout=30)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(diagnostic, " ".join(result.stderr.split()))
                    self.assertNotIn("executed untrusted manifest", result.stderr)
