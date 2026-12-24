"""Unit and hardening tests for probes/cost/budget.py and probes/cost/verify.py."""
import sys

sys.dont_write_bytecode = True

import os

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import gzip
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

_COST_DIR = Path(__file__).resolve().parent
if str(_COST_DIR) not in sys.path:
    sys.path.insert(0, str(_COST_DIR))

import budget
import verify as cost_verify

_REPO_ROOT = _COST_DIR.parents[1]


def _has_brotli() -> bool:
    try:
        import brotli  # noqa: F401
        return True
    except ImportError:
        return False


def _create_ntfs_junction(link_path: Path, target_path: Path) -> None:
    res = subprocess.run(
        ["cmd.exe", "/c", "mklink", "/J", str(link_path), str(target_path)],
        capture_output=True,
        text=True,
        shell=False,
        timeout=15,
    )
    if res.returncode != 0:
        raise RuntimeError(f"mklink /J failed ({res.returncode}): {res.stdout} {res.stderr}")


def _remove_junction_safe(link_path: Path) -> None:
    if link_path.exists() or cost_verify._is_reparse_point(link_path):
        try:
            os.rmdir(link_path)
        except OSError:
            pass


def _build_replay_fixture(root: Path, *, c11_ms=1200.0, c41_ms=1300.0,
                          c41_miss_idx=None, c11_extra_bytes=0, c41_extra_bytes=0):
    import brotli

    cost_dir = root / "cost"
    joined_dir = root / "joined"
    comp_dir = joined_dir / "compressed"
    cost_dir.mkdir(parents=True, exist_ok=True)
    comp_dir.mkdir(parents=True, exist_ok=True)

    seal_files = {}
    table = {}
    variants = {}

    for key, base_ms, miss_idx, extra_len in (
        ("C11", c11_ms, None, c11_extra_bytes),
        ("C41", c41_ms, c41_miss_idx, c41_extra_bytes),
    ):
        raw_wasm = (key.encode("ascii") * 64) + (os.urandom(extra_len) if extra_len else b"")
        packed = brotli.compress(raw_wasm, quality=1)
        wasm_name = f"{key}.wasm"
        (comp_dir / f"{wasm_name}.br").write_bytes(packed)
        seal_files[wasm_name] = hashlib.sha256(raw_wasm).hexdigest()
        table[key] = {"wasm": len(packed)}

        rounds = []
        under = 0
        for idx in range(1, 21):
            rname = f"{key}-cold-{idx:02d}"
            ms = 1500.0 if (miss_idx is not None and idx == miss_idx) else base_ms
            within = ms < 1500
            if within:
                under += 1
            rounds.append(dict(
                name=rname,
                ms=ms,
                difference=ms - 1500,
                withinReference=within,
                navigation=100.0,
            ))
            rdir = cost_dir / rname
            rdir.mkdir(parents=True, exist_ok=True)
            (rdir / "plan.json").write_text(json.dumps({"key": key}), encoding="utf-8")
            (rdir / "raw.json").write_text(
                json.dumps({
                    "failure": None,
                    "initialRequests": [wasm_name, f"{key}.js", "index.html"],
                    "processToFeedbackMs": ms,
                    "result": {"instances": 1, "errors": [], "leaks": 0},
                }),
                encoding="utf-8",
            )
        variants[key] = {
            "rounds": rounds,
            "cold": {"n": 20, "completed": 20, "under1500": under},
        }

    seal_bytes = json.dumps({"files": seal_files, "programs": ["A"]}).encode("utf-8")
    (joined_dir / "seal.json").write_bytes(seal_bytes)
    (cost_dir / "packages.json").write_text(json.dumps({"table": table}), encoding="utf-8")
    summary = {
        "seal": hashlib.sha256(seal_bytes).hexdigest(),
        "physicalWechat": "unverified",
        "variants": variants,
    }
    (cost_dir / "summary.json").write_text(json.dumps(summary), encoding="utf-8")
    return cost_dir, joined_dir


