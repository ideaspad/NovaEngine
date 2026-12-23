"""Consumer fixtures for optional reports. No build or device is used by these tests."""
from hashlib import sha256
from pathlib import Path
import re
import tempfile
import unittest
from unittest import mock

import extra_metrics as extra
import verify


class OptionalReportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.folder = self.root / "alias"
        self.folder.mkdir()
        (self.folder / "run.log").write_text("synthetic test\n", encoding="utf-8")

    def parse(self, script):
        return verify.suite_metrics("alias", self.folder, extra_script=script)

    def test_p23_requires_all_consumers(self):
        data = dict(suite="p23_presentation_integration", allChecksExecuted=True, skippedChecks=[],
                    totalChecks=6, executedChecks=6, passedChecks=6,
                    zeroStl=dict(checkedFiles=3, violations=[]), p21OpTableParity=dict(returncode=0),
                    cppAssemblyTests=dict(output="PASS nova_p23_assembly_tests"),
                    v00Exports=dict(emptyArtifactCount=1, emptyDeterministicMatch=True,
                                    singleNodeOk=True, fourNodeOk=True, badDepRecoveryOk=True),
                    td019LiveSlang=dict(projectMaterialCount=2, distinctPipelineKeys=["a", "b"], tamperRejected=True),
                    liveRuntimeE2E=dict(catalogBytes=52, payloadBytes=27, output="PASS nova_p23_live_runtime_e2e"))
        for key in extra.P23_KEYS:
            data[key]["status"] = "PASS"
        path = self.folder / "p23_integration_report.json"
        verify.save(path, data)
        self.assertEqual(self.parse(extra.P23)["passed"], 6)
        for key in extra.P23_KEYS:
            for status in ("SKIPPED_NO_SLANGC", "FAIL", "BLOCKED"):
                verify.save(path, dict(data, **{key: {"status": status}}))
                with self.assertRaises(ValueError):
                    self.parse(extra.P23)
        data["td019LiveSlang"]["tamperRejected"] = False
        verify.save(path, data)
        with self.assertRaises(ValueError):
            self.parse(extra.P23)

    @staticmethod
    def write_p24(folder):
        data = dict(package="P24", status="PASS", liveArtifactChecks={}, liveComputeHardwareVerified=False,
                    releaseAccepted=False,
                    unitTests=dict(ok=True, testsRun=4, failures=0, errors=0, skipped=0))
        verify.save(folder / "p24_verify_report.json", data)
        (folder / "unittest_output.txt").write_text("Ran 4 tests in 0.111s\n\nOK\n")
        return data

    def test_p24_alias_execution_replays_native_inputs(self):
        def simulate(folder, step, argv, cwd, env):
            self.write_p24(folder)
            log = folder / "run.log"
            log.write_text("synthetic test\n")
            return dict(step=step, argv=list(map(str, argv)), log=log.relative_to(self.root).as_posix(),
                        exit_code=0, sha256=verify.digest(log))

        active = verify.resolve_active_suites(verify.ROOT, extra=["p24_routing=" + extra.P24])
        with mock.patch.object(verify, "command", side_effect=simulate):
            row = verify.execute("p24_routing", verify.ROOT, self.root, "r", "b", {}, self.root, active)
        folder = self.root / "p24_routing"
        self.assertEqual(row["status"], "pass", row)
        self.assertFalse(row["metrics"]["live_compute_verified"])
        manifest = {}
        self.assertTrue(verify.verify_evidence(folder, row, manifest))
        self.assertIn("p24_routing/p24_verify_report.json", manifest)
        self.assertIn("p24_routing/unittest_output.txt", manifest)
        (folder / "unittest_output.txt").unlink()
        self.assertFalse(verify.verify_evidence(folder, row))
        self.write_p24(folder)
        self.assertTrue(verify.verify_evidence(folder, row))

    def test_p24_rejects_bad_counts_skip_and_live_overclaim(self):
        data = self.write_p24(self.folder)
        for change in (dict(failures=1), dict(skipped=1), dict(testsRun=0), dict(testsRun=3), dict(errors=1)):
            verify.save(self.folder / "p24_verify_report.json", dict(data, unitTests=dict(data["unitTests"], **change)))
            with self.assertRaises(ValueError):
                self.parse(extra.P24)
        for change in (dict(liveComputeHardwareVerified=True), dict(releaseAccepted=True), dict(releaseAccepted=0)):
            verify.save(self.folder / "p24_verify_report.json", dict(data, **change))
            with self.assertRaises(ValueError):
                self.parse(extra.P24)
        del data["releaseAccepted"]
        verify.save(self.folder / "p24_verify_report.json", data)
        with self.assertRaises(ValueError):
            self.parse(extra.P24)

    def test_vfx_two_runs_and_performance_recomputed(self):
        det = ("STRESS_G1 fixture hot_allocs=0 oom_cases=3 hash=1234567890abcdef\n"
               "STRESS_G2 fixture hash2d=1234567890abcdef\n"
               "STRESS_G3 pause_parity=1 ui_isolated=1 ws_ribbon_max_jump=0.1 hash=1234567890abcdef\n"
               "STRESS_G4_STATE particles=100000 steps=60 hot_allocs=0 hot_frees=0 fixture hash=1234567890abcdef\n"
               "VFX_STRESS_SUMMARY groups=4 checks=2345 failures=0 leaks=0")
        perf = "STRESS_G4_PERF min_ms=1.0 p50_ms=2.0 p95_ms=3.0 p99_ms=4.0 max_ms=5.0 mean_ms=2.2 mpps=45.45"
        raw = det + "\n" + perf + "\n"
        log1, log2 = [self.folder / f"wasm_run_{i}.log" for i in (1, 2)]
        log1.write_text(raw)
        summary = self.folder / "result.txt"
        summary.write_text(f"PASS wasm32 deterministic SHA256={sha256(det.encode()).hexdigest()}\n"
                           "wasm_100k   p50=2.000ms p95=3.000ms mean=2.200ms mpps=45.45\n")
        with self.assertRaises(OSError):
            self.parse(extra.VFX)
        for wrong in ("leaks=1", "checks=0", "p95_ms=1.0", "pause_parity=0", "fixture2"):
            key = wrong.partition("=")[0] if "=" in wrong else "fixture"
            log2.write_text(re.sub(key + (r"=\S+" if "=" in wrong else ""), wrong, raw))
            with self.assertRaises(ValueError):
                self.parse(extra.VFX)
        log2.write_text(raw.replace("mean_ms=2.2", "mean_ms=2.3"))
        self.assertEqual(self.parse(extra.VFX)["checks_per_run"], 2345)
        summary.write_text("PASS\n")
        with self.assertRaises(ValueError):
            self.parse(extra.VFX)

    def test_multiworld_rechecks_live_targets_and_teardown_parity(self):
        hashes = {k: "a" * 64 for k in ("primary_500_sha256", "mutant_sha256", "permuted_vfx_sha256",
                                        "cross_matrix_sha256", "overall_sha256")}
        sub = dict(sha256="a" * 64, teardowns="4")
        rows = dict(SUITE_PRIMARY_500=dict(sub, post_teardown_ticks="500", teardowns="5"),
                    SUITE_MUTANT_SENSITIVITY=dict(repeat_match="1", mutant_diverged="1", mutant_sha256="a"*64),
                    SUITE_PERMUTED_VFX=sub, SUITE_CROSS_MATRIX=sub,
                    NOVA_STRESS_MULTIWORLD_PASS=dict(failures="0", leaks="0", stale_rejected="7", checks="8",
                                                     overall_sha256="a" * 64))
        san = dict(emscripten_wasm32=dict(address=dict(status="LIVE"), undefined=dict(status="LIVE")))
        verify.save(self.folder / "sanitizer_selfcheck.json", san)
        runs = {f"wasm32_{k}": dict(suites=rows) for k in ("address", "undefined", "release")}
        data = dict(status="PASS", total_checks=8, total_stale_rejected=7, sanitizer_selfcheck=san,
                    hashes=hashes, runs=runs)
        path = self.folder / "summary.json"
        verify.save(path, data)
        self.assertEqual(self.parse(extra.MULTIWORLD)["checks_per_run"], 8)
        rows["SUITE_MUTANT_SENSITIVITY"]["mutant_diverged"] = "0"
        verify.save(path, data)
        with self.assertRaises(ValueError):
            self.parse(extra.MULTIWORLD)
        rows["SUITE_MUTANT_SENSITIVITY"]["mutant_diverged"] = "1"
        runs.pop("wasm32_address")
        verify.save(path, data)
        with self.assertRaises(ValueError):
            self.parse(extra.MULTIWORLD)

    def test_reload_rejects_missing_repeat_and_drift(self):
        lines = ["PASS TORTURE_50 cycles=50 commits=150 syntax_rb=50",
                 "created_ctx=2 destroyed_ctx=2 end_live_ctx=0 leaked_ctx=0",
                 *[f"PASS CYCLE_CHECKPOINT {n}" for n in range(4)],
                 "SUMMARY checks=58 active=0 bytes=0 leaked_ctx=0 clean=1"]
        det = "\n".join(lines)
        digest = sha256(det.encode()).hexdigest()
        metrics = dict(target="wasm32", steady_bytes="1", w1_bytes="2", w50_bytes="2", wmax_bytes="2",
                       global_peak_bytes="3", wasm_linear_w1="1", wasm_linear_w50="2", wasm_linear_max="2")
        target = dict(deterministic_sha256=digest, deterministic_lines=lines, contexts_created=2,
                      contexts_destroyed=2, checks=58, metrics=metrics, repeat_metrics=metrics)
        verify.save(self.folder / "summary.json", dict(targets=dict(wasm=target), parity=True, deterministic_sha256=digest))
        raw = det + "\nMETRIC " + " ".join(f"{k}={v}" for k, v in metrics.items())
        folder = self.folder / "verified/wasm"
        folder.mkdir(parents=True)
        (folder / "results.log").write_text(raw)
        with self.assertRaises(OSError):
            self.parse(extra.RELOAD)
        (folder / "results_repeat.log").write_text(raw.replace("active=0", "active=1"))
        with self.assertRaises(ValueError):
            self.parse(extra.RELOAD)
        (folder / "results_repeat.log").write_text(raw)
        self.assertEqual(self.parse(extra.RELOAD)["rounds"], 2)
