"""Reproducible driver for TASK-001-01 (FR-001-01 / TEST-001-01, P0-1, DAS-01..05)."""
from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import ctypes
import datetime
import json
import math
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import tempfile
import time

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
COMMON_DIR = SCRIPT_DIR.parent / "common"
if str(COMMON_DIR) not in sys.path:
    sys.path.insert(0, str(COMMON_DIR))

import replay  # noqa: E402

FORBIDDEN_NANO_SYMBOLS = (
    "das_yyparse",
    "das2_yyparse",
    "compileDaScript",
    "Module_BuiltIn",
    "simulateProgram",
)

EXPECTED_OFFSETS = [0, 4, 8, 12, 16, 20, 24, 32, 40, 44]
EXPECTED_POLICY_KEYS = ("globalVar", "initFn", "unsafeBlock")


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output: Path | str, repo_root: Path = REPO_ROOT) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\", "//", "\\/", "/\\")):
        raise ValueError(f"--output must not use UNC or device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                st_cur = os.lstat(cur)
            except (FileNotFoundError, NotADirectoryError):
                st_cur = None
            if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    _reject_reparse_ancestors(resolved)

    repo_lexical = Path(os.path.abspath(str(repo_root)))
    repo_resolved = repo_root.resolve()
    roots = [repo_lexical, repo_resolved]
    for base in (repo_lexical, repo_resolved):
        if base.parent != base and (base.parent / ".git").exists():
            roots.append(base.parent)
            roots.append(base.parent.resolve())

    for root in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def ensure_within_dir(base_dir: Path, target_path: Path) -> Path:
    base_resolved = base_dir.resolve()
    candidate_lexical = Path(os.path.abspath(str(target_path)))
    if not candidate_lexical.is_relative_to(base_resolved):
        raise ValueError(f"path escapes output directory ({base_resolved}): {candidate_lexical}")
    cur = base_resolved
    for part in candidate_lexical.relative_to(base_resolved).parts:
        cur = cur / part
        if _is_reparse_point(cur):
            raise ValueError(f"path traverses symlink or NTFS junction inside output dir: {cur}")
    candidate_resolved = candidate_lexical.resolve()
    if not candidate_resolved.is_relative_to(base_resolved):
        raise ValueError(f"resolved path escapes output directory ({base_resolved}): {candidate_resolved}")
    return candidate_resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(data, *, indent: int | None = 2) -> str:
    return json.dumps(data, indent=indent, ensure_ascii=False, allow_nan=False)


def save_json(path: Path, data) -> None:
    if _is_reparse_point(path):
        raise ValueError(f"refusing to write JSON to symlink or NTFS junction: {path}")
    path.write_text(strict_json_dumps(data, indent=2) + "\n", encoding="utf-8")


def _validate_timeout(timeout) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd) -> list[str]:
    if isinstance(cmd, (str, bytes, bytearray)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    values = [str(item) for item in cmd]
    if not values[0].strip() or "\x00" in values[0]:
        raise ValueError(f"invalid subprocess executable: {values[0]!r}")
    for item in values[1:]:
        if "\x00" in item:
            raise ValueError(f"invalid subprocess argument containing NUL: {item!r}")
    return values


def _child_env(env=None) -> dict[str, str]:
    child = dict(os.environ if env is None else env)
    child["PYTHONDONTWRITEBYTECODE"] = "1"
    return child


def wrap_command(command) -> list[str]:
    values = _validate_cmd(command)
    if os.name == "nt" and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def execute(cwd: Path, log_path: Path, *args, payload=None, timeout=600, env=None) -> str:
    raw_cmd = _validate_cmd(list(args))
    valid_timeout = _validate_timeout(timeout)
    child_env = _child_env(env)
    resolved_exe = shutil.which(raw_cmd[0], path=child_env.get("PATH")) or raw_cmd[0]
    cmd = wrap_command([resolved_exe, *raw_cmd[1:]])
    if _is_reparse_point(log_path):
        raise ValueError(f"refusing to write log to symlink or NTFS junction: {log_path}")
    with log_path.open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(cmd), file=log, flush=True)
        proc = subprocess.run(
            cmd,
            cwd=cwd,
            input=payload,
            text=True,
            encoding="utf-8",
            errors="replace",
            stdout=subprocess.PIPE,
            stderr=log,
            timeout=valid_timeout,
            shell=False,
            env=child_env,
        )
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{raw_cmd[0]} failed ({proc.returncode}), see {log_path}")
        return proc.stdout


