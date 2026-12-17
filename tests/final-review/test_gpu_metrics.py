"""Synthetic parser controls, without launching a browser or claiming device results."""
import json
from pathlib import Path
import tempfile
import unittest

from gpu_metrics import BATCH_NEGATIVES, PROBE_NEGATIVE_CODES, PROBE_NEGATIVE_FLAGS, PROBE_NEGATIVES, gpu_metrics


class GpuContractTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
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
