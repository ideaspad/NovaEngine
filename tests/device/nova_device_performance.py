"""Desktop WebGL2 draw/readback diagnostics. See docs/roadmap.md §4."""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import subprocess
import sys
from typing import Any, Mapping, Sequence

sys.dont_write_bytecode = True

TIERS = (1000, 5000, 10000, 20000, 50000)
MISSING = (
    "mobile_browser_android_midrange_20k",
    "mobile_browser_android_entry_6gb",
    "mobile_browser_ios_safari",
    "native_50k_presentation",
    "complete_dynamic_project_artifact_and_swap",
    "full_input_to_submit_cpu_excluding_gpu_wait",
    "actual_present_rate_and_intervals",
    "gpu_skips_and_simulation_backlog",
    "long_soak_thermal_and_resume",
)
MAX_JSON_BYTES = 16 * 1024 * 1024
MAX_COMMAND_TIMEOUT_S = 3600.0
ALLOWED_PERFORMANCE_STATUSES = ("blocked", "pass", "fail", "invalid")


def _is_exact_int(value: Any) -> bool:
    return type(value) is int


def _validate_non_negative_ms(value: Any) -> float:
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise ValueError(f"invalid non-negative finite millisecond sample: {value!r}")
    return 0.0 if value == 0 else float(value)


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"non-standard JSON constant not allowed: {token}")


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate JSON key: {key!r}")
        obj[key] = value
    return obj


def loads_strict_json(raw: str | bytes | bytearray, *, max_bytes: int = MAX_JSON_BYTES) -> Any:
    """Parse strict RFC 8259 JSON, rejecting NaN/Infinity, duplicate keys, and oversized payloads."""
    if not _is_exact_int(max_bytes) or max_bytes <= 0:
        raise ValueError(f"max_bytes must be a positive int: {max_bytes!r}")
    if isinstance(raw, (bytes, bytearray)):
        if len(raw) > max_bytes:
            raise ValueError(f"JSON payload exceeds {max_bytes} bytes")
        try:
            text = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("JSON payload is not valid UTF-8") from exc
    elif isinstance(raw, str):
        if len(raw.encode("utf-8")) > max_bytes:
            raise ValueError(f"JSON payload exceeds {max_bytes} bytes")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )


def dumps_strict_json(obj: Any, *, indent: int | None = 2) -> str:
    """Serialize strict JSON with allow_nan=False."""
    return json.dumps(obj, indent=indent, allow_nan=False)


def _validate_raw_path_str(path: Path | str) -> str:
    if not isinstance(path, (str, Path)):
        raise ValueError(f"path must be str or Path: {path!r}")
    raw = os.fspath(path)
    if not raw or not raw.strip():
        raise ValueError("path must be non-empty")
    if any(ord(ch) < 32 for ch in raw):
        raise ValueError(f"path contains control characters or NUL: {raw!r}")
    # Reject Windows alternate data stream colons outside a leading drive letter (e.g. C:).
    colon_check = raw[2:] if len(raw) >= 2 and raw[1] == ":" and raw[0].isalpha() else raw
    if ":" in colon_check:
        raise ValueError(f"path contains illegal colon: {raw!r}")
    return raw


