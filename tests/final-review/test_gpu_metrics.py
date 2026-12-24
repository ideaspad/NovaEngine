"""Synthetic parser controls, without launching a browser or claiming device results."""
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

from gpu_metrics import BATCH_NEGATIVES, PROBE_NEGATIVE_CODES, PROBE_NEGATIVE_FLAGS, PROBE_NEGATIVES, gpu_metrics
from industrial_metrics import industrial_metrics


def _temp_root():
    base = Path(tempfile.gettempdir()) / "nova-r10-final-review"
    base.mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=base)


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


class GpuContractTests(unittest.TestCase):
    def setUp(self):
        temp = _temp_root()
        self.addCleanup(temp.cleanup)
        self.run = Path(temp.name)
        self.sub = self.run / "run-1"
        self.sub.mkdir()

    def check(self, name, path, data, marker):
        path.write_text(json.dumps(data), encoding="utf-8")
        self.assertEqual(gpu_metrics(name, self.run, marker), data)
        with self.assertRaises(ValueError):
            gpu_metrics(name, self.run, "")
        return lambda: gpu_metrics(name, self.run, marker)

    def reject(self, read, path, data):
        path.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaises(ValueError):
            read()

    def _valid_render(self):
        zero = dict(maxChannel=0, pixels=0)
        return dict(web=dict(bytes=1, sha256="f" * 64),
                    metrics=dict(limits=dict(zero), gl=dict(recovery=dict(zero)), recoveryParity=dict(zero)),
                    browserCaptures=[dict(slot=0, mode="mixed"),
                                     dict(slot=1, mode="same_tex_1k", batches=1, gpuDraws=1, instances=1000),
                                     dict(slot=2, mode="mixed")])

    def _valid_batcher(self):
        zero = dict(maxChannel=0, pixels=0)
        captures = dict(initial=dict(epoch=1, orderHash="abc"), restored=dict(epoch=2, orderHash="abc"))
        negatives = {k: dict(rejected=1, submits=0, ringUsed=0) for k in BATCH_NEGATIVES}
        return dict(result="PASS", binaries=dict(web=dict(bytes=1, sha256="a" * 64)),
                    webgl2=dict(captures=captures, negatives=negatives),
                    comparisons=dict(gl_initial_vs_restored=zero))

    def _valid_probe(self):
        captures = [dict(frameId=i, simTick=t, inputSeq=s, score=score, sha256=str(i) * 64)
                    for i, t, s, score in [(1, 0, 0, 0), (2, 1, 4, 10), (3, 3, 6, 30)]]
        cases = ("software_frame", "stale_device_epoch", "missing_readback", "cross_session_splice",
                 "cross_match_epoch", "dom_snapshot_mismatch")
        in_proc = {**dict.fromkeys(PROBE_NEGATIVE_CODES, 1), **dict.fromkeys(PROBE_NEGATIVE_FLAGS, True)}
        return dict(result="PASS", shippingRejectedLocalProbe=True,
                    webgl2=dict(captures=captures, inProcessNegatives=in_proc),
                    qaCliNegatives={"neg_" + k: dict(rc=2) for k in cases})

    def _valid_aot(self):
        modes = ("gl_interp", "gl_aot")
        frames = ("tick01", "tick24", "tick48", "tick80", "perturbed48")
        hashes = {m: {f: dict(rgbaSha256="a" * 64) for f in frames} for m in modes}
        diffs = {f: dict(maxChannelDiff=0, diffPixels=0) for f in frames}
        wasm = dict(interpBinaryBytes=1, interpBinarySha256="a" * 64, aotBinaryBytes=2, aotBinarySha256="b" * 64)
        return dict(result="PASS", audits=dict(wasm=wasm), browsers={m: dict(glError=0) for m in modes},
                    equivalence=dict(trajectory=dict(trajectoryHash="abc"), ticks=dict.fromkeys(["1", "24", "48", "80"]),
                                     frameSha256=hashes,
                                     pixelComparisons=dict(gl_interp_vs_gl_aot=diffs)))

    def test_render_recovery_and_1k_draw(self):
        path = self.sub / "report.json"
        zero = dict(maxChannel=0, pixels=0)
        data = dict(web=dict(bytes=1, sha256="f" * 64),
                    metrics=dict(limits=zero, gl=dict(recovery=zero), recoveryParity=zero),
                    browserCaptures=[dict(slot=0, mode="mixed"),
                                     dict(slot=1, mode="same_tex_1k", batches=1, gpuDraws=1, instances=1000),
                                     dict(slot=2, mode="mixed")])
        read = self.check("render2d_gpu", path, data, f"PASS {zero}")
        self.reject(read, path, dict(data, vulkan={"captures": data["browserCaptures"]}))
        self.reject(read, path, dict(data, metrics=dict(data["metrics"], recoveryParity=dict(zero, pixels=1))))
        data["browserCaptures"][1]["gpuDraws"] = 2
        self.reject(read, path, data)

    def test_check01_requires_restored_context_comparison(self):
        path = self.sub / "report.json"
        zero = dict(maxChannel=0, pixels=0)
        captures = dict(initial=dict(epoch=1, orderHash="abc"), restored=dict(epoch=2, orderHash="abc"))
        negatives = {k: dict(rejected=1, submits=0, ringUsed=0) for k in BATCH_NEGATIVES}
        data = dict(result="PASS", binaries=dict(web=dict(bytes=1, sha256="a" * 64)),
                    webgl2=dict(captures=captures, negatives=negatives),
                    comparisons=dict(gl_initial_vs_restored=zero))
        read = self.check("check01_batcher_gpu", path, data, "CHECK-01 PASS:")
        self.reject(read, path, dict(data, comparisons=dict(vulkan_vs_webgl2=zero)))
        self.reject(read, path, dict(data, binaries=dict(data["binaries"], native={})))
        captures["restored"]["epoch"] = 1
        self.reject(read, path, data)

    def test_probe08_requires_distinct_frame_digests_and_rejections(self):
        self.assertEqual(len(PROBE_NEGATIVES), 14)
        self.assertIn("duplicateFrameCode", PROBE_NEGATIVE_CODES)
        self.assertEqual(PROBE_NEGATIVE_FLAGS, {"newEpochFrame1Accepted"})
        path = self.sub / "probe08_summary.json"
        captures = [dict(frameId=i, simTick=t, inputSeq=s, score=score, sha256=str(i) * 64)
                    for i, t, s, score in [(1, 0, 0, 0), (2, 1, 4, 10), (3, 3, 6, 30)]]
        cases = ("software_frame", "stale_device_epoch", "missing_readback", "cross_session_splice",
                 "cross_match_epoch", "dom_snapshot_mismatch")
        in_proc = {**dict.fromkeys(PROBE_NEGATIVE_CODES, 1), **dict.fromkeys(PROBE_NEGATIVE_FLAGS, True)}
        data = dict(result="PASS", shippingRejectedLocalProbe=True,
                    webgl2=dict(captures=captures, inProcessNegatives=in_proc),
                    qaCliNegatives={"neg_" + k: dict(rc=2) for k in cases})
        read = self.check("probe08_gpu", path, data, "RESULT PASS")
        self.reject(read, path, dict(data, vulkanVsWebgl2Parity=[{}] * 3))
        self.reject(read, path, dict(data, qaCliNegatives={}))
        for bad_in_proc in (
            {k: v for k, v in in_proc.items() if k not in ("duplicateFrameCode", "newEpochFrame1Accepted")},
            dict(in_proc, duplicateFrameCode=0),
            dict(in_proc, duplicateFrameCode=True),
            dict(in_proc, newEpochFrame1Accepted=False),
            dict(in_proc, newEpochFrame1Accepted=1),
        ):
            self.reject(read, path, dict(data, webgl2=dict(data["webgl2"], inProcessNegatives=bad_in_proc)))
        captures[2]["sha256"] = captures[0]["sha256"]
        self.reject(read, path, data)

    def test_aot_requires_wasm_only_and_matching_frame_digests(self):
        path = self.run / "summary.json"
        modes = ("gl_interp", "gl_aot")
        frames = ("tick01", "tick24", "tick48", "tick80", "perturbed48")
        hashes = {m: {f: dict(rgbaSha256="a" * 64) for f in frames} for m in modes}
        diffs = {f: dict(maxChannelDiff=0, diffPixels=0) for f in frames}
        wasm = dict(interpBinaryBytes=1, interpBinarySha256="a" * 64, aotBinaryBytes=2, aotBinarySha256="b" * 64)
        data = dict(result="PASS", audits=dict(wasm=wasm), browsers={m: dict(glError=0) for m in modes},
                    equivalence=dict(trajectory=dict(trajectoryHash="abc"), ticks=dict.fromkeys(["1","24","48","80"]),
                                     frameSha256=hashes,
                                     pixelComparisons=dict(gl_interp_vs_gl_aot=diffs)))
        read = self.check("dascript_aot", path, data, "PASS E02 daScript AOT Equivalence")
        self.reject(read, path, dict(data, audits=dict(native={}, wasm=wasm)))
        self.reject(read, path, dict(data, audits=dict(wasm={})))
        self.reject(read, path, dict(data, browsers=dict(gl_interp=dict(glError=0))))
        hashes["gl_aot"]["tick01"]["rgbaSha256"] = "b" * 64
        self.reject(read, path, data)

    def test_strict_json_rejects_nan_infinity_duplicates_and_non_object(self):
        path = self.sub / "report.json"
        data = self._valid_batcher()
        body = json.dumps(data)[1:-1]
        for idx, raw in enumerate((
            '{"extra": NaN, ' + body + '}',
            '{"extra": Infinity, ' + body + '}',
            '{"extra": -Infinity, ' + body + '}',
            '{"result": "FAIL", ' + body + '}',
            '[]',
            'null',
            json.dumps(data) + "\x00",
        )):
            with self.subTest(case=idx):
                path.write_text(raw, encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("check01_batcher_gpu", self.run, "CHECK-01 PASS:")

    def test_path_traversal_symlink_junction_and_nul_guards(self):
        path = self.sub / "report.json"
        data = self._valid_render()
        path.write_text(json.dumps(data), encoding="utf-8")
        for bad_name in ("../render2d_gpu", "unknown", "render2d_gpu\x00"):
            with self.subTest(bad_name=bad_name):
                with self.assertRaises(ValueError):
                    gpu_metrics(bad_name, self.run, "PASS {}")
        with self.assertRaises(ValueError):
            gpu_metrics("render2d_gpu", Path(str(self.run) + "\x00"), "PASS {}")
        with self.assertRaises(ValueError):
            gpu_metrics("render2d_gpu", self.run, "PASS {}\x00")
        # Symlinked report file must be rejected
        orig_is_symlink = Path.is_symlink
        with mock.patch.object(Path, "is_symlink", lambda self: self == path or orig_is_symlink(self)):
            with self.assertRaises(ValueError):
                gpu_metrics("render2d_gpu", self.run, "PASS {}")
        # Ambiguous multiple run-* directories
        extra_sub = self.run / "run-2"
        extra_sub.mkdir()
        with self.assertRaises(ValueError):
            gpu_metrics("render2d_gpu", self.run, "PASS {}")
        extra_sub.rmdir()
        # Real directory junction redirecting run-* outside run_dir
        with _temp_root() as outside_tmp:
            outside = Path(outside_tmp) / "real-run"
            outside.mkdir()
            (outside / "report.json").write_text(json.dumps(data), encoding="utf-8")
            junc_parent = Path(outside_tmp) / "caller-run"
            junc_parent.mkdir()
            self.assertTrue(_create_junction(junc_parent / "run-1", outside))
            with self.assertRaises(ValueError):
                gpu_metrics("render2d_gpu", junc_parent, "PASS {}")

    def test_overflow_negative_zero_sample_and_bool_guards(self):
        # render2d_gpu
        path = self.sub / "report.json"
        base_render = self._valid_render()
        render_mutations = [
            lambda d: d["web"].update(bytes=True),
            lambda d: d["web"].update(bytes=0),
            lambda d: d["web"].update(bytes=-1),
            lambda d: d["web"].update(bytes=1 << 63),
            lambda d: d["web"].update(bytes=1.5),
            lambda d: d["metrics"]["gl"]["recovery"].update(pixels=False),
            lambda d: d["metrics"]["recoveryParity"].update(maxChannel=0.0),
            lambda d: d["metrics"].update(limits={}),
            lambda d: d["metrics"].update(limits={"maxChannel": -1, "pixels": 0}),
            lambda d: d["metrics"].update(limits={"maxChannel": 1 << 63, "pixels": 0}),
            lambda d: d["browserCaptures"][0].update(slot=False),
            lambda d: d["browserCaptures"][1].update(batches=True),
            lambda d: d["browserCaptures"][1].update(gpuDraws=True),
            lambda d: d["browserCaptures"][1].update(instances=1000.0),
        ]
        for idx, mutate in enumerate(render_mutations):
            with self.subTest(suite="render2d_gpu", case=idx):
                bad = copy.deepcopy(base_render)
                mutate(bad)
                path.write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("render2d_gpu", self.run, "PASS {}")

        # check01_batcher_gpu
        base_batcher = self._valid_batcher()
        batcher_mutations = [
            lambda d: d["webgl2"]["captures"]["initial"].update(epoch=0),
            lambda d: d["webgl2"]["captures"]["initial"].update(epoch=-1),
            lambda d: d["webgl2"]["captures"]["initial"].update(epoch=False),
            lambda d: d["webgl2"]["captures"]["restored"].update(epoch=1),
            lambda d: (d["webgl2"]["captures"]["initial"].update(epoch=3),
                       d["webgl2"]["captures"]["restored"].update(epoch=2)),
            lambda d: d["webgl2"]["captures"]["restored"].update(epoch=1 << 63),
            lambda d: (d["webgl2"]["captures"]["initial"].update(orderHash=""),
                       d["webgl2"]["captures"]["restored"].update(orderHash="")),
            lambda d: d["webgl2"]["negatives"]["neg_empty_bindings"].update(rejected=True),
            lambda d: d["webgl2"]["negatives"]["neg_empty_bindings"].update(submits=False),
            lambda d: d["comparisons"]["gl_initial_vs_restored"].update(pixels=False),
        ]
        for idx, mutate in enumerate(batcher_mutations):
            with self.subTest(suite="check01_batcher_gpu", case=idx):
                bad = copy.deepcopy(base_batcher)
                mutate(bad)
                path.write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("check01_batcher_gpu", self.run, "CHECK-01 PASS:")

        # probe08_gpu
        probe_path = self.sub / "probe08_summary.json"
        base_probe = self._valid_probe()
        probe_mutations = [
            lambda d: d["webgl2"]["captures"][0].update(frameId=True),
            lambda d: d["webgl2"]["captures"][0].update(simTick=False),
            lambda d: d["qaCliNegatives"]["neg_software_frame"].update(rc=2.0),
            lambda d: d["webgl2"]["inProcessNegatives"].update(duplicateFrameCode=1 << 63),
        ]
        for idx, mutate in enumerate(probe_mutations):
            with self.subTest(suite="probe08_gpu", case=idx):
                bad = copy.deepcopy(base_probe)
                mutate(bad)
                probe_path.write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("probe08_gpu", self.run, "RESULT PASS")

        # dascript_aot
        aot_path = self.run / "summary.json"
        base_aot = self._valid_aot()
        aot_mutations = [
            lambda d: d["audits"]["wasm"].update(aotBinaryBytes=True),
            lambda d: d["audits"]["wasm"].update(interpBinaryBytes=1 << 63),
            lambda d: d["browsers"]["gl_aot"].update(glError=False),
            lambda d: d["equivalence"]["pixelComparisons"]["gl_interp_vs_gl_aot"]["tick01"].update(maxChannelDiff=False),
            lambda d: d["equivalence"]["trajectory"].update(trajectoryHash="   "),
            lambda d: d["equivalence"]["frameSha256"]["gl_aot"].update(extra_frame=dict(rgbaSha256="a" * 64)),
        ]
        for idx, mutate in enumerate(aot_mutations):
            with self.subTest(suite="dascript_aot", case=idx):
                bad = copy.deepcopy(base_aot)
                mutate(bad)
                aot_path.write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("dascript_aot", self.run, "PASS E02 daScript AOT Equivalence")

    def test_honest_blocked_untested_and_no_extrapolation_guards(self):
        path = self.sub / "report.json"
        base = self._valid_render()
        for changes in (
            dict(status="BLOCKED"),
            dict(status="UNTESTED"),
            dict(result="FAIL"),
            dict(blocked=True),
            dict(blockers=["no GPU"]),
            dict(untested=True),
            dict(skipped=1),
            dict(mock=True),
            dict(softwareFallback=True),
            dict(physicalDeviceExecuted=True),
            dict(desktop={}),
            dict(native_x64={}),
        ):
            with self.subTest(changes=changes):
                path.write_text(json.dumps(base | changes), encoding="utf-8")
                with self.assertRaises(ValueError):
                    gpu_metrics("render2d_gpu", self.run, "PASS {}")
        path.write_text(json.dumps(base), encoding="utf-8")
        for bad_log in ("PASS {}\nRESULT FAIL", "RESULT BLOCKED\nPASS {}", "PASS {}\nFAIL recovery"):
            with self.subTest(bad_log=bad_log):
                with self.assertRaises(ValueError):
                    gpu_metrics("render2d_gpu", self.run, bad_log)


class IndustrialMetricsHardeningTests(unittest.TestCase):
    def _write_run(self, root: Path, data, *, subdir=None, filename="summary.json", raw_text=None):
        target_dir = root / subdir if subdir else root
        target_dir.mkdir(parents=True, exist_ok=True)
        path = target_dir / filename
        path.write_text(raw_text if raw_text is not None else json.dumps(data), encoding="utf-8")
        return path

    def _valid_check02(self):
        metrics = dict(
            CHECK02_S1_STAGING=dict(natural_transient_delta="0", sync_transient_delta="0",
                                    race_overshoot="0", wasted_allocs="0"),
            CHECK02_S2_EVICT4096_FULL=dict(scan_passes="1", slot_scans="4096"),
            CHECK02_PASS=dict(checks="7", leaks="0", digest="abc"),
        )
        return dict(baseline_digest="abc",
                    runs={k: dict(metrics=copy.deepcopy(metrics)) for k in ("wasm", "wasm_address", "wasm_undefined")})

    def _valid_parity(self):
        triple = ("wasm", "wasm_address", "wasm_undefined")
        modes = {k: dict(status="LIVE", defect_exit=1, clean_exit=0, diagnostic=k) for k in ("address", "undefined")}
        modes["leak"] = dict(status="LIVE", defect_exit=1, diagnostic="LeakSanitizer: detected memory leaks")
        return dict(
            builds={k: dict(wasm=True, sanitizer=k.partition("_")[2]) for k in triple},
            suite=dict(parity_byte_identical=True, parity_stdout_sha256="h", parity_digest="d",
                       configs={k: dict(checks=10, failures=0, leaks=0, digest="d", stdout_sha256="h") for k in triple}),
            sanitizer_selfcheck=dict(emscripten_wasm32=modes),
        )

    def _valid_bud02(self):
        return dict(
            result="PASS",
            webgl2_summary=dict(t3_wasm_linear_memory_bytes=33554432),
            missing_counter_never_zero_selftest=dict(webgl2_vram_zero_rejected=dict(rejected=True)),
            comparisons=dict(gl_a_vs_neg_a=dict(pixels=0), gl_b_vs_neg_b=dict(pixels=0),
                             gl_bundle_a_vs_bundle_b=dict(pixels=10000)),
        )

    def test_industrial_strict_json_and_path_guards(self):
        with _temp_root() as temp:
            root = Path(temp)
            data = self._valid_check02()
            body = json.dumps(data)[1:-1]
            for idx, raw in enumerate((
                '{"extra": NaN, ' + body + '}',
                '{"extra": Infinity, ' + body + '}',
                '{"baseline_digest": "bad", ' + body + '}',
                '[]',
                'null',
                json.dumps(data) + "\x00",
            )):
                with self.subTest(case=idx):
                    self._write_run(root, None, raw_text=raw)
                    with self.assertRaises(ValueError):
                        industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS")
            path = self._write_run(root, data)
            for bad_name in ("../check02_asset_evict", "unknown", "check02_asset_evict\x00"):
                with self.assertRaises(ValueError):
                    industrial_metrics(bad_name, root, "CHECK02_VERIFY_PASS")
            with self.assertRaises(ValueError):
                industrial_metrics("check02_asset_evict", Path(str(root) + "\x00"), "CHECK02_VERIFY_PASS")
            with self.assertRaises(ValueError):
                industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS\x00")
            orig_is_symlink = Path.is_symlink
            with mock.patch.object(Path, "is_symlink", lambda self: self == path or orig_is_symlink(self)):
                with self.assertRaises(ValueError):
                    industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS")
            # Real directory junction redirecting run-* outside run_dir
            outside = root / "outside-wire03"
            outside.mkdir()
            w03 = dict(result="PASS", webgl2=dict(renderer="r"),
                       comparisons=dict(gl_reference_vs_retry=dict(maxChannel=0, pixels=0)))
            (outside / "report.json").write_text(json.dumps(w03), encoding="utf-8")
            junc_parent = root / "wire03-run"
            junc_parent.mkdir()
            self.assertTrue(_create_junction(junc_parent / "run-1", outside))
            with self.assertRaises(ValueError):
                industrial_metrics("wire03_rendergraph_2d", junc_parent, "WIRE-03 PASS:")

    def test_industrial_overflow_negative_zero_sample_and_bool_guards(self):
        with _temp_root() as temp:
            root = Path(temp)
            # check02_asset_evict
            c02 = self._valid_check02()
            for idx, mutate in enumerate((
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="0"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="-1"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks=True),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(checks="99999999999999999999999"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_PASS"].update(leaks=False),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S1_STAGING"].update(race_overshoot="-0"),
                lambda d: d["runs"]["wasm"]["metrics"]["CHECK02_S2_EVICT4096_FULL"].update(scan_passes=True),
            )):
                with self.subTest(suite="check02_asset_evict", case=idx):
                    bad = copy.deepcopy(c02)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS")

            # check03_bundle_peak (PARITY_SUITES)
            c03 = self._valid_parity()
            for idx, mutate in enumerate((
                lambda d: d["suite"]["configs"]["wasm"].update(checks=True),
                lambda d: d["suite"]["configs"]["wasm"].update(checks=1 << 63),
                lambda d: d["suite"]["configs"]["wasm"].update(failures=False),
                lambda d: d["suite"]["configs"]["wasm"].update(leaks=0.0),
                lambda d: d["sanitizer_selfcheck"]["emscripten_wasm32"]["address"].update(clean_exit=False),
            )):
                with self.subTest(suite="check03_bundle_peak", case=idx):
                    bad = copy.deepcopy(c03)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("check03_bundle_peak", root, "ALL PASS:")

            # check04_job_gameplay
            res04 = dict(traj_hash="t", step_digest_sha256="s", final_score=1, final_alive=2)
            c04 = dict(repeat_parity=dict(bit_identical_all_60_ticks=True, **res04),
                       wasm32_inline=dict(step_digest_count=60, **res04))
            for idx, mutate in enumerate((
                lambda d: d["wasm32_inline"].update(step_digest_count=60.0),
                lambda d: (d["repeat_parity"].update(final_score=-1), d["wasm32_inline"].update(final_score=-1)),
                lambda d: (d["repeat_parity"].update(final_alive=1 << 63), d["wasm32_inline"].update(final_alive=1 << 63)),
                lambda d: (d["repeat_parity"].update(final_score=True), d["wasm32_inline"].update(final_score=True)),
            )):
                with self.subTest(suite="check04_job_gameplay", case=idx):
                    bad = copy.deepcopy(c04)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("check04_job_gameplay", root, "CHECK04 VERIFY PASS:")

            # bud02_memory_attribution
            b02 = self._valid_bud02()
            for idx, mutate in enumerate((
                lambda d: d["comparisons"]["gl_a_vs_neg_a"].update(pixels=False),
                lambda d: d["comparisons"]["gl_bundle_a_vs_bundle_b"].update(pixels=1 << 63),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=0),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=-1),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=1 << 63),
                lambda d: d["webgl2_summary"].update(t3_wasm_linear_memory_bytes=True),
            )):
                with self.subTest(suite="bud02_memory_attribution", case=idx):
                    bad = copy.deepcopy(b02)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("bud02_memory_attribution", root, "BUD-02 ALL PASS")

            # wire07_generated_bindings & data03_ui_autobind
            row = dict(checks=2, leaks=0, overallHash="abc")
            w07 = dict(workItem="WIRE-07", deterministic=True, targets=dict(wasm=dict(failures=0, **row)),
                       wasmSanitizers={m: dict(schemaToolSelfTest="PASS", schemaToolGateExit=2, uiRmlUiProbeStatus="PASS")
                                       for m in ("address", "undefined")}, **row)
            for idx, mutate in enumerate((
                lambda d: (d.update(checks=True), d["targets"]["wasm"].update(checks=True)),
                lambda d: (d.update(leaks=False), d["targets"]["wasm"].update(leaks=False)),
                lambda d: d["wasmSanitizers"]["address"].update(schemaToolGateExit=2.0),
            )):
                with self.subTest(suite="wire07_generated_bindings", case=idx):
                    bad = copy.deepcopy(w07)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("wire07_generated_bindings", root, "PASS tests/wire07_generated_bindings")

            d03_dir = root / "d03"
            verified = dict(checks=8, failures=0, dirtyRefresh=dict(leftDiffPixels=123, rightDiffPixels=0),
                            badBindingNegatives=dict(postBadBindFullDiffPixels=0), recoveryClick=dict(clicks=1))
            d03 = dict(result="PASS", workItem="DATA-03", webgl2=dict(verified=verified, glError=0, lost=False))
            for idx, mutate in enumerate((
                lambda d: d["webgl2"].update(glError=False),
                lambda d: d["webgl2"]["verified"].update(checks=True),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(leftDiffPixels=0),
                lambda d: d["webgl2"]["verified"]["dirtyRefresh"].update(leftDiffPixels=1 << 63),
                lambda d: d["webgl2"]["verified"]["recoveryClick"].update(clicks=True),
            )):
                with self.subTest(suite="data03_ui_autobind", case=idx):
                    bad = copy.deepcopy(d03)
                    mutate(bad)
                    self._write_run(d03_dir, bad, subdir="run-1", filename="data03_summary.json")
                    with self.assertRaises(ValueError):
                        industrial_metrics("data03_ui_autobind", d03_dir, "RESULT PASS")

            # soak_2d_lifecycle, sust01_container_san, sust04_crash_diag, wire03_rendergraph_2d
            lsan = "LeakSanitizer: detected memory leaks"
            san_modes = {k: dict(status="LIVE", defect_exit_code=1, clean_exit_code=0, matched_diagnostic=k)
                         for k in ("address", "undefined")}
            san_modes["leak"] = dict(status="LIVE", defect_exit_code=1, matched_diagnostic=lsan)
            san = dict(emscripten_wasm32=san_modes)
            sig = dict(checks="2", overall_sha256="abc")
            s2 = dict(rounds="100", delta_steady_bytes="0", delta_steady_blocks="0",
                      monotonic_growth_rounds="0", max_post_teardown_bytes="0", tracker_leaks="0", exit_live_bytes="0")
            s4 = dict(frames="70000", steady_rebuilds="0", max_gen="65535", rollover_cycle="65536",
                      first_slot="0", post_rollover_slot="1", stale_checked="30", stale_rejected="30",
                      stale_false_hits="0", cross_epoch_rejected="1", tracker_leaks="0",
                      tracker_delta_bytes="0", tracker_delta_blocks="0", exit_live_bytes="0")
            soak = dict(status="PASS", cross_target_parity=True, parity_signature=sig, sanitizer_selfcheck=san,
                        profiles={p: dict(suites=dict(
                            SUITE_S2_ZERO_GROWTH=dict(s2),
                            SUITE_S4_EXT_VIEW_GEN_TRACKER=dict(s4),
                            NOVA_SOAK_2D_LIFECYCLE_PASS=dict(failures="0", leaks="0", **sig),
                        )) for p in ("wasm32_release", "wasm32_asan", "wasm32_ubsan")})
            for idx, mutate in enumerate((
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S2_ZERO_GROWTH"].update(rounds="99999999999999999999999"),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(frames=True),
                lambda d: d["profiles"]["wasm32_release"]["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"].update(first_slot="-1"),
                lambda d: d["parity_signature"].update(checks="0"),
            )):
                with self.subTest(suite="soak_2d_lifecycle", case=idx):
                    bad = copy.deepcopy(soak)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("soak_2d_lifecycle", root, "PASS soak_2d_lifecycle")

            crun = dict(checks=788, overall_hash="abc",
                        alloc=dict(active_count="0", active_bytes="0", invalid_deallocs="0", unexpected_cross="0",
                                   align_violations="0", total_allocs="72", total_frees="72"))
            sust01 = dict(result="PASS", blockers=[], baseline_checks=788, baseline_overall_hash="abc",
                          zero_stl=dict(violations=0),
                          runs={p: copy.deepcopy(crun) for p in ("wasm32_release", "wasm32_asan", "wasm32_ubsan")},
                          wasm_probes={})
            for tgt, flts in (("wasm32_asan", ("asan_hbo", "asan_uaf", "asan_nova_uaf")),
                              ("wasm32_ubsan", ("ub_overflow", "ub_shift", "ub_null")),
                              ("wasm32_lsan", ("lsan_leak",))):
                ms = {} if tgt == "wasm32_lsan" else dict(clean=dict(ok=True, exit=0))
                ms.update({k: dict(caught=True, defect_exit=1, diagnostic=lsan if k == "lsan_leak" else k) for k in flts})
                sust01[tgt + "_status"] = "LIVE"
                sust01["wasm_probes"][tgt] = dict(status="LIVE", modes=ms)
            for idx, mutate in enumerate((
                lambda d: d["zero_stl"].update(violations=False),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs="0", total_frees="0"),
                lambda d: d["runs"]["wasm32_release"]["alloc"].update(total_allocs="99999999999999999999999",
                                                                      total_frees="99999999999999999999999"),
                lambda d: d["wasm_probes"]["wasm32_asan"]["modes"]["clean"].update(exit=False),
            )):
                with self.subTest(suite="sust01_container_san", case=idx):
                    bad = copy.deepcopy(sust01)
                    mutate(bad)
                    self._write_run(root, bad)
                    with self.assertRaises(ValueError):
                        industrial_metrics("sust01_container_san", root,
                                           "RESULT PASS targets=3 checks=788 leaks=0 hash=abc")

            w03_dir = root / "w03"
            w03 = dict(result="PASS", webgl2=dict(renderer="r"),
                       comparisons=dict(gl_reference_vs_retry=dict(maxChannel=0, pixels=0)))
            for idx, mutate in enumerate((
                lambda d: d["comparisons"]["gl_reference_vs_retry"].update(pixels=False),
                lambda d: d["comparisons"]["gl_reference_vs_retry"].update(maxChannel=0.0),
                lambda d: d["webgl2"].update(glError=1),
                lambda d: d["webgl2"].update(lost=True),
            )):
                with self.subTest(suite="wire03_rendergraph_2d", case=idx):
                    bad = copy.deepcopy(w03)
                    mutate(bad)
                    self._write_run(w03_dir, bad, subdir="run-1", filename="report.json")
                    with self.assertRaises(ValueError):
                        industrial_metrics("wire03_rendergraph_2d", w03_dir, "WIRE-03 PASS:")

    def test_industrial_honest_blocked_untested_guards(self):
        with _temp_root() as temp:
            root = Path(temp)
            data = self._valid_check02()
            for changes in (
                dict(status="BLOCKED"),
                dict(status="UNTESTED"),
                dict(result="FAIL"),
                dict(blocked=True),
                dict(blockers=["no browser"]),
                dict(skipped=["case1"]),
                dict(untested=True),
                dict(mock=True),
                dict(physicalDeviceExecuted=True),
                dict(desktop={}),
            ):
                with self.subTest(changes=changes):
                    self._write_run(root, data | changes)
                    with self.assertRaises(ValueError):
                        industrial_metrics("check02_asset_evict", root, "CHECK02_VERIFY_PASS")
            self._write_run(root, data)
            for bad_log in ("CHECK02_VERIFY_PASS\nRESULT FAIL", "RESULT BLOCKED\nCHECK02_VERIFY_PASS"):
                with self.subTest(bad_log=bad_log):
                    with self.assertRaises(ValueError):
                        industrial_metrics("check02_asset_evict", root, bad_log)