def verify_depfile_public_header(dep_source) -> dict:
    if isinstance(dep_source, Path):
        text = dep_source.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
        label = str(dep_source)
    else:
        text = str(dep_source).replace("\\", "/")
        label = "ninja-deps"
    if not text.strip():
        raise ValueError(f"Public header depfile is empty: {label}")
    lowered = text.lower()
    if "host_state.hpp" not in lowered or "script_bridge.hpp" not in lowered:
        raise ValueError(f"Public header depfile missing expected public headers in {label}")
    if (
        "dascript" in lowered
        or "nova_embedded_builtin_das.h" in lowered
        or "host_a_nano.das.h" in lowered
    ):
        raise ValueError(f"Public header check leaked daScript include in {label}")
    return {"source": label, "leaksDaScript": False}


def verify_depfile_nano_shadow(dep_source) -> dict:
    if isinstance(dep_source, Path):
        text = dep_source.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
        label = str(dep_source)
    else:
        text = str(dep_source).replace("\\", "/")
        label = "ninja-deps"
    if not text.strip():
        raise ValueError(f"Nano header shadow audit failed: empty depfile for {label}")
    has_nano_sim = "/nano/include/daScript/simulate/simulate.h" in text
    has_nano_cfg = "/nano/include/daScript/das_config.h" in text
    # Ensure full runtime shadowed headers were NOT picked up.
    bad_full_sim = re.search(r"(?<!/nano)/include/daScript/simulate/simulate\.h\b", text, re.IGNORECASE) is not None
    bad_full_cfg = re.search(r"(?<!/nano)/include/daScript/das_config\.h\b", text, re.IGNORECASE) is not None
    bad_full_top = "/include/dascript/dascript.h" in text.lower()
    if not (has_nano_sim and has_nano_cfg) or bad_full_sim or bad_full_cfg or bad_full_top:
        raise ValueError(
            f"Nano header shadow audit failed for {label}: "
            f"nano_sim={has_nano_sim} nano_cfg={has_nano_cfg} "
            f"bad_full_sim={bad_full_sim} bad_full_cfg={bad_full_cfg} bad_full_top={bad_full_top}"
        )
    return {
        "source": label,
        "nanoSimulateHeaderSelected": has_nano_sim,
        "nanoConfigHeaderSelected": has_nano_cfg,
        "fullShadowedHeaderLeaked": False,
    }


def audit_link_map(map_path: Path, expect_compiler_absent: bool) -> dict:
    if not map_path.is_file() or map_path.stat().st_size == 0:
        raise ValueError(f"Link map file is missing or empty: {map_path}")
    text = map_path.read_text(encoding="utf-8", errors="replace")
    if not text.strip():
        raise ValueError(f"Link map file contains no symbols: {map_path}")
    found = [sym for sym in FORBIDDEN_NANO_SYMBOLS if sym in text]
    if expect_compiler_absent and found:
        raise ValueError(f"Nano link map {map_path} unexpectedly contains compiler symbols: {found}")
    if not expect_compiler_absent and not found:
        raise ValueError(f"Interpreter link map {map_path} missing expected compiler symbols")
    return {
        "mapFile": str(map_path),
        "expectCompilerAbsent": expect_compiler_absent,
        "matchedCompilerSymbols": found,
    }