def validate_safe_path(
    path: Path | str,
    *,
    base_dir: Path | str | None = None,
    forbid_under: Path | str | None = None,
    must_be_empty: bool = False,
    allow_symlinks: bool = False,
) -> Path:
    """Validate and resolve a filesystem path with traversal, symlink, and root boundary checks."""
    raw = _validate_raw_path_str(path)
    candidate = Path(raw)

    base_resolved: Path | None = None
    if base_dir is not None:
        base_raw = _validate_raw_path_str(base_dir)
        base_resolved = Path(base_raw).resolve(strict=False)
        if not candidate.is_absolute():
            if ".." in candidate.parts:
                raise ValueError(f"path traversal segment not allowed: {raw!r}")
            joined = base_resolved / candidate
        else:
            joined = candidate
    else:
        joined = candidate

    if not allow_symlinks:
        if joined.is_symlink():
            raise ValueError(f"symlink path not allowed: {raw!r}")
        if base_resolved is not None and not candidate.is_absolute():
            cur = base_resolved
            for part in candidate.parts:
                cur = cur / part
                if cur.is_symlink():
                    raise ValueError(f"symlink component not allowed: {cur}")

    resolved = joined.resolve(strict=False)

    if base_resolved is not None and not resolved.is_relative_to(base_resolved):
        raise ValueError(f"path escapes base_dir: {raw!r}")

    if forbid_under is not None:
        forbid_raw = _validate_raw_path_str(forbid_under)
        forbid_resolved = Path(forbid_raw).resolve(strict=False)
        if resolved.is_relative_to(forbid_resolved):
            raise ValueError(f"path must be outside forbidden root: {raw!r}")

    if must_be_empty and resolved.exists():
        if not resolved.is_dir():
            raise ValueError(f"output path is not a directory: {resolved}")
        if any(resolved.iterdir()):
            raise ValueError(f"output directory must be empty: {resolved}")

    return resolved


def load_strict_json_file(
    path: Path | str,
    *,
    base_dir: Path | str | None = None,
    forbid_under: Path | str | None = None,
    max_bytes: int = MAX_JSON_BYTES,
    allow_symlinks: bool = False,
) -> Any:
    """Safely open, size-check, and strictly parse a JSON file."""
    if not _is_exact_int(max_bytes) or max_bytes <= 0:
        raise ValueError(f"max_bytes must be a positive int: {max_bytes!r}")
    safe_path = validate_safe_path(
        path,
        base_dir=base_dir,
        forbid_under=forbid_under,
        allow_symlinks=allow_symlinks,
    )
    if not safe_path.is_file():
        raise FileNotFoundError(f"JSON file not found: {safe_path}")
    with safe_path.open("rb") as handle:
        data = handle.read(max_bytes + 1)
    if len(data) > max_bytes:
        raise ValueError(f"JSON file exceeds {max_bytes} bytes: {safe_path}")
    return loads_strict_json(data, max_bytes=max_bytes)


def run_command_safe(
    cmd: Sequence[str | os.PathLike[str]],
    *,
    timeout_s: float = 60.0,
    cwd: Path | str | None = None,
    env: Mapping[str, str] | None = None,
    input_text: str | None = None,
) -> subprocess.CompletedProcess[str]:
    """Run an argv command with shell=False, bounded timeout, and PYTHONDONTWRITEBYTECODE=1."""
    if isinstance(cmd, (str, bytes, bytearray)) or not isinstance(cmd, Sequence) or len(cmd) == 0:
        raise ValueError("cmd must be a non-empty sequence of arguments (shell=False)")
    argv: list[str] = []
    for index, item in enumerate(cmd):
        if not isinstance(item, (str, os.PathLike)):
            raise ValueError(f"cmd[{index}] must be str or PathLike: {item!r}")
        arg = os.fspath(item)
        if not isinstance(arg, str):
            raise ValueError(f"cmd[{index}] must decode to str: {item!r}")
        if "\x00" in arg:
            raise ValueError(f"cmd[{index}] contains NUL byte")
        if index == 0 and not arg.strip():
            raise ValueError("cmd[0] executable must be non-empty")
        argv.append(arg)

    if (
        type(timeout_s) not in (int, float)
        or not math.isfinite(timeout_s)
        or timeout_s <= 0
        or timeout_s > MAX_COMMAND_TIMEOUT_S
    ):
        raise ValueError(f"timeout_s must be finite in (0, {MAX_COMMAND_TIMEOUT_S}]: {timeout_s!r}")

    cwd_path: Path | None = None
    if cwd is not None:
        cwd_path = validate_safe_path(cwd)
        if not cwd_path.is_dir():
            raise ValueError(f"cwd is not an existing directory: {cwd_path}")

    child_env = dict(os.environ if env is None else env)
    child_env["PYTHONDONTWRITEBYTECODE"] = "1"
    for key, value in child_env.items():
        if not isinstance(key, str) or not isinstance(value, str) or "\x00" in key or "\x00" in value:
            raise ValueError(f"invalid environment entry for key {key!r}")

    return subprocess.run(
        argv,
        shell=False,
        cwd=str(cwd_path) if cwd_path is not None else None,
        env=child_env,
        input=input_text,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=float(timeout_s),
        check=False,
    )


