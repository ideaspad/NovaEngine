"""WebGL2 result contracts for the four standalone GPU verifiers."""
import json
import math
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True


MAX_INT64 = (1 << 63) - 1
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
RETIRED_KEYS = {"native", "windows-x64-mingw", "vulkan", "vulkanVsWebgl2Parity", "desktop", "mock"}
DISHONEST_FLAGS = (
    "blocked", "blockers", "skipped", "untested", "failures",
    "mock", "simulated", "extrapolated", "softwareFallback", "physicalDeviceExecuted",
)
CONTRADICTORY_LOG_PREFIXES = ("RESULT FAIL", "RESULT BLOCKED", "CHECK-01 FAIL", "FAIL ", "BLOCKED ")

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


def _is_reparse(path: Path) -> bool:
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _reject_constant(token: str):
    raise ValueError(f"non-finite JSON constant: {token}")


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key: {key!r}")
        obj[key] = value
    return obj


def _strict_loads(text: str) -> dict:
    if not isinstance(text, str) or "\x00" in text:
        raise ValueError("JSON payload must be a NUL-free string")
    data = json.loads(
        text,
        parse_constant=_reject_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    if not isinstance(data, dict):
        raise ValueError("JSON root must be an object")
    return data


def _safe_dir(path, label: str = "run_dir") -> Path:
    if not isinstance(path, (Path, str)) or not str(path) or "\x00" in str(path):
        raise ValueError(f"{label} contains invalid characters")
    directory = Path(path)
    if _is_reparse(directory) or not directory.is_dir():
        raise ValueError(f"{label} must be an existing non-symlink directory")
    return directory


def _safe_single_run_subdir(base_dir: Path) -> Path:
    base_resolved = base_dir.resolve()
    matches = sorted(base_dir.glob("run-*"))
    if len(matches) != 1:
        raise ValueError(f"expected exactly one run-* directory, found {len(matches)}")
    sub = matches[0]
    if _is_reparse(sub) or not sub.is_dir():
        raise ValueError(f"run-* entry must be a non-symlink directory: {sub}")
    if sub.resolve().parent != base_resolved:
        raise ValueError(f"run-* directory escapes run root: {sub}")
    return sub


def _safe_child_file(base_dir: Path, filename: str) -> Path:
    if not isinstance(filename, str) or not filename or "\x00" in filename or "/" in filename or "\\" in filename or filename in (".", ".."):
        raise ValueError(f"invalid report filename: {filename!r}")
    target = base_dir / filename
    if _is_reparse(target) or not target.is_file():
        raise ValueError(f"report file missing or symlinked: {target}")
    if not target.resolve().is_relative_to(base_dir.resolve()):
        raise ValueError(f"report file escapes run directory: {target}")
    return target


def _is_int(value) -> bool:
    return type(value) is int


def _is_exact_int(value, expected: int) -> bool:
    return type(value) is int and value == expected


def _is_nonneg_int(value, max_val: int = MAX_INT64) -> bool:
    return type(value) is int and 0 <= value <= max_val


def _is_pos_int(value, max_val: int = MAX_INT64) -> bool:
    return type(value) is int and 0 < value <= max_val


def _is_hex64(value) -> bool:
    return type(value) is str and bool(HEX64_RE.fullmatch(value))


def _is_nonempty_str(value) -> bool:
    return type(value) is str and bool(value.strip()) and "\x00" not in value


def _is_zero_diff(obj, k1: str, k2: str) -> bool:
    return (isinstance(obj, dict) and set(obj) == {k1, k2}
            and _is_exact_int(obj[k1], 0) and _is_exact_int(obj[k2], 0))


def _limits_valid(limits) -> bool:
    if not isinstance(limits, dict) or not limits:
        return False
    for val in limits.values():
        if type(val) is int:
            if val < 0 or val > MAX_INT64:
                return False
        elif type(val) is float:
            if not math.isfinite(val) or val < 0 or val > MAX_INT64:
                return False
        else:
            return False
    return True


def _web_binary(binary) -> bool:
    return isinstance(binary, dict) and _is_pos_int(binary["bytes"]) and _is_hex64(binary["sha256"])


def _render(data) -> bool:
    captures = data["browserCaptures"]
    metrics = data["metrics"]
    if not isinstance(metrics, dict) or not isinstance(captures, list) or len(captures) != 3:
        return False
    if not all(isinstance(c, dict) and _is_int(c["slot"]) and type(c["mode"]) is str for c in captures):
        return False
    return (
        set(metrics) == {"limits", "gl", "recoveryParity"}
        and _limits_valid(metrics["limits"])
        and isinstance(metrics["gl"], dict)
        and _is_zero_diff(metrics["gl"]["recovery"], "pixels", "maxChannel")
        and _is_zero_diff(metrics["recoveryParity"], "pixels", "maxChannel")
        and [(c["slot"], c["mode"]) for c in captures] == [(0, "mixed"), (1, "same_tex_1k"), (2, "mixed")]
        and _is_exact_int(captures[1]["instances"], 1000)
        and _is_exact_int(captures[1]["batches"], 1)
        and _is_exact_int(captures[1]["gpuDraws"], 1)
        and _web_binary(data["web"])
    )


def _batcher(data) -> bool:
    web = data["webgl2"]
    phases = web["captures"]
    if not isinstance(web, dict) or not isinstance(phases, dict) or not isinstance(web["negatives"], dict):
        return False
    if not isinstance(data["binaries"], dict) or not isinstance(data["comparisons"], dict):
        return False
    if set(phases) != {"initial", "restored"}:
        return False
    init_p, rest_p = phases["initial"], phases["restored"]
    if not isinstance(init_p, dict) or not isinstance(rest_p, dict):
        return False
    return (
        data["result"] == "PASS" and set(data["binaries"]) == {"web"} and _web_binary(data["binaries"]["web"])
        and _is_pos_int(init_p["epoch"]) and _is_pos_int(rest_p["epoch"])
        and rest_p["epoch"] > init_p["epoch"]
        and _is_nonempty_str(init_p["orderHash"]) and init_p["orderHash"] == rest_p["orderHash"]
        and set(data["comparisons"]) == {"gl_initial_vs_restored"}
        and _is_zero_diff(data["comparisons"]["gl_initial_vs_restored"], "pixels", "maxChannel")
        and set(web["negatives"]) == BATCH_NEGATIVES
        and all(
            isinstance(n, dict)
            and _is_exact_int(n["rejected"], 1)
            and _is_exact_int(n["submits"], 0)
            and _is_exact_int(n["ringUsed"], 0)
            for n in web["negatives"].values()
        )
    )


def _aot(data) -> bool:
    audit = data["audits"]["wasm"]
    eq = data["equivalence"]
    pairs = eq["pixelComparisons"]
    frames = pairs["gl_interp_vs_gl_aot"]
    hashes = eq["frameSha256"]
    modes = {"gl_interp", "gl_aot"}
    expected_frames = {"tick01", "tick24", "tick48", "tick80", "perturbed48"}
    if not all(isinstance(x, dict) for x in (data["audits"], audit, data["browsers"], eq, pairs, frames, hashes)):
        return False
    if not isinstance(eq["ticks"], (dict, list)) or len(eq["ticks"]) != 4:
        return False
    return (
        data["result"] == "PASS" and set(data["audits"]) == {"wasm"}
        and all(_is_pos_int(audit[f"{k}BinaryBytes"]) and _is_hex64(audit[f"{k}BinarySha256"])
                for k in ("aot", "interp"))
        and set(data["browsers"]) == set(hashes) == modes
        and all(isinstance(data["browsers"][mode], dict) and _is_exact_int(data["browsers"][mode]["glError"], 0)
                for mode in modes)
        and isinstance(eq["trajectory"], dict) and _is_nonempty_str(eq["trajectory"]["trajectoryHash"])
        and set(pairs) == {"gl_interp_vs_gl_aot"}
        and set(frames) == expected_frames
        and all(isinstance(hashes[mode], dict) and set(hashes[mode]) == expected_frames for mode in modes)
        and all(_is_zero_diff(m, "maxChannelDiff", "diffPixels") for m in frames.values())
        and all(
            isinstance(hashes["gl_interp"][f], dict) and isinstance(hashes["gl_aot"][f], dict)
            and hashes["gl_interp"][f]["rgbaSha256"] == hashes["gl_aot"][f]["rgbaSha256"]
            and _is_hex64(hashes["gl_aot"][f]["rgbaSha256"])
            for f in expected_frames
        )
    )


def _probe(data) -> bool:
    web = data["webgl2"]
    captures = web["captures"]
    negatives = data["qaCliNegatives"]
    in_proc = web["inProcessNegatives"]
    if not all(isinstance(x, dict) for x in (web, negatives, in_proc)) or not isinstance(captures, list) or len(captures) != 3:
        return False
    if not all(isinstance(c, dict) and all(_is_int(c[k]) for k in ("frameId", "simTick", "inputSeq", "score"))
               for c in captures):
        return False
    return (
        data["result"] == "PASS" and data["shippingRejectedLocalProbe"] is True
        and [(c["frameId"], c["simTick"], c["inputSeq"], c["score"]) for c in captures]
        == [(1, 0, 0, 0), (2, 1, 4, 10), (3, 3, 6, 30)]
        and len({c["sha256"] for c in captures}) == 3
        and all(_is_hex64(c["sha256"]) for c in captures)
        and set(in_proc) == PROBE_NEGATIVES
        and all(_is_int(in_proc[key]) and in_proc[key] != 0 and abs(in_proc[key]) <= MAX_INT64
                for key in PROBE_NEGATIVE_CODES)
        and all(in_proc[key] is True for key in PROBE_NEGATIVE_FLAGS)
        and set(negatives) == {"neg_software_frame", "neg_stale_device_epoch", "neg_missing_readback",
                              "neg_cross_session_splice", "neg_cross_match_epoch", "neg_dom_snapshot_mismatch"}
        and all(isinstance(n, dict) and _is_exact_int(n["rc"], 2) for n in negatives.values())
    )


def _check_honest_report(data: dict, log: str) -> bool:
    if any(k in RETIRED_KEYS or k.startswith(("native", "windows-", "vulkan")) for k in data):
        return False
    if "status" in data and data["status"] != "PASS":
        return False
    if "result" in data and data["result"] != "PASS":
        return False
    for flag in DISHONEST_FLAGS:
        if flag in data and data[flag]:
            return False
    if any(line.startswith(CONTRADICTORY_LOG_PREFIXES) for line in log.splitlines()):
        return False
    return True


_CONTRACTS = {
    "render2d_gpu": ("report.json", "PASS {", _render),
    "check01_batcher_gpu": ("report.json", "CHECK-01 PASS:", _batcher),
    "probe08_gpu": ("probe08_summary.json", "RESULT PASS", _probe),
    "dascript_aot": ("summary.json", "PASS E02 daScript AOT Equivalence", _aot),
}


def gpu_metrics(name: str, run_dir: Path, log: str, track=Path) -> dict:
    if not isinstance(name, str) or "\x00" in name or name not in _CONTRACTS:
        raise ValueError(f"unknown WebGL2 GPU suite: {name!r}")
    if not isinstance(log, str) or "\x00" in log:
        raise ValueError(f"{name} invalid log")
    filename, marker, validate = _CONTRACTS[name]
    try:
        base_dir = _safe_dir(run_dir)
        target_dir = base_dir if name == "dascript_aot" else _safe_single_run_subdir(base_dir)
        report_path = _safe_child_file(target_dir, filename)
        tracked = track(report_path)
        if _is_reparse(tracked) or not tracked.is_file() or not tracked.resolve().is_relative_to(target_dir.resolve()):
            raise ValueError(f"redirected or missing report: {tracked}")
        data = _strict_loads(tracked.read_text(encoding="utf-8"))
        if (_check_honest_report(data, log)
                and any(line.startswith(marker) for line in log.splitlines())
                and validate(data)):
            return data
    except (OSError, AttributeError, KeyError, TypeError, IndexError, ValueError, UnicodeDecodeError) as exc:
        raise ValueError(f"{name} malformed WebGL2 evidence: {exc}") from exc
    raise ValueError(f"{name} WebGL2 parity, scope or pass marker mismatch")

