import json
from pathlib import Path
import tempfile
import unittest

from build_native import UNITS, digest, unique, verify_binary, verify_generated


class NativeBuildTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.gen = Path(work.name)
        self.index = self.gen / "native_package.json"
        self.meta = dict(target="windows", backend="D3D12", buildId="nova-test",
                         program="1" * 64, prewarm="2" * 64, nvsh="3" * 64, files={})
        for name in UNITS:
            unit = self.gen / name
            unit.write_text(name, "utf-8")
            self.meta["files"][name] = digest(unit)
        self.index.write_text(json.dumps(self.meta), "utf-8")
        self.outer = dict(target="windows", buildId="nova-test", capabilityTable={"gpuBackend": "D3D12"},
                          staticProgramManifest={"programHash": "1" * 64},
                          prewarmManifest=dict(sha256="2" * 64, totalVariants=4, programCount=2, pipelineCount=10),
                          artifacts=[{"path": "builtin.nvsh", "sha256": "3" * 64}],
                          nativePackageSha256=digest(self.index))

    def test_index_cannot_replace_outer_pin(self):
        self.assertEqual(verify_generated(self.gen, self.outer)["backend"], "D3D12")
        unit = self.gen / "native_package.cpp"
        unit.write_text("modified", "utf-8")
        with self.assertRaisesRegex(ValueError, "unit mismatch"):
            verify_generated(self.gen, self.outer)
        self.meta["files"][unit.name] = digest(unit)
        self.index.write_text(json.dumps(self.meta), "utf-8")
        with self.assertRaisesRegex(ValueError, "nativePackageSha256"):
            verify_generated(self.gen, self.outer)

    def test_cross_package_mismatch(self):
        for key in ("buildId", "program", "prewarm", "nvsh", "backend", "target"):
            self.index.write_text(json.dumps({**self.meta, key: "wrong"}), "utf-8")
            with self.assertRaisesRegex(ValueError, key):
                verify_generated(self.gen, dict(self.outer, nativePackageSha256=digest(self.index)))

    def test_incomplete_runtime2d_program_set(self):
        for field in ("totalVariants", "programCount", "pipelineCount"):
            with self.assertRaisesRegex(ValueError, "Runtime2D"):
                verify_generated(self.gen, dict(self.outer, prewarmManifest={
                    **self.outer["prewarmManifest"], field: 1}))

    def test_unknown_include_and_duplicate_key(self):
        (self.gen / "runtime_app.hpp").write_text("shadow", "utf-8")
        with self.assertRaisesRegex(ValueError, "Unexpected entry"):
            verify_generated(self.gen, self.outer)
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            json.loads('{"a":1,"a":2}', object_pairs_hook=unique)

    def test_binary_machine_and_kind(self):
        path = self.gen / "image"
        elf = bytearray(64)
        elf[:6] = b"\x7fELF\x02\x01"
        elf[16:20] = b"\x03\0\xb7\0"
        path.write_bytes(elf)
        verify_binary(path, "android")
        with self.assertRaises(ValueError):
            verify_binary(path, "windows")
        pe = bytearray(90)
        pe[:2] = b"MZ"
        pe[60] = 64
        pe[64:70] = b"PE\0\0\x64\x86"
        pe[88:] = b"\x0b\x02"
        path.write_bytes(pe)
        verify_binary(path, "windows")
        pe[87] = 32
        path.write_bytes(pe)
        with self.assertRaises(ValueError):
            verify_binary(path, "windows")


if __name__ == "__main__":
    unittest.main()