def account_tier_deliverables(tier_name: str, files: dict, baseline_raw: int, baseline_br: int) -> dict:
    """Account raw and Brotli bytes for all required deliverables of a WASM tier.

    Requires BOTH 'wasm' and 'js' keys to exist as real non-empty files (and their .br siblings),
    failing loudly if glue JS or WASM is omitted.
    """
    if not isinstance(files, dict):
        raise ValueError(f"{tier_name}: files manifest must be a dict")
    if type(baseline_raw) is not int or baseline_raw < 0 or type(baseline_br) is not int or baseline_br < 0:
        raise ValueError(f"{tier_name}: baseline byte counts must be non-negative integers")

    required_keys = ("wasm", "js")
    for key in required_keys:
        if key not in files or files[key] is None:
            raise ValueError(f"{tier_name}: missing required deliverable '{key}' in manifest")
        path = Path(files[key])
        br_path = Path(str(path) + ".br")
        if _is_reparse_point(path) or not path.is_file() or path.stat().st_size == 0:
            raise ValueError(f"{tier_name}: missing or empty deliverable file {path}")
        if _is_reparse_point(br_path) or not br_path.is_file() or br_path.stat().st_size == 0:
            raise ValueError(f"{tier_name}: missing or empty Brotli file {br_path}")

    wasm_path = Path(files["wasm"])
    wasm_br_path = Path(str(wasm_path) + ".br")
    js_path = Path(files["js"])
    js_br_path = Path(str(js_path) + ".br")

    wasm_raw = wasm_path.stat().st_size
    wasm_br = wasm_br_path.stat().st_size
    js_raw = js_path.stat().st_size
    js_br = js_br_path.stat().st_size
    total_raw = wasm_raw + js_raw
    total_br = wasm_br + js_br

    return {
        "tier": tier_name,
        "wasm": {"file": wasm_path.name, "rawBytes": wasm_raw, "brotliBytes": wasm_br, "sha256": replay.digest(wasm_path)},
        "jsGlue": {"file": js_path.name, "rawBytes": js_raw, "brotliBytes": js_br, "sha256": replay.digest(js_path)},
        "totalRawBytes": total_raw,
        "totalBrotliBytes": total_br,
        "deltaWasmOnlyVsCommonShell": {
            "rawBytes": wasm_raw - baseline_raw,
            "brotliBytes": wasm_br - baseline_br,
        },
        "deltaTotalWithGlueVsCommonShell": {
            "rawBytes": total_raw - baseline_raw,
            "brotliBytes": total_br - baseline_br,
        },
        "withinReferenceWasm1_2MB": wasm_br <= 1_200_000,
    }


def verify_missing_glue_rejected(wasm_path: Path, baseline_raw: int, baseline_br: int) -> dict:
    """DAS-05 negative check: omitting JS glue must trigger manifest verification failure."""
    try:
        account_tier_deliverables("negative_missing_glue", {"wasm": wasm_path}, baseline_raw, baseline_br)
    except ValueError as exc:
        msg_omit = str(exc)
    else:
        raise RuntimeError("DAS-05 negative check failed: omitted JS glue was not rejected")

    missing_js = wasm_path.with_name("nonexistent_glue.js")
    try:
        account_tier_deliverables(
            "negative_missing_glue_file",
            {"wasm": wasm_path, "js": missing_js},
            baseline_raw,
            baseline_br,
        )
    except ValueError as exc:
        msg_missing = str(exc)
    else:
        raise RuntimeError("DAS-05 negative check failed: missing JS glue file was not rejected")

    return {"rejectedOmittedKey": msg_omit, "rejectedMissingFile": msg_missing}


def assert_common_checks(label: str, layout: dict, neg: dict, expected_ptr_size: int, is_interpreter: bool) -> None:
    if expected_ptr_size not in (4, 8):
        raise ValueError(f"{label}: expected_ptr_size must be 4 or 8, got {expected_ptr_size!r}")
    if (
        type(layout["structSize"]) is not int
        or type(layout["structAlign"]) is not int
        or type(layout["pointerSize"]) is not int
        or type(layout["fieldCount"]) is not int
        or not isinstance(layout["offsets"], list)
        or any(type(v) is not int for v in layout["offsets"])
        or layout["structSize"] != 48
        or layout["structAlign"] != 8
        or layout["pointerSize"] != expected_ptr_size
        or layout["fieldCount"] != 10
        or layout["offsets"] != EXPECTED_OFFSETS
    ):
        raise ValueError(f"{label}: unexpected layout {layout}")
    if layout["checks"] != {
        "valid": 0,
        "misalignedWorldKey": -10,
        "truncatedSize": -10,
        "loweredAlign": -10,
    }:
        raise ValueError(f"{label}: unexpected layout checks {layout['checks']}")

    if neg["missingBinding"] != -40:
        raise ValueError(f"{label}: missingBinding expected -40, got {neg['missingBinding']}")
    policy = neg.get("policy")
    if not isinstance(policy, dict) or tuple(sorted(policy.keys())) != tuple(sorted(EXPECTED_POLICY_KEYS)):
        raise ValueError(f"{label}: policy checks missing required keys {EXPECTED_POLICY_KEYS}, got {policy!r}")
    expected_pol = -12 if is_interpreter else -50
    for key in EXPECTED_POLICY_KEYS:
        val = policy[key]
        if type(val) is not int or val != expected_pol:
            raise ValueError(f"{label}: policy.{key} expected {expected_pol}, got {val!r}")
    if neg["resetRc"] != 0 or neg["step1Rc"] != 0:
        raise ValueError(f"{label}: reset/step1 failed: {neg}")
    if neg["knownProgramRc"] != 0 or neg["unknownProgramRc"] != -30 or neg["afterUnknownStepRc"] != 0:
        raise ValueError(f"{label}: program selection check failed: {neg}")
    expected_before = {
        "tick": 2, "score": 30, "x": 408, "y": 640,
        "actionSeq": 3, "events": 1, "eventCount": 3, "lastEventScore": 30,
    }
    if neg["beforePanic"] != expected_before:
        raise ValueError(f"{label}: beforePanic mismatch {neg['beforePanic']}")
    if neg["panicRc"] != -20:
        raise ValueError(f"{label}: panicRc expected -20, got {neg['panicRc']}")
    if neg["afterPanic"] != expected_before:
        raise ValueError(f"{label}: state mutated on panic: {neg['afterPanic']}")
    expected_after = {
        "tick": 3, "score": 40, "x": 424, "y": 640,
        "actionSeq": 4, "events": 1, "eventCount": 4, "lastEventScore": 40,
    }
    if neg["nextAfterPanicRc"] != 0 or neg["afterRecovery"] != expected_after:
        raise ValueError(f"{label}: recovery after panic failed: {neg}")
    if neg["shutdownRc"] != 0:
        raise ValueError(f"{label}: shutdown failed: {neg['shutdownRc']}")


