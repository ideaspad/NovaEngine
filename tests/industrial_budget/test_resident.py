"""TEST-009-04 / BUD-02. Synthetic host residency in bytes, timestamps in ms."""

import unittest

from resident import analyze


def sample(t_ms, phase, resident_bytes):
    return {"t_ms": t_ms, "phase": phase, "resident_bytes": resident_bytes}


def trace():
    return {
        "baseline_bytes": 100,
        "samples": [
            sample(0, "empty", 90),
            sample(30_000, "empty", 80),
            sample(31_000, "game", 70),
        ],
    }


class ResidentTests(unittest.TestCase):
    def test_signed_peaks_at_exactly_thirty_seconds(self):
        result = analyze(trace())
        self.assertIs(result["passed"], True)
        self.assertEqual(result["empty_peak_bytes"], -10)
        self.assertEqual(result["game_peak_bytes"], -30)

    def test_strict_decimal_byte_limits_after_baseline_subtraction(self):
        for empty, game, passed in (
            (39_999_999, 219_999_999, True),
            (40_000_000, 219_999_999, False),
            (39_999_999, 220_000_000, False),
            (40_000_001, 220_000_001, False),
        ):
            with self.subTest(empty=empty, game=game):
                data = trace()
                data["samples"][1]["resident_bytes"] = 100 + empty
                data["samples"][2]["resident_bytes"] = 100 + game
                result = analyze(data)
                self.assertEqual(result["empty_peak_bytes"], empty)
                self.assertEqual(result["game_peak_bytes"], game)
                self.assertIs(result["passed"], passed)

    def test_repeated_phases_preserve_first_peak_time(self):
        data = trace()
        data["samples"] += [
            sample(32_000.25, "game", 700),
            sample(33_000, "empty", 500),
            sample(34_000, "game", 700),
        ]
        result = analyze(data)
        self.assertEqual(result["empty_peak_bytes"], 400)
        self.assertEqual(result["empty_peak_time_ms"], 33_000)
        self.assertEqual(result["game_peak_bytes"], 600)
        self.assertEqual(result["game_peak_time_ms"], 32_000.25)

    def test_phase_coverage_cannot_bridge_a_game_interval(self):
        rows = trace()["samples"]
        for samples in (
            None, {}, [], [None], rows[:2], rows[2:],
            [sample(0.25, "empty", 0), *rows[1:]],
            [rows[0], sample(15_000, "game", 0), rows[1], rows[2]],
        ):
            with self.subTest(samples=samples), self.assertRaises(ValueError):
                analyze({"baseline_bytes": 0, "samples": samples})

    def test_missing_fields(self):
        for field in ("baseline_bytes", "samples", "phase", "t_ms", "resident_bytes"):
            data = trace()
            target = data if field in data else data["samples"][1]
            del target[field]
            with self.subTest(field=field), self.assertRaises(ValueError):
                analyze(data)

    def test_invalid_types_values_and_global_timestamp_order(self):
        bad_numbers = (True, False, -1, None, "1", float("inf"), float("-inf"), float("nan"))
        for field, values in (
            ("baseline_bytes", (*bad_numbers, 0.5, 1.0)),
            ("resident_bytes", (*bad_numbers, 0.5, 1.0)),
            ("phase", (None, [], " ", "load", 1)),
            ("t_ms", (30_000, 29_999)),
        ):
            for value in values:
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    data = trace()
                    target = data if field in data else data["samples"][-1]
                    target[field] = value
                    analyze(data)

        # An otherwise valid empty interval must not make bool or negative starts legal.
        for start in bad_numbers:
            with self.subTest(start=start), self.assertRaises(ValueError):
                data = trace()
                data["samples"][0]["t_ms"] = start
                data["samples"][1]["t_ms"] = 30_100
                analyze(data)
