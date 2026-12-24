"""Producer-shaped fixtures only. No runtime or device results are imported."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import industrial_metrics as im
import verify


TRIPLE = ("wasm", "wasm_address", "wasm_undefined")
WASM32 = ("wasm32_release", "wasm32_asan", "wasm32_ubsan")
LSAN = "LeakSanitizer: detected memory leaks"


def _create_junction(link_path: Path, target_path: Path) -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(link_path), str(target_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            shell=False,
            timeout=15,
        )
        return proc.returncode == 0
    try:
        os.symlink(target_path, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


def sanitizers():
    modes = {k: dict(status="LIVE", defect_exit_code=1, clean_exit_code=0, matched_diagnostic=k)
             for k in ("address", "undefined")}
    modes["leak"] = dict(status="LIVE", defect_exit_code=1, matched_diagnostic=LSAN)
    return dict(emscripten_wasm32=modes)


class IndustrialTests(unittest.TestCase):
    def check(self, name, data, log, *changes, path="summary.json"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            report = root / "run" / path
            report.parent.mkdir(parents=True, exist_ok=True)
            report.write_text(json.dumps(data), encoding="utf-8")
            (root / "run.log").write_text(log, encoding="utf-8")
            self.assertEqual(verify.suite_metrics(name, root), data)
            (root / "run.log").write_text("", encoding="utf-8")
            with self.assertRaises(ValueError):
                verify.suite_metrics(name, root)
            (root / "run.log").write_text(log, encoding="utf-8")
            for index, mutate in enumerate(changes):
                with self.subTest(suite=name, mutation=index):
                    bad = copy.deepcopy(data)
                    mutate(bad)
                    report.write_text(json.dumps(bad), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        verify.suite_metrics(name, root)

    def test_eviction_overshoot_and_digest_in_all_runs(self):
        metrics = dict(CHECK02_S1_STAGING=dict(natural_transient_delta="0", sync_transient_delta="0",
                                               race_overshoot="0", wasted_allocs="0"),
                       CHECK02_S2_EVICT4096_FULL=dict(scan_passes="1", slot_scans="4096"),
                       CHECK02_PASS=dict(checks="7", leaks="0", digest="abc"))
        data = dict(baseline_digest="abc", runs={k: dict(metrics=copy.deepcopy(metrics)) for k in TRIPLE})
        self.check("check02_asset_evict", data, "CHECK02_VERIFY_PASS digest=abc",
                   lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S1_STAGING"].update(race_overshoot="16"),
                   lambda d: d["runs"]["wasm_address"]["metrics"]["CHECK02_PASS"].update(digest="wrong"),
                   lambda d: d["runs"].pop("wasm_undefined"),
                   lambda d: d["runs"].update(native=d["runs"]["wasm"]))

    def test_parity_profiles_and_mixed_hashes(self):
        builds = {k: dict(wasm=True, sanitizer=k.partition("_")[2]) for k in TRIPLE}
        configs = {k: dict(checks=10, failures=0, leaks=0, digest="d", stdout_sha256="h") for k in TRIPLE}
        suite = dict(parity_byte_identical=True, parity_stdout_sha256="h", parity_digest="d", configs=configs)
        for name in ("check03_bundle_peak", "shader_runtime", "data01_cook_runtime"):
            modes = {k: dict(status="LIVE", defect_exit=1, clean_exit=0, diagnostic=k)
                     for k in ("address", "undefined")}
            modes["leak"] = dict(status="LIVE", defect_exit=1, diagnostic=LSAN)
            data = dict(builds=builds, suite=suite, sanitizer_selfcheck=dict(emscripten_wasm32=modes))
            if name == "data01_cook_runtime":
                data["baker"] = dict(profiles=dict(web_webgl2=dict(tree="a")))
            self.check(name, data, "ALL PASS:",
                       lambda d: d["builds"].pop("wasm"),
                       lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"].pop("address"),
                       lambda d: d["suite"]["configs"].pop("wasm_address"),
                       lambda d: d["suite"]["configs"]["wasm_undefined"].update(stdout_sha256="mixed"),
                       lambda d: d["suite"]["configs"]["wasm"].update(checks=0))

    def test_repeat_gameplay_not_native_parity(self):
        result = dict(traj_hash="t", step_digest_sha256="s", final_score=1, final_alive=2)
        data = dict(repeat_parity=dict(bit_identical_all_60_ticks=True, **result),
                    wasm32_inline=dict(step_digest_count=60, **result))
        self.check("check04_job_gameplay", data, "CHECK04 VERIFY PASS:",
                   lambda d: d.update(cross_target_parity=d.pop("repeat_parity")),
                   lambda d: d["wasm32_inline"].update(step_digest_count=59),
                   lambda d: d["repeat_parity"].update(step_digest_sha256="mixed"))

    def test_soak_profiles(self):
        signature = dict(checks="2", overall_sha256="abc")
        s2 = dict(rounds="100", delta_steady_bytes="0", delta_steady_blocks="0",
                  monotonic_growth_rounds="0", max_post_teardown_bytes="0", tracker_leaks="0", exit_live_bytes="0")
        s4 = dict(frames="70000", steady_rebuilds="0", max_gen="65535", rollover_cycle="65536",
                  first_slot="0", post_rollover_slot="1", stale_checked="30", stale_rejected="30",
                  stale_false_hits="0", cross_epoch_rejected="1", tracker_leaks="0",
                  tracker_delta_bytes="0", tracker_delta_blocks="0", exit_live_bytes="0")
        data = dict(status="PASS", cross_target_parity=True, parity_signature=signature,
                    sanitizer_selfcheck=sanitizers(),
                    profiles={p: dict(suites=dict(
                        SUITE_S2_ZERO_GROWTH=dict(s2),
                        SUITE_S4_EXT_VIEW_GEN_TRACKER=dict(s4),
                        NOVA_SOAK_2D_LIFECYCLE_PASS=dict(failures="0", leaks="0", **signature),
                    )) for p in WASM32})
        self.check("soak_2d_lifecycle", data, "PASS soak_2d_lifecycle",
                   lambda d: d["profiles"].pop("wasm32_ubsan"),
                   lambda d: d["profiles"]["wasm32_asan"]["suites"]["NOVA_SOAK_2D_LIFECYCLE_PASS"].update(leaks="1"),
                   lambda d: d["profiles"]["wasm32_asan"]["suites"].pop("SUITE_S2_ZERO_GROWTH"),
                   lambda d: d["profiles"]["wasm32_ubsan"]["suites"].pop("SUITE_S4_EXT_VIEW_GEN_TRACKER"),
                   lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].pop("tracker_leaks"),
                   lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].update(monotonic_growth_rounds="1"),
                   lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(frames="69999"),
                   lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(stale_false_hits="1"),
                   lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(tracker_leaks="1"))

    def test_container_profiles_and_all_seven_live_controls(self):
        run = dict(checks=788, overall_hash="abc",
                   alloc=dict(active_count="0", active_bytes="0", invalid_deallocs="0", unexpected_cross="0",
                              align_violations="0", total_allocs="72", total_frees="72"))
        data = dict(result="PASS", blockers=[], baseline_checks=788, baseline_overall_hash="abc",
                    zero_stl=dict(violations=0), runs={p: copy.deepcopy(run) for p in WASM32}, wasm_probes={})
        for target, faults in (("wasm32_asan", ("asan_hbo", "asan_uaf", "asan_nova_uaf")),
                               ("wasm32_ubsan", ("ub_overflow", "ub_shift", "ub_null")),
                               ("wasm32_lsan", ("lsan_leak",))):
            modes = {} if target == "wasm32_lsan" else dict(clean=dict(ok=True, exit=0))
            modes.update({k: dict(caught=True, defect_exit=1, diagnostic=LSAN if k == "lsan_leak" else k)
                          for k in faults})
            data[target + "_status"] = "LIVE"
            data["wasm_probes"][target] = dict(status="LIVE", modes=modes)
        self.check("sust01_container_san", data, "RESULT PASS targets=3 checks=788 leaks=0 hash=abc",
                   lambda d: d.update(native_x64_ubsan_status="LIVE_TRAP_MODE"),
                   lambda d: d.update(native_x64_ubsan_status="BLOCKED"),
                   lambda d: d["runs"].pop("wasm32_release"),
                   lambda d: d["runs"]["wasm32_asan"].update(overall_hash="bad"),
                   lambda d: d["runs"]["wasm32_ubsan"]["alloc"].update(active_count="1"),
                   lambda d: d["wasm_probes"]["wasm32_asan"]["modes"].pop("asan_uaf"),
                   lambda d: d["wasm_probes"]["wasm32_ubsan"].update(status="BLOCKED"),
                   lambda d: d["wasm_probes"].pop("wasm32_lsan"),
                   lambda d: d["wasm_probes"]["wasm32_lsan"]["modes"]["lsan_leak"].update(defect_exit=0))

    def test_crash_diagnostics_four_wasm_profiles(self):
        profiles = {p: dict(checks="2", failures="0", leaks="0", digest="b" if p == "wasm_ship" else "a")
                    for p in ("wasm_dev", "wasm_ship", "wasm_dev_asan", "wasm_dev_ubsan")}
        data = dict(status="PASS", bench_workload_checksum="x", builds={p: {} for p in profiles},
                    cross_process_scenarios={p: dict(recover=True) for p in profiles},
                    bench_profiles=dict(wasm_dev={}, wasm_ship={}), sanitizer_selfcheck=sanitizers(),
                    session_parity=dict(dev_digest="a", ship_digest="b", profiles=profiles))
        self.check("sust04_crash_diag", data, "PASS sust04_crash_diag",
                   lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["leak"].update(defect_exit_code=0),
                   lambda d: d["session_parity"]["profiles"]["wasm_dev_asan"].update(digest="bad"),
                   lambda d: d["cross_process_scenarios"].pop("wasm_ship"))

    def test_webgl_readbacks(self):
        for name, marker, keys in (
                ("wire03_rendergraph_2d", "WIRE-03 PASS:", ["gl_reference_vs_retry"]),
                ("wire05_shader_prewarm", "WIRE-05 PASS", ["gl_cold_vs_warm", "gl_cold_vs_rebuilt_driver",
                                                           "gl_cold_vs_rebuilt_build", "gl_cold_vs_retry"])):
            data = dict(result="PASS", webgl2=dict(renderer="renderer"),
                        comparisons={k: dict(maxChannel=0, pixels=0) for k in keys})
            self.check(name, data, marker, lambda d: d["comparisons"][keys[0]].update(pixels=1),
                       lambda d: d["comparisons"].update(reference_vk_vs_gl=d["comparisons"].pop(keys[0])),
                       path="run-abc/report.json")

    def test_wasm_generated_bindings(self):
        row = dict(checks=2, leaks=0, overallHash="abc")
        data = dict(workItem="WIRE-07", deterministic=True, targets=dict(wasm=dict(failures=0, **row)),
                    wasmSanitizers={m: dict(schemaToolSelfTest="PASS", schemaToolGateExit=2, uiRmlUiProbeStatus="PASS")
                                    for m in ("address", "undefined")}, **row)
        self.check("wire07_generated_bindings", data, "PASS tests/wire07_generated_bindings",
                   lambda d: d.update(parity=d.pop("deterministic")),
                   lambda d: d["targets"].update(native=d["targets"]["wasm"]),
                   lambda d: d["wasmSanitizers"]["address"].update(uiRmlUiProbeStatus="CONFLICT_RUNTIME"))

    def test_webgl_autobind_recovery(self):
        verified = dict(checks=8, failures=0, dirtyRefresh=dict(leftDiffPixels=123, rightDiffPixels=0),
                        badBindingNegatives=dict(postBadBindFullDiffPixels=0), recoveryClick=dict(clicks=1))
        data = dict(result="PASS", workItem="DATA-03", webgl2=dict(verified=verified, glError=0, lost=False))
        self.check("data03_ui_autobind", data, "RESULT PASS",
                   lambda d: d.update(vulkan=dict(verified=verified)),
                   lambda d: d["webgl2"]["verified"]["recoveryClick"].update(clicks=2),
                   path="run-abc/data03_summary.json")

    def test_webgl_oom_and_never_zero(self):
        data = dict(result="PASS", webgl2_summary=dict(t3_wasm_linear_memory_bytes=33554432),
                    missing_counter_never_zero_selftest=dict(webgl2_vram_zero_rejected=dict(rejected=True)),
                    comparisons=dict(gl_a_vs_neg_a=dict(pixels=0), gl_b_vs_neg_b=dict(pixels=0),
                                     gl_bundle_a_vs_bundle_b=dict(pixels=10000)))
        self.check("bud02_memory_attribution", data, "BUD-02 ALL PASS",
                   lambda d: d["comparisons"]["gl_a_vs_neg_a"].update(pixels=2),
                   lambda d: d["comparisons"].update(vk_b_vs_neg_b=d["comparisons"].pop("gl_b_vs_neg_b")),
                   lambda d: d["missing_counter_never_zero_selftest"].clear())


class IndustrialHardeningTests(unittest.TestCase):
    def _valid_check02(self):
        metrics = dict(
            CHECK02_S1_STAGING=dict(natural_transient_delta="0", sync_transient_delta="0",
                                    race_overshoot="0", wasted_allocs="0"),
            CHECK02_S2_EVICT4096_FULL=dict(scan_passes="1", slot_scans="4096"),
            CHECK02_PASS=dict(checks="7", leaks="0", digest="abc"),
        )
        return dict(baseline_digest="abc", runs={k: dict(metrics=copy.deepcopy(metrics)) for k in TRIPLE})

    def _valid_parity(self, name="check03_bundle_peak"):
        builds = {k: dict(wasm=True, sanitizer=k.partition("_")[2]) for k in TRIPLE}
        configs = {k: dict(checks=10, failures=0, leaks=0, digest="d", stdout_sha256="h") for k in TRIPLE}
        suite = dict(parity_byte_identical=True, parity_stdout_sha256="h", parity_digest="d", configs=configs)
        modes = {k: dict(status="LIVE", defect_exit=1, clean_exit=0, diagnostic=k) for k in ("address", "undefined")}
        modes["leak"] = dict(status="LIVE", defect_exit=1, diagnostic=LSAN)
        data = dict(builds=builds, suite=suite, sanitizer_selfcheck=dict(emscripten_wasm32=modes))
        if name == "data01_cook_runtime":
            data["baker"] = dict(profiles=dict(web_webgl2=dict(tree="a")))
        return data

    def _valid_check04(self):
        res = dict(traj_hash="t", step_digest_sha256="s", final_score=1, final_alive=2)
        return dict(repeat_parity=dict(bit_identical_all_60_ticks=True, **res),
                    wasm32_inline=dict(step_digest_count=60, **res))

    def _valid_soak(self):
        signature = dict(checks="2", overall_sha256="abc")
        s2 = dict(rounds="100", delta_steady_bytes="0", delta_steady_blocks="0",
                  monotonic_growth_rounds="0", max_post_teardown_bytes="0", tracker_leaks="0", exit_live_bytes="0")
        s4 = dict(frames="70000", steady_rebuilds="0", max_gen="65535", rollover_cycle="65536",
                  first_slot="0", post_rollover_slot="1", stale_checked="30", stale_rejected="30",
                  stale_false_hits="0", cross_epoch_rejected="1", tracker_leaks="0",
                  tracker_delta_bytes="0", tracker_delta_blocks="0", exit_live_bytes="0")
        return dict(status="PASS", cross_target_parity=True, parity_signature=signature,
                    sanitizer_selfcheck=sanitizers(),
                    profiles={p: dict(suites=dict(
                        SUITE_S2_ZERO_GROWTH=dict(s2),
                        SUITE_S4_EXT_VIEW_GEN_TRACKER=dict(s4),
                        NOVA_SOAK_2D_LIFECYCLE_PASS=dict(failures="0", leaks="0", **signature),
                    )) for p in WASM32})

    def _valid_sust01(self):
        run = dict(checks=788, overall_hash="abc",
                   alloc=dict(active_count="0", active_bytes="0", invalid_deallocs="0", unexpected_cross="0",
                              align_violations="0", total_allocs="72", total_frees="72"))
        data = dict(result="PASS", blockers=[], baseline_checks=788, baseline_overall_hash="abc",
                    zero_stl=dict(violations=0), runs={p: copy.deepcopy(run) for p in WASM32}, wasm_probes={})
        for target, faults in (("wasm32_asan", ("asan_hbo", "asan_uaf", "asan_nova_uaf")),
                               ("wasm32_ubsan", ("ub_overflow", "ub_shift", "ub_null")),
                               ("wasm32_lsan", ("lsan_leak",))):
            modes = {} if target == "wasm32_lsan" else dict(clean=dict(ok=True, exit=0))
            modes.update({k: dict(caught=True, defect_exit=1, diagnostic=LSAN if k == "lsan_leak" else k)
                          for k in faults})
            data[target + "_status"] = "LIVE"
            data["wasm_probes"][target] = dict(status="LIVE", modes=modes)
        return data

    def _valid_sust04(self):
        profiles = {p: dict(checks="2", failures="0", leaks="0", digest="b" if p == "wasm_ship" else "a")
                    for p in ("wasm_dev", "wasm_ship", "wasm_dev_asan", "wasm_dev_ubsan")}
        return dict(status="PASS", bench_workload_checksum="x", builds={p: {} for p in profiles},
                    cross_process_scenarios={p: dict(recover=True) for p in profiles},
                    bench_profiles=dict(wasm_dev={}, wasm_ship={}), sanitizer_selfcheck=sanitizers(),
                    session_parity=dict(dev_digest="a", ship_digest="b", profiles=profiles))

    def _valid_wire03(self):
        return dict(result="PASS", webgl2=dict(renderer="renderer", glError=0, lost=False),
                    comparisons=dict(gl_reference_vs_retry=dict(maxChannel=0, pixels=0)))

    def _valid_wire05(self):
        keys = ("gl_cold_vs_warm", "gl_cold_vs_rebuilt_driver", "gl_cold_vs_rebuilt_build", "gl_cold_vs_retry")
        return dict(result="PASS", webgl2=dict(renderer="renderer", glError=0, lost=False),
                    comparisons={k: dict(maxChannel=0, pixels=0) for k in keys})

    def _valid_wire07(self):
        row = dict(checks=2, leaks=0, overallHash="abc")
        return dict(workItem="WIRE-07", deterministic=True, targets=dict(wasm=dict(failures=0, **row)),
                    wasmSanitizers={m: dict(schemaToolSelfTest="PASS", schemaToolGateExit=2, uiRmlUiProbeStatus="PASS")
                                    for m in ("address", "undefined")}, **row)

    def _valid_data03(self):
        verified = dict(checks=8, failures=0, dirtyRefresh=dict(leftDiffPixels=123, rightDiffPixels=0),
                        badBindingNegatives=dict(postBadBindFullDiffPixels=0), recoveryClick=dict(clicks=1))
        return dict(result="PASS", workItem="DATA-03", webgl2=dict(verified=verified, glError=0, lost=False))

    def _valid_bud02(self):
        return dict(result="PASS", webgl2_summary=dict(t3_wasm_linear_memory_bytes=33554432),
                    missing_counter_never_zero_selftest=dict(webgl2_vram_zero_rejected=dict(rejected=True)),
                    comparisons=dict(gl_a_vs_neg_a=dict(pixels=0), gl_b_vs_neg_b=dict(pixels=0),
                                     gl_bundle_a_vs_bundle_b=dict(pixels=10000)))

    def _write_run(self, root: Path, data, *, subdir=None, filename="summary.json"):
        target_dir = root / subdir if subdir else root
        target_dir.mkdir(parents=True, exist_ok=True)
        path = target_dir / filename
        path.write_text(data if isinstance(data, str) else json.dumps(data), encoding="utf-8")
        return path

    def test_strict_json_rejects_nan_infinity_duplicates_nul_and_non_object(self):
        self.assertTrue(sys.dont_write_bytecode)
        suites = (
            ("check02_asset_evict", self._valid_check02(), "CHECK02_VERIFY_PASS", None, "summary.json"),
            ("sust01_container_san", self._valid_sust01(),
             "RESULT PASS targets=3 checks=788 leaks=0 hash=abc", None, "summary.json"),
            ("wire03_rendergraph_2d", self._valid_wire03(), "WIRE-03 PASS:", "run-1", "report.json"),
            ("data03_ui_autobind", self._valid_data03(), "RESULT PASS", "run-1", "data03_summary.json"),
        )
        for name, data, log, subdir, filename in suites:
            with tempfile.TemporaryDirectory() as tmp:
                run_dir = Path(tmp) / "run"
                report = self._write_run(run_dir, data, subdir=subdir, filename=filename)
                self.assertEqual(im.industrial_metrics(name, run_dir, log), data)
                body = json.dumps(data)[1:-1]
                dup_key = next(iter(data))
                dup_val = json.dumps(data[dup_key])
                bad_payloads = [
                    '{"extra": NaN, ' + body + '}',
                    '{"extra": Infinity, ' + body + '}',
                    '{"extra": -Infinity, ' + body + '}',
                    '{' + f'{json.dumps(dup_key)}: {dup_val}, ' + body + '}',
                    '{"bad\\u0000key": 1, ' + body + '}',
                    json.dumps(data) + "\x00",
                    "[]",
                    "null",
                    "123",
                    '"PASS"',
                ]
                for idx, raw in enumerate(bad_payloads):
                    with self.subTest(suite=name, case=idx):
                        report.write_text(raw, encoding="utf-8")
                        with self.assertRaises(ValueError):
                            im.industrial_metrics(name, run_dir, log)
                with self.subTest(suite=name, case="invalid_utf8"):
                    report.write_bytes(b"\xff\xfe\x00")
                    with self.assertRaises(ValueError):
                        im.industrial_metrics(name, run_dir, log)
                # Also verify via verify.suite_metrics integration path
                (Path(tmp) / "run.log").write_text(log, encoding="utf-8")
                report.write_text('{"extra": NaN, ' + body + '}', encoding="utf-8")
                with self.assertRaises(ValueError):
                    verify.suite_metrics(name, Path(tmp))

    def test_path_traversal_symlink_junction_nul_and_track_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            run_dir = base / "run"
            data = self._valid_check02()
            report = self._write_run(run_dir, data)
            log = "CHECK02_VERIFY_PASS"

            # Invalid / traversal / NUL suite names, run_dir, and log
            for bad_name in ("../check02_asset_evict", "check02_asset_evict\x00", "unknown_suite", 123):
                with self.subTest(bad_name=bad_name):
                    with self.assertRaises(ValueError):
                        im.industrial_metrics(bad_name, run_dir, log)
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", Path(str(run_dir) + "\x00"), log)
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", run_dir, log + "\x00")
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", run_dir, None)
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", base / "missing_dir", log)
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", report, log)

            # Symlink guard on run_dir and summary.json
            orig_is_symlink = Path.is_symlink
            with mock.patch.object(Path, "is_symlink", lambda self: self == run_dir or orig_is_symlink(self)):
                with self.assertRaises(ValueError):
                    im.industrial_metrics("check02_asset_evict", run_dir, log)
            with mock.patch.object(Path, "is_symlink", lambda self: self == report or orig_is_symlink(self)):
                with self.assertRaises(ValueError):
                    im.industrial_metrics("check02_asset_evict", run_dir, log)

            # track callback redirecting outside run_dir or to a symlink
            outside_file = base / "outside.json"
            outside_file.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", run_dir, log, track=lambda _p: outside_file)

            # Real NTFS junction on run_dir itself
            junc_run_dir = base / "junc_run"
            self.assertTrue(_create_junction(junc_run_dir, run_dir))
            with self.assertRaises(ValueError):
                im.industrial_metrics("check02_asset_evict", junc_run_dir, log)

            # Real NTFS junction on run-* subdirectory for comparison & data03 suites
            for suite_name, payload, marker, filename in (
                ("wire03_rendergraph_2d", self._valid_wire03(), "WIRE-03 PASS:", "report.json"),
                ("wire05_shader_prewarm", self._valid_wire05(), "WIRE-05 PASS", "report.json"),
                ("data03_ui_autobind", self._valid_data03(), "RESULT PASS", "data03_summary.json"),
            ):
                with self.subTest(junction_suite=suite_name):
                    outside = base / f"outside_{suite_name}"
                    outside.mkdir()
                    (outside / filename).write_text(json.dumps(payload), encoding="utf-8")
                    holder = base / f"holder_{suite_name}"
                    holder.mkdir()
                    self.assertTrue(_create_junction(holder / "run-1", outside))
                    with self.assertRaises(ValueError):
                        im.industrial_metrics(suite_name, holder, marker)

            # Zero, duplicate, or regular-file run-* entries
            empty_holder = base / "empty_holder"
            empty_holder.mkdir()
            with self.assertRaises(ValueError):
                im.industrial_metrics("wire03_rendergraph_2d", empty_holder, "WIRE-03 PASS:")

            dup_holder = base / "dup_holder"
            self._write_run(dup_holder, self._valid_wire03(), subdir="run-1", filename="report.json")
            self._write_run(dup_holder, self._valid_wire03(), subdir="run-2", filename="report.json")
            with self.assertRaises(ValueError):
                im.industrial_metrics("wire03_rendergraph_2d", dup_holder, "WIRE-03 PASS:")

            file_holder = base / "file_holder"
            file_holder.mkdir()
            (file_holder / "run-1").write_text("not a dir", encoding="utf-8")
            with self.assertRaises(ValueError):
                im.industrial_metrics("wire03_rendergraph_2d", file_holder, "WIRE-03 PASS:")

    def test_overflow_negative_bool_as_int_and_noncanonical_digit_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # check02_asset_evict
            c02 = self._valid_check02()
            for idx, mutate in enumerate((
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(scan_passes=True),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(scan_passes=1.0),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(slot_scans="04096"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(slot_scans="+4096"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(slot_scans="4096 "),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S1_STAGING"].update(race_overshoot=False),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(leaks=False),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="0"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks=True),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks=1 << 63),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="9223372036854775808"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="-1"),
                lambda d: d.update(baseline_digest="   "),
            )):
                with self.subTest(suite="check02_asset_evict", case=idx):
                    bad = copy.deepcopy(c02)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS")

            # Parity suites (check03_bundle_peak, shader_runtime, data01_cook_runtime)
            for pname in ("check03_bundle_peak", "shader_runtime", "data01_cook_runtime"):
                pdata = self._valid_parity(pname)
                mutations = [
                    lambda d: d["suite"]["configs"]["wasm"].update(checks=True),
                    lambda d: d["suite"]["configs"]["wasm"].update(checks=0),
                    lambda d: d["suite"]["configs"]["wasm"].update(checks=-1),
                    lambda d: d["suite"]["configs"]["wasm"].update(checks=1 << 63),
                    lambda d: d["suite"]["configs"]["wasm"].update(failures=False),
                    lambda d: d["suite"]["configs"]["wasm"].update(leaks=0.0),
                    lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(defect_exit=True),
                    lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(defect_exit=1 << 63),
                    lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(defect_exit=-(1 << 63)),
                    lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(clean_exit=False),
                    lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(diagnostic="   "),
                ]
                if pname == "data01_cook_runtime":
                    mutations.append(lambda d: d["baker"]["profiles"].update(web_webgl2={}))
                for idx, mutate in enumerate(mutations):
                    with self.subTest(suite=pname, case=idx):
                        bad = copy.deepcopy(pdata)
                        mutate(bad)
                        self._write_run(root, bad)
                        with self.assertRaises(ValueError):
                            im.industrial_metrics(pname, root, "ALL PASS:")

            # check04_job_gameplay
            c04 = self._valid_check04()
            for idx, mutate in enumerate((
                lambda d: d["wasm32_inline"].update(step_digest_count=60.0),
                lambda d: d["wasm32_inline"].update(step_digest_count=True),
                lambda d: (d["repeat_parity"].update(final_score=-1), d["wasm32_inline"].update(final_score=-1)),
                lambda d: (d["repeat_parity"].update(final_score=True), d["wasm32_inline"].update(final_score=True)),
                lambda d: (d["repeat_parity"].update(final_alive=1 << 63), d["wasm32_inline"].update(final_alive=1 << 63)),
                lambda d: (d["repeat_parity"].update(traj_hash=" "), d["wasm32_inline"].update(traj_hash=" ")),
            )):
                with self.subTest(suite="check04_job_gameplay", case=idx):
                    bad = copy.deepcopy(c04)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("check04_job_gameplay", root, "CHECK04 VERIFY PASS:")

            # soak_2d_lifecycle
            soak = self._valid_soak()
            for idx, mutate in enumerate((
                lambda d: d["parity_signature"].update(checks="0"),
                lambda d: d["parity_signature"].update(checks=True),
                lambda d: d["parity_signature"].update(checks="02"),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].update(rounds="99"),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].update(rounds=True),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].update(rounds="9223372036854775808"),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(frames=True),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(first_slot="-1"),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(post_rollover_slot="0"),
                lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(clean_exit_code=False),
                lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["undefined"].update(defect_exit_code=True),
            )):
                with self.subTest(suite="soak_2d_lifecycle", case=idx):
                    bad = copy.deepcopy(soak)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("soak_2d_lifecycle", root, "PASS soak_2d_lifecycle")

            # sust01_container_san
            sust01 = self._valid_sust01()
            for idx, mutate in enumerate((
                lambda d: d.update(baseline_checks=True),
                lambda d: d.update(baseline_checks=0),
                lambda d: d.update(baseline_checks=1 << 63),
                lambda d: d["zero_stl"].update(violations=False),
                lambda d: d["zero_stl"].update(violations=0.0),
                lambda d: d["runs"]["wasm32_release"].update(checks=True),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs="0", total_frees="0"),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs="072", total_frees="072"),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs=True, total_frees=True),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs="9223372036854775808",
                                                                      total_frees="9223372036854775808"),
                lambda d: d["wasm_probes"]["wasm32_asan"]["modes"]["clean"].update(exit=False),
                lambda d: d["wasm_probes"]["wasm32_asan"]["modes"]["asan_uaf"].update(defect_exit=True),
                lambda d: d["wasm_probes"]["wasm32_asan"]["modes"]["asan_uaf"].update(defect_exit=1 << 63),
                lambda d: d["wasm_probes"]["wasm32_lsan"]["modes"]["lsan_leak"].update(diagnostic="generic error"),
            )):
                with self.subTest(suite="sust01_container_san", case=idx):
                    bad = copy.deepcopy(sust01)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("sust01_container_san", root,
                                              "RESULT PASS targets=3 checks=788 leaks=0 hash=abc")

            # sust04_crash_diag
            sust04 = self._valid_sust04()
            for idx, mutate in enumerate((
                lambda d: d["session_parity"]["profiles"]["wasm_dev"].update(checks="0"),
                lambda d: d["session_parity"]["profiles"]["wasm_dev"].update(checks=True),
                lambda d: d["session_parity"]["profiles"]["wasm_dev"].update(checks="9223372036854775808"),
                lambda d: d["cross_process_scenarios"].update(wasm_dev={}),
                lambda d: d["cross_process_scenarios"]["wasm_dev"].update(status="FAIL"),
                lambda d: d["cross_process_scenarios"]["wasm_dev"].update(recover=False),
                lambda d: d.update(bench_workload_checksum="   "),
            )):
                with self.subTest(suite="sust04_crash_diag", case=idx):
                    bad = copy.deepcopy(sust04)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("sust04_crash_diag", root, "PASS sust04_crash_diag")

            # wire03_rendergraph_2d & wire05_shader_prewarm
            for wname, wdata, wmarker, wkey in (
                ("wire03_rendergraph_2d", self._valid_wire03(), "WIRE-03 PASS:", "gl_reference_vs_retry"),
                ("wire05_shader_prewarm", self._valid_wire05(), "WIRE-05 PASS", "gl_cold_vs_warm"),
            ):
                wdir = root / wname
                for idx, mutate in enumerate((
                    lambda d, k=wkey: d["comparisons"][k].update(maxChannel=False),
                    lambda d, k=wkey: d["comparisons"][k].update(maxChannel=0.0),
                    lambda d, k=wkey: d["comparisons"][k].update(pixels=False),
                    lambda d, k=wkey: d["comparisons"][k].update(pixels=-1),
                    lambda d, k=wkey: d["comparisons"][k].update(pixels=1 << 63),
                    lambda d: d.update(webgl2={}),
                    lambda d: d["webgl2"].update(glError=1),
                    lambda d: d["webgl2"].update(glError=False),
                    lambda d: d["webgl2"].update(lost=True),
                )):
                    with self.subTest(suite=wname, case=idx):
                        bad = copy.deepcopy(wdata)
                        mutate(bad)
                        self._write_run(wdir, bad, subdir="run-1", filename="report.json")
                        with self.assertRaises(ValueError):
                            im.industrial_metrics(wname, wdir, wmarker)

            # wire07_generated_bindings
            w07 = self._valid_wire07()
            for idx, mutate in enumerate((
                lambda d: (d.update(checks=True), d["targets"]["wasm"].update(checks=True)),
                lambda d: (d.update(checks=0), d["targets"]["wasm"].update(checks=0)),
                lambda d: (d.update(checks=1 << 63), d["targets"]["wasm"].update(checks=1 << 63)),
                lambda d: (d.update(leaks=False), d["targets"]["wasm"].update(leaks=False)),
                lambda d: d["targets"]["wasm"].update(failures=False),
                lambda d: d["wasmSanitizers"]["address"].update(schemaToolGateExit=2.0),
                lambda d: d["wasmSanitizers"]["address"].update(schemaToolGateExit=True),
                lambda d: (d.update(overallHash=" "), d["targets"]["wasm"].update(overallHash=" ")),
            )):
                with self.subTest(suite="wire07_generated_bindings", case=idx):
                    bad = copy.deepcopy(w07)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("wire07_generated_bindings", root,
                                              "PASS tests/wire07_generated_bindings")

            # data03_ui_autobind
            d03 = self._valid_data03()
            d03_dir = root / "d03"
            for idx, mutate in enumerate((
                lambda d: d["webgl2"].update(glError=False),
                lambda d: d["webgl2"].update(glError=1),
                lambda d: d["webgl2"].update(lost=True),
                lambda d: d["webgl2"]["verified"].update(checks=True),
                lambda d: d["webgl2"]["verified"].update(checks=0),
                lambda d: d["webgl2"]["verified"].update(failures=False),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(leftDiffPixels=0),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(leftDiffPixels=True),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(leftDiffPixels=1 << 63),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(rightDiffPixels=False),
                lambda d: d["webgl2"]["verified"]["badBindingNegatives"].update(postBadBindFullDiffPixels=False),
                lambda d: d["webgl2"]["verified"]["recoveryClick"].update(clicks=True),
            )):
                with self.subTest(suite="data03_ui_autobind", case=idx):
                    bad = copy.deepcopy(d03)
                    mutate(bad)
                    self._write_run(d03_dir, bad, subdir="run-1", filename="data03_summary.json")
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("data03_ui_autobind", d03_dir, "RESULT PASS")

            # bud02_memory_attribution
            b02 = self._valid_bud02()
            # Missing optional VRAM counter represented as None is honest and accepted
            b02_none = copy.deepcopy(b02)
            b02_none["webgl2_summary"]["vram_bytes"] = None
            self._write_run(root, b02_none)
            self.assertEqual(im.industrial_metrics("bud02_memory_attribution", root, "BUD-02 ALL PASS"), b02_none)

            for idx, mutate in enumerate((
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=0),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=-1),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=True),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=1 << 63),
                lambda d: d["webgl2_summary"].update(vram_bytes=-1),
                lambda d: d["webgl2_summary"].update(vram_bytes=False),
                lambda d: d["webgl2_summary"].update(vram_bytes=1 << 63),
                lambda d: d["webgl2_summary"].update(extra_count=-1),
                lambda d: d["webgl2_summary"].update(extra_count=1 << 63),
                lambda d: d["webgl2_summary"].update(extra_ratio=-0.5),
                lambda d: d["webgl2_summary"].update(extra_ratio=1e30),
                lambda d: d["comparisons"]["gl_a_vs_neg_a"].update(pixels=False),
                lambda d: d["comparisons"]["gl_bundle_a_vs_bundle_b"].update(pixels=9999),
                lambda d: d["comparisons"]["gl_bundle_a_vs_bundle_b"].update(pixels=1 << 63),
                lambda d: d["missing_counter_never_zero_selftest"]["webgl2_vram_zero_rejected"].update(rejected=False),
            )):
                with self.subTest(suite="bud02_memory_attribution", case=idx):
                    bad = copy.deepcopy(b02)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("bud02_memory_attribution", root, "BUD-02 ALL PASS")

    def test_honest_reporting_blocked_untested_retired_and_contradictory_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data = self._valid_check02()
            good_log = "CHECK02_VERIFY_PASS"

            dishonest_mutations = [
                dict(status="BLOCKED"),
                dict(status="UNTESTED"),
                dict(status="FAIL"),
                dict(status="PARTIAL"),
                dict(result="BLOCKED"),
                dict(result="FAIL"),
                dict(result="UNTESTED"),
                dict(blocked=True),
                dict(blockers=["no browser"]),
                dict(skipped=["case1"]),
                dict(untested=True),
                dict(failures=1),
                dict(mock=True),
                dict(simulated=True),
                dict(extrapolated=True),
                dict(physicalDeviceExecuted=True),
                dict(native={}),
                dict(desktop={}),
                dict(vulkan={}),
                dict(vulkanVsWebgl2Parity={}),
                {"windows-x64-mingw": {}},
                {"windows-msvc": {}},
                dict(native_fallback=True),
                dict(vulkan_android={}),
            ]
            for idx, changes in enumerate(dishonest_mutations):
                with self.subTest(dishonest_case=idx, changes=changes):
                    self._write_run(root, data | changes)
                    with self.assertRaises(ValueError):
                        im.industrial_metrics("check02_asset_evict", root, good_log)

            # Contradictory failure/blocked lines anywhere in the log must be rejected
            self._write_run(root, data)
            for prefix in im.CONTRADICTORY_LOG_PREFIXES:
                for bad_log in (f"{good_log}\n{prefix} detail", f"{prefix} detail\n{good_log}"):
                    with self.subTest(prefix=prefix, bad_log=bad_log):
                        with self.assertRaises(ValueError):
                            im.industrial_metrics("check02_asset_evict", root, bad_log)