def run_native_dll(label: str, dll_path: Path, cases: list, is_interpreter: bool) -> dict:
    if not dll_path.is_file():
        raise ValueError(f"{label}: missing native DLL {dll_path}")
    t0 = time.perf_counter()
    api = ctypes.CDLL(str(dll_path))
    t_load = (time.perf_counter() - t0) * 1000.0
    sigs = (
        ("nova_reset", 0), ("nova_step", 2), ("nova_read", 1),
        ("nova_layout_info", 1), ("nova_check_layout_case", 1),
        ("nova_select_program", 1), ("nova_inject_panic", 0),
        ("nova_test_missing_binding", 0), ("nova_test_policy", 1),
        ("nova_event_count", 0), ("nova_last_event_score", 0),
        ("nova_shutdown", 0),
    )
    for name, n in sigs:
        fn = getattr(api, name)
        fn.argtypes = [ctypes.c_int32] * n
        fn.restype = ctypes.c_int32

    shutdown_done = False
    try:
        field_count = api.nova_layout_info(-4)
        if field_count <= 0 or field_count > 64:
            raise ValueError(f"{label}: invalid layout fieldCount={field_count}")
        layout = {
            "structSize": api.nova_layout_info(-1),
            "structAlign": api.nova_layout_info(-2),
            "pointerSize": api.nova_layout_info(-3),
            "fieldCount": field_count,
            "offsets": [api.nova_layout_info(i) for i in range(field_count)],
            "checks": {
                "valid": api.nova_check_layout_case(0),
                "misalignedWorldKey": api.nova_check_layout_case(1),
                "truncatedSize": api.nova_check_layout_case(2),
                "loweredAlign": api.nova_check_layout_case(3),
            },
        }

        t_replay0 = time.perf_counter()
        first_reset_ms = None
        results = []
        for _, call, _ in cases:
            if first_reset_ms is None and call[0] == "nova_reset":
                tr0 = time.perf_counter()
                results.append(getattr(api, call[0])(*call[1:]))
                first_reset_ms = (time.perf_counter() - tr0) * 1000.0
            else:
                results.append(getattr(api, call[0])(*call[1:]))
        replay_ms = (time.perf_counter() - t_replay0) * 1000.0
        replay.verify(label, cases, results)

        def snap():
            return {
                "tick": api.nova_read(0),
                "score": api.nova_read(1),
                "x": api.nova_read(2),
                "y": api.nova_read(3),
                "actionSeq": api.nova_read(4),
                "events": api.nova_read(5),
                "eventCount": api.nova_event_count(),
                "lastEventScore": api.nova_last_event_score(),
            }

        neg = {
            "missingBinding": api.nova_test_missing_binding(),
            "policy": {
                "globalVar": api.nova_test_policy(1),
                "initFn": api.nova_test_policy(2),
                "unsafeBlock": api.nova_test_policy(3),
            },
            "resetRc": api.nova_reset(),
            "step1Rc": api.nova_step(1, 2),
            "knownProgramRc": api.nova_select_program(0),
            "unknownProgramRc": api.nova_select_program(99),
            "afterUnknownStepRc": api.nova_step(2, 1),
        }
        neg["beforePanic"] = snap()
        neg["panicRc"] = api.nova_inject_panic()
        neg["afterPanic"] = snap()
        neg["nextAfterPanicRc"] = api.nova_step(3, 1)
        neg["afterRecovery"] = snap()
        neg["shutdownRc"] = api.nova_shutdown()
        shutdown_done = True
    finally:
        if not shutdown_done:
            try:
                api.nova_shutdown()
            except Exception:
                pass

    assert_common_checks(label, layout, neg, expected_ptr_size=8, is_interpreter=is_interpreter)
    return {
        "binary": dll_path.name,
        "bytes": dll_path.stat().st_size,
        "sha256": replay.digest(dll_path),
        "timingMs": {
            "loadDll": round(t_load, 3),
            "firstReset": round(first_reset_ms or 0.0, 3),
            "totalInit": round(t_load + (first_reset_ms or 0.0), 3),
            "replayAllChecks": round(replay_ms, 3),
        },
        "checksPassed": len(cases),
        "layout": layout,
        "negativeChecks": neg,
    }


