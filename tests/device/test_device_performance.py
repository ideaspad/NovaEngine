"""No Chrome, GPU or toolchain required."""
import contextlib
import io
import unittest

from nova_device_performance import TIERS, evaluate, functional_result, reference_trace, first_difference


def fixtures(endurance=False):
    return [{"sprites": size, "frames": n, "round": group, "glErrors": 0, "drawReadbackMs": [1.0] * n}
            for n in [120 if endurance else 30]
            for group, size in enumerate([20000] * 5 if endurance else TIERS, 1)]


class PerformanceTests(unittest.TestCase):
    def test_starfield_input_boundaries_and_truncation(self):
        trace = reference_trace()
        self.assertEqual(len(trace), 140)
        self.assertEqual([trace[i] for i in (0, 9, 10, 34, 35, 69, 70, 139)], [
            "b0123f85d1ed8e05", "ca7b911fd2d93341", "72acdd62e01714ae", "cb1dc2a6001daca6",
            "b1935c4690adbfdd", "e9bf5b53dd7c1387", "654abaed00eae729", "6605a82a1f1e7256"])
        self.assertIsNone(first_difference(trace, trace))
        self.assertEqual(first_difference(trace, trace[:-1]), 139)
        self.assertEqual(first_difference(trace, trace + trace[:1]), 140)
        # A single wrong step must fail, even when the terminal fingerprint matches.
        delayed = trace.copy()
        delayed[10] = trace[9]
        self.assertEqual(first_difference(trace, delayed), 10)

    def test_fast_desktop_cannot_clear_product_gate(self):
        report = evaluate(fixtures())
        self.assertEqual(report["performanceStatus"], "blocked")
        self.assertEqual(report["performance"]["sampleStatus"], "complete")
        self.assertEqual(report["performance"]["diagnosticStatus"], "within_reference")
        self.assertIn("mobile_browser_ios_safari", report["performance"]["missing"])
        self.assertFalse(any("wechat" in m for m in report["performance"]["missing"]))
        report.update(checks=[{}], passed=1, failed=0)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(functional_result(report, False), 0)
            self.assertEqual(functional_result(report, True), 2)
            report.update(passed=0, failed=1)
            self.assertEqual(functional_result(report, True), 1)

    def test_exact_cpu_limit_is_flagged_even_with_fast_p95(self):
        rows = fixtures()
        rows[-1]["drawReadbackMs"][3] = 8.0
        perf = evaluate(rows)["performance"]
        self.assertEqual(perf["diagnosticStatus"], "over_reference")
        self.assertEqual(perf["samples"][-1]["atLeast8MsIndices"], [3])
        self.assertEqual(rows[-1]["p95Ms"], 1.0)
        self.assertEqual(rows[-1]["drawReadbackMs"][3], 8.0)

    def test_long_frame_ratios_and_nearest_rank(self):
        rows = fixtures(True)
        rows[2]["drawReadbackMs"][:4] = [16.67, 16.68, 33.33, 40.0]
        sample = evaluate(rows, endurance=True)["performance"]["samples"][2]
        self.assertEqual(sample["maxMs"], 40.0)
        self.assertEqual(sample["p99Ms"], 33.33)
        self.assertEqual(sample["over16_67MsRatio"], 3 / 120)
        self.assertEqual(sample["over33_33MsRatio"], 1 / 120)

    def test_missing_wrong_or_duplicate_tier(self):
        for rows in ([], fixtures()[:-1], fixtures() + fixtures()):
            self.assertEqual(evaluate(rows)["performance"]["sampleStatus"], "invalid")
        self.assertEqual(TIERS, (1000, 5000, 10000, 20000, 50000))
        rows = fixtures()
        rows[2]["sprites"] = 5000
        self.assertEqual(evaluate(rows)["performance"]["sampleStatus"], "invalid")

    def test_missing_bad_timing_and_bad_round(self):
        for bad in (None, float("nan"), float("inf"), -0.1, True, "1.2"):
            rows = fixtures(True)
            rows[1]["drawReadbackMs"][5] = bad
            self.assertEqual(evaluate(rows, endurance=True)["performance"]["sampleStatus"], "invalid")
        for patch in ({"drawReadbackMs": [1]}, {"frames": 0}, {"round": 2}, {"glErrors": 1}):
            rows = fixtures(True)
            rows[0].update(patch)
            self.assertEqual(evaluate(rows, endurance=True)["performance"]["sampleStatus"], "invalid")
