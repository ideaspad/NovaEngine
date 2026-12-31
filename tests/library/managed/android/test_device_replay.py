"""Synthetic LBPORT-04 transcripts only. No browser, device or ADB subprocess."""
from contextlib import redirect_stdout
import copy
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from test_managed_android_probe_contract import _make_probe_build_dir, _MockProbeAdb, run_android as probe


class ProbeReplayTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(subprocess, "run", side_effect=AssertionError("unexpected process")))
        tmp = self.enterContext(tempfile.TemporaryDirectory())
        self.root, self.apk, _ = _make_probe_build_dir(Path(tmp))
        self.build = self.root / "build.json"
        self.trace = self.root / "synthetic.json"
        self.pin = probe.digest(self.build)
        self.args = SimpleNamespace(adb="mock", serial="PHONE", port="5038", pause="intent", pin=self.pin)

    def capture(self, modify=None):
        self.adb = _MockProbeAdb(serial=self.args.serial, port=self.args.port)

        def simulated(log, *args):
            value = self.adb(log, *args)
            return modify(args[5:], value) if modify else value

        with patch.object(probe, "run", side_effect=simulated), redirect_stdout(io.StringIO()):
            return probe.verify(self.args, self.root, io.StringIO())

    def save(self, doc):
        self.trace.write_text(json.dumps(doc), encoding="utf-8")
        return probe.digest(self.trace)

    def replay(self, pin):
        return probe.replay(self.root, self.pin, self.args.serial, self.trace, pin)

    def test_physical_eligibility_fails_before_install_and_during_replay(self):
        doc = self.capture()
        for key, invalid in (
                ("get-state", "unauthorized"), ("ro.boot.qemu", "1"), ("ro.kernel.qemu", "true"),
                ("ro.hardware", "Goldfish"), ("ro.hardware", "cutf_cvm"), ("ro.hardware", ""),
                ("ro.product.model", "cuttlefish"), ("ro.product.model", "sdk_gphone64_arm64"),
                ("ro.build.fingerprint", ""), ("ro.product.manufacturer", ""), ("ro.build.version.sdk", "28"),
                ("ro.build.version.release", ""), ("ro.product.cpu.abi", "x86_64")):
            with self.subTest(key=key, value=invalid):
                with self.assertRaises(RuntimeError):
                    self.capture(lambda command, value: invalid if command[-1] == key else value)
                self.assertFalse(self.adb.installed)
                bad = copy.deepcopy(doc)
                next(row for row in bad["records"] if row["args"][-1] == key)["stdout"] = invalid
                with self.assertRaises(RuntimeError):
                    self.replay(self.save(bad))

        def failed_read(command, value):
            if command[-1] == "ro.boot.qemu":
                raise subprocess.CalledProcessError(1, "mock getprop")
            return value

        with self.assertRaises(subprocess.CalledProcessError):
            self.capture(failed_read)
        self.assertFalse(self.adb.installed)
        self.assertEqual(self.replay(self.save(doc))["deviceExecution"], "not_run")

    def test_target_and_independent_pins_precede_device_access(self):
        doc = self.capture()
        pin = self.save(doc)
        for serial in ("", "PHONE B", "EMULATOR-5554"):
            with self.subTest(serial=serial), patch.object(self.args, "serial", serial):
                with self.assertRaises(RuntimeError):
                    self.capture()
                self.assertFalse(self.adb.commands)
        with self.assertRaises(RuntimeError):
            probe.replay(self.root, self.pin, "OTHER", self.trace, pin)
        with self.assertRaises(RuntimeError):
            self.replay("0" * 64)
        with patch.object(self.args, "pin", "0" * 64), self.assertRaises(RuntimeError):
            self.capture()
        self.assertFalse(self.adb.commands)
        for file in (self.apk, self.build, self.trace):
            original = file.read_bytes()
            file.write_bytes(original + b"\n")
            with self.assertRaises(RuntimeError):
                self.replay(pin)
            file.write_bytes(original)
        self.assertEqual(self.replay(pin)["tracePin"], pin)

    def test_replay_rechecks_activity_cleanup_and_unchanged_record_order(self):
        for pause in ("intent", "keyevent"):
            self.args.pause = pause
            doc = self.capture()
            for label, change in (
                    ("other build", lambda d: d.update(buildPin="0" * 64)),
                    ("different launch", lambda d: d.update(nonce="z" * 24)),
                    ("missing cleanup", lambda d: d["records"].pop()),
                    ("failed cleanup", lambda d: d["records"][-1].update(stdout="No Success")),
                    ("extra command", lambda d: d["records"].append(None)),
                    ("missing HOME", lambda d: d["records"].pop(-5)),
                    ("misordered", lambda d: d["records"].reverse()),
                    ("synthetic", lambda d: d.update(syntheticControlOnly=True)),
            ):
                with self.subTest(pause=pause, change=label):
                    bad = copy.deepcopy(doc)
                    change(bad)
                    with self.assertRaises(RuntimeError):
                        self.replay(self.save(bad))
            for old, new in (("stale=0", "stale=1"), ("callbacks=1", "callbacks=0"),
                             ("1/2", "1/1"), ("1/2", "1/4294967296"),
                             ("Status: ok", "Error: denied"),
                             ("destroyed", "destroyed extra"), (".NET 10.0.14", ".NET 100.0.14")):
                bad = copy.deepcopy(doc)
                for row in bad["records"]:
                    row["stdout"] = row["stdout"].replace(old, new)
                with self.subTest(change=new), self.assertRaises(RuntimeError):
                    self.replay(self.save(bad))
            pin = self.save(doc)
            output = io.StringIO()
            with patch.object(sys, "argv", ["run_android.py", "--run", str(self.root), "replay",
                                          "--serial", self.args.serial, "--pin", self.pin,
                                          "--trace", str(self.trace), "--trace-pin", pin]), redirect_stdout(output):
                probe.main()
            self.assertEqual(json.loads(output.getvalue()), self.replay(pin))
            self.assertEqual(self.replay(pin)["status"], "MATCHED_OFFLINE_ONLY")
            self.assertEqual(len(self.replay(pin)["timeline"]), 6)


if __name__ == "__main__":
    unittest.main()
