"""TEST-009-04 / BUD-01. All timestamps and durations are milliseconds."""

import unittest
from copy import deepcopy

from startup import analyze

MAX_INT64 = (1 << 63) - 1


class _StrSubclass(str):
    pass


class _DictSubclass(dict):
    pass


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

    def test_rejects_non_dict_root_and_corrupt_truncated_inputs(self):
        for payload in (None, [], '{"runs":[', b'{"runs":', 0, True, _DictSubclass(runs=runs())):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                analyze(payload)
        rows = runs()
        rows[0] = _DictSubclass(rows[0])
        with self.assertRaises(ValueError):
            analyze({"runs": rows})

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
            with self.subTest(top=extra), self.assertRaises(ValueError):
                analyze({"runs": runs()} | extra)
            with self.subTest(run=extra), self.assertRaises(ValueError):
                rows = runs()
                rows[3] = rows[3] | extra
                analyze({"runs": rows})

    def test_rejects_negative_zero_overflow_and_dirty_labels(self):
        for field in ("host_ms", "input_ms", "visible_ms"):
            for value in (-0.0, MAX_INT64 + 1, float(1 << 63), 1e308, 10**400):
                rows = runs()
                rows[0].update(host_ms=0, input_ms=0, visible_ms=0)
                rows[0][field] = value
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    analyze({"runs": rows})
        for bad_id in (" start-0", "start-0 ", "start-0\n", "start-0\r", "start-0\t",
                       "start-0\x00", "start-0\x7f", _StrSubclass("start-0")):
            rows = runs()
            rows[0]["id"] = bad_id
            with self.subTest(id=bad_id), self.assertRaises(ValueError):
                analyze({"runs": rows})
        for bad_cache in ("cold ", " warm", "cold\n", _StrSubclass("cold")):
            rows = runs()
            rows[0]["cache"] = bad_cache
            with self.subTest(cache=bad_cache), self.assertRaises(ValueError):
                analyze({"runs": rows})

    def test_exact_boundary_at_1500ms_does_not_round_down_to_pass(self):
        # 2500.2 - 1000.2 is 1499.9999999999998 in binary float, but exactly 1500 ms.
        rows = runs()
        rows[0].update(host_ms=1000.2, input_ms=1000.3, visible_ms=2500.2)
        result = analyze({"runs": rows})
        self.assertIs(result["passed"], False)
        self.assertEqual(result["times_ms"][0], 1500)
        self.assertEqual(result["host_to_input_ms"][0], 0.1)
        self.assertEqual(result["input_to_visible_ms"][0], 1499.9)
        self.assertEqual(result["worst_ms"], 1500)
        self.assertEqual(result["worst_id"], "start-0")

        # Tie-breaking on exact 1500 ms must preserve first-seen run even with float offsets.
        rows[1].update(host_ms=0, input_ms=0, visible_ms=1500)
        tied = analyze({"runs": rows})
        self.assertEqual(tied["worst_id"], "start-0")
        self.assertIs(tied["passed"], False)

    def test_deterministic_by_cache_key_order(self):
        rows = runs()
        rows[0]["cache"] = "warm"
        rows[1]["cache"] = "cold"
        result = analyze({"runs": rows})
        self.assertEqual(list(result["by_cache"].keys()), ["cold", "warm"])
