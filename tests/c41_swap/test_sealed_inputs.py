"""Offline input checks. Tiny fixtures are scoped to a private verifier module."""
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


def load_verifier(**settings):
    spec = importlib.util.spec_from_file_location("c41_inputs", Path(__file__).with_name("verify.py"))
    module = importlib.util.module_from_spec(spec)
    with patch.dict(os.environ, settings):
        spec.loader.exec_module(module)
    return module


class SealedInputTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = self.base / "archive copy"
        self.v = load_verifier(NOVA_C41_ROOT=str(self.root), DASCRIPT_DIR=str(self.base / "das"),
                               NOVA_NODE=str(self.base / "node.exe"))

    def test_configured_locations_and_legacy_defaults(self):
        self.assertEqual(self.v.SEALED_SHELL, self.root / "active/shell")
        self.assertEqual(self.v.RESTORE_BUILD, self.root / "restore")
        self.assertEqual(self.v.DAS_DIR, self.base / "das")
        self.assertEqual(self.v.NODE, self.base / "node.exe")
        with patch("shutil.which", return_value="C:/tools/node.exe"):
            default = load_verifier(NOVA_C41_ROOT="", DASCRIPT_DIR="", NOVA_NODE="")
        self.assertEqual(default.C41_ROOT, (default.TEMP_BASE / "M0-WEBGL-COMBINED").absolute())
        self.assertEqual(default.DAS_DIR, (default.TEMP_BASE / "deps/dascript-886801f9").absolute())
        self.assertEqual(default.NODE, Path("C:/tools/node.exe").absolute())
        with patch("shutil.which", return_value=None):
            self.assertEqual(load_verifier(NOVA_NODE="").NODE, Path("C:/nvm4w/nodejs/node.exe").absolute())

    def test_missing_or_unpinned_seal_does_not_fall_back(self):
        with self.assertRaisesRegex(RuntimeError, "Missing seal.json"):
            self.v.verify_sealed_shell("pre-test")
        self.v.SEALED_ROOT.mkdir(parents=True)
        (self.v.SEALED_ROOT / "seal.json").write_bytes(b"{}")
        with self.assertRaisesRegex(RuntimeError, "seal.json SHA-256 mismatch"):
            self.v.verify_sealed_shell("pre-test")

    def test_output_profile_and_cache_cannot_overlap_inputs(self):
        for option, path in (("--output", self.root / "active/out"), ("--profile", self.root / "restore"),
                             ("--output", self.root)):
            with self.subTest(path=path), patch.object(sys, "argv", ["verify.py", option, str(path)]):
                with self.assertRaisesRegex(RuntimeError, "overlaps read-only"):
                    self.v.main()
        with patch.dict(os.environ, EM_CACHE=str(self.root / "active/cache")), patch.object(sys, "argv", ["verify.py"]):
            with self.assertRaisesRegex(RuntimeError, "overlaps read-only"):
                self.v.main()
        self.assertFalse(self.root.exists())

    def test_toolchain_still_requires_c_drive(self):
        v = load_verifier(NOVA_TOOLCHAIN_ROOT="F:/wrong-sdk")
        with self.assertRaisesRegex(RuntimeError, "Toolchain must reside on C:"):
            v.prepare_environment(self.base / "out")

    def make_fixture(self):
        v = self.v
        v.SEALED_SHELL.mkdir(parents=True)
        v.RESTORE_BUILD.mkdir()
        for name in ("C41.wasm", "C41.js", "A.nvprog"):
            (v.SEALED_SHELL / name).write_bytes(name.encode())
        for name in ("libnova_das_full.a", "libnova_das_uriparser.a"):
            (v.RESTORE_BUILD / name).write_bytes(name.encode())
        files = v.hash_tree(v.SEALED_SHELL)
        seal = v.SEALED_ROOT / "seal.json"
        seal.write_text(json.dumps({"files": files, "inventory": {"objects": v.hash_tree(v.RESTORE_BUILD)}}),
                        encoding="utf-8")
        v.EXPECTED_SEAL_SHA256 = v.sha256_file(seal)
        v.EXPECTED_C41_WASM_SHA256 = files["C41.wasm"]
        v.EXPECTED_C41_JS_SHA256 = files["C41.js"]
        v.EXPECTED_A_NVPROG_SHA256 = files["A.nvprog"]
        raw = (v.SEALED_SHELL / "C41.wasm").read_bytes()
        v.EXPECTED_C41_RAW_BYTES = len(raw)
        v.EXPECTED_C41_BROTLI_BYTES = len(v.brotli.compress(raw, quality=11, lgwin=22))

    def test_changed_shell_rejected_after_valid_precheck(self):
        self.make_fixture()
        self.v.verify_sealed_shell("pre-test")
        (self.v.SEALED_SHELL / "A.nvprog").write_bytes(b"changed")
        with self.assertRaisesRegex(RuntimeError, "sealed shell file hashes differ"):
            self.v.verify_sealed_shell("post-test")

    def test_changed_and_missing_restore_libraries_rejected(self):
        self.make_fixture()
        path = self.v.RESTORE_BUILD / "libnova_das_full.a"
        path.write_bytes(b"changed")
        with self.assertRaisesRegex(RuntimeError, "libnova_das_full.a SHA-256 mismatch"):
            self.v.verify_sealed_shell("pre-test")
        path.unlink()
        with self.assertRaisesRegex(RuntimeError, "missing library"):
            self.v.verify_sealed_shell("pre-test")


if __name__ == "__main__":
    unittest.main()
