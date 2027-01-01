"""CPU checks without application launches or foreground access."""
from pathlib import Path
from runpy import run_path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import Mock

BOOT = run_path(str(Path(__file__).with_name("run.py")))
ROUTE = BOOT["drive"].__globals__


def sample(index):
    return dict(birth=f"birth-{index}", start=2*index, end=2*index+1, local="one",
                timing=dict(coldStartMs=index+1, firstCorrectMs=index+.1),
                counters=dict(peakWorkingSetBytes=index+2, peakCommitBytes=index+3))


class BootTests(unittest.TestCase):
    def test_cards(self):
        events, plan = BOOT["prepare"]("Starfall", (960, 540))
        self.assertEqual([e.name for e in events],
                         ["hangar", "launch", "entry", "lane-1", "steered-1", "crossed-1",
                          "lane-2", "steered-2", "crossed-2"])
        self.assertEqual([e.point for e in events if e.point], [(480, 490), (336, 446), (624, 446)])
        self.assertEqual([c["gems"] for c in plan["crossings"][:2]], [1, 2])
        self.assertEqual(BOOT["prepare"]("Starport", (1080, 1800))[0], (270, 1530))
        with self.assertRaises(ValueError):
            BOOT["prepare"]("Starfall", (480, 270))

    def test_first_matching_exposure(self):
        window = Mock()
        window.read.side_effect = lambda name: SimpleNamespace(path=Path(name + ".ppm"),
                                                              time=int(name[-2:]) + 10)
        check = Mock(side_effect=[ValueError("moving"), {"ships": 3}])
        when, result = ROUTE["sample"](window, "hangar", check)
        self.assertEqual((when, result["name"], result["misses"]), (11, "hangar-01", ["moving"]))
        self.assertEqual(window.read.call_count, 2)
        with self.assertRaisesRegex(ValueError, "after 20"):
            ROUTE["sample"](window, "ground", Mock(side_effect=ValueError("wrong label")))
        window.read.side_effect = ValueError("lost focus")
        with self.assertRaisesRegex(ValueError, "^lost focus$"):
            ROUTE["sample"](window, "ground", check)

    def test_timing_keeps_foreground(self):
        trace = dict(start=1, windowAt=1.25, ready=7.5,
                     idle=[dict(timeoutMs=5000, idleMs=0, remainingMs=5000, foregroundAt=6.25, focusedAt=7)],
                     steps=[dict(op="capture", time=7.75), dict(op="down", start=8.2),
                            dict(op="up", time=8.25)])
        t = BOOT["timings"](trace, dict(first=8, feedback=8.35))
        self.assertEqual(t["foregroundWaitMs"], 5000)
        self.assertEqual(t["coldStartMs"], 7350)
        self.assertEqual(t["firstCorrectMs"], 7000)
        self.assertEqual(t["inputToFeedbackMs"], 150)
        self.assertEqual(t["releaseToFeedbackMs"], 100)
        with self.assertRaises(ValueError):
            BOOT["timings"](trace, dict(first=8, feedback=8.24))
        with self.assertRaises(ValueError):
            BOOT["timings"](dict(trace, windowAt=7), dict(first=8, feedback=9))

    def test_no_duplicate_or_mixed_account(self):
        for delta in (dict(birth="birth-0"), dict(local="second"), dict(start=.5)):
            with self.subTest(delta=delta), self.assertRaises(ValueError):
                BOOT["summary"]([sample(0), dict(sample(1), **delta)], 20)

    def test_nearest_rank_and_short_preflight(self):
        rows = [sample(i) for i in range(20)]
        self.assertFalse(BOOT["summary"](rows[:1], 1)["complete"])
        self.assertFalse(BOOT["summary"](rows[:-1], 20)["complete"])
        result = BOOT["summary"](rows, 20)
        self.assertTrue(result["complete"])
        self.assertEqual(result["slowest"], 20)
        self.assertEqual(result["metrics"]["coldStartMs"],
                         dict(min=1, max=20, p50=10, p95=19, p99=20, mean=10.5))

    def test_wrong_action_or_release(self):
        trace = dict(canvas=[960, 540], divisor=1,
                     steps=[dict(op="down", name="launch-down", point=[480, 490], time=1),
                            dict(op="up", name="launch-up", point=[480, 490], time=1.04)])
        self.assertEqual(BOOT["Playback"](None, trace).tap("launch", (480, 490)), 1.04)
        with self.assertRaises(ValueError):
            BOOT["Playback"](None, trace).tap("launch", (481, 490))
        trace["steps"][1]["time"] = 1.01
        with self.assertRaises(ValueError):
            BOOT["Playback"](None, trace).tap("launch", (480, 490))
        trace["steps"].reverse()
        with self.assertRaises(ValueError):
            BOOT["Playback"](None, trace).tap("launch", (480, 490))

    def test_pinned_evidence_including_failures(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            failure = root / "stderr.log"
            failure.write_bytes(b"original")
            report = root / "report.json"
            BOOT["save"](report, dict(ok=False, inventory=BOOT["inventory"](root)))
            pin = BOOT["digest"](report)
            with self.assertRaisesRegex(ValueError, "different input"):
                BOOT["replay"](root, "0"*64)
            failure.write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "changed evidence"):
                BOOT["replay"](root, pin)


if __name__ == "__main__":
    unittest.main()
