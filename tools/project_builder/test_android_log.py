"""Android builder command logging with a disposable echo process, no SDK or keys."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nova_builder import platform_android as android


class AndroidCommandLog(unittest.TestCase):
    def setUp(self):
        folder = self.enterContext(tempfile.TemporaryDirectory(prefix="nova cmd "))
        self.work = Path(folder).resolve()
        self.echo = self.work / "echo.py"
        self.echo.write_text(
            "import json, os, sys\n"
            "assert sys.argv[2:] == json.loads(os.environ['EXPECTED_ARGS'])\n"
            "print(' '.join(sys.argv[2:]))\n"
            "print('tool diagnostic:', repr(sys.argv[2:]), file=sys.stderr)\n"
            "sys.exit(int(sys.argv[1]))\n", encoding="utf-8")

    def invoke(self, label, args, code):
        command = [sys.executable, "-I", "-B", str(self.echo), str(code), *args]
        original = list(command)
        env = dict(os.environ, EXPECTED_ARGS=json.dumps(args))
        if code:
            with self.assertRaisesRegex(RuntimeError, f"{label} exited {code}, see "):
                android._invoke(self.work, env, label, command)
        else:
            android._invoke(self.work, env, label, command)
        self.assertEqual(command, original)
        trace = (self.work / "commands.jsonl").read_text(encoding="utf-8")
        record = json.loads(trace.splitlines()[-1])
        self.assertEqual(record["log"], label + ".log")
        self.assertEqual(record["returncode"], code)
        self.assertEqual(record["cwd"], str(self.work))
        log = (self.work / record["log"]).read_text(encoding="utf-8")
        self.assertNotIn("sample-value", trace + log)
        return record["argv"][5:], log

    def test_keytool_success(self):
        args = ["-storepass", "sample-value 1", "-keypass", "sample-value 2", "-v"]
        argv, log = self.invoke("keystore", args, 0)
        self.assertEqual(argv, ["-storepass", "<redacted>", "-keypass", "<redacted>", "-v"])
        self.assertIn("exit 0", log)

    def test_apksigner_failure_and_retry(self):
        args = ["sign", "--ks-pass", "pass:sample-value", "--key-pass", "env:sample-value", "--out", "game.apk"]
        for code in (7, 0):
            argv, log = self.invoke("sign-" + str(code), args, code)
            self.assertEqual(argv, ["sign", "--ks-pass", "<redacted>", "--key-pass", "<redacted>",
                                    "--out", "game.apk"])
            self.assertIn(f"exit {code}", log)

    def test_inline_and_repeated_arguments(self):
        args = ["--ks-pass=pass:sample-value", "-storepass:env", "sample-value",
                "-p:AndroidSigningKeyPass=sample-value", "--key-pass=sample-value"]
        argv, _ = self.invoke("inline", args, 1)
        self.assertEqual(argv, ["--ks-pass=<redacted>", "-storepass:env", "<redacted>",
                                "-p:AndroidSigningKeyPass=<redacted>", "--key-pass=<redacted>"])

    def test_normal_diagnostics_and_arguments_unchanged(self):
        args = ["verify", "--verbose", "android/game.apk"]
        for code in (0, 3):
            argv, log = self.invoke("verify-" + str(code), args, code)
            self.assertEqual(argv, args)
            self.assertIn("verify --verbose android/game.apk", log)
            self.assertIn("tool diagnostic:", log)


if __name__ == "__main__":
    unittest.main()
