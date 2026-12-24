"""BUD-03 actual presentation intervals. Input timestamps are in milliseconds."""

import decimal
import unittest

from present import analyze

MAX_INT64 = (1 << 63) - 1


class _StrSubclass(str):
    pass


class _DictSubclass(dict):
    pass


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

    def test_rejects_non_dict_root_and_corrupt_truncated_inputs(self):
        for payload in (None, [], '{"source":"present"', b'{"source":', 0, True,
                        _DictSubclass(source="present", timestamps_ms=[0, 16])):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                analyze(payload)
        with self.assertRaises(ValueError):
            analyze({"source": _StrSubclass("present"), "timestamps_ms": [0, 16]})

    def test_rejects_extra_keys_and_dishonest_status_fields(self):
        for extra in (
            {"status": "blocked"},
            {"status": "untested"},
            {"blocked": True},
            {"untested": True},
            {"skipped": True},
            {"simulated": True},
            {"mock": True},
            {"extrapolated": True},
            {"truncated": True},
            {"unexpected": 1},
            {1: "bad", "extra": 2},
        ):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                analyze({"source": "present", "timestamps_ms": [0, 16]} | extra)

    def test_rejects_negative_zero_overflow_and_fps_overflow(self):
        for timestamps in (
            [-0.0, 16],
            [0, MAX_INT64 + 1],
            [0, float(1 << 63)],
            [0, 1e308],
            [0, 10**400],
            [0, 1e-20],
            [0, 1e-305],
        ):
            with self.subTest(timestamps=timestamps), self.assertRaises(ValueError):
                analyze({"source": "present", "timestamps_ms": timestamps})

    def test_exact_sixty_fps_gate_does_not_round_up_to_pass(self):
        # Exact span is 50.000000000000001 ms > 50 ms for 3 intervals, so FPS < 60.
        result = analyze({"source": "present", "timestamps_ms": [9e-15, 16, 32, 50.00000000000001]})
        self.assertIs(result["passed"], False)
        with decimal.localcontext() as ctx:
            ctx.prec = 3
            boundary = analyze({"source": "present", "timestamps_ms": [100, 116.67, 150]})
        self.assertEqual(boundary["over_16_ratio"], 0.5)
        self.assertEqual(boundary["over_33_ratio"], 0.0)
        self.assertIs(boundary["passed"], False)
