"""Offline verifier regressions. No compiler, network or vendor checkout required."""
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest
from unittest.mock import patch


E2E = runpy.run_path(str(Path(__file__).with_name("verify.py")))
DAS = E2E["LOCK"]


class DependencyTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="nova offline ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.cache = self.root / "archive set"
        self.das = self.root / "script source"
        self.rml = self.root / "ui source"
        self.tc = self.root / "tools"
        self.out = self.root / "no build"
        self.cli = ["--preflight-only", "--output", str(self.out), "--dascript-dir", str(self.das),
                    "--das-cache", str(self.cache)]

    def test_archive_digest_and_missing_wasm(self):
        archives = self.cache / "wasm"
        archives.mkdir(parents=True)
        full = archives / "libnova_das_full.a"
        uri = archives / "libnova_das_uriparser.a"
        full.write_bytes(b"full")
        hashes = tuple(hashlib.sha256(value).hexdigest() for value in (b"full", b"uri"))
        with patch.dict(DAS["HASHES"], {"wasm": hashes}), patch.dict(os.environ):
            # Exercise the built-in two-archive pins independently of any SDK batch.
            os.environ.pop("NOVA_VENDOR_LOCK", None)
            with self.assertRaisesRegex(RuntimeError, "wasm: missing .*libnova_das_uriparser"):
                DAS["check_archives"](archives, "wasm")
            uri.write_bytes(b"uri")
            self.assertEqual(DAS["check_archives"](archives, "wasm"), [full, uri])
            full.write_bytes(b"changed")
            with self.assertRaisesRegex(RuntimeError, "libnova_das_full.*SHA-256 mismatch"):
                DAS["check_archives"](archives, "wasm")

    def test_wrong_revision_and_dirty_checkout(self):
        self.das.mkdir()
        (self.das / "CMakeLists.txt").write_text("VERSION 1", encoding="utf-8")
        for rev, status, reason in [("abc", "", "expected HEAD"), ("def", "?? new.dat", "dirty checkout")]:
            replies = [subprocess.CompletedProcess([], 0, value, "") for value in (str(self.das), rev, status)]
            with patch.object(subprocess, "run", side_effect=replies), self.assertRaisesRegex(RuntimeError, reason):
                DAS["check_checkout"](self.das, "def", "vendor", "VERSION 1", ())
        with self.assertRaisesRegex(RuntimeError, "version mismatch"):
            DAS["check_checkout"](self.das, "def", "vendor", "VERSION 2", ())

    def test_e2e_paths_cli_over_env_no_build(self):
        opts = {"DASCRIPT_DIR": "unused", "NOVA_DAS_CACHE": "unused", "RMLUI_SOURCE_DIR": str(self.rml),
                "NOVA_TOOLCHAIN_ROOT": str(self.tc)}
        with patch.dict(os.environ, opts), patch.dict(E2E["main"].__globals__, preflight=self.assert_inputs), \
                patch.object(subprocess, "run", side_effect=AssertionError("unexpected command")), redirect_stdout(io.StringIO()):
            self.assertEqual(E2E["main"](self.cli), 0)
        self.assertFalse(self.out.exists())

    def assert_inputs(self, das, cache, rml, tc):
        self.assertEqual((das, cache, rml, tc), (self.das, self.cache, self.rml, self.tc))

    def test_missing_checkout_names_path_before_build(self):
        for entry in (DAS, E2E):
            stderr = io.StringIO()
            with patch("shutil.which", return_value="git"), redirect_stderr(stderr), self.assertRaises(SystemExit):
                entry["main"](self.cli)
            self.assertIn(str(self.das / "CMakeLists.txt"), stderr.getvalue())
            self.assertFalse(self.out.exists())

    def test_source_build_preflight_needs_no_cache(self):
        with patch.dict(DAS["main"].__globals__, check_dascript=lambda d: self.assertEqual(d, self.das),
                        check_tools=lambda _: None), redirect_stdout(io.StringIO()), patch.dict(os.environ):
            os.environ.pop("NOVA_VENDOR_LOCK", None)
            DAS["main"]([*self.cli, "--target", "wasm", "--rebuild-vendor"])
        self.assertFalse(self.out.exists())

    def test_locked_preflight_rejects_missing_lock_and_source_rebuild(self):
        stderr = io.StringIO()
        with patch.dict(os.environ, NOVA_VENDOR_LOCK=str(self.root / "missing.json")):
            with self.assertRaisesRegex(RuntimeError, "NOVA_VENDOR_LOCK: .*missing[.]json"):
                DAS["check_archives"](self.cache / "wasm", "wasm")
            with redirect_stderr(stderr), self.assertRaises(SystemExit) as rejected:
                DAS["main"]([*self.cli, "--target", "wasm", "--rebuild-vendor"])
            self.assertEqual(rejected.exception.code, 2)
            self.assertIn("--rebuild-vendor cannot replace", stderr.getvalue())
        self.assertFalse(self.out.exists())

    def test_include_audit_follows_custom_paths(self):
        self.assertTrue(DAS["vendor_path_in"](f'-I"{self.das}/include"', self.das))
        self.assertFalse(DAS["vendor_path_in"](f'-I"{self.das}-other/include"', self.das))


if __name__ == "__main__":
    unittest.main()
