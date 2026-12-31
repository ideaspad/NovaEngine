"""Offline compiler selection shared by the host and Metal contract runners."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import run_ios_host_contracts as host
import run_metal_contracts as metal


class HostCompilerTests(unittest.TestCase):
    def test_metal_diagnostics_preserve_utf8_paths_and_non_utf8_bytes(self):
        code = ("import sys; sys.stdout.buffer.write(sys.argv[1].encode('utf-8')); "
                "sys.stderr.buffer.write(b'prefix\\xff message')")
        result = metal._capture([sys.executable, "-I", "-B", "-S", "-c", code, "目录, 文件"], cwd=Path.cwd())
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "目录, 文件")
        self.assertEqual(result.stderr, r"prefix\xff message")

    def test_extracted_cli_can_load_sibling_in_isolated_python(self):
        with tempfile.TemporaryDirectory() as work:
            result = subprocess.run([sys.executable, "-I", "-B", "-S", metal.__file__, "--help"],
                                    cwd=work, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b"--objcxx-compiler", result.stdout)

    def test_configured_developer_prompt_without_vswhere(self):
        work = Path.cwd()
        for runner in (host, metal):
            with self.subTest(runner=runner.__name__), patch.dict(os.environ, {
                "PATH": "toolchain", "INCLUDE": "headers", "LIB": "libs",
            }, clear=True), patch.object(os, "name", "nt"), patch(
                "shutil.which", side_effect=lambda name: "toolchain/cl.exe" if name == "cl.exe" else None
            ):
                kind, compiler, env = runner.discover_compiler(work)
                self.assertEqual((kind, compiler), ("msvc", "toolchain/cl.exe"))
                self.assertEqual(env["LIB"], "libs")
                self.assertEqual(env["INCLUDE"], "headers")
                self.assertNotIn("VSLANG", os.environ)

    def test_partial_environment_does_not_mask_fallback(self):
        work = Path.cwd()
        for missing in ("LIB", "INCLUDE", "cl.exe"):
            with self.subTest(missing=missing), patch.dict(os.environ, {
                "PATH": "tools", "INCLUDE": "headers", "LIB": "libs",
            }, clear=True), patch.object(os, "name", "nt"), patch(
                "shutil.which", side_effect=lambda name: None if name == missing else name
            ):
                os.environ.pop(missing, None)
                self.assertEqual(host.discover_compiler(work)[:2], ("posix", "clang++"))


if __name__ == "__main__":
    unittest.main()
