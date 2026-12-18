"""TEST-009-04: offline command line and first-load accounting."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

try:
    import brotli
except ImportError:
    brotli = None


class BudgetCliTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def invoke(self, code, kind, *args):
        process = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve().with_name("verify.py")), kind, *args],
            cwd=self.root, capture_output=True, text=True, timeout=45,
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

    def test_package_exit_codes_and_evidence_hash(self):
        path = self.root / "measure.json"
        for size, code in ((1_200_000, 0), (1_200_001, 1)):
            entry = dict(name="game.wasm", br_bytes=size, first_screen=True)
            raw = json.dumps(dict(required_wasm=["game.wasm"], files=[entry])).encode("utf-8-sig")
            path.write_bytes(raw)
            result = self.invoke(code, "package", path)
            self.assertEqual(result["input_sha256"], hashlib.sha256(raw).hexdigest())
            self.assertEqual(result["wasm_bytes"], size)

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
