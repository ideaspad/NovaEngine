"""Self-tests use synthetic board rows. The only live process is this test's console child."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from time import perf_counter_ns, sleep
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import resources as res


def gpu(value=15):
    return dict(status=0, csv=f"0, Test board, 1, bus, 51, 15.3, 900, 8500, 0x0, Not Active, "
                              f"Not Active, Active, {value}, 10, 200, 1, [N/A], P0, Not Active")


def fake_gpu():
    return dict(startNs=perf_counter_ns(), gpu=gpu(), endNs=perf_counter_ns())


class Replay(unittest.TestCase):
    def setUp(self):
        self.out = Path(self.enterContext(tempfile.TemporaryDirectory()))
        a = dict(created=10, exited=0, kernel100ns=10, user100ns=30, workingSetBytes=4,
                 peakWorkingSetBytes=8, privateBytes=9, peakCommitBytes=14,
                 handles=5, gdi=4, user=8, threads=None)
        b = dict(a, kernel100ns=12, user100ns=33, handles=8, privateBytes=8)
        res.save(self.out / "interval.json", dict(beginNs=10, endNs=20, startUtc=res.utc(10),
                 schema="nova.soak.resources.v1", clock="perf_counter_ns", gpuFields=list(res.FIELDS)))
        self.rows = [dict(startNs=1, endNs=3, gpu=gpu()),
                     dict(startNs=4, endNs=5, process=a),
                     dict(startNs=21, endNs=22, process=b),
                     dict(startNs=23, endNs=25, gpu=gpu(20))]

    def summary(self):
        lines = "".join(json.dumps(row) + "\n" for row in self.rows)
        (self.out / "samples.jsonl").write_text(lines, encoding="utf8")
        return res.summarize(self.out)

    def test_summarize(self):
        data = self.summary()
        self.assertEqual(data["process"]["cpuNs"], 500)
        self.assertEqual(data["process"]["handles"]["delta"], 3)
        self.assertEqual(data["process"]["threads"]["missing"], 2)
        self.assertEqual(data["gpu"]["powerCap"]["active"], 2)
        self.assertEqual(data["gpu"]["hwThermalUs"]["delta"], 5)
        self.assertEqual(data["gpu"]["fanPercent"]["missing"], 2)
        self.assertIsNone(data["gpu"]["fanPercent"]["max"])

    def test_sensor_unavailable_does_not_mean_zero(self):
        self.rows[-1]["gpu"] = dict(status="TimeoutExpired", csv="")
        output = self.summary()["gpu"]
        self.assertEqual(output["failedQueries"], 1)
        self.assertIsNone(output["temperatureC"]["delta"])
        self.assertIsNone(output["hwThermalUs"]["delta"])
        self.assertEqual(output["hwThermal"]["missing"], 1)
        self.rows[0]["gpu"] = dict(status=1, csv="failed")
        output = self.summary()["gpu"]
        self.assertEqual(output["failedQueries"], 2)
        self.assertIsNone(output["name"])
        self.assertIsNone(output["temperatureC"]["max"])

    def test_counter_reset(self):
        self.rows[-1]["gpu"] = gpu(1)
        thermal = self.summary()["gpu"]["hwThermalUs"]
        self.assertTrue(thermal["counterReset"])
        self.assertIsNone(thermal["delta"])

    def test_identity_change_and_recovery(self):
        row = self.rows[-1]["gpu"]
        original = row["csv"]
        for fail in (original.replace("bus", "other"), original.replace("15.3", "nan"),
                     original + "\n" + original, original.replace("Not Active", "Unknown")):
            row["csv"] = fail
            with self.assertRaises(ValueError):
                self.summary()
        row["csv"] = original
        self.summary()

    def test_interval_and_process_failures(self):
        for obj, name, invalid in ((self.rows[1], "endNs", 11), (self.rows[-1], "startNs", 1),
                                   (self.rows[2]["process"], "kernel100ns", 9),
                                   (self.rows[2]["process"], "created", 30),
                                   (self.rows[2]["process"], "exited", 7),
                                   (self.rows[2]["process"], "peakWorkingSetBytes", 1)):
            with self.subTest(field=name), patch.dict(obj, {name: invalid}), self.assertRaises(ValueError):
                self.summary()

    def test_raw_digest_verification(self):
        report = self.out / "report.json"
        res.save(report, self.summary())
        expected = res.pin(report)
        res.verify(self.out, expected)
        with self.assertRaisesRegex(ValueError, "changed resource report"):
            res.verify(self.out, "f" * 64)
        self.rows[2]["process"]["handles"] += 1
        self.summary()
        with self.assertRaisesRegex(ValueError, "changed samples"):
            res.verify(self.out, expected)


@unittest.skipUnless(sys.platform == "win32" and sys.maxsize > 2**32, "Windows x64 only")
class Windows(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory())) / "child"
        cmd = [sys.executable, "-IBS", "-c", "input(); bytearray(1<<20)"]
        self.child = self.enterContext(subprocess.Popen(cmd, stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW))
        self.addCleanup(self.finish)
        self.enterContext(patch.object(res, "query_gpu", fake_gpu))

    def finish(self):
        if self.child.poll() is None:
            self.child.communicate(b"\n", timeout=5)

    def test_lifetime(self):
        with patch.object(res, "GPU_PERIOD", 100_000_000):
            with res.monitor(self.child, sys.executable, self.folder) as session:
                sleep(1.2)
        data = res.verify(self.folder, session["pin"])
        self.assertGreater(data["process"]["samples"], 2)
        self.assertGreater(data["gpu"]["samples"], 2)
        self.assertGreater(data["process"]["handles"]["first"], 0)
        with self.assertRaisesRegex(ValueError, "wait for"):
            res.after_exit(self.child, self.folder, session["pin"])
        self.finish()
        end = res.after_exit(self.child, self.folder, session["pin"])
        self.assertEqual(end["exitCode"], 0)
        self.assertEqual(end["pin"], res.pin(self.folder / "exit.json"))
        self.assertGreaterEqual(end["cpuNs"], data["process"]["cpuNs"])
        self.assertGreaterEqual(end["peakCommitBytes"], data["process"]["peakCommitBytes"])
        self.assertEqual(end, res.verify_exit(self.folder, session["pin"], end["pin"]))
        with self.assertRaisesRegex(ValueError, "changed exit counters"):
            res.verify_exit(self.folder, session["pin"], "f" * 64)

    def test_wrong_executable_and_interruption(self):
        with self.assertRaisesRegex(ValueError, "different executable"):
            with res.monitor(self.child, Path(__file__), self.folder):
                self.fail()
        with self.assertRaisesRegex(RuntimeError, "cancel"):
            with res.monitor(self.child, sys.executable, self.folder):
                raise RuntimeError("cancel")
        self.assertFalse((self.folder / "report.json").exists())
        self.assertTrue((self.folder / "samples.jsonl").is_file())
        self.assertIsNone(self.child.poll())


if __name__ == "__main__":
    unittest.main()
