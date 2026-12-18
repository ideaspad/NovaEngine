"""BUD-03 actual presentation intervals. Input timestamps are in milliseconds."""

import unittest

from present import analyze


class PresentTests(unittest.TestCase):
    def test_exactly_sixty_fps_despite_a_long_interval(self):
        # Three intervals in 50 ms. The candidate tail limits are reported separately.
        result = analyze({"source": "present", "timestamps_ms": [250, 258, 292, 300]})
        self.assertAlmostEqual(result["fps"], 60)
        self.assertIs(result["passed"], True)
        self.assertEqual(result["p50_ms"], 8)
        self.assertEqual(result["p95_ms"], 34)
        self.assertEqual(result["p99_ms"], 34)
        self.assertAlmostEqual(result["over_16_ratio"], 1 / 3)
        self.assertAlmostEqual(result["over_33_ratio"], 1 / 3)
        self.assertIs(result["over_16_candidate_passed"], False)
        self.assertIs(result["over_33_candidate_passed"], False)

    def test_candidate_boundaries_and_nonzero_time_origin(self):
        # 50/1000 exceed 16.67 ms and 1/1000 exceeds 33.33 ms.
        timestamps = [100, 116.67, 150]
        for interval in [34] + [17] * 48 + [10] * 949:
            timestamps.append(timestamps[-1] + interval)
        result = analyze({"source": "present", "timestamps_ms": timestamps})
        self.assertAlmostEqual(result["over_16_ratio"], 0.05)
        self.assertAlmostEqual(result["over_33_ratio"], 0.001)
        self.assertIs(result["over_16_candidate_passed"], True)
        self.assertIs(result["over_33_candidate_passed"], True)

    def test_two_timestamps_and_strict_interval_thresholds(self):
        for interval, over_16, over_33, passed in (
            (16, 0, 0, True),
            (16.67, 0, 0, False),
            (16.6701, 1, 0, False),
            (33.33, 1, 0, False),
            (33.3301, 1, 1, False),
        ):
            with self.subTest(interval=interval):
                result = analyze({"source": "present", "timestamps_ms": [0, interval]})
                self.assertAlmostEqual(result["fps"], 1000 / interval)
                self.assertIs(result["passed"], passed)
                self.assertEqual(result["over_16_ratio"], over_16)
                self.assertEqual(result["over_33_ratio"], over_33)
                for key in ("p50_ms", "p95_ms", "p99_ms"):
                    self.assertAlmostEqual(result[key], interval)

    def test_nearest_rank_on_intervals_not_timestamps(self):
        timestamps = [1000]
        for interval in range(100, 0, -1):
            timestamps.append(timestamps[-1] + interval)
        result = analyze({"source": "present", "timestamps_ms": timestamps})
        self.assertEqual(result["p50_ms"], 50)
        self.assertEqual(result["p95_ms"], 95)
        self.assertEqual(result["p99_ms"], 99)
        self.assertAlmostEqual(result["fps"], 100000 / 5050)
        self.assertAlmostEqual(result["over_16_ratio"], 0.84)
        self.assertAlmostEqual(result["over_33_ratio"], 0.67)
        self.assertIs(result["passed"], False)

    def test_missing_or_non_present_measurements_are_rejected(self):
        for data in ({}, {"source": "present"}, {"timestamps_ms": [0, 1]}):
            with self.subTest(data=data), self.assertRaises(ValueError):
                analyze(data)
        for source in ("callback", "submit", "readback", "present ", None, True, ["present"]):
            with self.subTest(source=source), self.assertRaises(ValueError):
                analyze({"source": source, "timestamps_ms": [0, 1]})

    def test_requires_strictly_increasing_finite_nonnegative_times(self):
        for timestamps in (
            None, "12", (0, 1), [], [0], [0, 1, 1], [0, 5, 4], [-1, 0],
            [False, 1], [0, True], [0, "1"], [0, None], [0, float("inf")],
            [float("-inf"), 1], [0, float("nan"), 1],
        ):
            with self.subTest(timestamps=timestamps), self.assertRaises(ValueError):
                analyze({"source": "present", "timestamps_ms": timestamps})