class BudgetTests(unittest.TestCase):
    def setUp(self):
        self.rows = [dict(name=f"C41-cold-{i:02d}", ms=1499.9, navigation=100)
                     for i in range(1, 21)]

    def test_bytecode_suppression_enabled(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertEqual(os.environ.get("PYTHONDONTWRITEBYTECODE"), "1")

    def test_inclusive_size_and_strict_process(self):
        good = budget.judge("C41", 1200000, self.rows)
        self.assertTrue(good["wasmPass"] and good["processPass"])
        self.assertEqual(good["wasmBytes"], 1200000)
        self.assertEqual(good["processUnder1500"], 20)
        self.assertEqual(good["processMisses"], [])

        # Even if caller lies with withinReference=True at ms=1500, judge must fail it.
        self.rows[6].update(ms=1500, withinReference=True)
        bad = budget.judge("C41", 1200001, self.rows)
        self.assertFalse(bad["wasmPass"])
        self.assertFalse(bad["processPass"])
        self.assertEqual(bad["processMisses"], ["C41-cold-07"])
        self.assertEqual(bad["processUnder1500"], 19)

    def test_exact_boundary_values(self):
        # Minimum positive WASM and process timing pass
        low_rows = [dict(name=f"C11-cold-{i:02d}", ms=0.001, navigation=0.001)
                    for i in range(1, 21)]
        low = budget.judge("C11", 1, low_rows)
        self.assertTrue(low["wasmPass"])
        self.assertTrue(low["processPass"])

        # Float 1500.0 is strictly >= 1500 (miss), while 1499.999 passes
        edge_rows = [dict(name=f"C41-cold-{i:02d}", ms=1499.999) for i in range(1, 21)]
        self.assertTrue(budget.judge("C41", 1200000, edge_rows)["processPass"])
        edge_rows[19]["ms"] = 1500.0
        missed = budget.judge("C41", 1200000, edge_rows)
        self.assertTrue(missed["wasmPass"])
        self.assertFalse(missed["processPass"])
        self.assertEqual(missed["processMisses"], ["C41-cold-20"])
        self.assertEqual(missed["processUnder1500"], 19)

    def test_no_dropped_duplicate_or_mixed_samples(self):
        extra = self.rows + [dict(name="C41-cold-21", ms=1000)]
        reordered = list(reversed(self.rows))
        for rows in (
            self.rows[:-1],
            extra,
            self.rows[:-1] + self.rows[:1],
            reordered,
            [dict(self.rows[0], name="C11-cold-01")] + self.rows[1:],
        ):
            with self.assertRaises(ValueError):
                budget.judge("C41", 800885, rows)

    def test_invalid_measurement_and_error_field(self):
        for ms in (float("nan"), float("inf"), float("-inf"), -1, -0.001, -0.0, 0, 0.0, True, False, None, "100"):
            rows = [dict(r) for r in self.rows]
            rows[0]["ms"] = ms
            with self.assertRaises(ValueError):
                budget.judge("C41", 800885, rows)

        rows_err = [dict(r) for r in self.rows]
        rows_err[3]["error"] = "timeout"
        with self.assertRaises(ValueError):
            budget.judge("C41", 800885, rows_err)

        rows_no_ms = [dict(r) for r in self.rows]
        del rows_no_ms[0]["ms"]
        with self.assertRaises(ValueError):
            budget.judge("C41", 800885, rows_no_ms)

    def test_bool_as_int_and_negative_metrics_in_judge(self):
        for bad_wasm in (True, False, 0, -1, -1200000, 1200000.0, float("nan"), float("inf"), None, "800885"):
            with self.assertRaises(ValueError):
                budget.judge("C41", bad_wasm, self.rows)

        for bad_nav in (True, False, 0, -1, -0.5, float("nan"), float("inf"), float("-inf"), None):
            rows = [dict(r) for r in self.rows]
            rows[0]["navigation"] = bad_nav
            with self.assertRaises(ValueError):
                budget.judge("C41", 800885, rows)

        for bad_within in (1, 0, "true", None):
            rows = [dict(r) for r in self.rows]
            rows[0]["withinReference"] = bad_within
            with self.assertRaises(ValueError):
                budget.judge("C41", 800885, rows)

        for bad_key in ("", "../C41", "C41/x", None, 41):
            with self.assertRaises(ValueError):
                budget.judge(bad_key, 800885, self.rows)

    def test_strict_json_rejects_nan_inf_duplicates_bom_and_nul(self):
        bad_payloads = [
            '{"ms": NaN}',
            '{"ms": Infinity}',
            '{"ms": -Infinity}',
            '{"ms": 1e400}',
            '{"ms": -1e400}',
            '{"a": 1, "a": 2}',
            '{"nested": {"k": 1, "k": 1}}',
            '\ufeff{"a": 1}',
            '{"a": "bad\x00nul"}',
            b'\xef\xbb\xbf{"a": 1}',
            b'{"a": 1}\x00',
        ]
        for loader in (budget.strict_json_loads, cost_verify.strict_json_loads):
            for payload in bad_payloads:
                with self.assertRaises(ValueError):
                    loader(payload)

        for dumper in (budget.strict_json_dumps, cost_verify.strict_json_dumps):
            for bad_obj in ({"x": float("nan")}, {"x": float("inf")}, {"x": float("-inf")}):
                with self.assertRaises(ValueError):
                    dumper(bad_obj)

    def test_verify_stats_and_timeout_validation(self):
        res = cost_verify.stats([0, 10, 20, 30, 40])
        self.assertEqual(res["n"], 5)
        self.assertEqual(res["min"], 0)
        self.assertEqual(res["median"], 20)
        self.assertEqual(res["p95"], 40)
        self.assertEqual(res["max"], 40)

        for bad_values in (
            [],
            [-1],
            [10, -0.001],
            [float("nan")],
            [float("inf")],
            [float("-inf")],
            [True],
            [False, 1],
            ["10"],
        ):
            with self.assertRaises(ValueError):
                cost_verify.stats(bad_values)

        self.assertEqual(cost_verify._validate_timeout(120), 120.0)
        self.assertEqual(cost_verify._validate_timeout(0.5), 0.5)
        for bad_timeout in (True, False, 0, -1, -0.01, float("nan"), float("inf"), float("-inf"), "10", None):
            with self.assertRaises(ValueError):
                cost_verify._validate_timeout(bad_timeout)

    def test_verify_resident_boundaries_and_negative_metrics(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "empty"
            d.mkdir()
            data = {"origin": 1000, "memory": [{"ms": 100}, {"ms": 300}]}
            raw = {"preEngineEpoch": 500}

            # Missing idle window -> Unavailable (never fill 0)
            (d / "rss.json").write_text(json.dumps([{"epoch": 550, "rss": 1000}]), encoding="utf-8")
            self.assertEqual(cost_verify.resident(d, data, raw), {"status": "Unavailable"})

            # Valid baseline + idle window
            (d / "rss.json").write_text(
                json.dumps([
                    {"epoch": 550, "rss": 50_000_000},
                    {"epoch": 1100, "rss": 80_000_000},
                    {"epoch": 1200, "rss": 90_000_000},
                ]),
                encoding="utf-8",
            )
            res = cost_verify.resident(d, data, raw)
            self.assertEqual(res["baseline"], 50_000_000)
            self.assertEqual(res["maxBytes"], 90_000_000)
            self.assertEqual(res["delta"], 40_000_000)
            self.assertEqual(res["difference"], 0)
            self.assertEqual(res["intervalsMs"]["median"], 100)

            # Duplicate key in rss.json
            (d / "rss.json").write_text('[{"epoch": 550, "rss": 1, "rss": 2}]', encoding="utf-8")
            with self.assertRaises(ValueError):
                cost_verify.resident(d, data, raw)

            # NaN in rss.json
            (d / "rss.json").write_text('[{"epoch": 550, "rss": NaN}]', encoding="utf-8")
            with self.assertRaises(ValueError):
                cost_verify.resident(d, data, raw)

            # Bool-as-int in rss.json
            (d / "rss.json").write_text('[{"epoch": true, "rss": 100}]', encoding="utf-8")
            with self.assertRaises(ValueError):
                cost_verify.resident(d, data, raw)

            # Negative RSS
            (d / "rss.json").write_text('[{"epoch": 550, "rss": -1}]', encoding="utf-8")
            with self.assertRaises(ValueError):
                cost_verify.resident(d, data, raw)

            # Non-monotonic idle timestamps (negative interval)
            (d / "rss.json").write_text(
                json.dumps([
                    {"epoch": 550, "rss": 100},
                    {"epoch": 1200, "rss": 200},
                    {"epoch": 1150, "rss": 250},
                ]),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cost_verify.resident(d, data, raw)

    def test_path_containment_out_of_repo_and_lexical_ancestors(self):
        bad_paths = [
            _REPO_ROOT,
            _REPO_ROOT / "probes" / "cost",
            _REPO_ROOT.parent,
            Path(_REPO_ROOT.anchor),
            "",
            "   ",
            "bad\x00path",
            r"\\?\C:\temp\cost",
            r"\\.\C:\temp\cost",
            r"\\server\share\cost",
            r"//server/share/cost",
            r"\/127.0.0.1\f$\NovaEngine\out",
            r"/\127.0.0.1\f$\NovaEngine\out",
            r"\/?\C:\temp\cost",
            r"/\.\C:\temp\cost",
            "C:relative_dir",
            r"C:\temp\cost:ads",
        ]
        for validator in (budget.validate_dir_path, cost_verify.validate_dir_path):
            for bad in bad_paths:
                with self.assertRaises(ValueError, msg=f"accepted {bad!r}"):
                    validator(bad, label="--output", must_exist=False)

        for bad_unc in (
            r"\/127.0.0.1\f$\NovaEngine\summary.json",
            r"/\127.0.0.1\f$\NovaEngine\summary.json",
        ):
            with self.assertRaises(ValueError, msg=f"read accepted {bad_unc!r}"):
                budget.read(bad_unc)

    @unittest.skipUnless(os.name == "nt", "NTFS junction negative tests require Windows")
    def test_ntfs_junction_containment_negative(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            real_target = base / "real_target"
            real_target.mkdir()
            (real_target / "nested").mkdir()
            real_json = base / "real.json"
            real_json.write_text('{"ok": true}', encoding="utf-8")

            junc = base / "junc_dir"
            junc_repo = base / "junc_to_repo"
            _create_ntfs_junction(junc, real_target)
            _create_ntfs_junction(junc_repo, _REPO_ROOT)
            try:
                for validator in (budget.validate_dir_path, cost_verify.validate_dir_path):
                    # Direct NTFS junction
                    with self.assertRaises(ValueError):
                        validator(junc, label="--output", must_exist=True)
                    # Subdirectory through NTFS junction (existing and non-existent leaf)
                    with self.assertRaises(ValueError):
                        validator(junc / "nested", label="--output", must_exist=True)
                    with self.assertRaises(ValueError):
                        validator(junc / "nested" / "out", label="--output", must_exist=False)
                    # Lexical traversal through NTFS junction + ..
                    with self.assertRaises(ValueError):
                        validator(str(junc) + "\\..\\real_target", label="--output", must_exist=True)
                    # Junction pointing into repo
                    with self.assertRaises(ValueError):
                        validator(junc_repo, label="--output", must_exist=True)
                    with self.assertRaises(ValueError):
                        validator(junc_repo / "probes" / "cost", label="--output", must_exist=True)

                # verify.py CLI rejects NTFS junction-ancestor junc/nested/out with exit 2
                cli_env = os.environ.copy()
                cli_env["PYTHONDONTWRITEBYTECODE"] = "1"
                r_junc_cli = subprocess.run(
                    [sys.executable, "-B", str(_COST_DIR / "verify.py"),
                     "--joined", str(real_target), "--output", str(junc / "nested" / "out")],
                    capture_output=True, text=True, shell=False, timeout=30, env=cli_env,
                )
                self.assertEqual(r_junc_cli.returncode, 2)
                self.assertFalse((real_target / "nested" / "out").exists())

                # budget.read() must reject lexical traversal through junction
                with self.assertRaises(ValueError):
                    budget.read(str(junc) + "\\..\\real.json")

                # verify.write_json() must reject writing inside a junction
                with self.assertRaises(ValueError):
                    cost_verify.write_json(junc / "out.json", {"ok": True})

                # verify.sealed() must reject junction inside shell tree
                joined = base / "joined_junc"
                shell = joined / "shell"
                shell.mkdir(parents=True)
                shell_junc = shell / "linked"
                _create_ntfs_junction(shell_junc, real_target)
                try:
                    (joined / "seal.json").write_text(
                        json.dumps({"files": {}, "programs": ["A"]}),
                        encoding="utf-8",
                    )
                    with self.assertRaises(ValueError):
                        cost_verify.sealed(joined)
                finally:
                    _remove_junction_safe(shell_junc)
            finally:
                _remove_junction_safe(junc)
                _remove_junction_safe(junc_repo)

    @unittest.skipUnless(_has_brotli(), "brotli module required for replay tests")
    def test_replay_pass_fail_and_hardening_negatives(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            cost_dir, joined_dir = _build_replay_fixture(base / "ok")
            report = budget.replay(cost_dir, joined_dir)
            self.assertEqual(report["desktopSizeAndCold"], "pass")
            self.assertEqual(report["physicalWechat"], "unverified")
            self.assertEqual(report["combinedBudget"], "blocked")
            self.assertIsNone(report["gameResidentBytes"])
            self.assertTrue(report["variants"]["C11"]["wasmPass"])
            self.assertTrue(report["variants"]["C41"]["processPass"])

            # Missed process target -> desktopSizeAndCold == "fail"
            cost_fail, joined_fail = _build_replay_fixture(base / "miss", c41_miss_idx=7)
            fail_report = budget.replay(cost_fail, joined_fail)
            self.assertEqual(fail_report["desktopSizeAndCold"], "fail")
            self.assertEqual(fail_report["variants"]["C41"]["processMisses"], ["C41-cold-07"])
            self.assertEqual(fail_report["variants"]["C41"]["processUnder1500"], 19)

            # Bool-as-int in raw.json: instances=True must be rejected
            cost_b1, joined_b1 = _build_replay_fixture(base / "bool_inst")
            raw_p = cost_b1 / "C11-cold-01" / "raw.json"
            raw_obj = json.loads(raw_p.read_text(encoding="utf-8"))
            raw_obj["result"]["instances"] = True
            raw_p.write_text(json.dumps(raw_obj), encoding="utf-8")
            with self.assertRaises(ValueError):
                budget.replay(cost_b1, joined_b1)

            # Bool-as-int in raw.json: leaks=False must be rejected
            cost_b2, joined_b2 = _build_replay_fixture(base / "bool_leaks")
            raw_p2 = cost_b2 / "C41-cold-01" / "raw.json"
            raw_obj2 = json.loads(raw_p2.read_text(encoding="utf-8"))
            raw_obj2["result"]["leaks"] = False
            raw_p2.write_text(json.dumps(raw_obj2), encoding="utf-8")
            with self.assertRaises(ValueError):
                budget.replay(cost_b2, joined_b2)

            # Duplicate key in summary.json must be rejected
            cost_dup, joined_dup = _build_replay_fixture(base / "dup_key")
            raw_sum = (cost_dup / "summary.json").read_text(encoding="utf-8")
            (cost_dup / "summary.json").write_text(
                raw_sum[:-1] + ', "physicalWechat": "unverified"}',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                budget.replay(cost_dup, joined_dup)

            # NaN in raw.json must be rejected
            cost_nan, joined_nan = _build_replay_fixture(base / "nan_raw")
            raw_pn = cost_nan / "C11-cold-02" / "raw.json"
            raw_pn.write_text(
                '{"failure": null, "initialRequests": ["C11.wasm"], '
                '"processToFeedbackMs": NaN, "result": {"instances": 1, "errors": [], "leaks": 0}}',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                budget.replay(cost_nan, joined_nan)

            # Negative leaks in raw.json must be rejected
            cost_neg, joined_neg = _build_replay_fixture(base / "neg_leaks")
            raw_pneg = cost_neg / "C41-cold-02" / "raw.json"
            raw_neg = json.loads(raw_pneg.read_text(encoding="utf-8"))
            raw_neg["result"]["leaks"] = -1
            raw_pneg.write_text(json.dumps(raw_neg), encoding="utf-8")
            with self.assertRaises(ValueError):
                budget.replay(cost_neg, joined_neg)

            # NTFS junction replacing a round folder inside cost_dir must be rejected
            if os.name == "nt":
                cost_j, joined_j = _build_replay_fixture(base / "round_junc")
                round_dir = cost_j / "C11-cold-01"
                moved_dir = base / "moved_round"
                shutil.move(str(round_dir), str(moved_dir))
                _create_ntfs_junction(round_dir, moved_dir)
                try:
                    with self.assertRaises(ValueError):
                        budget.replay(cost_j, joined_j)
                finally:
                    _remove_junction_safe(round_dir)

    def test_cli_entrypoints_and_exit_codes(self):
        env = os.environ.copy()
        env["PYTHONDONTWRITEBYTECODE"] = "1"

        # budget.py --help -> exit 0
        r_bhelp = subprocess.run(
            [sys.executable, "-B", str(_COST_DIR / "budget.py"), "--help"],
            capture_output=True, text=True, shell=False, timeout=30, env=env,
        )
        self.assertEqual(r_bhelp.returncode, 0)
        self.assertIn("--cost", r_bhelp.stdout)
        self.assertIn("--joined", r_bhelp.stdout)

        # verify.py --help -> exit 0 (pure stdlib, no psutil/brotli needed)
        r_vhelp = subprocess.run(
            [sys.executable, "-B", str(_COST_DIR / "verify.py"), "--help"],
            capture_output=True, text=True, shell=False, timeout=30, env=env,
        )
        self.assertEqual(r_vhelp.returncode, 0)
        self.assertIn("--output", r_vhelp.stdout)
        self.assertIn("--joined", r_vhelp.stdout)
        self.assertIn("--timeout", r_vhelp.stdout)

        # verify.py rejects in-repo --output and non-positive --timeout with exit 2
        with tempfile.TemporaryDirectory() as tmp:
            joined = Path(tmp) / "joined"
            joined.mkdir()
            r_inrepo = subprocess.run(
                [sys.executable, "-B", str(_COST_DIR / "verify.py"),
                 "--joined", str(joined), "--output", str(_REPO_ROOT / "probes" / "cost")],
                capture_output=True, text=True, shell=False, timeout=30, env=env,
            )
            self.assertEqual(r_inrepo.returncode, 2)

            r_badt = subprocess.run(
                [sys.executable, "-B", str(_COST_DIR / "verify.py"),
                 "--joined", str(joined), "--output", str(Path(tmp) / "out"), "--timeout", "0"],
                capture_output=True, text=True, shell=False, timeout=30, env=env,
            )
            self.assertEqual(r_badt.returncode, 2)

            if _has_brotli():
                cost_ok, joined_ok = _build_replay_fixture(Path(tmp) / "cli_ok")
                r_ok = subprocess.run(
                    [sys.executable, "-B", str(_COST_DIR / "budget.py"),
                     "--cost", str(cost_ok), "--joined", str(joined_ok)],
                    capture_output=True, text=True, shell=False, timeout=30, env=env,
                )
                self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
                parsed = budget.strict_json_loads(r_ok.stdout)
                self.assertEqual(parsed["desktopSizeAndCold"], "pass")

                cost_miss, joined_miss = _build_replay_fixture(Path(tmp) / "cli_miss", c41_miss_idx=14)
                r_miss = subprocess.run(
                    [sys.executable, "-B", str(_COST_DIR / "budget.py"),
                     "--cost", str(cost_miss), "--joined", str(joined_miss)],
                    capture_output=True, text=True, shell=False, timeout=30, env=env,
                )
                self.assertEqual(r_miss.returncode, 1, r_miss.stderr)
                parsed_miss = budget.strict_json_loads(r_miss.stdout)
                self.assertEqual(parsed_miss["desktopSizeAndCold"], "fail")

    @unittest.skipUnless(_has_brotli(), "brotli module required for packages test")
    def test_verify_packages_compression_and_budget_thresholds(self):
        import brotli

        with tempfile.TemporaryDirectory() as tmp:
            joined = Path(tmp) / "joined"
            shell = joined / "shell"
            comp = joined / "compressed"
            shell.mkdir(parents=True)
            comp.mkdir(parents=True)

            common_files = ["index.html", "host_bridge.js", "play.js", "lock.json", "A.json", "A.das", "A.nvprog"]
            seal_files = {"chrome.cjs": hashlib.sha256(b"driver").hexdigest()}
            (shell / "chrome.cjs").write_bytes(b"driver")
            sizes = {}

            def add_file(fname: str, content: bytes):
                (shell / fname).write_bytes(content)
                br = brotli.compress(content, quality=1)
                gz = gzip.compress(content, compresslevel=1, mtime=0)
                (comp / (fname + ".br")).write_bytes(br)
                (comp / (fname + ".gz")).write_bytes(gz)
                digest = hashlib.sha256(content).hexdigest()
                seal_files[fname] = digest
                sizes[fname] = {"raw": len(content), "br": len(br), "gzip": len(gz), "sha256": digest}

            for fname in common_files:
                add_file(fname, (fname + "-payload").encode("utf-8"))
            for k in cost_verify.MATRIX:
                add_file(f"{k}.wasm", f"wasm-{k}".encode("utf-8"))
                add_file(f"{k}.js", f"js-{k}".encode("utf-8"))
                reqs = [f"{k}.wasm", f"{k}.js", "index.html", "host_bridge.js", "play.js", "lock.json", "A.json"]
                if k[1] == "1":
                    reqs.append("A.das")
                if k[1] in "34":
                    reqs.append("A.nvprog")
                kdir = joined / k
                kdir.mkdir()
                (kdir / "raw.json").write_text(json.dumps({"initialRequests": reqs}), encoding="utf-8")

            (joined / "sizes.json").write_text(json.dumps(sizes), encoding="utf-8")
            seal = {"files": seal_files, "programs": ["A"]}
            (joined / "seal.json").write_text(json.dumps(seal), encoding="utf-8")

            verified_seal = cost_verify.sealed(joined)
            self.assertEqual(verified_seal["programs"], ["A"])
            pkg = cost_verify.packages(joined, verified_seal)
            self.assertEqual(set(pkg["table"]), set(cost_verify.MATRIX))
            for k in cost_verify.MATRIX:
                self.assertTrue(pkg["table"][k]["withinReference"])
                self.assertEqual(pkg["table"][k]["wasmDifference"], pkg["table"][k]["wasm"] - 1_200_000)

            # verify.py rejects overlapping --output and --joined
            with self.assertRaises(ValueError):
                cost_verify._require_non_overlapping(joined, joined)
            with self.assertRaises(ValueError):
                cost_verify._require_non_overlapping(joined / "sub_out", joined)
            with self.assertRaises(ValueError):
                cost_verify._require_non_overlapping(joined, joined / "sub_joined")

            # verify.measure() rejects NaN/negative browser timing without writing NaN JSON
            out_dir = Path(tmp) / "measure_out"
            out_dir.mkdir()

            def bad_browser(directory, site, plan):
                if plan.get("empty"):
                    directory.mkdir(parents=True, exist_ok=True)
                    (directory / "rss.json").write_text("[]", encoding="utf-8")
                    return {
                        "preEngineEpoch": 100,
                        "result": {
                            "emptyMs": 30000,
                            "origin": 1000,
                            "memory": [
                                {"ms": 0, "jsUsed": 10, "wasm": 100},
                                {"ms": 100, "jsUsed": 10, "wasm": 100},
                                {"ms": 200, "jsUsed": 10, "wasm": 100},
                            ],
                        },
                    }
                if plan.get("draw"):
                    draws = []
                    for cnt in (1000, 5000, 20000):
                        samples = [{"warmup": False, "cpu": 0.1, "sync": 0.2} for _ in range(30)]
                        draws.append({"count": cnt, "samples": samples})
                    return {"result": {"draws": draws}}
                return {
                    "processToFeedbackMs": float("nan"),
                    "result": {"timing": {"visible": 100.0}},
                }

            with self.assertRaises(RuntimeError):
                cost_verify.measure(out_dir, joined, browser_fn=bad_browser)
            parsed_summary = cost_verify.strict_json_loads((out_dir / "summary.json").read_bytes())
            self.assertEqual(parsed_summary["physicalWechat"], "unverified")
            self.assertEqual(len(parsed_summary["variants"]["C11"]["rounds"]), 20)
            self.assertTrue(all("error" in r for r in parsed_summary["variants"]["C11"]["rounds"]))


if __name__ == "__main__":
    unittest.main()
