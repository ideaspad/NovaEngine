"""Unit tests for ci/perf_regression_gate.py and ci/perf_baseline.json (ADR-0021 core WASM)."""
from __future__ import annotations

import copy
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

CI_DIR = Path(__file__).resolve().parent
if str(CI_DIR) not in sys.path:
    sys.path.insert(0, str(CI_DIR))

import perf_regression_gate as gate  # noqa: E402


def _safe_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def _create_dir_link(link_path: Path, target_dir: Path) -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["cmd.exe", "/c", "mklink", "/J", str(link_path), str(target_dir)],
            shell=False,
            capture_output=True,
            text=True,
            timeout=15,
            env=_safe_env(),
            check=False,
        )
        return proc.returncode == 0
    try:
        os.symlink(target_dir, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


def _remove_dir_link(link_path: Path) -> None:
    if os.name == "nt" and link_path.exists():
        subprocess.run(
            ["cmd.exe", "/c", "rmdir", str(link_path)],
            shell=False,
            capture_output=True,
            text=True,
            timeout=15,
            env=_safe_env(),
            check=False,
        )
    elif link_path.is_symlink():
        link_path.unlink()


def _make_passing_flat_metrics(baseline_cfg: dict) -> dict[str, dict]:
    return {
        suite: {name: spec["baseline"] for name, spec in cfg["metrics"].items()}
        for suite, cfg in baseline_cfg["suites"].items()
    }


def _make_sample_real_artifacts() -> dict[str, object]:
    wasm_budget = {
        "ok": True,
        "scopeHonesty": {"desktopChromeWebGL2Verified": True, "mobileBrowserWebGL2Verified": False},
        "chrome": {"tier_a": {"ok": True}, "tier_b": {"ok": True}},
        "sizes": {
            "tier_a": {
                "wasm": {"brotliBytes": 325320},
                "firstLoadBrotliBytes": 350790,
            },
            "tier_b": {
                "wasm": {"brotliBytes": 831666},
                "firstLoadBrotliBytes": 902955,
            },
        },
        "linkerMaps": {
            "tier_a": {"totalHits": 0},
            "tier_b": {"totalHits": 0},
        },
    }
    check02 = {
        "baseline_digest": "0123abcd",
        "runs": {
            "wasm": {
                "metrics": {
                    "CHECK02_S1_STAGING": {
                        "natural_transient_delta": "0",
                        "sync_transient_delta": "0",
                        "race_overshoot": "0",
                        "wasted_allocs": "0",
                    },
                    "CHECK02_S2_EVICT4096_FULL": {
                        "scan_passes": "1",
                        "slot_scans": "4096",
                        "p50_us": "910.40",
                    },
                    "CHECK02_PASS": {"leaks": "0", "checks": "15", "digest": "0123abcd"},
                }
            },
        }
    }
    for name in ("wasm_address", "wasm_undefined"):
        check02["runs"][name] = copy.deepcopy(check02["runs"]["wasm"])
    return {
        "wasm_budget_2d": wasm_budget,
        "check02_asset_evict": check02,
    }


class PerfRegressionGateTests(unittest.TestCase):
    def setUp(self) -> None:
        self.baseline = gate.load_baseline(gate.DEFAULT_BASELINE)
        self.passing = _make_passing_flat_metrics(self.baseline)

    def test_committed_baseline_covers_all_required_core_suites(self) -> None:
        self.assertEqual(set(self.baseline["suites"]), set(gate.SUPPORTED_SUITES))
        self.assertEqual(self.baseline["scope_honesty"]["physical_wechat_verified"], False)
        wasm_metrics = self.baseline["suites"]["wasm_budget_2d"]["metrics"]
        for key in ("tier_a_wasm_brotli_bytes", "tier_a_first_load_brotli_bytes",
                    "tier_b_wasm_brotli_bytes", "tier_b_first_load_brotli_bytes"):
            self.assertEqual(wasm_metrics[key]["hard_max"], 1200000)
            self.assertEqual(wasm_metrics[key]["max_regression_pct"], 10.0)
        for key in ("tier_a_forbidden_compiler_symbols", "tier_b_forbidden_compiler_symbols"):
            self.assertEqual(wasm_metrics[key]["baseline"], 0)
            self.assertEqual(wasm_metrics[key]["hard_max"], 0)
        check02_metrics = self.baseline["suites"]["check02_asset_evict"]["metrics"]
        self.assertFalse(any(k.startswith("native_") for k in check02_metrics))
        self.assertIn("archived_adr0021_native_metrics", self.baseline["suites"]["check02_asset_evict"])
        self.assertEqual(check02_metrics["wasm_scan_passes"]["hard_min"], 1)
        self.assertEqual(check02_metrics["wasm_scan_passes"]["hard_max"], 1)
        self.assertEqual(check02_metrics["wasm_slot_scans"]["hard_max"], 4096)
        self.assertEqual(check02_metrics["wasm_evict4096_p50_us"]["hard_max"], 10000.0)
        self.assertEqual(check02_metrics["wasm_evict4096_p50_us"]["max_regression_pct"], 50.0)
        self.assertTrue(check02_metrics["wasm_race_overshoot_bytes"]["zero_overshoot"])

    def test_exact_baseline_and_improvements_pass(self) -> None:
        rep = gate.evaluate(self.baseline, self.passing, require_all_suites=True)
        self.assertTrue(rep["ok"])
        self.assertEqual(rep["failed_metrics"], 0)
        self.assertEqual(rep["passed_metrics"], rep["total_metrics"])

        improved = copy.deepcopy(self.passing)
        improved["wasm_budget_2d"]["tier_a_wasm_brotli_bytes"] = 320000
        improved["check02_asset_evict"]["wasm_evict4096_p50_us"] = 910.4
        rep2 = gate.evaluate(self.baseline, improved, require_all_suites=True)
        self.assertTrue(rep2["ok"])

    def test_fixed_performance_denominator_and_retired_inputs(self) -> None:
        rep = gate.evaluate(self.baseline, self.passing, require_all_suites=True)
        self.assertEqual(rep["total_metrics"], 14)
        self.assertFalse(gate.evaluate(self.baseline, {})["ok"])
        self.passing["check02_asset_evict"]["native_slot_scans"] = 4
        rep = gate.evaluate(self.baseline, self.passing, require_all_suites=True)
        self.assertFalse(rep["ok"])
        self.assertIn("check02_asset_evict.native_slot_scans", rep["unknown_metrics"])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.json"
            for mutate in (
                lambda suites: suites.pop("check02_asset_evict"),
                lambda suites: suites.update(showcase={}),
                lambda suites: suites["check02_asset_evict"]["metrics"].pop("wasm_slot_scans"),
                lambda suites: suites["check02_asset_evict"]["metrics"].update(native_slot_scans={}),
            ):
                baseline = copy.deepcopy(self.baseline)
                mutate(baseline["suites"])
                path.write_text(json.dumps(baseline), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gate.load_baseline(path)

    def test_wrong_profiles_empty_and_mixed_digests_rejected(self) -> None:
        samples = _make_sample_real_artifacts()
        budget = samples["wasm_budget_2d"]
        with self.assertRaises(ValueError):
            gate.extract_wasm_budget_2d(dict(budget, ok=False))
        with self.assertRaisesRegex(ValueError, "Chrome"):
            gate.extract_wasm_budget_2d(dict(budget, chrome={}))
        with self.assertRaisesRegex(ValueError, "Chrome"):
            gate.extract_wasm_budget_2d(dict(
                budget,
                scopeHonesty={"desktopChromeWebGL2Verified": True, "mobileBrowserWebGL2Verified": True},
            ))
        with self.assertRaisesRegex(ValueError, "Chrome"):
            gate.extract_wasm_budget_2d(dict(
                budget,
                chrome={"tier_a": {"ok": True}, "tier_b": {"ok": False}},
            ))
        bad_budget = copy.deepcopy(budget)
        bad_budget["sizes"]["native"] = {}
        with self.assertRaises(ValueError):
            gate.extract_wasm_budget_2d(bad_budget)
        for mutate in (
            lambda runs: runs.update(native={}),
            lambda runs: runs.update({"windows-x64-mingw": {}}),
            lambda runs: runs.pop("wasm_address"),
            lambda runs: runs.pop("wasm_undefined"),
            lambda runs: runs["wasm"]["metrics"]["CHECK02_PASS"].update(checks="0"),
            lambda runs: runs["wasm"]["metrics"]["CHECK02_PASS"].update(checks="NaN"),
            lambda runs: runs["wasm_address"]["metrics"]["CHECK02_PASS"].update(digest="other"),
        ):
            data = copy.deepcopy(samples["check02_asset_evict"])
            mutate(data["runs"])
            with self.assertRaises(ValueError):
                gate.extract_check02_asset_evict(data)
        for bad_digest in ("", "   ", None, True, 12345):
            data = copy.deepcopy(samples["check02_asset_evict"])
            data["baseline_digest"] = bad_digest
            with self.subTest(bad_digest=bad_digest), self.assertRaises(ValueError):
                gate.extract_check02_asset_evict(data)

    def test_batch_identity_and_source_modes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            samples = _make_sample_real_artifacts()
            for subdir in ("", "run"):
                paths = {}
                plan = {"revision": "r1", "batch_id": "b1"}
                for name, data in samples.items():
                    path = root / "batch" / name / subdir / "summary.json"
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(json.dumps(data), encoding="utf-8")
                    paths[name] = path
                    if subdir:
                        (root / "batch" / "plan.json").write_text(json.dumps(plan), encoding="utf-8")
                        audit = {**plan, "summary_sha256": sha256(path.read_bytes()).hexdigest()}
                        audit_path = path.parent.parent / "audit.json"
                        audit_path.write_text(json.dumps(audit), encoding="utf-8")
                if not subdir:
                    with self.assertRaisesRegex(ValueError, "performance_inputs"):
                        gate._load_artifacts(paths)
                    manifest = root / "batch/performance_inputs.json"
                    hashes = {k: sha256(v.read_bytes()).hexdigest() for k, v in paths.items()}
                    manifest.write_text(json.dumps({**plan, "sha256": hashes}), encoding="utf-8")
                measured, sources = gate._load_artifacts(paths)
                self.assertEqual(set(measured), set(samples))
                self.assertEqual(len(sources["check02_asset_evict"]["sha256"]), 64)
                with self.assertRaisesRegex(ValueError, "batch directories"):
                    gate._load_artifacts(dict(paths, wasm_budget_2d=root / "other" / "budget" / "summary.json"))
                if subdir:
                    for key in ("revision", "batch_id", "summary_sha256"):
                        audit_path.write_text(json.dumps({**audit, key: "wrong"}), encoding="utf-8")
                        with self.assertRaisesRegex(ValueError, key):
                            gate._load_artifacts(paths)
                    audit_path.write_text(json.dumps(audit), encoding="utf-8")
                    path.write_bytes(path.read_bytes() + b" ")
                    with self.assertRaisesRegex(ValueError, "summary_sha256"):
                        gate._load_artifacts(paths)
                    continue
                path.write_bytes(path.read_bytes() + b" ")
                with self.assertRaisesRegex(ValueError, "sha256"):
                    gate._load_artifacts(paths)
                manifest.unlink()
                for key in ("revision", "batch_id", "build_id"):
                    for index, (name, path) in enumerate(paths.items()):
                        path.write_text(json.dumps({**samples[name], key: str(index)}), encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, key):
                        gate._load_artifacts(paths)
        for args in (["--self-test", "--require-all-suites"], ["--metrics-json", "x", "--check02", "y"]):
            with self.assertRaises(SystemExit) as caught:
                gate.main(args)
            self.assertEqual(caught.exception.code, 2)

    def test_within_tolerance_jitter_passes(self) -> None:
        jitter = copy.deepcopy(self.passing)
        jitter["wasm_budget_2d"]["tier_a_wasm_brotli_bytes"] = int(325320 * 1.05)
        jitter["check02_asset_evict"]["wasm_evict4096_p50_us"] = 1500.0  # +28.9% <= +50%
        rep = gate.evaluate(self.baseline, jitter, require_all_suites=True)
        self.assertTrue(rep["ok"])

    def test_exact_boundary_pass_and_fail_thresholds(self) -> None:
        # Exact upper boundaries pass; +epsilon above threshold fails closed.
        at_limit = copy.deepcopy(self.passing)
        at_limit["wasm_budget_2d"]["tier_a_wasm_brotli_bytes"] = 325320 * 1.10
        at_limit["wasm_budget_2d"]["tier_b_first_load_brotli_bytes"] = 902955 * 1.10
        at_limit["check02_asset_evict"]["wasm_evict4096_p50_us"] = 1163.6 * 1.50
        at_limit["check02_asset_evict"]["wasm_slot_scans"] = 4096
        at_limit["check02_asset_evict"]["wasm_scan_passes"] = 1
        self.assertTrue(gate.evaluate(self.baseline, at_limit, require_all_suites=True)["ok"])

        for suite, metric, value, expected_reason in (
            ("wasm_budget_2d", "tier_a_wasm_brotli_bytes", 325320 * 1.10 + 1, "REGRESSION_EXCEEDED"),
            ("wasm_budget_2d", "tier_b_first_load_brotli_bytes", 902955 * 1.10 + 1, "REGRESSION_EXCEEDED"),
            ("wasm_budget_2d", "tier_a_forbidden_compiler_symbols", 1, "BUDGET_EXCEEDED"),
            ("wasm_budget_2d", "tier_b_forbidden_compiler_symbols", 1, "BUDGET_EXCEEDED"),
            ("check02_asset_evict", "wasm_scan_passes", 2, "BUDGET_EXCEEDED"),
            ("check02_asset_evict", "wasm_evict4096_p50_us", 1163.6 * 1.50 + 0.01, "REGRESSION_EXCEEDED"),
            ("check02_asset_evict", "wasm_evict4096_p50_us", 10000.01, "BUDGET_EXCEEDED"),
        ):
            with self.subTest(suite=suite, metric=metric, value=value):
                case = copy.deepcopy(self.passing)
                case[suite][metric] = value
                rep = gate.evaluate(self.baseline, case, require_all_suites=True)
                self.assertFalse(rep["ok"])
                self.assertTrue(any(expected_reason in " ".join(f["reasons"]) for f in rep["failures"]))

    def test_hard_budget_exceeded_rejected(self) -> None:
        bad_wasm = copy.deepcopy(self.passing)
        bad_wasm["wasm_budget_2d"]["tier_b_first_load_brotli_bytes"] = 1_200_001
        rep = gate.evaluate(self.baseline, bad_wasm, require_all_suites=True)
        self.assertFalse(rep["ok"])
        self.assertTrue(any("BUDGET_EXCEEDED" in " ".join(f["reasons"]) for f in rep["failures"]))

        bad_scans = copy.deepcopy(self.passing)
        bad_scans["check02_asset_evict"]["wasm_slot_scans"] = 4097
        rep2 = gate.evaluate(self.baseline, bad_scans, require_all_suites=True)
        self.assertFalse(rep2["ok"])
        self.assertTrue(any("BUDGET_EXCEEDED" in " ".join(f["reasons"]) for f in rep2["failures"]))

        zero_passes = copy.deepcopy(self.passing)
        zero_passes["check02_asset_evict"]["wasm_scan_passes"] = 0
        rep3 = gate.evaluate(self.baseline, zero_passes, require_all_suites=True)
        self.assertFalse(rep3["ok"])
        self.assertTrue(any("BELOW_HARD_MIN" in " ".join(f["reasons"]) for f in rep3["failures"]))

    def test_performance_regression_threshold_intercepted(self) -> None:
        # check02 WASM evict4096 P50 regresses above +50% tolerance (under 10000 us hard cap)
        reg_evict = copy.deepcopy(self.passing)
        reg_evict["check02_asset_evict"]["wasm_evict4096_p50_us"] = 2500.0
        rep = gate.evaluate(self.baseline, reg_evict, require_all_suites=True)
        self.assertFalse(rep["ok"])
        self.assertTrue(any("REGRESSION_EXCEEDED" in " ".join(f["reasons"]) for f in rep["failures"]))

        # WASM Brotli regresses +15% (under 1.2MB hard cap, but above +10% regression cap!)
        reg_size = copy.deepcopy(self.passing)
        reg_size["wasm_budget_2d"]["tier_a_wasm_brotli_bytes"] = 400000
        rep2 = gate.evaluate(self.baseline, reg_size, require_all_suites=True)
        self.assertFalse(rep2["ok"])
        self.assertTrue(any("REGRESSION_EXCEEDED" in " ".join(f["reasons"]) for f in rep2["failures"]))

    def test_zero_overshoot_guard_rejects_any_positive_overshoot(self) -> None:
        for field in (
            "wasm_natural_transient_delta_bytes",
            "wasm_sync_transient_delta_bytes",
            "wasm_race_overshoot_bytes",
            "wasm_wasted_allocs",
            "wasm_leaks",
        ):
            with self.subTest(field=field):
                bad = copy.deepcopy(self.passing)
                bad["check02_asset_evict"][field] = 1
                rep = gate.evaluate(self.baseline, bad, require_all_suites=True)
                self.assertFalse(rep["ok"])
                self.assertTrue(
                    any("OVERSHOOT_VIOLATION" in " ".join(f["reasons"]) for f in rep["failures"]),
                    f"expected OVERSHOOT_VIOLATION for {field}",
                )

    def test_missing_fields_and_invalid_values_rejected_fail_closed(self) -> None:
        missing_metric = copy.deepcopy(self.passing)
        missing_metric["check02_asset_evict"].pop("wasm_slot_scans")
        rep = gate.evaluate(self.baseline, missing_metric, require_all_suites=True)
        self.assertFalse(rep["ok"])
        self.assertTrue(any("MISSING_METRIC" in " ".join(f["reasons"]) for f in rep["failures"]))

        missing_suite = copy.deepcopy(self.passing)
        missing_suite.pop("check02_asset_evict")
        rep2 = gate.evaluate(self.baseline, missing_suite, require_all_suites=True)
        self.assertFalse(rep2["ok"])
        self.assertIn("check02_asset_evict", rep2["missing_suites"])

        for bad_val in (
            -1.0, -0.0001, float("nan"), float("inf"), float("-inf"),
            True, False, "not-a-number", "NaN", "Infinity", "-Infinity",
            "1_000", "", "   ", "1e999", {}, [],
        ):
            with self.subTest(bad_val=bad_val):
                bad = copy.deepcopy(self.passing)
                bad["check02_asset_evict"]["wasm_evict4096_p50_us"] = bad_val
                rep3 = gate.evaluate(self.baseline, bad, require_all_suites=True)
                self.assertFalse(rep3["ok"])
                self.assertTrue(any("INVALID_VALUE" in " ".join(f["reasons"]) for f in rep3["failures"]))

        # Unknown suite and non-dict suite payloads fail closed.
        with_unknown = copy.deepcopy(self.passing)
        with_unknown["phantom_suite"] = {"x": 1}
        rep_u = gate.evaluate(self.baseline, with_unknown, require_all_suites=True)
        self.assertFalse(rep_u["ok"])
        self.assertEqual(rep_u["unknown_suites"], ["phantom_suite"])

        non_dict_suite = copy.deepcopy(self.passing)
        non_dict_suite["check02_asset_evict"] = "not-a-dict"
        rep_nd = gate.evaluate(self.baseline, non_dict_suite, require_all_suites=True)
        self.assertFalse(rep_nd["ok"])
        self.assertIn("check02_asset_evict", rep_nd["missing_suites"])

    def test_malformed_baseline_specs_and_directions_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bad_path = Path(tmp) / "bad_baseline.json"
            mutations = (
                ("bad_hard_max_str", lambda m: m.update(hard_max="oops")),
                ("bad_hard_max_bool", lambda m: m.update(hard_max=True)),
                ("bad_hard_max_neg", lambda m: m.update(hard_max=-1)),
                ("bad_hard_min_gt_max", lambda m: m.update(hard_min=2000000)),
                ("bad_reg_pct_str", lambda m: m.update(max_regression_pct="10")),
                ("bad_reg_pct_neg", lambda m: m.update(max_regression_pct=-5.0)),
                ("bad_min_abs_margin_neg", lambda m: m.update(min_abs_margin=-1.0)),
                ("bad_baseline_neg", lambda m: m.update(baseline=-10)),
                ("bad_baseline_gt_hard_max", lambda m: m.update(baseline=1200001)),
                ("bad_baseline_str", lambda m: m.update(baseline="325320")),
                ("bad_direction", lambda m: m.update(direction="sideways")),
                ("bad_zero_overshoot_type", lambda m: m.update(zero_overshoot="yes")),
                ("zero_overshoot_pos_baseline", lambda m: m.update(zero_overshoot=True)),
                ("not_required", lambda m: m.update(required=False)),
            )
            for label, mutate in mutations:
                with self.subTest(case=label):
                    doc = copy.deepcopy(self.baseline)
                    mutate(doc["suites"]["wasm_budget_2d"]["metrics"]["tier_a_wasm_brotli_bytes"])
                    bad_path.write_text(json.dumps(doc), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        gate.load_baseline(bad_path)

        # higher_is_better & min_abs_margin evaluate_metric coverage.
        hib_spec = {"baseline": 100.0, "direction": "higher_is_better", "max_regression_pct": 10.0, "required": True}
        self.assertEqual(gate.evaluate_metric("s", "fps", hib_spec, 90.0)["status"], "PASS")
        hib_fail = gate.evaluate_metric("s", "fps", hib_spec, 89.9)
        self.assertEqual(hib_fail["status"], "FAIL")
        self.assertTrue(any("REGRESSION_EXCEEDED" in r for r in hib_fail["reasons"]))

        margin_spec = {"baseline": 10.0, "direction": "lower_is_better",
                       "max_regression_pct": 5.0, "min_abs_margin": 2.0, "required": True}
        self.assertEqual(gate.evaluate_metric("s", "lat", margin_spec, 12.0)["status"], "PASS")
        self.assertEqual(gate.evaluate_metric("s", "lat", margin_spec, 12.01)["status"], "FAIL")

    def test_strict_json_rejects_nan_infinity_duplicates_and_oversized(self) -> None:
        for label, payload in (
            ("nan", b'{"schema_version": 1, "val": NaN}'),
            ("inf", b'{"schema_version": 1, "val": Infinity}'),
            ("neg_inf", b'{"schema_version": 1, "val": -Infinity}'),
            ("overflow_pos", b'{"schema_version": 1, "val": 1e999}'),
            ("overflow_neg", b'{"schema_version": 1, "val": -1e999}'),
            ("dup_top", b'{"a": 1, "a": 2}'),
            ("dup_nested", b'{"outer": {"x": 1, "x": 2}}'),
            ("bad_utf8", b'\xff\xfe{}'),
            ("truncated", b'{"a": '),
        ):
            with self.subTest(case=label), self.assertRaises(ValueError):
                gate.parse_strict_json(payload)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            gate.parse_strict_json(b'{"a": 1}', max_bytes=4)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Duplicate key and NaN rejected in baseline and artifact files.
            nan_baseline = root / "nan_baseline.json"
            nan_baseline.write_text('{"schema_version": 1, "suites": NaN}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "non-standard JSON"):
                gate.load_baseline(nan_baseline)

            dup_metrics = root / "dup_metrics.json"
            dup_metrics.write_text('{"check02_asset_evict": {}, "check02_asset_evict": {}}', encoding="utf-8")
            with self.assertRaises(SystemExit) as caught:
                gate.main(["--metrics-json", str(dup_metrics)])
            self.assertEqual(caught.exception.code, 2)

            # Oversized JSON rejected via MAX_JSON_BYTES guard.
            with mock.patch.object(gate, "MAX_JSON_BYTES", 32):
                with self.assertRaisesRegex(ValueError, "exceeds"):
                    gate.load_baseline(gate.DEFAULT_BASELINE)

    def test_path_guards_reject_traversal_symlinks_and_junctions(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            sub = root / "sub"
            sub.mkdir()
            valid_baseline = root / "baseline.json"
            valid_baseline.write_text(gate.DEFAULT_BASELINE.read_text(encoding="utf-8"), encoding="utf-8")

            # '..' traversal rejected on baseline, metrics-json, and report outputs.
            with self.assertRaisesRegex(ValueError, "traversal"):
                gate.load_baseline(sub / ".." / "baseline.json")
            with self.assertRaisesRegex(ValueError, "traversal"):
                gate._guard_writable_output(sub / ".." / "report.json", label="--report-json")

            # Real NTFS directory junction rejected for direct AND ancestor paths (junc/existing_sub/<file>).
            nested_sub = sub / "existing_sub"
            nested_sub.mkdir()
            nested_baseline = nested_sub / "baseline.json"
            nested_baseline.write_text(gate.DEFAULT_BASELINE.read_text(encoding="utf-8"), encoding="utf-8")
            nested_metrics = nested_sub / "metrics.json"
            nested_metrics.write_text(json.dumps(self.passing), encoding="utf-8")
            linked_dir = root / "linked_sub"
            if _create_dir_link(linked_dir, sub):
                try:
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate._guard_writable_output(linked_dir / "report.json", label="--report-json")
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate._guard_writable_output(linked_dir / "existing_sub" / "report.json", label="--report-json")
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate._guard_writable_output(
                            linked_dir / "existing_sub" / "new_nested" / "report.json", label="--report-md"
                        )
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate.load_baseline(linked_dir / "existing_sub" / "baseline.json")
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate._read_strict_json_file(
                            linked_dir / "existing_sub" / "metrics.json", label="--metrics-json", root=None
                        )
                    # Junctioned batch directory rejected in _load_artifacts (both direct and nested ancestor).
                    samples = _make_sample_real_artifacts()
                    real_batch = nested_sub / "real_batch"
                    summary = real_batch / "check02_asset_evict" / "summary.json"
                    summary.parent.mkdir(parents=True)
                    summary.write_text(json.dumps(samples["check02_asset_evict"]), encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        gate._load_artifacts({
                            "check02_asset_evict": linked_dir / "existing_sub" / "real_batch" / "check02_asset_evict" / "summary.json"
                        })
                    batch_link = root / "batch_junction"
                    if _create_dir_link(batch_link, real_batch):
                        try:
                            with self.assertRaisesRegex(ValueError, "symlink or junction"):
                                gate._load_artifacts({"check02_asset_evict": batch_link / "check02_asset_evict" / "summary.json"})
                        finally:
                            _remove_dir_link(batch_link)
                finally:
                    _remove_dir_link(linked_dir)

            # Mocked symlink on baseline file and output report file rejected.
            orig_is_symlink = Path.is_symlink
            with mock.patch.object(
                Path, "is_symlink",
                autospec=True,
                side_effect=lambda p: True if p == valid_baseline else orig_is_symlink(p),
            ):
                with self.assertRaisesRegex(ValueError, "symlink or junction"):
                    gate.load_baseline(valid_baseline)

            out_report = root / "out.json"
            with mock.patch.object(
                Path, "is_symlink",
                autospec=True,
                side_effect=lambda p: True if p == out_report else orig_is_symlink(p),
            ):
                with self.assertRaisesRegex(ValueError, "symlink or junction"):
                    gate._guard_writable_output(out_report, label="--report-json")

    def test_deterministic_sorted_output_and_cli_subprocess(self) -> None:
        reversed_measured = {
            suite: dict(reversed(list(metrics.items())))
            for suite, metrics in reversed(list(self.passing.items()))
        }
        rep_a = gate.evaluate(self.baseline, self.passing, require_all_suites=True)
        rep_b = gate.evaluate(self.baseline, reversed_measured, require_all_suites=True)
        rep_a["generated_utc"] = rep_b["generated_utc"] = "2026-01-01T00:00:00+00:00"
        self.assertEqual(rep_a["evaluated_suites"], sorted(gate.SUPPORTED_SUITES))
        self.assertEqual(rep_a, rep_b)
        self.assertEqual(gate.render_markdown(rep_a), gate.render_markdown(rep_b))

        proc = subprocess.run(
            [sys.executable, "-B", str(CI_DIR / "perf_regression_gate.py"), "--self-test"],
            shell=False,
            capture_output=True,
            text=True,
            timeout=30,
            env=_safe_env(),
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("[perf-gate] PASS", proc.stdout)

        # allow_abbrev=False rejects abbreviated flags like --self.
        proc_abbrev = subprocess.run(
            [sys.executable, "-B", str(CI_DIR / "perf_regression_gate.py"), "--self"],
            shell=False,
            capture_output=True,
            text=True,
            timeout=30,
            env=_safe_env(),
            check=False,
        )
        self.assertEqual(proc_abbrev.returncode, 2)
        self.assertFalse((CI_DIR / "__pycache__").exists())

    def test_real_artifact_extractors_and_cli_reports(self) -> None:
        samples = _make_sample_real_artifacts()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            paths = {}
            for name, payload in samples.items():
                p = root / name / "summary.json"
                p.parent.mkdir()
                p.write_text(json.dumps(payload), encoding="utf-8")
                paths[name] = p
            (root / "performance_inputs.json").write_text(json.dumps({
                "revision": "r1", "batch_id": "b1",
                "sha256": {k: sha256(v.read_bytes()).hexdigest() for k, v in paths.items()},
            }), encoding="utf-8")
            rep_md = root / "report.md"
            rep_json = root / "report.json"

            rc = gate.main([
                "--baseline", str(gate.DEFAULT_BASELINE),
                "--wasm-budget", str(paths["wasm_budget_2d"]),
                "--check02", str(paths["check02_asset_evict"]),
                "--require-all-suites",
                "--report-md", str(rep_md),
                "--report-json", str(rep_json),
            ])
            self.assertEqual(rc, 0)
            self.assertTrue(rep_md.is_file() and rep_json.is_file())
            parsed = gate.parse_strict_json(rep_json.read_bytes(), label="report.json")
            self.assertTrue(parsed["ok"])
            self.assertEqual(parsed["passed_metrics"], parsed["total_metrics"])
            md = rep_md.read_text(encoding="utf-8")
            self.assertIn("PASS", md)
            self.assertIn("wasm_budget_2d", md)
            self.assertIn("check02_asset_evict", md)

            # Mutate check02 to inject overshoot > 0 and verify non-zero CLI exit
            (root / "performance_inputs.json").unlink()
            bad_c2 = copy.deepcopy(samples["check02_asset_evict"])
            bad_c2["runs"]["wasm"]["metrics"]["CHECK02_S1_STAGING"]["race_overshoot"] = "265104"
            paths["check02_asset_evict"].write_text(json.dumps(bad_c2), encoding="utf-8")
            rc_fail = gate.main([
                "--baseline", str(gate.DEFAULT_BASELINE),
                "--check02", str(paths["check02_asset_evict"]),
                "--report-md", str(rep_md),
                "--report-json", str(rep_json),
            ])
            self.assertNotEqual(rc_fail, 0)
            self.assertIn("OVERSHOOT_VIOLATION", rep_md.read_text(encoding="utf-8"))

    def test_cli_self_test_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rep_md = root / "self_test.md"
            rep_json = root / "self_test.json"
            rc = gate.main([
                "--self-test",
                "--baseline", str(gate.DEFAULT_BASELINE),
                "--report-md", str(rep_md),
                "--report-json", str(rep_json),
            ])
            self.assertEqual(rc, 0)
            parsed = gate.parse_strict_json(rep_json.read_bytes(), label="self_test.json")
            self.assertTrue(parsed["ok"])
            self.assertTrue(parsed["self_test"]["ok"])


if __name__ == "__main__":
    unittest.main()
