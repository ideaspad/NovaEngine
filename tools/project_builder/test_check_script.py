"""Project selection, byte identity and child protocol tests for check-script."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if not sys.path or sys.path[0] != str(HERE):
    sys.path.insert(0, str(HERE))

from nova_builder import check_script, pipeline


def receipt(ok=True, diagnostic="", rc=None):
    payload = json.dumps({"ok": ok, "diagnostic": diagnostic}, ensure_ascii=False).encode("utf-8")
    return subprocess.CompletedProcess([], int(not ok) if rc is None else rc,
                                        b"startup\r\nNOVA_SCRIPT_CHECK " + payload + b"\r\n", b"")


class CheckScriptTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve() / "本地 项目"
        self.root.mkdir()
        self.entry = "scripts/计分 脚本.das"
        self.path = self.root / self.entry
        self.path.parent.mkdir()
        self.source = ("options gen2\r\nrequire nova_runtime2d\r\n[export]\r\n"
                       "def on_step(var world : Runtime2DWorldCtx) {\r\n    // 迭代\r\n}\r\n").encode("utf-8")
        self.path.write_bytes(self.source)
        self.manifest = self.root / "nova.project.json"
        self.config = {"simulationMode": "script-driven", "entryScript": self.entry,
                       "requiredProjectFiles": [self.entry]}
        self.write_config(self.config)
        self.runner = self.root.parent / "test runner.exe"
        self.runner.touch()

    def write_config(self, config):
        self.manifest.write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")

    def check(self):
        return check_script.check_project_script(self.root, self.runner)

    def test_exact_bytes_and_explicit_entry_even_with_earlier_script(self):
        (self.root / "a.das").write_bytes(b"unrelated")
        nested = {"entryScript": self.entry, "simulationMode": "script-driven"}
        for config in ({"runtime2d": nested}, {**nested, "runtime2d": nested},
                       {"entryScript": None, "runtime2d": nested},
                       {**nested, "runtime2d": {"entryScript": None}}):
            self.write_config({**config, "requiredProjectFiles": ["a.das", self.entry]})
            with self.subTest(config=config), patch.object(subprocess, "run", return_value=receipt()) as run:
                result = self.check()
                self.assertTrue(result["ok"], result)
                self.assertEqual(result["project"], str(self.root))
                self.assertEqual(result["entryScript"], self.entry)
                self.assertEqual(result["sourceBytes"], len(self.source))
                self.assertEqual(result["sourceSha256"], hashlib.sha256(self.source).hexdigest())
                self.assertEqual(result["runnerExitCode"], 0)
                self.assertIsNone(result["line"])
                self.assertEqual(run.call_args.args[0], [str(self.runner)])
                self.assertEqual(run.call_args.kwargs["input"], self.source)
                self.assertGreater(run.call_args.kwargs["timeout"], 0)
                self.assertFalse(run.call_args.kwargs.get("shell", False))

    def test_checked_bytes_match_both_runtime2d_export_inputs(self):
        # The extra script would be chosen first by an alphabetical fallback.
        (self.root / "a.das").write_bytes(b"unrelated")
        (self.root / "hud.rml").write_bytes(b'<rml><body data-model="hud">Hello</body></rml>')
        (self.root / "hud.rcss").write_bytes(b"body { margin: 0; }")
        self.config["requiredProjectFiles"].extend(["a.das", "hud.rml", "hud.rcss"])
        self.write_config(self.config)
        with patch.object(subprocess, "run", return_value=receipt()) as run:
            result = self.check()
        self.assertTrue(result["ok"], result)
        source = run.call_args.kwargs["input"]
        deps = {rel: self.root / rel for rel in self.config["requiredProjectFiles"]}
        hashes = {rel: hashlib.sha256(path.read_bytes()).hexdigest() for rel, path in deps.items()}
        for profile in ("interpreter", "nano-aot"):
            with self.subTest(profile=profile):
                target = self.root.parent / profile
                meta, assets, _, aot_source = pipeline._cook_runtime2d_assets(
                    self.config, deps, hashes, target / "content", dynamic_script_allowed=profile == "interpreter",
                    web_script_profile=profile, env={})
                self.assertEqual(meta["entryScript"], result["entryScript"])
                if profile == "interpreter":
                    self.assertEqual((target / assets["script"]["path"]).read_bytes(), source)
                    self.assertEqual(assets["script"]["sha256"], result["sourceSha256"])
                else:
                    self.assertEqual(aot_source, source)
                    self.assertEqual(meta["aotScriptSource"]["sha256"], result["sourceSha256"])

    @unittest.skipUnless(shutil.which("node"), "Node.js is required for the JS transport test")
    def test_live_node_transport_binary_stdin_and_utf8_diagnostic(self):
        # Protocol-only child. Check exact input without requiring a daScript compiler in Python unit tests.
        self.runner = self.root.parent / "脚本 runner.js"
        data = b"\xef\xbb\xbf" + self.source
        self.path.write_bytes(data)
        raw = "res://main.das:4:0: 语法错误\r\n  原文\n"
        self.runner.write_text(
            "const data = require('fs').readFileSync(0);\n"
            f"if (process.argv.length !== 2 || data.toString('hex') !== '{data.hex()}') process.exit(9);\n"
            "console.log('NOVA_SCRIPT_CHECK ' + JSON.stringify({ok:false,diagnostic:"
            + json.dumps(raw) + "}));\nprocess.exitCode = 1;\n", encoding="utf-8")
        result = self.check()
        self.assertEqual(result["code"], "script_compile_failed", result)
        self.assertEqual(result["sourceSha256"], hashlib.sha256(data).hexdigest())
        self.assertEqual(result["rawDiagnostic"], raw)
        self.assertEqual(result["diagnostic"], raw.replace("res://main.das", self.entry))
        self.assertEqual((result["line"], result["column"], result["runnerExitCode"]), (4, 0, 1))

    def test_only_runner_entry_locations_are_remapped(self):
        raw = ("res://other.das:1:2: previous error\nnotmain.das:2:3: no\n"
               "lib/main.das:4:5: no\nres://main.das:6:8: 错误\nmain.das:7:1: referenced here")
        with patch.object(subprocess, "run", return_value=receipt(False, raw)):
            result = self.check()
        self.assertFalse(result["ok"])
        self.assertEqual(result["rawDiagnostic"], raw)
        self.assertEqual((result["line"], result["column"]), (6, 8))
        self.assertEqual(result["diagnostic"], raw.replace("res://main.das", self.entry)
                         .replace("main.das:7", self.entry + ":7"))
        with patch.object(subprocess, "run", return_value=receipt(False, "invalid on_step signature")):
            result = self.check()
        self.assertEqual(result["code"], "script_compile_failed")
        self.assertIsNone(result["line"])
        self.assertIsNone(result["column"])

    def test_config_and_entry_rejections_never_start_runner(self):
        cases = [
            ({"simulationMode": "script-driven"}, "missing_or_empty_script"),
            ({"entryScript": self.entry}, "missing_simulation_mode"),
            ({**self.config, "runtimeMode": "static"}, "retired_runtime_mode"),
            ({**self.config, "runtime2d": False}, "invalid_project_config"),
            ({**self.config, "runtime2d": None}, "invalid_project_config"),
            ({**self.config, "runtime2d": {"simulationMode": "other"}}, "conflicting_simulation_mode"),
            ({**self.config, "runtime2d": {"entryScript": "other.das"}}, "conflicting_entry_script"),
            ({**self.config, "entryScript": []}, "missing_or_empty_script"),
            ({**self.config, "requiredProjectFiles": []}, "missing_or_empty_script"),
            ({**self.config, "requiredProjectFiles": self.entry}, "invalid_project_config"),
            ({**self.config, "requiredProjectFiles": [self.entry, None]}, "invalid_project_config"),
            ({**self.config, "requiredProjectFiles": [self.entry, self.entry]}, "invalid_project_config"),
            ({**self.config, "requiredProjectFiles": [self.entry, "missing.rml"]}, "missing_project_dependency"),
        ]
        with patch.object(subprocess, "run") as run:
            for config, code in cases:
                with self.subTest(config=config):
                    self.write_config(config)
                    result = self.check()
                    self.assertFalse(result["ok"])
                    self.assertEqual(result["code"], code, result)
            self.manifest.write_bytes(b'{"entryScript":"a","entryScript":"b"}')
            self.assertEqual(self.check()["code"], "invalid_project_config")
            self.manifest.unlink()
            self.assertEqual(self.check()["code"], "missing_project_config")
            run.assert_not_called()

    def test_paths_outside_project_and_reserved_names_are_rejected(self):
        with patch.object(subprocess, "run") as run:
            for entry in ("../game.das", r"scripts\..\game.das", "/absolute.das", "C:/game.das", "NUL.das"):
                with self.subTest(entry=entry):
                    self.write_config({**self.config, "entryScript": entry, "requiredProjectFiles": [entry]})
                    self.assertEqual(self.check()["code"], "path_traversal_rejected")
            run.assert_not_called()

    def test_empty_invalid_and_oversized_source(self):
        limit = 1024 * 1024
        with patch.object(subprocess, "run", return_value=receipt()) as run:
            for data, code in ((b"", "invalid_script_source"), (b"\xef\xbb\xbf \r\n", "invalid_script_source"),
                               (b"bad\0script", "invalid_script_source"), (b"\xff", "invalid_script_utf8"),
                               (b"a" * (limit + 1), "script_too_large")):
                self.path.write_bytes(data)
                self.assertEqual(self.check()["code"], code)
            run.assert_not_called()
            self.path.write_bytes(b"a" * limit)
            self.assertTrue(self.check()["ok"])
            run.assert_called_once()

    def test_timeout_launch_error_missing_or_wrong_runner(self):
        for error, code in ((OSError("bad executable"), "script_runner_failed"),
                            (subprocess.TimeoutExpired("runner", 30), "script_runner_timeout")):
            with self.subTest(code=code), patch.object(subprocess, "run", side_effect=error):
                self.assertEqual(self.check()["code"], code)
        with patch.object(subprocess, "run") as run:
            self.runner = self.root.parent / "missing.exe"
            self.assertEqual(self.check()["code"], "missing_script_runner")
            self.runner = self.manifest
            self.assertEqual(self.check()["code"], "invalid_script_runner")
            self.runner = self.root.parent / "runner.js"
            self.runner.touch()
            with patch.object(shutil, "which", return_value=None):
                self.assertEqual(self.check()["code"], "missing_node")
            run.assert_not_called()

    def test_missing_malformed_ambiguous_or_inconsistent_receipt(self):
        valid = receipt().stdout
        for output in (b"", valid + b"trailing\n", valid + valid, b"junk " + valid.splitlines()[-1],
                       b"NOVA_SCRIPT_CHECK \xff", b"NOVA_SCRIPT_CHECK []", b"NOVA_SCRIPT_CHECK {",
                       b'NOVA_SCRIPT_CHECK {"ok":1,"diagnostic":""}',
                       b'NOVA_SCRIPT_CHECK {"ok":true,"diagnostic":null}',
                       b'NOVA_SCRIPT_CHECK {"ok":false,"ok":true,"diagnostic":""}',
                       b'NOVA_SCRIPT_CHECK {"ok":false,"diagnostic":""}'):
            proc = subprocess.CompletedProcess([], 0, output, valid)
            with self.subTest(output=output), patch.object(subprocess, "run", return_value=proc):
                result = self.check()
                self.assertFalse(result["ok"])
                self.assertEqual(result["code"], "invalid_script_receipt")
        for proc in (receipt(rc=1), receipt(False, "failure", 0), receipt(False, "failure", 2), receipt(rc=-9)):
            with self.subTest(proc=proc), patch.object(subprocess, "run", return_value=proc):
                result = self.check()
                self.assertFalse(result["ok"])
                self.assertEqual(result["code"], "script_runner_failed")
                self.assertEqual(result["runnerExitCode"], proc.returncode)

    def test_concurrent_save_or_entry_change_invalidates_old_success(self):
        def change_source(*args, **kwargs):
            self.path.write_bytes(self.source + b"// changed")
            return receipt()

        def change_entry(*args, **kwargs):
            (self.root / "next.das").write_bytes(self.source)
            self.write_config({**self.config, "entryScript": "next.das", "requiredProjectFiles": ["next.das"]})
            return receipt()

        for mutation in (change_source, change_entry):
            self.path.write_bytes(self.source)
            with self.subTest(mutation=mutation), patch.object(subprocess, "run", side_effect=mutation):
                result = self.check()
                self.assertFalse(result["ok"])
                self.assertEqual(result["code"], "source_changed")
                self.assertEqual(result["sourceSha256"], hashlib.sha256(self.source).hexdigest())


if __name__ == "__main__":
    unittest.main()
