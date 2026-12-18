"""TEST-009-04 / BUD-03. Event timestamps and elapsed times are milliseconds."""

import unittest
from copy import deepcopy
from itertools import permutations

from latency import analyze


def frame(session="a", index=0, times=(10, 12, 17)):
    return [
        dict(session=session, frame=index, stage=stage, t_ms=t)
        for stage, t in zip(("input", "submit", "present"), times)
    ]


class LatencyTests(unittest.TestCase):
    def test_interleaved_frames_and_reused_indices_follow_input_order(self):
        a = frame("a", 7, (8.5, 12.5, 25))
        b = frame("a", 8, (9, 10, 13))
        c = frame("b", 7, (0, 0, 0))
        data = {"events": [a[0], b[0], c[0], c[1], b[1], a[1], b[2], c[2], a[2]]}
        before = deepcopy(data)
        result = analyze(data)
        self.assertEqual(data, before)
        self.assertIs(result["passed"], True)
        self.assertEqual(result["times_ms"], [16.5, 4, 0])
        self.assertEqual(result["input_to_submit_ms"], [4, 1, 0])
        self.assertEqual(result["submit_to_present_ms"], [12.5, 3, 0])
        self.assertEqual(result["p95_ms"], 16.5)
        self.assertEqual(result["max_ms"], 16.5)

    def test_nearest_rank_excludes_single_outlier_at_twenty_samples(self):
        durations = [5000, *range(1, 20)]
        events = []
        for index, duration in enumerate(durations):
            start = index * 6000
            events.extend(frame("a", index, (start, start + 1, start + duration)))
        result = analyze({"events": events})
        self.assertEqual(result["times_ms"], durations)
        self.assertEqual(result["p95_ms"], 19)
        self.assertEqual(result["max_ms"], 5000)
        self.assertIs(result["passed"], True)

    def test_rejects_missing_duplicate_or_reordered_stages_even_when_times_tie(self):
        events = frame(times=(0, 0, 0))
        self.assertEqual(analyze({"events": events})["times_ms"], [0])
        for i in range(3):
            for variant in (events[:i] + events[i + 1:], events[:i] + [events[i]] + events[i:]):
                with self.subTest(variant=variant), self.assertRaises(ValueError):
                    analyze({"events": frame("other") + variant})
        for order in permutations(range(3)):
            if order != (0, 1, 2):
                with self.subTest(order=order), self.assertRaises(ValueError):
                    analyze({"events": [events[i] for i in order]})
        with self.assertRaises(ValueError):
            analyze({"events": events + events})

    def test_rejects_backwards_clocks_and_unmatched_completion(self):
        for times in ((5, 4, 8), (5, 9, 8)):
            with self.subTest(times=times), self.assertRaises(ValueError):
                analyze({"events": frame(times=times)})
        for key, value in (("session", "other"), ("frame", 1)):
            events = frame()
            events[-1][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                analyze({"events": events})

    def test_rejects_malformed_rows_and_fields(self):
        for data in ({}, {"events": []}, {"events": {}}, {"events": [None]}, {"events": "input"}):
            with self.subTest(data=data), self.assertRaises(ValueError):
                analyze(data)
        invalid = {
            "frame": [None, -1, 0.0, False, "0"],
            "session": [None, "", "   ", 1, True, []],
            "stage": [None, "callback", "readback", True, []],
            "t_ms": [None, -1, True, "12", float("nan"), float("inf"), -float("inf")],
        }
        for key, values in invalid.items():
            events = frame()
            del events[1][key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                analyze({"events": events})
            for value in values:
                events = frame()
                # Keep clocks equal so that a type error cannot hide behind a backwards-time failure.
                targets = events[1:2] if key == "stage" else events
                for event in targets:
                    event[key] = value
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    analyze({"events": events})
