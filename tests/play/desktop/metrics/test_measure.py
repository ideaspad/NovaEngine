"""Offline ledger tests plus a Windows console-only test using one child."""
from copy import deepcopy
from datetime import timedelta
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import measure
from receipt import GAMES, PIN, digest, read, save


class Samples(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.out = self.folder / "players"
        rows = []
        for game in GAMES:
            files = {}
            steps = []
            for phase, version in enumerate("ABB"):
                pid = 1 + phase + 3 * len(rows)
                directory = self.out / "evidence" / game / f"phase{phase}"
                directory.mkdir(parents=True)
                start = 134432717366591755 + pid * 10000000
                save(directory / "health.json", dict(pid=pid, startUtc=measure.utc(start).isoformat()))
                pin = digest((directory / "health.json").read_bytes())
                trace = b'{"action":"capture","stamp":1000}\n'
                (directory / "steps.jsonl").write_bytes(trace)
                files[f"phase{phase}/steps.jsonl"] = digest(trace)
                steps.append(dict(phase=phase, health=pin, pid=pid, version=version, frames=1))
                a = dict(created=start, exited=0, clockNs=100, kernel100ns=1, user100ns=3,
                         workingSetBytes=15, peakWorkingSetBytes=20, privateBytes=30, peakCommitBytes=48)
                b = dict(a, clockNs=1500, kernel100ns=2, user100ns=4, peakWorkingSetBytes=28)
                end = dict(b, clockNs=1700, exited=start + 15, peakWorkingSetBytes=32, peakCommitBytes=64)
                save(self.folder / f"{game}-{phase}.json",
                     dict(game=game, phase=phase, pid=pid, health=pin, ready=a, beforeClose=b, terminated=end))
            rows.append(dict(game=game, steps=steps, rawFiles=files))
        save(self.out / "review.json", dict(release=PIN, mode="live", results=rows, windowsLaunched=6,
                                            physicalDisconnectionVerified=False, independentHardwareVerified=False))
        self.pin = digest((self.out / "review.json").read_bytes())

    def summary(self):
        return measure.report(self.folder, self.out, self.pin)

    def test_cumulative_peaks_and_interval(self):
        data = self.summary()
        self.assertEqual(len(data["processes"]), 6)
        self.assertIn("gcPause", data["unmeasured"])
        for row in data["processes"]:
            self.assertEqual(row["peakWorkingSetBytes"], 32)
            self.assertEqual(row["peakCommitBytes"], 64)
            self.assertEqual(row["kernelNs"], 200)
            self.assertEqual(row["userNs"], 400)
            self.assertEqual(row["readyToCloseCpuNs"], 200)
            self.assertEqual(row["readyToCloseNs"], 1400)

    def test_interchanged_recorder_rejected(self):
        original = self.folder / "Starfall-0.json"
        a = original.read_bytes()
        original.write_bytes((self.folder / "Starport-0.json").read_bytes())
        with self.assertRaisesRegex(ValueError, "unrelated"):
            self.summary()
        original.write_bytes(a)
        self.summary()

    def test_altered_interval_and_peak_rejected(self):
        path = self.folder / "Starport-2.json"
        sample = read(path)
        for point, key, value in (("ready", "clockNs", 1000), ("beforeClose", "clockNs", 999),
                                  ("beforeClose", "created", 11), ("beforeClose", "user100ns", -1),
                                  ("terminated", "kernel100ns", 1), ("terminated", "peakWorkingSetBytes", 25),
                                  ("terminated", "peakCommitBytes", False), ("terminated", "exited", 0)):
            row = deepcopy(sample)
            row[point][key] = value
            path.write_text(measure.json.dumps(row), encoding="utf8")
            with self.subTest(point=point, key=key), self.assertRaises(ValueError):
                self.summary()

    def test_verify_binds_each_raw_file(self):
        save(self.folder / "report.json", self.summary())
        pin = digest((self.folder / "report.json").read_bytes())
        argv = ["measure.py", "verify", "--metrics", str(self.folder), "--out", str(self.out), "--report-pin", pin]
        with patch.object(sys, "argv", argv), patch("builtins.print"):
            measure.main()
            with (self.folder / "Starport-1.json").open("ab") as stream:
                stream.write(b" ")
            with self.assertRaisesRegex(ValueError, "mismatch"):
                measure.main()

    def test_edited_health_or_events_rejected(self):
        phase = self.out / "evidence/Starfall/phase1"
        for name in ("steps.jsonl", "health.json"):
            path = phase / name
            original = path.read_bytes()
            path.write_bytes(original + b" ")
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "changed"):
                self.summary()
            path.write_bytes(original)
            self.summary()

    @unittest.skipUnless(sys.platform == "win32" and sys.maxsize > 2**32, "Windows x64 only")
    def test_own_console_child(self):
        sys.path.insert(0, str(measure.HERE.parents[3] / "tools/cli/verify/round/delivery"))
        import receive
        command = [sys.executable, "-I", "-B", "-S", "-c", "input(); payload = bytearray(1048576)"]
        with subprocess.Popen(command, stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as child:
            try:
                start = receive.birth_time(child._handle)
                with self.assertRaisesRegex(ValueError, "wrong process"):
                    measure.Counters(child.pid, Path(sys.executable), start + timedelta(seconds=1))
                with self.assertRaisesRegex(ValueError, "wrong executable"):
                    measure.Counters(child.pid, Path(__file__), start)
                meter = measure.Counters(child.pid, Path(sys.executable), start)
                self.addCleanup(meter.close)
                sample = meter.snapshot()
            finally:
                child.communicate(b"\n", timeout=10)
            end = meter.after_exit()
            self.assertEqual(measure.utc(end["created"]), start)
            self.assertGreater(end["exited"], end["created"])
            self.assertGreaterEqual(end["peakWorkingSetBytes"], sample["workingSetBytes"])


if __name__ == "__main__":
    unittest.main()
