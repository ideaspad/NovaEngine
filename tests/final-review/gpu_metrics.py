"""WebGL2 result contracts for the four standalone GPU verifiers."""
import json
import re
from pathlib import Path


BATCH_NEGATIVES = {
    "neg_empty_bindings", "neg_wrong_binding_count", "neg_missing_texture_slot", "neg_wrong_binding_type",
    "neg_swapped_texture_slots", "neg_wrong_sampler", "neg_old_epoch_color_target", "neg_old_epoch_bind_group",
    "neg_old_epoch_index_buffer", "neg_old_epoch_compiled_frame",
}
PROBE_NEGATIVE_CODES = {
    "softwareOnlyCode", "softwareSourceCode", "softwareSpoofPollCode", "staleEpochBumpCode",
    "staleEpochPollCode", "missingReadbackCode", "emptyRgbaCode", "crossResetCode", "crossSessionCode",
    "crossEpochCode", "mismatchDomCode", "mismatchTickCode", "duplicateFrameCode",
}
PROBE_NEGATIVE_FLAGS = {"newEpochFrame1Accepted"}
PROBE_NEGATIVES = PROBE_NEGATIVE_CODES | PROBE_NEGATIVE_FLAGS


def _web_binary(binary):
    return binary["bytes"] > 0 and re.fullmatch("[0-9a-f]{64}", binary["sha256"])


def _render(data):
    captures = data["browserCaptures"]
    metrics = data["metrics"]
    return (
        set(metrics) == {"limits", "gl", "recoveryParity"}
        and metrics["gl"]["recovery"] == metrics["recoveryParity"] == {"pixels": 0, "maxChannel": 0}
        and [(c["slot"], c["mode"]) for c in captures] == [(0, "mixed"), (1, "same_tex_1k"), (2, "mixed")]
        and captures[1]["instances"] == 1000
        and captures[1]["batches"] == captures[1]["gpuDraws"] == 1
        and _web_binary(data["web"])
    )


def _batcher(data):
    web = data["webgl2"]
    phases = web["captures"]
    return (
        data["result"] == "PASS" and set(data["binaries"]) == {"web"} and _web_binary(data["binaries"]["web"])
        and set(phases) == {"initial", "restored"}
        and phases["initial"]["epoch"] != phases["restored"]["epoch"]
        and phases["initial"]["orderHash"] == phases["restored"]["orderHash"]
        and data["comparisons"] == {"gl_initial_vs_restored": {"pixels": 0, "maxChannel": 0}}
        and set(web["negatives"]) == BATCH_NEGATIVES
        and all(n["rejected"] == 1 and n["submits"] == n["ringUsed"] == 0 for n in web["negatives"].values())
    )


def _aot(data):
    audit = data["audits"]["wasm"]
    eq = data["equivalence"]
    pairs = eq["pixelComparisons"]
    frames = pairs["gl_interp_vs_gl_aot"]
    hashes = eq["frameSha256"]
    modes = {"gl_interp", "gl_aot"}
    return (
        data["result"] == "PASS" and set(data["audits"]) == {"wasm"}
        and all(audit[f"{k}BinaryBytes"] > 0 and re.fullmatch("[0-9a-f]{64}", audit[f"{k}BinarySha256"])
                for k in ("aot", "interp"))
        and set(data["browsers"]) == set(hashes) == modes
        and all(data["browsers"][mode]["glError"] == 0 for mode in modes)
        and eq["trajectory"]["trajectoryHash"] and len(eq["ticks"]) == 4
        and set(pairs) == {"gl_interp_vs_gl_aot"}
        and set(frames) == {"tick01", "tick24", "tick48", "tick80", "perturbed48"}
        and all(m["maxChannelDiff"] == m["diffPixels"] == 0 for m in frames.values())
        and all(hashes["gl_interp"][f]["rgbaSha256"] == hashes["gl_aot"][f]["rgbaSha256"]
                and re.fullmatch("[0-9a-f]{64}", hashes["gl_aot"][f]["rgbaSha256"]) for f in frames)
    )


def _probe(data):
    web = data["webgl2"]
    captures = web["captures"]
    negatives = data["qaCliNegatives"]
    in_proc = web["inProcessNegatives"]
    return (
        data["result"] == "PASS" and data["shippingRejectedLocalProbe"] is True
        and [(c["frameId"], c["simTick"], c["inputSeq"], c["score"]) for c in captures]
        == [(1, 0, 0, 0), (2, 1, 4, 10), (3, 3, 6, 30)]
        and len({c["sha256"] for c in captures}) == 3
        and all(re.fullmatch("[0-9a-f]{64}", c["sha256"]) for c in captures)
        and set(in_proc) == PROBE_NEGATIVES
        and all(type(in_proc[key]) is int and in_proc[key] != 0 for key in PROBE_NEGATIVE_CODES)
        and all(in_proc[key] is True for key in PROBE_NEGATIVE_FLAGS)
        and set(negatives) == {"neg_software_frame", "neg_stale_device_epoch", "neg_missing_readback",
                              "neg_cross_session_splice", "neg_cross_match_epoch", "neg_dom_snapshot_mismatch"}
        and all(n["rc"] == 2 for n in negatives.values())
    )


_CONTRACTS = {
    "render2d_gpu": ("report.json", "PASS {", _render),
    "check01_batcher_gpu": ("report.json", "CHECK-01 PASS:", _batcher),
    "probe08_gpu": ("probe08_summary.json", "RESULT PASS", _probe),
    "dascript_aot": ("summary.json", "PASS E02 daScript AOT Equivalence", _aot),
}


def gpu_metrics(name: str, run_dir: Path, log: str, track=Path) -> dict:
    filename, marker, validate = _CONTRACTS[name]
    if name != "dascript_aot":
        run_dir, = run_dir.glob("run-*")
    try:
        data = json.loads(track(run_dir / filename).read_text(encoding="utf-8"))
        retired = {"native", "windows-x64-mingw", "vulkan", "vulkanVsWebgl2Parity"}
        if (not retired.intersection(data) and any(line.startswith(marker) for line in log.splitlines())
                and validate(data)):
            return data
    except (OSError, AttributeError, KeyError, TypeError, IndexError, ValueError) as exc:
        raise ValueError(f"{name} malformed WebGL2 evidence: {exc}") from exc
    raise ValueError(f"{name} WebGL2 parity, scope or pass marker mismatch")
