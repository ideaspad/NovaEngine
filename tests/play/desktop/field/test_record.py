"""Negative cases use empty workspaces with no runnable games."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("record.ps1")
SHELL = shutil.which("pwsh.exe") or shutil.which("powershell.exe")


@unittest.skipUnless(os.name == "nt" and SHELL, "requires Windows PowerShell")
class RecordTest(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.tool = self.base / SCRIPT.name
        shutil.copyfile(SCRIPT, self.tool)
        self.out = self.base / "a new folder"

    def reject(self, *options, task="First"):
        proc = subprocess.run([SHELL, "-NoProfile", "-NonInteractive", "-File", self.tool,
                               "-Task", task, "-OutputDirectory", self.out, *options],
                              cwd=self.base, capture_output=True, timeout=30)
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse((self.out / "summary.json").exists())
        self.assertFalse((self.out / "run").exists())
        return proc.stderr

    def test_requires_explicit_exclusive_session(self):
        for flag in ("-Live", "-ExclusiveDesktop"):
            with self.subTest(flag=flag):
                self.assertIn(b"must be used together", self.reject(flag))
                self.assertFalse(self.out.exists())

    def test_output_must_be_new(self):
        self.out.mkdir()
        original = self.out / "events.jsonl"
        original.write_bytes(b"original")
        self.assertIn(b"Use a new directory", self.reject())
        self.assertEqual(original.read_bytes(), b"original")

    def test_changed_first_package(self):
        (self.base / "PLFIRST-03.zip").write_bytes(b"changed")
        self.assertIn(b"Wrong input digest", self.reject())
        self.assertFalse((self.out / "input").exists())

    def test_round_requires_explicit_runtime(self):
        self.assertIn(b"Specify the trusted", self.reject(task="Round"))

    def test_changed_round_package(self):
        (self.base / "PLROUND-02-reviewer.zip").write_bytes(b"changed")
        exe = self.base / "dotnet.exe"
        exe.write_bytes(b"not executable")
        self.assertIn(b"Wrong input digest", self.reject("-Dotnet", exe, task="Round"))
        self.assertFalse((self.out / "input").exists())


if __name__ == "__main__":
    unittest.main()