def run_wasm_tier(label: str, js_path: Path, wasm_path: Path, cases: list, brotli_cfg: dict, is_interpreter: bool, cwd: Path, log_path: Path) -> dict:
    calls = [call for _, call, _ in cases]
    payload = strict_json_dumps({"calls": calls, "brotli": brotli_cfg, "isInterpreter": is_interpreter}, indent=None)
    out = execute(cwd, log_path, "node", SCRIPT_DIR / "wasm_runner.cjs", js_path, wasm_path, payload=payload, timeout=300)
    data = strict_json_loads(out)
    if not isinstance(data, dict):
        raise ValueError(f"{label}: expected JSON object from wasm_runner.cjs")
    for required_key in ("results", "layout", "negativeChecks"):
        if required_key not in data:
            raise ValueError(f"{label}: missing '{required_key}' in wasm_runner.cjs output")
    replay.verify(label, cases, data["results"])
    assert_common_checks(label, data["layout"], data["negativeChecks"], expected_ptr_size=4, is_interpreter=is_interpreter)
    data["checksPassed"] = len(cases)
    del data["results"]
    return data


def run(baseline_dir: Path, dascript_dir: Path, out_dir: Path, skip_build: bool) -> dict:
    if not baseline_dir.is_dir():
        raise ValueError(f"baseline directory does not exist: {baseline_dir}")
    if not dascript_dir.is_dir():
        raise ValueError(f"daScript directory does not exist: {dascript_dir}")
    out_dir = validate_output_dir(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    log_path = ensure_within_dir(out_dir, out_dir / "commands.log")

    # 1. Consume verified TASK-001-00 baseline (never skip).
    baseline_manifest_digest, das_lock, sessions = replay.consume(baseline_dir, "daScript")
    baseline_manifest = replay.read(baseline_dir / "manifest.json")
    baseline_lock = replay.read(baseline_dir / "baseline.lock.json")
    baseline_wasm_raw = baseline_manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    baseline_wasm_br = baseline_manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]
    if type(baseline_wasm_raw) is not int or baseline_wasm_raw <= 0 or type(baseline_wasm_br) is not int or baseline_wasm_br <= 0:
        raise ValueError("baseline manifest has invalid WASM byte counts")

    # Verify locked daScript commit and clean unpatched tree.
    actual_commit = execute(dascript_dir, log_path, "git", "rev-parse", "HEAD", timeout=60).strip()
    if actual_commit != das_lock["commit"]:
        raise ValueError(f"daScript commit mismatch: expected {das_lock['commit']}, got {actual_commit}")
    dirty = execute(dascript_dir, log_path, "git", "status", "--porcelain", timeout=60).strip()
    if dirty:
        raise ValueError(f"daScript checkout is modified (expected unpatched):\n{dirty}")

    native_dir = ensure_within_dir(out_dir, out_dir / "native")
    wasm_dir = ensure_within_dir(out_dir, out_dir / "wasm")
    gen_dir = ensure_within_dir(out_dir, out_dir / "standalone_gen")

    if not skip_build:
        execute(
            out_dir, log_path, "cmake", "-S", SCRIPT_DIR, "-B", native_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=gcc", "-DCMAKE_CXX_COMPILER=g++",
            f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
            timeout=600,
        )
        execute(
            out_dir, log_path, "cmake", "--build", native_dir, "--target",
            "nova_script_public_check", "nova_daslang_host", "nova_script_interp",
            timeout=1800,
        )
        gen_dir.mkdir(parents=True, exist_ok=True)
        execute(
            dascript_dir, log_path, native_dir / "nova_daslang_host.exe",
            "utils/aot/main.das", "--", "-ctx",
            (SCRIPT_DIR / "host_a_nano.das").as_posix(), f"{gen_dir.as_posix()}/", "-cross_platform",
            timeout=600,
        )
        execute(
            out_dir, log_path, "cmake", "-S", SCRIPT_DIR, "-B", native_dir, "-G", "Ninja",
            f"-DNOVA_STANDALONE_GEN_DIR={gen_dir.as_posix()}",
            timeout=600,
        )
        execute(out_dir, log_path, "cmake", "--build", native_dir, "--target", "nova_script_nano", timeout=600)

        execute(
            out_dir, log_path, "emcmake", "cmake", "-S", SCRIPT_DIR, "-B", wasm_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
            f"-DNOVA_STANDALONE_GEN_DIR={gen_dir.as_posix()}",
            timeout=600,
        )
        execute(
            out_dir, log_path, "cmake", "--build", wasm_dir, "--target",
            "nova_script_public_check", "nova_script_interp", "nova_script_nano",
            timeout=1800,
        )

    # 2. Header isolation & link-map audits (DAS-01, DAS-03, DAS-04).
    nat_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", native_dir, "-t", "deps",
        "CMakeFiles/nova_script_public_check.dir/public_header_check.cpp.obj",
        timeout=60,
    )
    wasm_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_script_public_check.dir/public_header_check.cpp.o",
        timeout=60,
    )
    nat_nano_deps = execute(
        out_dir, log_path, "ninja", "-C", native_dir, "-t", "deps",
        "CMakeFiles/nova_script_nano.dir/standalone_bridge.cpp.obj",
        timeout=60,
    )
    wasm_nano_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_script_nano.dir/standalone_bridge.cpp.o",
        timeout=60,
    )
    audits = {
        "nativePublicHeader": verify_depfile_public_header(nat_pub_deps),
        "wasmPublicHeader": verify_depfile_public_header(wasm_pub_deps),
        "nativeNanoHeaderShadow": verify_depfile_nano_shadow(nat_nano_deps),
        "wasmNanoHeaderShadow": verify_depfile_nano_shadow(wasm_nano_deps),
        "nativeInterpMap": audit_link_map(native_dir / "nova_script_interp.map", expect_compiler_absent=False),
        "nativeNanoMap": audit_link_map(native_dir / "nova_script_nano.map", expect_compiler_absent=True),
        "wasmInterpMap": audit_link_map(wasm_dir / "nova_script_interp.map", expect_compiler_absent=False),
        "wasmNanoMap": audit_link_map(wasm_dir / "nova_script_nano.map", expect_compiler_absent=True),
    }

    # 3. Replay & negative tests across all 4 binaries (Native/WASM x Interpreter/Nano).
    cases = list(replay.checks(sessions))
    native_interp = run_native_dll("native_interp", native_dir / "nova_script_interp.dll", cases, is_interpreter=True)
    native_nano = run_native_dll("native_nano", native_dir / "nova_script_nano.dll", cases, is_interpreter=False)
    wasm_interp = run_wasm_tier(
        "wasm_interp",
        wasm_dir / "nova_script_interp.js",
        wasm_dir / "nova_script_interp.wasm",
        cases,
        baseline_lock["brotli"],
        is_interpreter=True,
        cwd=out_dir,
        log_path=log_path,
    )
    wasm_nano = run_wasm_tier(
        "wasm_nano",
        wasm_dir / "nova_script_nano.js",
        wasm_dir / "nova_script_nano.wasm",
        cases,
        baseline_lock["brotli"],
        is_interpreter=False,
        cwd=out_dir,
        log_path=log_path,
    )

    # Cross-ABI layout equality check (x64 vs wasm32).
    for key in ("structSize", "structAlign", "fieldCount", "offsets"):
        vals = {
            tuple(tier["layout"][key]) if isinstance(tier["layout"][key], list) else tier["layout"][key]
            for tier in (native_interp, native_nano, wasm_interp, wasm_nano)
        }
        if len(vals) != 1:
            raise ValueError(f"Cross-ABI layout mismatch for {key}: {vals}")

    # 4. DAS-05 byte accounting + negative missing-glue verification.
    accounting = {
        "commonShellBaseline": {
            "manifestSha256": baseline_manifest_digest,
            "wasmRawBytes": baseline_wasm_raw,
            "wasmBrotliBytes": baseline_wasm_br,
            "jsGlueRawBytes": 0,
            "jsGlueBrotliBytes": 0,
        },
        "interpreterWasm": account_tier_deliverables(
            "interpreter_wasm",
            {"wasm": wasm_dir / "nova_script_interp.wasm", "js": wasm_dir / "nova_script_interp.js"},
            baseline_wasm_raw,
            baseline_wasm_br,
        ),
        "standaloneNanoWasm": account_tier_deliverables(
            "standalone_nano_wasm",
            {"wasm": wasm_dir / "nova_script_nano.wasm", "js": wasm_dir / "nova_script_nano.js"},
            baseline_wasm_raw,
            baseline_wasm_br,
        ),
        "missingGlueNegativeCheck": verify_missing_glue_rejected(
            wasm_dir / "nova_script_nano.wasm", baseline_wasm_raw, baseline_wasm_br
        ),
    }

    tools_info = {}
    for name in ("cmake", "ninja", "g++", "em++", "node"):
        lines = execute(out_dir, log_path, name, "--version", timeout=60).splitlines()
        tools_info[name] = lines[0] if lines else ""

    report = {
        "schema": 1,
        "task": "TASK-001-01",
        "test": "TEST-001-01",
        "host": platform.platform(),
        "python": platform.python_version(),
        "tools": tools_info,
        "baseline": {
            "directory": str(baseline_dir),
            "manifestSha256": baseline_manifest_digest,
            "daScript": das_lock,
            "runs": len(sessions),
            "ticks": sum(map(len, sessions.values())),
            "checksPerTarget": len(cases),
        },
        "audits": audits,
        "tiers": {
            "nativeInterp": native_interp,
            "nativeNano": native_nano,
            "wasmInterp": wasm_interp,
            "wasmNano": wasm_nano,
        },
        "accounting": accounting,
    }
    save_json(ensure_within_dir(out_dir, out_dir / "manifest.json"), report)
    print(
        f"PASS TEST-001-01: {len(sessions)} runs, {report['baseline']['ticks']} ticks, "
        f"{len(cases)} checks x 4 binaries | "
        f"interp WASM {accounting['interpreterWasm']['wasm']['rawBytes']}B raw / "
        f"{accounting['interpreterWasm']['wasm']['brotliBytes']}B br "
        f"(+{accounting['interpreterWasm']['jsGlue']['rawBytes']}B/{accounting['interpreterWasm']['jsGlue']['brotliBytes']}B js) | "
        f"nano WASM {accounting['standaloneNanoWasm']['wasm']['rawBytes']}B raw / "
        f"{accounting['standaloneNanoWasm']['wasm']['brotliBytes']}B br "
        f"(+{accounting['standaloneNanoWasm']['jsGlue']['rawBytes']}B/{accounting['standaloneNanoWasm']['jsGlue']['brotliBytes']}B js)"
    )
    return report


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--baseline",
        type=Path,
        default=Path(r"C:\AA\.temp\NovaEngine\TASK-001-00\review-20261215\first"),
    )
    parser.add_argument(
        "--dascript",
        type=Path,
        default=Path(r"C:\AA\.temp\NovaEngine\deps\dascript-886801f9"),
    )
    parser.add_argument("--output", type=Path, help="out-of-source build/evidence directory")
    parser.add_argument("--skip-build", action="store_true", help="skip CMake build and re-run verification")
    args = parser.parse_args(argv)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    raw_out = args.output or (Path(tempfile.gettempdir()) / "NovaEngine" / "TASK-001-01" / stamp)
    try:
        out = validate_output_dir(raw_out)
    except ValueError as exc:
        raise SystemExit(str(exc)) from exc
    run(args.baseline.resolve(), args.dascript.resolve(), out, args.skip_build)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
