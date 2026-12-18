"""TEST-009-04, BUD-04. Synthetic timings in ms, tolerance as a fraction."""

import math
import unittest

from compare import analyze


def sample(baseline=100, current=110, limit=110, tolerance=0.1):
    identity = dict(device="phone-a", tier="A", workload="20K", unit="ms", metric="startup")
    return dict(baseline=dict(identity, value=baseline), current=dict(identity, value=current),
                limit=limit, tolerance=tolerance)


class CompareTests(unittest.TestCase):
    def check_result(self, data, absolute, relative, ratio):
        result = analyze(data)
        self.assertIs(result["absolute_passed"], absolute)
        self.assertIs(result["relative_passed"], relative)
        self.assertIs(result["passed"], absolute and relative)
        if ratio is None:
            self.assertIsNone(result["ratio"])
        else:
            self.assertAlmostEqual(result["ratio"], ratio)

    def test_independent_absolute_and_relative_decisions(self):
        self.check_result(sample(), True, True, 0.1)
        self.check_result(sample(limit=109), False, True, 0.1)
        self.check_result(sample(current=111, limit=112), True, False, 0.11)
        self.check_result(sample(current=111), False, False, 0.11)
        self.check_result(sample(current=75), True, True, -0.25)
        self.check_result(sample(current=0, limit=0, tolerance=0), True, True, -1)

    def test_zero_baseline_has_no_ratio(self):
        self.check_result(sample(0, 0, 0, 0), True, True, None)
        self.check_result(sample(0, 0.001, 1, 10), True, False, None)
        self.check_result(sample(0, 1, 0), False, False, None)

    def test_inclusive_decimal_boundary_without_rounding_away_regressions(self):
        # Binary floating point evaluates 100 * 1.15 slightly below 115.
        self.check_result(sample(100, 115, 115, 0.15), True, True, 0.15)
        self.check_result(sample(100, math.nextafter(115.0, math.inf), 116, 0.15),
                          True, False, 0.15)
        self.check_result(sample(1.5, 1.5, 1.5, 0), True, True, 0)

    def test_every_identity_field_must_match(self):
        for field in ("device", "tier", "workload", "unit", "metric"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                data = sample()
                data["current"][field] += "-different"
                analyze(data)

    def test_missing_or_malformed_records(self):
        for key in sample():
            with self.subTest(missing=key), self.assertRaises(ValueError):
                data = sample()
                del data[key]
                analyze(data)
        for side in ("baseline", "current"):
            for value in (None, [], "", 0, False):
                with self.subTest(side=side, value=value), self.assertRaises(ValueError):
                    data = sample()
                    data[side] = value
                    analyze(data)
            for field in sample()[side]:
                with self.subTest(side=side, missing=field), self.assertRaises(ValueError):
                    data = sample()
                    del data[side][field]
                    analyze(data)
                if field != "value":
                    for value in ("", "  ", 1, True, None):
                        with self.subTest(side=side, field=field, value=value), self.assertRaises(ValueError):
                            data = sample()
                            data[side][field] = value
                            analyze(data)

    def test_invalid_numbers_are_not_budget_failures(self):
        for key in ("baseline", "current", "limit", "tolerance"):
            for value in (-1, False, True, "1", None, math.nan, math.inf, -math.inf):
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    analyze(sample(**{key: value}))
