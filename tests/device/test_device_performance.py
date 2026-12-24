"""No Chrome, GPU or toolchain required."""
from __future__ import annotations

import contextlib
import io
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_device_performance as ndp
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
        # Non-sequence or non-string trace inputs fail closed at index 0.
        for bad_trace in (None, 123, "b0123f85d1ed8e05", [None] * 140):
            self.assertEqual(first_difference(trace, bad_trace), 0)

    def test_fast_desktop_cannot_clear_product_gate(self):
        report = evaluate(fixtures())
        self.assertEqual(report["performanceStatus"], "blocked")
        self.assertTrue(report["performance"]["hostOnly"])
        self.assertIs(report["performance"]["physicalDeviceExecuted"], False)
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

    def test_honest_host_only_gate_rejects_forged_pass_and_inconsistent_checks(self):
        with contextlib.redirect_stdout(io.StringIO()):
            # Forged performanceStatus="pass" on host-only / missing-evidence report must fail closed (exit 1).
            forged = evaluate(fixtures())
            forged["performanceStatus"] = "pass"
            forged.update(checks=[{"ok": True}], passed=1, failed=0)
            self.assertEqual(functional_result(forged, False), 1)
            self.assertEqual(functional_result(forged, True), 1)

            # Even if missing is cleared, webgl2_draw_readback / physicalDeviceExecuted=False cannot pass product gate.
            forged_no_missing = evaluate(fixtures())
            forged_no_missing["performanceStatus"] = "pass"
            forged_no_missing["performance"]["missing"] = []
            forged_no_missing.update(checks=[{"ok": True}], passed=1, failed=0)
            self.assertEqual(functional_result(forged_no_missing, True), 1)

            # Unknown performanceStatus fails closed.
            bad_status = evaluate(fixtures())
            bad_status["performanceStatus"] = "ok"
            bad_status.update(checks=[{"ok": True}], passed=1, failed=0)
            self.assertEqual(functional_result(bad_status, False), 1)

            # Zero checks, bool failed=False, mismatched totals, or failing check item cannot pass.
            for bad_patch in (
                {"checks": [], "passed": 0, "failed": 0},
                {"checks": [{"ok": True}], "passed": 1, "failed": False},
                {"checks": [{"ok": True}], "passed": 2, "failed": 0},
                {"checks": [{"ok": False}], "passed": 1, "failed": 0},
                {"checks": [{"ok": True}, {"ok": True}], "passed": -1, "failed": 3},
            ):
                rep = evaluate(fixtures())
                rep.update(bad_patch)
                self.assertEqual(functional_result(rep, False), 1, f"patch={bad_patch!r}")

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

    def test_summarize_guards_nan_inf_negative_bool_and_empty(self):
        for bad in (
            [],
            None,
            "123",
            [float("nan")],
            [1.0, float("inf")],
            [1.0, float("-inf")],
            [-0.001],
            [True],
            [False],
            ["1.0"],
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    ndp.summarize(bad)
        # Negative zero normalizes to +0.0 without leaking -0.0.
        stats = ndp.summarize([-0.0, 2.0])
        self.assertEqual(stats["p50Ms"], 0.0)
        self.assertEqual(math.copysign(1.0, stats["p50Ms"]), 1.0)

    def test_missing_wrong_or_duplicate_tier(self):
        for rows in ([], None, "not-a-list", fixtures()[:-1], fixtures() + fixtures()):
            self.assertEqual(evaluate(rows)["performance"]["sampleStatus"], "invalid")
        self.assertEqual(TIERS, (1000, 5000, 10000, 20000, 50000))
        rows = fixtures()
        rows[2]["sprites"] = 5000
        self.assertEqual(evaluate(rows)["performance"]["sampleStatus"], "invalid")

    def test_missing_bad_timing_bool_trap_and_bad_round(self):
        for bad in (None, float("nan"), float("inf"), float("-inf"), -0.1, True, False, "1.2"):
            rows = fixtures(True)
            rows[1]["drawReadbackMs"][5] = bad
            self.assertEqual(evaluate(rows, endurance=True)["performance"]["sampleStatus"], "invalid")
        # Reject bool/float masquerading as integer metadata (False == 0, True == 1, 30.0 == 30).
        for patch in (
            {"drawReadbackMs": [1]},
            {"frames": 0},
            {"frames": 120.0},
            {"sprites": 20000.0},
            {"round": 2},
            {"round": True},
            {"glErrors": 1},
            {"glErrors": False},
        ):
            with self.subTest(patch=patch):
                rows = fixtures(True)
                rows[0].update(patch)
                self.assertEqual(evaluate(rows, endurance=True)["performance"]["sampleStatus"], "invalid")

    def test_strict_json_rejects_nan_infinity_duplicates_and_oversize(self):
        for bad in (
            '{"a": NaN}',
            '{"a": Infinity}',
            '{"a": -Infinity}',
            '{"glErrors": 1, "glErrors": 0}',
            '{"nested": {"k": 1, "k": 2}}',
            '{invalid',
            b'\xff\xfe',
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    ndp.loads_strict_json(bad)
        with self.assertRaises(TypeError):
            ndp.loads_strict_json(123)
        with self.assertRaises(ValueError):
            ndp.loads_strict_json('{"a": 1}', max_bytes=4)
        with self.assertRaises(ValueError):
            ndp.dumps_strict_json({"ms": float("nan")})
        with self.assertRaises(ValueError):
            ndp.dumps_strict_json({"ms": float("inf")})
        parsed = ndp.loads_strict_json(ndp.dumps_strict_json(fixtures()))
        self.assertEqual(ndp.evaluate_json(json.dumps(parsed))["performance"]["sampleStatus"], "complete")
        with self.assertRaises(ValueError):
            ndp.evaluate_json('[{"sprites": 1000, "sprites": 1000}]')

    def test_path_safety_blocks_traversal_forbidden_root_nul_and_non_empty(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            allowed = root / "work"
            allowed.mkdir()
            repo = root / "repo"
            repo.mkdir()
            good = ndp.validate_safe_path("sub/report.json", base_dir=allowed, forbid_under=repo)
            self.assertEqual(good, (allowed / "sub" / "report.json").resolve())

            for bad in ("", "   ", "bad\x00name.json", "bad\nname.json", "ads.json:stream", "../escape.json", "sub/../../escape.json"):
                with self.subTest(bad=bad):
                    with self.assertRaises(ValueError):
                        ndp.validate_safe_path(bad, base_dir=allowed)

            # Symlinks must be rejected by default to prevent symlink escapes.
            with mock.patch.object(Path, "is_symlink", return_value=True):
                with self.assertRaisesRegex(ValueError, "symlink"):
                    ndp.validate_safe_path("link.json", base_dir=allowed)

            # Prefix collision (e.g. work2 next to work) must not bypass base_dir containment.
            sibling = root / "work2" / "file.json"
            with self.assertRaises(ValueError):
                ndp.validate_safe_path(sibling, base_dir=allowed)

            # Output inside forbidden repo root must be rejected.
            with self.assertRaises(ValueError):
                ndp.validate_safe_path(repo / "out", forbid_under=repo)

            # must_be_empty rejects non-empty directories and regular files.
            non_empty = allowed / "non_empty"
            non_empty.mkdir()
            (non_empty / "existing.json").write_text("{}", encoding="utf-8")
            with self.assertRaises(ValueError):
                ndp.validate_safe_path(non_empty, base_dir=allowed, must_be_empty=True)
            with self.assertRaises(ValueError):
                ndp.validate_safe_path(non_empty / "existing.json", base_dir=allowed, must_be_empty=True)

            # load_strict_json_file enforces both path safety and strict JSON / size limits.
            valid_file = allowed / "ok.json"
            valid_file.write_text('{"ok": true}', encoding="utf-8")
            self.assertEqual(ndp.load_strict_json_file("ok.json", base_dir=allowed), {"ok": True})
            with self.assertRaises(ValueError):
                ndp.load_strict_json_file("ok.json", base_dir=allowed, max_bytes=4)
            with self.assertRaises(ValueError):
                ndp.load_strict_json_file("../repo/out.json", base_dir=allowed)

    def test_safe_subprocess_enforces_shell_false_args_and_timeout(self):
        # String command (shell injection surface) and empty command must be rejected.
        for bad_cmd in ("echo hi", [], [""], ["python", "arg\x00bad"]):
            with self.subTest(bad_cmd=bad_cmd):
                with self.assertRaises(ValueError):
                    ndp.run_command_safe(bad_cmd, timeout_s=5)
        for bad_timeout in (0, -1, float("nan"), float("inf"), True, 999999):
            with self.subTest(bad_timeout=bad_timeout):
                with self.assertRaises(ValueError):
                    ndp.run_command_safe([sys.executable, "-B", "-c", "pass"], timeout_s=bad_timeout)

        # Valid command runs with shell=False and PYTHONDONTWRITEBYTECODE=1.
        res = ndp.run_command_safe(
            [sys.executable, "-B", "-c", "import os, sys; print(os.environ.get('PYTHONDONTWRITEBYTECODE', ''))"],
            timeout_s=10,
        )
        self.assertEqual(res.returncode, 0)
        self.assertEqual(res.stdout.strip(), "1")

        # Timeout is enforced and raises TimeoutExpired.
        with self.assertRaises(subprocess.TimeoutExpired):
            ndp.run_command_safe(
                [sys.executable, "-B", "-c", "import time; time.sleep(5)"],
                timeout_s=0.2,
            )

    def test_zero_pycache_in_device_test_dir(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertFalse((HERE / "__pycache__").exists())

    def test_device_bench_cpp_has_zero_banned_stl_includes(self):
        banned = re.compile(
            r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
            r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|optional|variant|any|regex)>",
            re.I,
        )
        source = (HERE / "device_bench.cpp").read_text(encoding="utf-8")
        self.assertIsNone(banned.search(source))


if __name__ == "__main__":
    unittest.main()
