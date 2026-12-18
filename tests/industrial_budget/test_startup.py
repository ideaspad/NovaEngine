"""TEST-009-04 / BUD-01. All timestamps and durations are milliseconds."""

import unittest
from copy import deepcopy

from startup import analyze


def runs():
    # Each fresh process has its own clock. Host offsets must not count as launch time.
    return [
        dict(id=f"start-{i}", cache="warm" if i % 2 else "cold", local=True, fresh=True,
             host_ms=2000 - i, input_ms=2100 - i, visible_ms=2200, correct=True)
        for i in range(20)
    ]


class StartupTests(unittest.TestCase):
    def test_host_to_feedback_in_input_order_and_by_cache(self):
        rows = runs()
        rows[2]["visible_ms"] = rows[2]["host_ms"] + 1499.75
        rows[9]["visible_ms"] = rows[9]["host_ms"] + 1499.75
        before = deepcopy(rows)
        result = analyze({"runs": rows})
        self.assertEqual(rows, before)
        times = [r["visible_ms"] - r["host_ms"] for r in rows]
        self.assertEqual(result["times_ms"], times)
        self.assertEqual(result["host_to_input_ms"], [100] * 20)
        self.assertEqual(result["input_to_visible_ms"], [t - 100 for t in times])
        self.assertEqual(result["worst_ms"], 1499.75)
        self.assertEqual(result["worst_id"], "start-2")
        self.assertIs(result["passed"], True)
        for cache, index in (("cold", 0), ("warm", 1)):
            stats = result["by_cache"][cache]
            self.assertEqual(stats["times_ms"], times[index::2])
            self.assertEqual(stats["count"], 10)
            self.assertEqual(stats["worst_ms"], 1499.75)
            self.assertEqual(stats["worst_id"], "start-9" if index else "start-2")

    def test_equal_timestamps_and_one_cache_are_valid(self):
        rows = runs()
        for r in rows:
            r.update(cache="cold", host_ms=0, input_ms=0, visible_ms=0)
        result = analyze({"runs": rows})
        self.assertEqual(result["times_ms"], [0] * 20)
        self.assertEqual(result["worst_id"], "start-0")
        self.assertIs(result["passed"], True)

    def test_one_failure_cannot_be_hidden_by_the_median(self):
        for duration, correct in ((1500, True), (1500.25, True), (120, False)):
            with self.subTest(duration=duration, correct=correct):
                rows = runs()
                rows[-1].update(visible_ms=rows[-1]["host_ms"] + duration, correct=correct)
                result = analyze({"runs": rows})
                self.assertIs(result["passed"], False)
                self.assertEqual(result["times_ms"][-1], duration)
                self.assertIs(result["by_cache"]["warm"]["passed"], False)
                self.assertIs(result["by_cache"]["cold"]["passed"], True)

    def test_requires_twenty_independent_samples(self):
        extra = dict(runs()[0], id="start-20")
        for invalid in ({}, {"runs": None}, {"runs": []}, {"runs": runs()[:-1]},
                        {"runs": runs() + [extra]}, {"runs": runs()[:-1] + [None]},
                        {"runs": tuple(runs())}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                analyze(invalid)

    def test_each_field_is_mandatory(self):
        for key in runs()[0]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                rows = runs()
                del rows[17][key]
                analyze({"runs": rows})

    def test_boolean_is_not_a_timestamp_even_when_order_is_valid(self):
        for field in ("host_ms", "input_ms", "visible_ms"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                rows = runs()
                rows[0].update(host_ms=1, input_ms=1, visible_ms=1)
                rows[0][field] = True
                analyze({"runs": rows})

    def test_rejects_invalid_evidence(self):
        invalid = {
            "id": ["", "  ", 7, "start-0"],
            "cache": ["hot", None, [], True],
            "correct": [0, 1, "true", None],
            "local": [False, 1, "yes"],
            "fresh": [False, 1, "yes"],
            "host_ms": [2100],  # Run 17 receives input at 2083 ms.
            "input_ms": [1982, 2201],
            "visible_ms": [2082],
        }
        for field in ("host_ms", "input_ms", "visible_ms"):
            invalid[field].extend([True, -1, "5", None, float("nan"), float("inf"), -float("inf")])
        for field, values in invalid.items():
            for value in values:
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    rows = runs()
                    rows[17][field] = value
                    analyze({"runs": rows})