def reference_trace() -> list[str]:
    """Independent closed-form oracle for the 140-step seeded starfield."""
    seed = 0x53544152
    initial = []
    for _ in range(1000):
        seed = (1664525 * seed + 1013904223) % 2**32
        x = seed >> 16
        seed = (1664525 * seed + 1013904223) % 2**32
        initial.append((x, seed >> 16))
    fingerprint = 14695981039346656037
    trace = []
    for tick in range(1, 141):
        distance = tick + 6 * max(0, min(tick, 35) - 10)
        drift = 17 * max(0, min(tick, 70) - 35)
        for i, (x, y) in enumerate(initial):
            for axis in (x + (i % 13 + 1) * distance, y + drift):
                for byte in (axis & 255, (axis >> 8) & 255):
                    fingerprint = ((fingerprint ^ byte) * 1099511628211) & 0xffffffffffffffff
        trace.append(f"{fingerprint:016x}")
    return trace


def first_difference(expected: list[str], trace: list[str]) -> int | None:
    if not isinstance(expected, (list, tuple)) or not isinstance(trace, (list, tuple)):
        return 0
    for i, (a, b) in enumerate(zip(expected, trace)):
        if not isinstance(a, str) or not isinstance(b, str) or a != b:
            return i
    return None if len(trace) == len(expected) else min(len(trace), len(expected))


def summarize(times: Sequence[float]) -> dict[str, Any]:
    """Use nearest ranks. Keep original sample order for tracing outliers."""
    if not isinstance(times, (list, tuple)) or len(times) == 0:
        raise ValueError("times must be a non-empty list or tuple of finite non-negative numbers")
    cleaned = [_validate_non_negative_ms(value) for value in times]
    ordered = sorted(cleaned)
    count = len(cleaned)
    over_cpu = [i for i, value in enumerate(cleaned) if value >= 8]
    long = sum(v > 16.67 for v in cleaned)
    very_long = sum(v > 33.33 for v in cleaned)
    return {
        **{f"p{p}Ms": ordered[math.ceil(count * p / 100) - 1] for p in (50, 95, 99)},
        "maxMs": ordered[-1],
        "atLeast8MsIndices": over_cpu,
        "over16_67MsRatio": long / count,
        "over33_33MsRatio": very_long / count,
        "withinReference": not over_cpu and long / count <= 0.05 and very_long / count <= 0.001,
    }


