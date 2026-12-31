"""Exercise the Metal byte-array writer and C++ consumer without Apple SDKs."""
from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

GRAPHICS = Path(__file__).resolve().parents[4] / "engine/rendering/library"
WRITER = GRAPHICS / "src/build_shaders.py"


class MetalHeaderTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve() / "重定位 SDK"
        self.root.mkdir()
        self.library = self.root / "quad_metal.metallib"
        self.header = self.root / "quad_shaders.hpp"

    def emit(self, raw, *, accept=True):
        self.library.write_bytes(raw)
        result = subprocess.run([sys.executable, "-I", "-B", "-O", WRITER, "--backend", "metal",
                                 "--metallib", self.library, "--out", self.header],
                                cwd=self.root, capture_output=True, timeout=30)
        if accept:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"invalid metallib", result.stderr)

    def test_cmake_pipeline_and_rejection_under_optimization(self):
        cmake = (GRAPHICS / "CMakeLists.txt").read_text("utf-8")
        self.assertIn("--sdk iphoneos metal -std=ios-metal2.4", cmake)
        self.assertIn('--sdk iphoneos metallib "${_metal_air}" -o "${_metal_lib}"', cmake)
        self.assertIn('--backend metal --metallib "${_metal_lib}" --out "${_shaders}"', cmake)
        # Synthetic bytes verify embedding only, never GPU admission.
        raw = b"MTLB" + bytes(range(256))
        self.emit(raw)
        before = self.header.read_bytes()
        for value in (b"", b"MTLB", b"NOT-MTLB"):
            self.emit(value, accept=False)
            self.assertEqual(self.header.read_bytes(), before)
        self.emit(raw)
        self.assertEqual(self.header.read_bytes(), before)

    def test_cpp_consumer_checks_every_byte_and_digest(self):
        compiler = shutil.which("cl.exe" if os.name == "nt" else "c++")
        if not compiler:
            self.skipTest("requires a C++20 compiler")
        raw = b"MTLB" + bytes(range(63))
        self.emit(raw)
        checks = ['#include "quad_shaders.hpp"', "using namespace nova::graphics::detail;"]
        for stage in ("Vertex", "Fragment"):
            for suffix, data in (("", raw), ("Digest", sha256(raw).digest())):
                symbol = f"k{stage}Shader{suffix}"
                checks.append(f"static_assert(sizeof({symbol}) == {len(data)});")
                checks.extend(f"static_assert({symbol}[{i}] == {b});" for i, b in enumerate(data))
        (self.root / "consumer.cpp").write_text("\n".join(checks) + "\n", "ascii")
        flags = ["/nologo", "/std:c++20", "/Zs"] if os.name == "nt" else ["-std=c++20", "-fsyntax-only"]
        proc = subprocess.run([compiler, *flags, "consumer.cpp"], cwd=self.root, capture_output=True, timeout=60)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)


if __name__ == "__main__":
    unittest.main()
