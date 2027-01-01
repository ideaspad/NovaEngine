"""CPU-only timeline cases. No live window and no release claim."""
from copy import deepcopy
import unittest

import tails


def stream(*rows, pid=7, chain=1, close=240_000_000_000):
    header = "ProcessID,Runtime,SwapChainAddress,QPCTime,Dropped,msUntilDisplayed,PresentMode"
    raw = "\n".join([header, *(f"7,DXGI,0x1,{t},{drop},{delay},flip" for t, drop, delay in rows)])
    return tails.records(raw.encode(), 1000, pid, chain, close)


def check(displayed, active, events=(), end=240_000_000_000):
    expected = tails.budget.select(displayed, active, frames=True)[0]
    return tails.summarize("osDisplay", displayed, active, [0, end], expected, events)


class Intervals(unittest.TestCase):
    def test_dropped_records_keep_the_real_display_interval(self):
        calls, shown = stream((4, 0, 8), (21, 1, 0), (41, 1, 0), (54, 0, 3))
        self.assertEqual((len(calls), len(shown)), (4, 2))
        active = [[0, 70_000_000]]
        row = check(shown, active)["longest"][0]
        self.assertEqual([row["first"]["record"], row["last"]["record"]], [1, 4])
        self.assertEqual((row["interveningRecords"], row["intervalNs"]), (2, 45_000_000))
        self.assertEqual(row["offsetNs"], 12_000_000)
        expected = tails.budget.select(calls, active, frames=True)[0]
        result = tails.summarize("presentCall", calls, active, [0, 70_000_000],
                                 dict(expected, dropped=2, unknown=0), [])
        self.assertEqual(result["longest"][0]["intervalNs"], 20_000_000)
        self.assertEqual(result["statistics"]["samples"], 4)

    def test_gap_excludes_other_foreground_segments_and_actions(self):
        _, shown = stream((10, 0, 2), (26, 0, 2), (2500, 0, 4), (2580, 0, 6))
        events = [dict(name=f"key{i}", op="up", time=t) for i, t in
                  enumerate((.025, 2.49, 2.51, 2.59, 2.66))]
        result = check(shown, [[0, 50_000_000], [2_500_000_000, 2_600_000_000]], events)
        self.assertEqual(result["statistics"]["intervals"], 2)
        self.assertEqual(result["statistics"]["excludedPairs"], 1)
        self.assertEqual(result["statistics"]["uncoveredMs"], 52)
        row = result["longest"][0]
        self.assertEqual(row["foregroundIndex"], 1)
        self.assertEqual(row["intervalNs"], 82_000_000)
        self.assertEqual([s["name"] for s in row["adjacent"]], ["key2", "key3"])

    def test_minute_boundary_and_empty_bins(self):
        _, shown = stream((59950, 0, 2), (60000, 0, 2), (60100, 0, 2), (60201, 0, 2))
        result = check(shown, [[0, 180_000_000_000]], end=180_000_000_000)
        bins = result["minutes"]
        self.assertEqual([b["intervals"] for b in bins], [1, 2, 0])
        self.assertEqual([b["over50ms"] for b in bins], [0, 2, 0])
        self.assertEqual([b["over100ms"] for b in bins], [0, 1, 0])
        self.assertEqual([b["topNs"] for b in bins], [50_000_000, 101_000_000, None])

    def test_close_excludes_teardown(self):
        calls, shown = stream((2, 0, 3), (5, 1, 0), (16, 0, 4), (20, 0, 0), close=20_000_000)
        self.assertEqual((len(calls), len(shown)), (3, 2))
        self.assertEqual(shown[-1][0], 20_000_000)

    def test_unknown_reversed_and_foreign(self):
        for rows in (((1, 0, 0),), ((2, 0, 2), (1, 0, 10)), ((1, 0, 10), (4, 0, 1)),
                     ((1, 0, 2), (1, 0, 3)), ((1, 0, "NaN"),), ((1, 2, 0),)):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                stream(*rows)
        for args in (dict(pid=8), dict(chain=3)):
            with self.assertRaises(ValueError):
                stream((1, 0, 1), **args)

    def test_reject_changed_totals_and_unordered_actions(self):
        _, shown = stream((4, 0, 8), (14, 0, 2))
        active = [[0, 30_000_000]]
        expected = tails.budget.select(shown, active, frames=True)[0]
        for field in ("intervals", "over50ms", "p99Ms", "uncoveredMs"):
            edited = deepcopy(expected)
            edited[field] += 1
            with self.assertRaisesRegex(ValueError, "statistics"):
                tails.summarize("osDisplay", shown, active, active[0], edited, [])
        with self.assertRaisesRegex(ValueError, "timeline"):
            check(shown, active, [dict(time=.02), dict(time=.01)])

    def test_first_five_equal_maxima(self):
        _, shown = stream(*[(t, 0, 1) for t in range(10)])
        result = check(shown, [[0, 11_000_000]])
        self.assertEqual([r["first"]["record"] for r in result["longest"]], [1, 2, 3, 4, 5])
        self.assertEqual(result["statistics"]["intervals"], 9)


if __name__ == "__main__":
    unittest.main()
