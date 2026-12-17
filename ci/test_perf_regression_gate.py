"""Unit tests for ci/perf_regression_gate.py and ci/perf_baseline.json (ADR-0021 core WASM)."""
from __future__ import annotations

import copy
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile
import unittest

CI_DIR = Path(__file__).resolve().parent
if str(CI_DIR) not in sys.path:
    sys.path.insert(0, str(CI_DIR))

import perf_regression_gate as gate  # noqa: E402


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
        check02_metrics = self.baseline["suites"]["check02_asset_evict"]["metrics"]
        self.assertFalse(any(k.startswith("native_") for k in check02_metrics))
        self.assertIn("archived_adr0021_native_metrics", self.baseline["suites"]["check02_asset_evict"])
        self.assertEqual(check02_metrics["wasm_slot_scans"]["hard_max"], 4096)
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
        budget["sizes"]["native"] = {}
        with self.assertRaises(ValueError):
            gate.extract_wasm_budget_2d(budget)
        for mutate in (
            lambda runs: runs.update(native={}),
            lambda runs: runs.update({"windows-x64-mingw": {}}),
            lambda runs: runs.pop("wasm_address"),
            lambda runs: runs.pop("wasm_undefined"),
            lambda runs: runs["wasm"]["metrics"]["CHECK02_PASS"].update(checks="0"),
            lambda runs: runs["wasm_address"]["metrics"]["CHECK02_PASS"].update(digest="other"),
        ):
            data = copy.deepcopy(samples["check02_asset_evict"])
            mutate(data["runs"])
            with self.assertRaises(ValueError):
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

        for bad_val in (-1.0, float("nan"), float("inf"), True, "not-a-number"):
            with self.subTest(bad_val=bad_val):
                bad = copy.deepcopy(self.passing)
                bad["check02_asset_evict"]["wasm_evict4096_p50_us"] = bad_val
                rep3 = gate.evaluate(self.baseline, bad, require_all_suites=True)
                self.assertFalse(rep3["ok"])
                self.assertTrue(any("INVALID_VALUE" in " ".join(f["reasons"]) for f in rep3["failures"]))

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
            parsed = json.loads(rep_json.read_text(encoding="utf-8"))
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
            parsed = json.loads(rep_json.read_text(encoding="utf-8"))
            self.assertTrue(parsed["ok"])
            self.assertTrue(parsed["self_test"]["ok"])


if __name__ == "__main__":
    unittest.main()
