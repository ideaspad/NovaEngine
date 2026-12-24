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

    def test_uriparser_library_tamper_truncation_and_deletion_rejected(self):
        self.make_fixture()
        path = self.v.RESTORE_BUILD / "libnova_das_uriparser.a"
        orig = path.read_bytes()
        flipped = bytearray(orig)
        flipped[0] ^= 0x01
        path.write_bytes(bytes(flipped))
        with self.assertRaisesRegex(RuntimeError, "libnova_das_uriparser.a SHA-256 mismatch"):
            self.v.verify_sealed_shell("pre-test")
        path.write_bytes(b"")
        with self.assertRaisesRegex(RuntimeError, "libnova_das_uriparser.a SHA-256 mismatch"):
            self.v.verify_sealed_shell("pre-test")
        path.unlink()
        with self.assertRaisesRegex(RuntimeError, "missing library"):
            self.v.verify_sealed_shell("pre-test")

    def test_tampered_c41_wasm_rejected_with_and_without_seal_resign(self):
        self.make_fixture()
        wasm_path = self.v.SEALED_SHELL / "C41.wasm"
        orig = wasm_path.read_bytes()

        # Single-bit flip caught by seal file hash tree.
        flipped = bytearray(orig)
        flipped[-1] ^= 0x80
        wasm_path.write_bytes(bytes(flipped))
        with self.assertRaisesRegex(RuntimeError, "sealed shell file hashes differ"):
            self.v.verify_sealed_shell("pre-test")

        # Even if seal.json is rewritten to match the tampered wasm, pinned EXPECTED_C41_WASM_SHA256 rejects it.
        files = self.v.hash_tree(self.v.SEALED_SHELL)
        seal_path = self.v.SEALED_ROOT / "seal.json"
        seal_path.write_text(
            json.dumps({"files": files, "inventory": {"objects": self.v.hash_tree(self.v.RESTORE_BUILD)}}),
            encoding="utf-8",
        )
        self.v.EXPECTED_SEAL_SHA256 = self.v.sha256_file(seal_path)
        with self.assertRaisesRegex(RuntimeError, "C41.wasm SHA-256 mismatch"):
            self.v.verify_sealed_shell("pre-test")

        # Truncated wasm with updated hash pins still caught by raw byte length check.
        wasm_path.write_bytes(orig[:-1])
        files = self.v.hash_tree(self.v.SEALED_SHELL)
        seal_path.write_text(
            json.dumps({"files": files, "inventory": {"objects": self.v.hash_tree(self.v.RESTORE_BUILD)}}),
            encoding="utf-8",
        )
        self.v.EXPECTED_SEAL_SHA256 = self.v.sha256_file(seal_path)
        self.v.EXPECTED_C41_WASM_SHA256 = files["C41.wasm"]
        with self.assertRaisesRegex(RuntimeError, "C41.wasm raw bytes="):
            self.v.verify_sealed_shell("pre-test")

        # Brotli length drift & budget cap checks fail closed.
        self.v.EXPECTED_C41_RAW_BYTES = len(orig) - 1
        self.v.EXPECTED_C41_BROTLI_BYTES = 999999
        with self.assertRaisesRegex(RuntimeError, "C41.wasm Brotli q11/lgwin22="):
            self.v.verify_sealed_shell("pre-test")

        actual_br = len(self.v.brotli.compress(orig[:-1], quality=11, lgwin=22))
        self.v.EXPECTED_C41_BROTLI_BYTES = actual_br
        self.v.BROTLI_BUDGET_BYTES = actual_br
        with self.assertRaisesRegex(RuntimeError, "exceeds 1.2 MB budget"):
            self.v.verify_sealed_shell("pre-test")

    def test_tampered_c41_js_and_a_nvprog_rejected_even_if_seal_resigned(self):
        self.make_fixture()
        for fname, err_pat in (("C41.js", "C41.js SHA-256 mismatch"), ("A.nvprog", "A.nvprog SHA-256 mismatch")):
            with self.subTest(file=fname):
                target = self.v.SEALED_SHELL / fname
                saved = target.read_bytes()
                seal_path = self.v.SEALED_ROOT / "seal.json"
                saved_seal = seal_path.read_bytes()
                saved_expected_seal = self.v.EXPECTED_SEAL_SHA256
                try:
                    target.write_bytes(b"tampered-bytes")
                    files = self.v.hash_tree(self.v.SEALED_SHELL)
                    seal_path.write_text(
                        json.dumps({"files": files, "inventory": {"objects": self.v.hash_tree(self.v.RESTORE_BUILD)}}),
                        encoding="utf-8",
                    )
                    self.v.EXPECTED_SEAL_SHA256 = self.v.sha256_file(seal_path)
                    with self.assertRaisesRegex(RuntimeError, err_pat):
                        self.v.verify_sealed_shell("post-test")
                finally:
                    target.write_bytes(saved)
                    seal_path.write_bytes(saved_seal)
                    self.v.EXPECTED_SEAL_SHA256 = saved_expected_seal

    def test_deleted_or_injected_sealed_shell_files_rejected(self):
        self.make_fixture()
        extra = self.v.SEALED_SHELL / "injected.js"
        extra.write_bytes(b"console.log('tamper');")
        with self.assertRaisesRegex(RuntimeError, "sealed shell file hashes differ"):
            self.v.verify_sealed_shell("post-test")
        extra.unlink()

        nested = self.v.SEALED_SHELL / "sub/extra.nvprog"
        nested.parent.mkdir()
        nested.write_bytes(b"NVPROG01")
        with self.assertRaisesRegex(RuntimeError, "sealed shell file hashes differ"):
            self.v.verify_sealed_shell("post-test")
        nested.unlink()
        nested.parent.rmdir()

        for fname in ("C41.wasm", "C41.js", "A.nvprog"):
            with self.subTest(deleted=fname):
                target = self.v.SEALED_SHELL / fname
                saved = target.read_bytes()
                target.unlink()
                with self.assertRaisesRegex(RuntimeError, "sealed shell file hashes differ"):
                    self.v.verify_sealed_shell("post-test")
                target.write_bytes(saved)

    def test_malformed_seal_json_fails_closed(self):
        self.make_fixture()
        seal_path = self.v.SEALED_ROOT / "seal.json"
        for payload, exc_type in (
            (b"{truncated", json.JSONDecodeError),
            (b'{"inventory":{"objects":{}}}', KeyError),
            (json.dumps({"files": self.v.hash_tree(self.v.SEALED_SHELL)}).encode(), KeyError),
        ):
            with self.subTest(payload=payload[:20]):
                seal_path.write_bytes(payload)
                self.v.EXPECTED_SEAL_SHA256 = self.v.sha256_file(seal_path)
                with self.assertRaises(exc_type):
                    self.v.verify_sealed_shell("pre-test")

    def test_overlap_checks_cover_nested_and_parent_paths(self):
        for option, path in (
            ("--output", self.root / "restore/sub"),
            ("--profile", self.root / "active/shell/prof"),
            ("--output", self.base),
        ):
            with self.subTest(option=option, path=path), patch.object(sys, "argv", ["verify.py", option, str(path)]):
                with self.assertRaisesRegex(RuntimeError, "overlaps read-only"):
                    self.v.main()
        for em_cache in (self.root / "active", self.base):
            with self.subTest(em_cache=em_cache), patch.dict(os.environ, EM_CACHE=str(em_cache)), \
                    patch.object(sys, "argv", ["verify.py", "--output", str(self.base / "isolated_out")]):
                with self.assertRaisesRegex(RuntimeError, "overlaps read-only"):
                    self.v.main()

    def test_prepare_environment_requires_node_and_scrubs_f_drive(self):
        with self.assertRaisesRegex(RuntimeError, "Missing Node executable"):
            self.v.prepare_environment(self.base / "out")

        node_path = self.base / "node.exe"
        node_path.write_bytes(b"stub")
        cache_dir = self.base / "em_cache_existing"
        cache_dir.mkdir()
        with patch.dict(os.environ, {"PATH": r"F:\bad\bin;C:\Windows\System32", "EM_CACHE": str(cache_dir)}):
            env = self.v.prepare_environment(self.base / "out")
        self.assertEqual(env["PYTHONDONTWRITEBYTECODE"], "1")
        path_entries = [p.lower() for p in env["PATH"].split(os.pathsep)]
        self.assertFalse(any(p.startswith("f:") for p in path_entries))

    def test_audit_adr0012_passes_repo_and_rejects_stl(self):
        res = self.v.audit_adr0012()
        self.assertTrue(res["passed"])
        self.assertIn("tests/c41_swap/nvprog_writer.cpp", res["checkedFiles"])

        fake_here = self.base / "fake_c41"
        fake_here.mkdir()
        for snippet in ("#include <vector>\n", "std::string s;\n", "using namespace std;\n"):
            with self.subTest(snippet=snippet.strip()):
                (fake_here / "bad.cpp").write_text(snippet, encoding="utf-8")
                old_here = self.v.HERE
                try:
                    self.v.HERE = fake_here
                    with self.assertRaisesRegex(RuntimeError, "ADR-0012 violation"):
                        self.v.audit_adr0012()
                finally:
                    self.v.HERE = old_here


if __name__ == "__main__":
    unittest.main()
