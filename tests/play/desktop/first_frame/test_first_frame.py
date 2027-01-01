"""No desktop, process launch or graphics is needed."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
from runpy import run_path
from tempfile import TemporaryDirectory
from threading import Event
from time import monotonic
import unittest

hold = run_path(str(Path(__file__).resolve().with_name("hold.py")))
assess, continuity = hold["assess"], hold["frame"]["continuity"]


def sample(stalled):
    rows = []
    times = [500, 1760, 1800] if stalled else list(range(500, 1550, 20))
    for i, t in enumerate(times):
        rows.append(dict(Start=t-5, Presented=t+1, End=1750 if stalled and i == 0 else t+2,
                         Surface=t, Completion=17+i, ElapsedNs=500_000_000 if stalled and i == 1 else 20_000_000))
    return dict(rows=rows, frequency=1000)


def trial():
    return (dict(start=.02, ready=1.9),
            dict(acquired=.01, windowAt=.2, releaseBegin=1.01, releaseEnd=1.011, error=32))


class Tests(unittest.TestCase):
    def test_gap_continues_beyond_first_second(self):
        value = continuity(sample(True))
        self.assertTrue(value["secondAtCap"])
        self.assertEqual(value["surfaceIntervalNs"], 1_260_000_000)
        self.assertEqual(value["firstSecond"]["longest"]["inWindowNs"], 1_000_000_000)
        self.assertEqual(value["firstSecond"]["surfaceReturns"], 1)
        self.assertEqual(value["firstSecond"]["betweenFramesNs"], 0)
        self.assertEqual(value["firstPresentedToEndNs"], 1_249_000_000)

    def test_endpoint_not_counted_twice(self):
        value = continuity(sample(False))
        self.assertFalse(value["secondAtCap"])
        period = value["firstSecond"]
        self.assertEqual(period["surfaceReturns"], 50)
        self.assertEqual(period["workNs"], 350_000_000)
        self.assertEqual(period["betweenFramesNs"], 650_000_000)
        self.assertEqual(period["nextBoundaryOffsetNs"], 1_000_000_000)
        self.assertEqual(value["firstEndToSecondStartNs"], 13_000_000)

    def test_truncated_or_overlapping(self):
        meter = sample(False)
        with self.assertRaises(ValueError):
            continuity(dict(meter, rows=meter["rows"][:50]))
        meter["rows"][1]["Start"] = 501
        with self.assertRaises(ValueError):
            continuity(meter)

    def test_exclusive_verdicts(self):
        trace, state = trial()
        for stalled, expected, wrong in ((True, "blocked", "progress"), (False, "progress", "blocked")):
            meter = sample(stalled)
            value = assess(meter, trace, state, expected)
            self.assertEqual(value["subsequentReturnsBeforeRelease"], 0 if stalled else 25)
            with self.assertRaises(ValueError):
                assess(meter, trace, state, wrong)
            for fault in (dict(error=5), dict(acquired=.03), dict(releaseEnd=.1), dict(windowAt=.6)):
                with self.assertRaises(ValueError):
                    assess(meter, trace, state | fault, expected)

    @unittest.skipUnless(os.name == "nt", "Windows exclusive handle")
    def test_actual_guard_only(self):
        with TemporaryDirectory() as tmp, ThreadPoolExecutor(max_workers=1) as pool:
            path = Path(tmp) / "health.lock"
            path.touch(exist_ok=False)
            acquired, visible, state = Event(), Event(), {}
            worker = pool.submit(hold["hold_until"], path, acquired, visible, state)
            try:
                self.assertTrue(acquired.wait(3))
                with self.assertRaises(OSError):
                    path.read_bytes()
                state["windowAt"] = monotonic()
            finally:
                visible.set()
            worker.result(timeout=3)
            self.assertEqual(state["error"], 32)
            self.assertGreaterEqual(state["releaseBegin"]-state["windowAt"], .8)
            self.assertEqual(path.read_bytes(), b"")


if __name__ == "__main__":
    unittest.main()
