"""BUD-02 同时刻归因。时间为毫秒，计数为字节。"""

import unittest

from domains import analyze


def sample(t_ms, total, cpu=0, gpu=0, third=0, staging=0):
    return dict(t_ms=t_ms, total_bytes=total, cpu_bytes=cpu, gpu_bytes=gpu,
                third_party_bytes=third, staging_bytes=staging)


class DomainTests(unittest.TestCase):
    def test_first_total_peak_uses_same_sample_for_attribution(self):
        result = analyze({"samples": [
            sample(0, 90, cpu=80),
            sample(1.25, 100, 10, 40, 20, 5),
            sample(2, 100, gpu=100),
            sample(3, 99, third=99),
            sample(4, 98, staging=98),
        ]})
        self.assertIs(result["passed"], True)
        self.assertEqual(result["peak_bytes"], 100)
        self.assertEqual(result["peak_time_ms"], 1.25)
        self.assertEqual(result["unattributed_bytes"], 25)
        self.assertEqual(result["domain_peaks_bytes"], {
            "cpu_bytes": 80, "gpu_bytes": 100,
            "third_party_bytes": 99, "staging_bytes": 98,
        })

    def test_zero_and_exact_counts(self):
        for total in (0, 2**53 + 1):
            with self.subTest(total=total):
                result = analyze({"samples": [sample(0, total, cpu=total)]})
                self.assertIs(result["passed"], True)
                self.assertEqual(result["peak_bytes"], total)
                self.assertEqual(result["peak_time_ms"], 0)
                self.assertEqual(result["unattributed_bytes"], 0)

    def test_overcount_in_non_peak_is_invalid(self):
        with self.assertRaises(ValueError):
            analyze({"samples": [sample(0, 100), sample(1, 9, 1, 2, 3, 4)]})

    def test_reject_missing_and_malformed_samples(self):
        for data in ({}, {"samples": []}, {"samples": None}, {"samples": {}},
                     {"samples": [None]}, {"samples": [sample(0, 0), {}]}):
            with self.subTest(data=data), self.assertRaises(ValueError):
                analyze(data)

    def test_missing_is_not_zero_and_numbers_have_strict_types(self):
        row = sample(0, 10)
        for field in row:
            missing = row.copy()
            del missing[field]
            with self.subTest(missing=field), self.assertRaises(ValueError):
                analyze({"samples": [missing]})
            invalid = [True, False, -1, None, "0", float("nan"), float("inf")]
            if field != "t_ms":
                invalid.append(1.0)
            for value in invalid:
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    analyze({"samples": [row | {field: value}]})

    def test_timestamps_must_strictly_increase(self):
        for second in (0.5, 1):
            with self.subTest(second=second), self.assertRaises(ValueError):
                analyze({"samples": [sample(1, 10), sample(second, 20)]})

    def test_rejects_non_dict_and_unexpected_schema_keys(self):
        for bad in (None, [], "samples", 42, True):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                analyze(bad)
        for extra in ({"extra": 1}, {"mock": True}, {"passed": True}):
            with self.subTest(top_extra=extra), self.assertRaises(ValueError):
                analyze({"samples": [sample(0, 10)]} | extra)
        for extra in ({"leak_bytes": 1}, {"extra": 0}, {"unattributed_bytes": 0}):
            with self.subTest(sample_extra=extra), self.assertRaises(ValueError):
                analyze({"samples": [sample(0, 10) | extra]})

    def test_rejects_u64_overflow_and_negative_zero_timestamps(self):
        u64_max = (1 << 64) - 1
        result = analyze({"samples": [sample(0.0, u64_max, cpu=u64_max)]})
        self.assertIs(result["passed"], True)
        self.assertEqual(result["peak_bytes"], u64_max)
        self.assertEqual(result["unattributed_bytes"], 0)

        overflow = 1 << 64
        row = sample(0, 10)
        for field in ("total_bytes", "cpu_bytes", "gpu_bytes", "third_party_bytes", "staging_bytes"):
            with self.subTest(overflow_field=field), self.assertRaises(ValueError):
                analyze({"samples": [row | {field: overflow}]})
        for bad_t in (-0.0, overflow, float(1 << 64), 1e308, float("-inf")):
            with self.subTest(bad_t=bad_t), self.assertRaises(ValueError):
                analyze({"samples": [sample(bad_t, 10)]})
