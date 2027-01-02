"""Use synthetic clocks for interval context. No live desktop required."""
import unittest

import stall_context as context
import tails
from test_tails import stream


def gc(begin, end, value):
    return dict(beginNs=begin, endNs=end, allocated=value*32, pause=value/1000, gc=[value, 1, 0])


def example():
    stamps = [(2, 0, 1), (12, 1, 0), (155, 0, 7)]
    _, series = stream(*stamps)
    active = [[0, 180_000_000]]
    expected = tails.budget.select(series, active, frames=True)[0]
    gap = tails.summarize("osDisplay", series, active, active[0], expected, [])["longest"][0]
    rows = [dict(ProcessID="7", QPCTime=str(t), Dropped=str(drop), msUntilDisplayed=str(delay),
                 msInPresentAPI=".217", PresentMode="flip") for t, drop, delay in stamps]
    return gap, rows, active


class Context(unittest.TestCase):
    def test_display_interval_is_distinct_from_api_and_call_spacing(self):
        gap, rows, active = example()
        data = context.explain(gap, rows, 1000, 7, active, [])
        self.assertEqual((data["intervalNs"], data["largestCallSpacingNs"], data["maxApiNs"]),
                         (159_000_000, 143_000_000, 217_000))
        self.assertEqual(data["largestSpacingAfterRecord"], 2)
        self.assertIsNone(data["calls"][1]["displayedNs"])
        self.assertIsNone(data["runtime"])

    def test_no_missing_data_row_or_mixed_process(self):
        for i, change in ((0, dict(QPCTime="3")), (1, dict(ProcessID="99")),
                          (1, dict(Dropped="0", msUntilDisplayed="1")), (1, dict(msInPresentAPI="-1")),
                          (2, dict(msInPresentAPI="nan")), (2, dict(PresentMode="other"))):
            gap, rows, active = example()
            rows[i].update(change)
            with self.subTest(i=i, change=change), self.assertRaises(ValueError):
                context.explain(gap, rows, 1000, 7, active, [])

    def test_no_runtime_borrow_before_foreground(self):
        gap, rows, active = example()
        active[0][0] = 2_500_000
        result = context.explain(gap, rows, 1000, 7, active, [gc(0, 1, 0), gc(163_000_000, 164_000_000, 1)])
        self.assertTrue(result["earlierSubmission"])
        self.assertIsNone(result["runtime"])
        active[0][1] = 161_000_000
        with self.assertRaises(ValueError):
            context.explain(gap, rows, 1000, 7, active, [])

    def test_runtime_brackets_keep_uncertainty(self):
        readings = [gc(1, 2, 0), gc(4, 7, 1), gc(8, 9, 1), gc(13, 14, 2)]
        data = context.bracket(readings, [0, 15], 5, 11)
        self.assertEqual((data["pauseMs"], data["allocatedBytes"], data["collections"],
                          data["readingsBetween"]), (2, 64, [2, 0, 0], 2))
        self.assertIsNone(context.bracket(readings, [0, 13], 5, 11))
        self.assertIsNone(context.bracket(readings, [3, 15], 5, 11))

    def test_counter_regression(self):
        with self.assertRaises(ValueError):
            context.bracket([gc(1, 2, 8), gc(5, 6, 1)], [0, 7], 3, 4)

    def test_all_slow_and_only_five_by_default(self):
        _, shown = stream(*[(t, 0, 1) for t in (0, 101, 202, 303, 404, 505, 606, 706)])
        active = [[0, 800_000_000]]
        expected = tails.budget.select(shown, active, frames=True)[0]
        args = "osDisplay", shown, active, active[0], expected, []
        self.assertEqual(len(tails.summarize(*args)["longest"]), 5)
        expanded = tails.summarize(*args, include_slow=True)
        self.assertEqual(len(expanded["longest"]), 6)
        self.assertEqual(expanded["statistics"], expected)


if __name__ == "__main__":
    unittest.main()
