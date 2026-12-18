"""BUD-03 CPU frame accounting. All timestamps and durations are milliseconds."""

import unittest

from cpu import analyze


def frame(start, end, *waits):
    return {
        "input_ms": start,
        "submit_ms": end,
        "waits": [{"start_ms": lo, "end_ms": hi} for lo, hi in waits],
    }


class CpuTests(unittest.TestCase):
    def test_wait_union_and_original_frame_order(self):
        data = {"frames": [
            # The union is [10, 17] and [22, 24]. Nested and duplicate waits count once.
            frame(10, 24, (22, 24), (13, 16), (10, 14), (11, 12), (16, 17), (13, 16)),
            frame(25, 34, (28, 34), (25, 28)),
            frame(35.25, 43),
        ]}
        result = analyze(data)
        self.assertEqual(result["times_ms"], [5, 0, 7.75])
        self.assertEqual(result["max_ms"], 7.75)
        self.assertEqual(result["p95_ms"], 7.75)
        self.assertEqual(result["over_limit_indices"], [])
        self.assertIs(result["passed"], True)

    def test_each_frame_must_be_strictly_under_eight(self):
        result = analyze({"frames": [
            frame(0, 7.999), frame(10, 22, (12, 16)), frame(30, 40), frame(50, 58),
        ]})
        self.assertEqual(result["times_ms"], [7.999, 8, 10, 8])
        self.assertEqual(result["over_limit_indices"], [1, 2, 3])
        self.assertIs(result["passed"], False)

    def test_nearest_rank_p95_does_not_hide_an_outlier(self):
        frames = [frame(0, 9)] + [frame(i, i + 2) for i in range(10, 200, 10)]
        result = analyze({"frames": frames})
        self.assertEqual(result["p95_ms"], 2)
        self.assertEqual(result["max_ms"], 9)
        self.assertEqual(result["over_limit_indices"], [0])
        self.assertIs(result["passed"], False)

    def test_missing_or_malformed_samples(self):
        for data in ({}, {"frames": []}, {"frames": [None]}, {"frames": {}},
                     {"frames": [frame(0, 1), {}]}):
            with self.subTest(data=data), self.assertRaises(ValueError):
                analyze(data)
        for bad in (None, {}, "none", [0], [[]], [{}], [{"start_ms": 2}], [{"end_ms": 3}]):
            with self.subTest(waits=bad), self.assertRaises(ValueError):
                analyze({"frames": [dict(frame(1, 4), waits=bad)]})

    def test_timestamp_validation(self):
        for key in ("input_ms", "submit_ms", "start_ms", "end_ms"):
            for value in (None, False, True, -1, "2", float("nan"), float("inf"), -float("inf")):
                item = frame(0, 4, (1, 3))
                target = item if key in item else item["waits"][0]
                target[key] = value
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    analyze({"frames": [item]})
        for key in ("input_ms", "submit_ms", "waits"):
            item = frame(0, 1)
            del item[key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                analyze({"frames": [item]})

    def test_invalid_intervals_are_rejected_before_merging(self):
        for item in (frame(7, 6), frame(5, 10, (4, 6)), frame(5, 10, (8, 11)),
                     frame(5, 10, (5, 10), (9, 6))):
            with self.subTest(item=item), self.assertRaises(ValueError):
                analyze({"frames": [item]})