def evaluate(rows: list[dict], *, endurance: bool = False) -> dict[str, Any]:
    """Only sampling integrity can pass here. Wall times include synchronous readback."""
    if type(endurance) is not bool:
        raise TypeError("endurance must be a bool")
    expected = (20000,) * 5 if endurance else TIERS
    count = 120 if endurance else 30
    samples = []
    errors = []
    if not isinstance(rows, list) or len(rows) != len(expected):
        errors.append("unexpected sample group count")
    for index, (sprites, row) in enumerate(zip(expected, rows if isinstance(rows, list) else []), 1):
        times = row.get("drawReadbackMs") if isinstance(row, dict) else None
        if (
            not isinstance(row, dict)
            or not isinstance(times, list)
            or len(times) != count
            or any(type(t) not in (int, float) or t < 0 or not math.isfinite(t) for t in times)
            or not _is_exact_int(row.get("frames"))
            or row.get("frames") != count
            or not _is_exact_int(row.get("sprites"))
            or row.get("sprites") != sprites
            or not _is_exact_int(row.get("glErrors"))
            or row.get("glErrors") != 0
            or (endurance and (not _is_exact_int(row.get("round")) or row.get("round") != index))
        ):
            errors.append(f"invalid group {index}")
            continue
        stats = summarize(times)
        # Preserve the original report fields for readers of web_result / final03_endurance.
        row.update({key: stats[key] for key in ("p50Ms", "p95Ms", "p99Ms")})
        samples.append({"group": index, "sprites": sprites, "frames": count, **stats})
    within = all(sample["withinReference"] for sample in samples)
    return {
        "performanceStatus": "blocked",
        "performance": {
            "scope": "webgl2_draw_readback",
            "hostOnly": True,
            "physicalDeviceExecuted": False,
            "sampleStatus": "invalid" if errors else "complete",
            "diagnosticStatus": "invalid" if errors else ("within_reference" if within else "over_reference"),
            "reference": {"eachMsBelow": 8, "maxRatioOver16_67Ms": 0.05, "maxRatioOver33_33Ms": 0.001},
            "samples": samples,
            "errors": errors,
            "missing": list(MISSING),
        },
    }


def evaluate_json(raw: str | bytes | bytearray, *, endurance: bool = False) -> dict[str, Any]:
    """Strictly parse JSON sample rows and evaluate them."""
    parsed = loads_strict_json(raw)
    return evaluate(parsed, endurance=endurance)


def functional_result(report: dict, require_performance: bool) -> int:
    if type(require_performance) is not bool:
        raise TypeError("require_performance must be a bool")
    if not isinstance(report, dict):
        print("RESULT FAIL 0/0 scope=functional performance=invalid draw_readback=invalid", flush=True)
        return 1

    checks = report.get("checks")
    passed = report.get("passed")
    failed = report.get("failed")
    perf = report.get("performance")
    perf_status = report.get("performanceStatus")

    checks_valid = (
        isinstance(checks, list)
        and len(checks) > 0
        and _is_exact_int(passed)
        and _is_exact_int(failed)
        and passed >= 0
        and failed >= 0
        and passed + failed == len(checks)
        and all(
            isinstance(item, dict) and ("ok" not in item or type(item["ok"]) is bool)
            for item in checks
        )
    )
    any_check_failed = (
        isinstance(checks, list)
        and any(isinstance(item, dict) and item.get("ok") is False for item in checks)
    )
    perf_valid = (
        isinstance(perf, dict)
        and isinstance(perf_status, str)
        and perf_status in ALLOWED_PERFORMANCE_STATUSES
        and isinstance(perf.get("diagnosticStatus"), str)
    )

    dishonest_pass = False
    if perf_valid and perf_status == "pass":
        is_host_only = (
            perf.get("scope") == "webgl2_draw_readback"
            or perf.get("hostOnly") is True
            or perf.get("physicalDeviceExecuted") is not True
        )
        missing = perf.get("missing")
        has_missing = not isinstance(missing, list) or len(missing) > 0
        samples_incomplete = (
            perf.get("sampleStatus") != "complete"
            or perf.get("diagnosticStatus") != "within_reference"
        )
        dishonest_pass = is_host_only or has_missing or samples_incomplete

    ok = checks_valid and perf_valid and failed == 0 and not any_check_failed and not dishonest_pass
    passed_display = passed if _is_exact_int(passed) else 0
    total_display = len(checks) if isinstance(checks, list) else 0
    status_display = perf_status if isinstance(perf_status, str) else "invalid"
    diag_display = perf.get("diagnosticStatus", "invalid") if isinstance(perf, dict) else "invalid"
    print(
        f"RESULT {'PASS' if ok else 'FAIL'} {passed_display}/{total_display} "
        f"scope=functional performance={status_display} "
        f"draw_readback={diag_display}",
        flush=True,
    )
    if not ok:
        return 1
    return 2 if require_performance and perf_status != "pass" else 0
