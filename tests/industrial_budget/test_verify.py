"""TEST-009-04: offline command line and first-load accounting."""
from fractions import Fraction
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import common
import verify

try:
    import brotli
except ImportError:
    brotli = None

try:
    import _winapi
except ImportError:
    _winapi = None


class BudgetCliTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def invoke(self, code, kind, *args):
        process = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve().with_name("verify.py")), kind, *args],
            cwd=self.root, capture_output=True, text=True, timeout=45, shell=False,
        )
        self.assertEqual(process.returncode, code, process.stderr)
        if code == 2:
            self.assertFalse(process.stdout)
            self.assertTrue(process.stderr.strip())
            self.assertNotIn("Traceback", process.stderr)
            return process.stderr
        report = json.loads(process.stdout)
        self.assertEqual(report["scope"], "offline_diagnostic")
        self.assertEqual(report["analysis"], kind)
        self.assertIs(report["result"]["passed"], code == 0)
        return report["result"]

    def make_site(self):
        site = self.root / "site"
        site.mkdir(exist_ok=True)
        common_files = ["host_runtime.js", "host.html"]
        tiers = {
            "tier_a": ["nova_budget_2d_aot.wasm", "nova_budget_2d_aot.js", *common_files],
            "tier_b": ["nova_budget_2d_nvprog.wasm", "nova_budget_2d_nvprog.js", *common_files, "A.nvprog"],
        }
        sizes = {}
        for name in set(tiers["tier_a"] + tiers["tier_b"] + ["B.nvprog"]):
            raw = b"\0asm\1\0\0\0" if name.endswith(".wasm") else name.encode() * 10
            (site / name).write_bytes(raw)
            if brotli is not None:
                sizes[name] = len(brotli.compress(raw, quality=11, lgwin=22))
        metrics = {}
        if brotli is not None:
            for tier, names in tiers.items():
                for key, size in (("wasm", sizes[names[0]]), ("first_load", sum(sizes[n] for n in names))):
                    metrics[f"{tier}_{key}_brotli_bytes"] = dict(
                        unit="B", direction="lower_is_better", baseline=size, hard_max=size, max_regression_pct=10)
        return site, tiers, sizes, metrics

    def _create_junction(self, link_path: Path, target_path: Path):
        _winapi.CreateJunction(str(target_path), str(link_path))
        self.addCleanup(lambda p=link_path: os.rmdir(p) if p.exists() or p.is_junction() else None)

    def test_package_exit_codes_and_evidence_hash(self):
        path = self.root / "measure.json"
        for size, code in ((1_200_000, 0), (1_200_001, 1)):
            entry = dict(name="game.wasm", br_bytes=size, first_screen=True)
            raw = json.dumps(dict(required_wasm=["game.wasm"], files=[entry])).encode("utf-8-sig")
            path.write_bytes(raw)
            result = self.invoke(code, "package", path)
            self.assertEqual(result["input_sha256"], hashlib.sha256(raw).hexdigest())
            self.assertEqual(result["wasm_bytes"], size)

    def test_resident_sparse_trace_only_reports_observed_offline_peaks(self):
        path = self.root / "resident.json"
        baseline = 10_000_000
        samples = [
            dict(t_ms=0, phase="empty", resident_bytes=baseline + 10),
            dict(t_ms=30_000, phase="empty", resident_bytes=baseline + 20),
            dict(t_ms=31_000, phase="game", resident_bytes=baseline + 30),
        ]
        trace = dict(baseline_bytes=baseline, samples=samples)

        def measure(code, **claims):
            raw = json.dumps(trace | claims).encode()
            path.write_bytes(raw)
            result = self.invoke(code, "resident", path)
            if code != 2:
                self.assertEqual(result["input_sha256"], hashlib.sha256(raw).hexdigest())
            return result

        # The minimum historical input is valid only for offline diagnostics.
        sparse = measure(0)
        self.assertEqual((sparse["empty_peak_bytes"], sparse["game_peak_bytes"]), (20, 30))
        for claim in ("hardware_gate_passed", "target_hardware_verified", "physical_mobile_verified"):
            with self.subTest(claim=claim):
                self.assertIn(claim, measure(2, **{claim: True}))

        # Preserve both endpoints and show the effect of observing an intermediate peak.
        samples.insert(1, dict(t_ms=15_000, phase="empty", resident_bytes=baseline + 40_000_000))
        observed = measure(1)
        self.assertEqual((observed["empty_peak_bytes"], observed["empty_peak_time_ms"]), (40_000_000, 15_000))
        samples[1]["phase"] = "game"
        self.assertIn("30 continuous seconds", measure(2))

    def test_missing_or_ambiguous_measurements_are_errors(self):
        path = self.root / "bad.json"
        self.invoke(2, "package", path)
        path.write_text('{"files":[{"br_bytes":1,"br_bytes":2}]}', encoding="utf-8")
        self.assertIn("duplicate", self.invoke(2, "package", path))
        for raw in ("{}", "[]", '{"files": NaN}'):
            path.write_text(raw, encoding="utf-8")
            self.invoke(2, "package", path)
        self.invoke(2, "site", self.root)

    @unittest.skipUnless(brotli, "Brotli unavailable")
    def test_site_reports_two_tiers_and_rejects_extra_wasm(self):
        site = self.root / "site"
        site.mkdir()
        baseline = self.root / "baseline.json"
        common = ["host_runtime.js", "host.html"]
        tiers = {
            "tier_a": ["nova_budget_2d_aot.wasm", "nova_budget_2d_aot.js", *common],
            "tier_b": ["nova_budget_2d_nvprog.wasm", "nova_budget_2d_nvprog.js", *common, "A.nvprog"],
        }
        sizes = {}
        for name in set(tiers["tier_a"] + tiers["tier_b"] + ["B.nvprog"]):
            raw = b"\0asm\1\0\0\0" if name.endswith(".wasm") else name.encode() * 10
            (site / name).write_bytes(raw)
            sizes[name] = len(brotli.compress(raw, quality=11, lgwin=22))
        metrics = {}
        for tier, names in tiers.items():
            for key, size in (("wasm", sizes[names[0]]), ("first_load", sum(sizes[n] for n in names))):
                metrics[f"{tier}_{key}_brotli_bytes"] = dict(
                    unit="B", direction="lower_is_better", baseline=size, hard_max=size, max_regression_pct=10)

        def check(code):
            baseline.write_text(json.dumps({"suites": {"wasm_budget_2d": {"metrics": metrics}}}), encoding="utf-8")
            return self.invoke(code, "site", site, "--baseline", baseline)

        good = check(0)
        self.assertEqual(good["baseline_sha256"], hashlib.sha256(baseline.read_bytes()).hexdigest())
        for tier, names in tiers.items():
            report = good["tiers"][tier]
            self.assertCountEqual([x["name"] for x in report["first_load_files"]], names)
            self.assertEqual(report["comparisons"]["first_load"]["value"], sum(sizes[n] for n in names))
        metrics["tier_b_first_load_brotli_bytes"]["hard_max"] -= 1
        failed = check(1)["tiers"]["tier_b"]["comparisons"]["first_load"]
        self.assertFalse(failed["absolute_passed"])
        self.assertTrue(failed["relative_passed"])
        (site / "extra.wasm").write_bytes(b"\0asm\1\0\0\0")
        self.assertIn("extra.wasm", check(2))
        (site / "extra.wasm").unlink()
        (site / "A.nvprog").unlink()
        self.assertIn("A.nvprog", check(2))

    def test_strict_json_rejects_overflow_nul_surrogates_and_deep_nesting(self):
        path = self.root / "strict.json"
        for label_case, raw in (
            ("inf_token", b'{"files": Infinity}'),
            ("neg_inf_token", b'{"files": -Infinity}'),
            ("nan_token", b'{"files": NaN}'),
            ("float_overflow", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true,"extra":1e400}]}'),
            ("neg_float_overflow", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true,"extra":-1e400}]}'),
            ("raw_nul", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true}]}\x00'),
            ("escaped_nul_key", b'{"a\\u0000b": 1}'),
            ("escaped_nul_val", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true,"note":"x\\u0000y"}]}'),
            ("lone_surrogate", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true,"note":"\\ud800"}]}'),
            ("deep_nesting", b"[" * 1500 + b"]" * 1500),
            ("nested_dup_key", b'{"required_wasm":["a.wasm"],"files":[{"name":"a.wasm","br_bytes":1,"first_screen":true,"first_screen":false}]}'),
        ):
            with self.subTest(case=label_case):
                path.write_bytes(raw)
                self.invoke(2, "package", path)

    def test_path_guards_reject_traversal_nul_ads_and_directory(self):
        sub = self.root / "sub"
        sub.mkdir()
        target = self.root / "measure.json"
        entry = dict(name="game.wasm", br_bytes=100, first_screen=True)
        target.write_text(json.dumps(dict(required_wasm=["game.wasm"], files=[entry])), encoding="utf-8")
        # Traversal component '..' must be rejected even if it resolves to a valid file.
        traversal = str(sub / ".." / "measure.json")
        self.assertIn("..", self.invoke(2, "package", traversal))
        # Passing a directory as a JSON input file must fail cleanly.
        self.invoke(2, "package", sub)
        # Empty --baseline must fail cleanly.
        self.invoke(2, "site", sub, "--baseline", "")
        # Direct API NUL and NTFS ADS guards.
        for bad in (str(target) + "\x00", str(target) + ":hidden", "", "   "):
            with self.subTest(bad_path=bad), self.assertRaises(ValueError):
                common.read_safe_file(bad)

    @unittest.skipUnless(_winapi is not None and hasattr(_winapi, "CreateJunction"), "NTFS junction unavailable")
    def test_ntfs_junction_rejected_for_input_baseline_and_site(self):
        real_dir = self.root / "real_dir"
        real_dir.mkdir()
        sample_file = real_dir / "measure.json"
        entry = dict(name="game.wasm", br_bytes=100, first_screen=True)
        sample_file.write_text(json.dumps(dict(required_wasm=["game.wasm"], files=[entry])), encoding="utf-8")
        junc = self.root / "junc_dir"
        self._create_junction(junc, real_dir)
        # Input inside a junction ancestor must be rejected (absolute and relative via cwd).
        self.invoke(2, "package", junc / "measure.json")
        with self.assertRaises(ValueError):
            common.run_command([sys.executable, "-B", "-c", "pass"], cwd=junc, timeout=10)
        junc_proc = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve().with_name("verify.py")), "package", "measure.json"],
            cwd=junc, capture_output=True, text=True, timeout=30, shell=False,
        )
        self.assertEqual(junc_proc.returncode, 2, junc_proc.stderr)
        self.assertNotIn("Traceback", junc_proc.stderr)
        if brotli is not None:
            site, _, _, metrics = self.make_site()
            baseline = real_dir / "baseline.json"
            baseline.write_text(json.dumps({"suites": {"wasm_budget_2d": {"metrics": metrics}}}), encoding="utf-8")
            # Baseline through a junction ancestor must be rejected.
            self.invoke(2, "site", site, "--baseline", junc / "baseline.json")
            # Site itself as a junction must be rejected.
            site_junc = self.root / "site_junc"
            self._create_junction(site_junc, site)
            self.invoke(2, "site", site_junc, "--baseline", self.root / "b.json")
            # Junction embedded inside site must be rejected.
            outside = self.root / "outside"
            outside.mkdir()
            self._create_junction(site / "linked_sub", outside)
            clean_baseline = self.root / "clean_baseline.json"
            clean_baseline.write_text(json.dumps({"suites": {"wasm_budget_2d": {"metrics": metrics}}}), encoding="utf-8")
            self.invoke(2, "site", site, "--baseline", clean_baseline)

    def test_symlink_rejected_when_detected(self):
        target = self.root / "measure.json"
        entry = dict(name="game.wasm", br_bytes=100, first_screen=True)
        target.write_text(json.dumps(dict(required_wasm=["game.wasm"], files=[entry])), encoding="utf-8")
        link = self.root / "link.json"
        try:
            link.symlink_to(target)
        except OSError:
            # Verify symlink rejection deterministically even without OS symlink privilege.
            with patch.object(Path, "is_symlink", autospec=True,
                              side_effect=lambda p: p == target):
                with self.assertRaises(ValueError):
                    common.read_safe_file(target)
            return
        self.invoke(2, "package", link)

    def test_exact_site_tolerance_avoids_binary_float_drift(self):
        self.assertEqual(verify._site_tolerance(0.14), Fraction(7, 5000))
        self.assertEqual(verify._site_tolerance(0.57), Fraction(57, 10000))
        self.assertEqual(verify._site_tolerance(10), Fraction(1, 10))
        with self.assertRaises(ValueError):
            verify._site_tolerance(10.0001)

    @unittest.skipUnless(brotli, "Brotli unavailable")
    def test_site_fail_closed_on_malformed_or_weakened_baseline_and_honesty(self):
        site, _, sizes, metrics = self.make_site()
        baseline = self.root / "baseline.json"

        def run_with_doc(doc, code):
            baseline.write_text(json.dumps(doc), encoding="utf-8")
            return self.invoke(code, "site", site, "--baseline", baseline)

        # Good baseline emits deterministic site_sha256 and honest offline-only scope.
        good = run_with_doc({"schema_version": 1, "suites": {"wasm_budget_2d": {"metrics": metrics}}}, 0)
        self.assertRegex(good["site_sha256"], r"\A[0-9a-f]{64}\Z")
        self.assertEqual(good["scope_honesty"], {
            "offline_compression_only": True,
            "target_hardware_verified": False,
            "physical_mobile_verified": False,
            "physical_wechat_verified": False,
            "extrapolated": False,
        })

        # Exact decimal tolerance boundary (0.14 / 100 has binary float drift > 0.0014).
        exact_metrics = json.loads(json.dumps(metrics))
        exact_metrics["tier_a_wasm_brotli_bytes"]["baseline"] = 10_000
        exact_metrics["tier_a_wasm_brotli_bytes"]["hard_max"] = 1_200_000
        exact_metrics["tier_a_wasm_brotli_bytes"]["max_regression_pct"] = 0.14
        run_with_doc({"suites": {"wasm_budget_2d": {"metrics": exact_metrics}}}, 0)

        # Malformed or weakened baselines must fail closed with exit 2.
        bad_docs = [
            ("missing_suites", {}),
            ("bad_schema_version", {"schema_version": 2, "suites": {"wasm_budget_2d": {"metrics": metrics}}}),
            ("wechat_claimed_true", {
                "scope_honesty": {"physical_wechat_verified": True},
                "suites": {"wasm_budget_2d": {"metrics": metrics}},
            }),
            ("extrapolated_root", {"extrapolated": True, "suites": {"wasm_budget_2d": {"metrics": metrics}}}),
            ("missing_metric", {
                "suites": {"wasm_budget_2d": {"metrics": {
                    k: v for k, v in metrics.items() if k != "tier_b_wasm_brotli_bytes"
                }}}
            }),
        ]
        weak_hard_max = json.loads(json.dumps(metrics))
        weak_hard_max["tier_a_wasm_brotli_bytes"]["hard_max"] = 1_200_001
        bad_docs.append(("weakened_hard_max", {"suites": {"wasm_budget_2d": {"metrics": weak_hard_max}}}))

        weak_reg = json.loads(json.dumps(metrics))
        weak_reg["tier_a_wasm_brotli_bytes"]["max_regression_pct"] = 10.1
        bad_docs.append(("weakened_regression_pct", {"suites": {"wasm_budget_2d": {"metrics": weak_reg}}}))

        non_req = json.loads(json.dumps(metrics))
        non_req["tier_a_wasm_brotli_bytes"]["required"] = False
        bad_docs.append(("waived_required", {"suites": {"wasm_budget_2d": {"metrics": non_req}}}))

        for name, doc in bad_docs:
            with self.subTest(bad_baseline=name):
                run_with_doc(doc, 2)

        # Extra .wasm inside a subdirectory and directory named *.wasm must be rejected.
        sub = site / "nested"
        sub.mkdir()
        (sub / "extra.wasm").write_bytes(b"\0asm\1\0\0\0")
        run_with_doc({"suites": {"wasm_budget_2d": {"metrics": metrics}}}, 2)
        (sub / "extra.wasm").unlink()
        (site / "fake.wasm").mkdir()
        run_with_doc({"suites": {"wasm_budget_2d": {"metrics": metrics}}}, 2)
        (site / "fake.wasm").rmdir()

        # Real repository ci/perf_baseline.json parses cleanly without error.
        repo_baseline = Path(__file__).resolve().parents[2] / "ci" / "perf_baseline.json"
        if repo_baseline.is_file():
            res = self.invoke(0, "site", site, "--baseline", repo_baseline)
            self.assertEqual(res["baseline_sha256"], hashlib.sha256(repo_baseline.read_bytes()).hexdigest())

    def test_common_run_command_and_percentile_hardening(self):
        proc = common.run_command([sys.executable, "-B", "-c", "print('ok')"], cwd=self.root, timeout=10, text=True)
        self.assertEqual(proc.returncode, 0)
        self.assertEqual(proc.stdout.strip(), "ok")
        with self.assertRaises(TypeError):
            common.run_command([sys.executable, "-B", "-c", "print('x')"], shell=True)
        for bad_argv in ([], "echo hi", [""], ["echo", "a\x00b"]):
            with self.subTest(bad_argv=bad_argv), self.assertRaises(ValueError):
                common.run_command(bad_argv)
        for bad_timeout in (0, -1, math.nan, math.inf, False, "5"):
            with self.subTest(bad_timeout=bad_timeout), self.assertRaises(ValueError):
                common.run_command([sys.executable, "-B", "-c", "pass"], timeout=bad_timeout)
        with self.assertRaises(ValueError):
            common.run_command([sys.executable, "-B", "-c", "pass"], env={"BAD\x00KEY": "1"})
        with self.assertRaises(subprocess.TimeoutExpired):
            common.run_command([sys.executable, "-B", "-c", "import time; time.sleep(5)"], timeout=0.1)
        for bad_values in ([], "abc", {"a": 1}, [1.0, math.nan], [1.0, math.inf], [True, False]):
            with self.subTest(bad_percentile=bad_values), self.assertRaises(ValueError):
                common.percentile(bad_values, 50)
        fracs = [Fraction(33, 2), Fraction(10, 1), Fraction(25, 2), Fraction(20, 1)]
        self.assertEqual(common.percentile(fracs, 50), Fraction(25, 2))
        self.assertEqual(common.percentile(tuple(fracs), 95), Fraction(20, 1))
        self.assertIsInstance(common.percentile(fracs, 50), Fraction)

    def test_cli_rejects_dishonest_top_level_claim_and_sorts_output(self):
        path = self.root / "dishonest.json"
        entry = dict(name="game.wasm", br_bytes=100, first_screen=True)
        path.write_text(json.dumps(dict(required_wasm=["game.wasm"], files=[entry], extrapolated=True)), encoding="utf-8")
        self.invoke(2, "package", path)
        # Verify deterministic sorted output on compare mode.
        cmp_a = self.root / "cmp_a.json"
        cmp_b = self.root / "cmp_b.json"
        ident = dict(device="phone-a", tier="A", workload="20K", unit="ms", metric="startup")
        cmp_a.write_text(json.dumps(dict(baseline=dict(ident, value=100), current=dict(ident, value=110),
                                         limit=110, tolerance=0.1)), encoding="utf-8")
        cmp_b.write_text(json.dumps(dict(tolerance=0.10, limit=110.0,
                                         current=dict(metric="startup", unit="ms", workload="20K", tier="A",
                                                      device="phone-a", value=110.0),
                                         baseline=dict(value=100.0, device="phone-a", tier="A",
                                                       workload="20K", unit="ms", metric="startup"))), encoding="utf-8")
        res_a = self.invoke(0, "compare", cmp_a)
        res_b = self.invoke(0, "compare", cmp_b)
        self.assertEqual(res_a["comparison_sha256"], res_b["comparison_sha256"])
