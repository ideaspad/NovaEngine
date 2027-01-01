"""CPU-only clock and trace regressions. No game process and no simulated pass for pixels."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
import tempfile
import unittest
from unittest.mock import patch


WORK = run_path(str(Path(__file__).with_name("workload.py")))
drive, verify = WORK["drive"], WORK["verify"]
ORACLE = WORK["PORT"].parent / "oracle"


class ClockWindow:
    canvas = (1080, 1800)

    def __init__(self, folder, divisor):
        self.folder = folder
        self.divisor = divisor
        self.pauses = 0
        self.now = 9876.5
        self.trace = dict(profile="pack", health=dict(application="starport"),
                          canvas=self.canvas, size=[v // divisor for v in self.canvas],
                          divisor=divisor, ready=self.now, steps=[])

    def wait(self, seconds):
        self.now += seconds

    def record(self, name, op, **fields):
        self.trace["steps"].append(dict(name=name, op=op, start=self.now, time=self.now, **fields))

    def read(self, name):
        # Small tokens for testing trace/hash binding, rejected by the real pixel reader.
        token = b"zh air" if name.endswith("-high") else b"en ground"
        path = self.folder / (name + ".ppm")
        path.write_bytes(token)
        self.record(name, "capture", file=path.name, bytes=len(token), sha256=sha256(token).hexdigest())

    def tap(self, name, point, hold):
        d = self.divisor
        client = tuple((v + d // 2) // d for v in point)
        for down in (True, False):
            if not down:
                self.wait(hold)
            op = "down" if down else "up"
            self.record(name + "-" + op, op, point=point, client=client, logical=[v*d for v in client],
                        message=513 if down else 514, flags=int(down), heldBefore=not down, heldAfter=down)

    def minimize(self, seconds):
        self.pauses += 1
        self.record(f"minimize-{self.pauses}", "minimize", minimized=True, foreground=False, heldBefore=False)
        self.wait(seconds)
        self.record(f"restore-{self.pauses}", "restore", minimized=False, foreground=True, heldAfter=False)


def token_check(view, raw, language, launch, pose):
    if raw != f"{language} {pose}".encode() or launch != (pose == "air"):
        raise ValueError("wrong test token")
    return dict(language=language, pose=pose)


class WorkloadTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        raw = run_path(str(ORACLE / "freeze.py"))["encoded"]()
        actions = list(run_path(str(ORACLE / "cards.py"))["cards"](json.loads(raw)))
        self.oracle = self.folder / "oracle"
        self.oracle.mkdir()
        (self.oracle / "expected.json").write_bytes(raw)
        (self.oracle / "actions.json").write_bytes(
            (json.dumps(actions, separators=(",", ":"), allow_nan=False, sort_keys=True) + "\n").encode())

    def drive(self, seconds, divisor=2):
        win = ClockWindow(self.folder, divisor)
        deadline = win.now + seconds
        with patch.dict(drive.__globals__, monotonic=lambda: win.now):
            self.assertIsNone(drive(win, deadline, self.oracle))
        self.assertGreaterEqual(win.now, deadline)
        self.assertLess(win.now, deadline + 7)
        return json.loads(json.dumps(win.trace))

    def check_trace(self, trace):
        with patch.object(WORK["View"], "inspect", token_check):
            stats = verify(self.folder, trace, self.oracle)
        self.assertEqual(json.loads(json.dumps(stats, allow_nan=False)), stats)
        return stats

    def test_explicit_preview(self):
        source = self.drive(15)
        with self.assertRaises(ValueError):
            verify(self.folder, source, self.oracle, profile="preview")
        source.update(profile="preview", schema="nova.play.realtime-preview.v1")
        with self.assertRaises(ValueError):
            verify(self.folder, source, self.oracle, profile="preview")
        source["health"]["profile"] = "preview"
        with self.assertRaises(ValueError):
            verify(self.folder, source, self.oracle)
        with patch.object(WORK["View"], "inspect", token_check):
            stats = verify(self.folder, source, self.oracle, profile="preview")
            self.assertGreater(stats["cycles"], 0)

    def test_deadlines_recovery_and_memory(self):
        for seconds in (15, 30, 150, 1800):
            for divisor in (1, 2, 3):
                with self.subTest(seconds=seconds, divisor=divisor):
                    trace = self.drive(seconds, divisor)
                    stats = self.check_trace(trace)
                    self.assertEqual(stats["restores"], 1 if seconds <= 150 else 10)
                    self.assertEqual(stats["taps"], stats["cycles"] * 4)
                    self.assertEqual(len(stats["rounds"]), stats["cycles"])
                    self.assertEqual(sum(r["sampled"] for r in stats["rounds"]) * 2 + 1, stats["captures"])
                    self.assertEqual(sum(r["restored"] for r in stats["rounds"]), stats["restores"])
                    self.assertGreaterEqual(stats["cycles"], seconds // 6)
                    self.assertLess(stats["captures"] * (1080*1800*3//divisor**2 + 32), 128 << 20)
                    cursor = trace["steps"][0]["start"]
                    for segment, pause in zip(stats["foreground"][:-1], stats["pauses"], strict=True):
                        self.assertEqual(segment, dict(start=cursor, end=pause["start"]))
                        self.assertAlmostEqual(pause["restoring"] - pause["minimized"], .8)
                        cursor = pause["end"]
                    self.assertEqual(stats["foreground"][-1], dict(start=cursor, end=trace["steps"][-1]["time"]))

    def test_stale_focus_missing_actions_and_wrong_language(self):
        source = self.drive(15)
        for name, change in (
                ("port-0001-zh-down", dict(point=[810, 1530])),
                ("port-0001-launch-up", dict(heldAfter=True)),
                ("minimize-1", dict(foreground=True)),
                ("restore-1", dict(heldAfter=True)),
                ("port-0001-en-up", dict(op="down")),
                ("port-0001-land-down", dict(message=514)),
                ("port-settled", dict(file="port-0001-pad.ppm"))):
            trace = deepcopy(source)
            next(row for row in trace["steps"] if row["name"] == name).update(change)
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.check_trace(trace)
        trace = deepcopy(source)
        row = next(r for r in trace["steps"] if r["op"] == "restore")
        row["start"] -= .2
        with self.assertRaisesRegex(ValueError, "wrong timing"):
            self.check_trace(trace)
        with self.assertRaises(ValueError):
            self.check_trace(dict(source, steps=source["steps"][:-1]))
        with self.assertRaisesRegex(ValueError, "wrong P6"):
            verify(self.folder, source, self.oracle)
        path = self.folder / "port-0001-high.ppm"
        path.write_bytes(b"en ground")
        with self.assertRaisesRegex(ValueError, "changed frame"):
            self.check_trace(source)
        row = next(r for r in source["steps"] if r["name"] == path.stem)
        row.update(bytes=path.stat().st_size, sha256=sha256(path.read_bytes()).hexdigest())
        with self.assertRaisesRegex(ValueError, "wrong test token"):
            self.check_trace(source)

    def test_changed_cards_rejected(self):
        (self.oracle / "actions.json").write_bytes(b"[]")
        with self.assertRaisesRegex(ValueError, "wrong PLCASE"):
            self.drive(15)


if __name__ == "__main__":
    unittest.main()
