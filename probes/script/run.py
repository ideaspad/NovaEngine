"""Reproducible driver for TASK-001-01 (FR-001-01 / TEST-001-01, P0-1, DAS-01..05)."""
import argparse
import ctypes
import datetime
import json
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time

SCRIPT_DIR = Path(__file__).resolve().parent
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


def save_json(path: Path, data) -> None:
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def execute(cwd: Path, log_path: Path, *args, payload=None, timeout=600) -> str:
    cmd = [shutil.which(args[0]) or args[0], *map(str, args[1:])]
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
            timeout=timeout,
        )
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}), see {log_path}")
        return proc.stdout


def verify_depfile_public_header(dep_source) -> dict:
    if isinstance(dep_source, Path):
        text = dep_source.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
        label = str(dep_source)
    else:
        text = str(dep_source).replace("\\", "/")
        label = "ninja-deps"
    has_dascript = "dascript" in text.lower()
    if has_dascript:
        raise ValueError(f"Public header check leaked daScript include in {label}")
    return {"source": label, "leaksDaScript": False}


def verify_depfile_nano_shadow(dep_source) -> dict:
    if isinstance(dep_source, Path):
        text = dep_source.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
        label = str(dep_source)
    else:
        text = str(dep_source).replace("\\", "/")
        label = "ninja-deps"
    has_nano_sim = "/nano/include/daScript/simulate/simulate.h" in text
    has_nano_cfg = "/nano/include/daScript/das_config.h" in text
    # Ensure full runtime shadowed headers were NOT picked up.
    bad_full_sim = re.search(r"(?<!/nano)/include/daScript/simulate/simulate\.h\b", text) is not None
    bad_full_cfg = re.search(r"(?<!/nano)/include/daScript/das_config\.h\b", text) is not None
    bad_full_top = "/include/daScript/daScript.h" in text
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
    text = map_path.read_text(encoding="utf-8", errors="replace")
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
    required_keys = ("wasm", "js")
    for key in required_keys:
        if key not in files or files[key] is None:
            raise ValueError(f"{tier_name}: missing required deliverable '{key}' in manifest")
        path = Path(files[key])
        br_path = Path(str(path) + ".br")
        if not path.is_file() or path.stat().st_size == 0:
            raise ValueError(f"{tier_name}: missing or empty deliverable file {path}")
        if not br_path.is_file() or br_path.stat().st_size == 0:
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
    if (
        layout["structSize"] != 48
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
    expected_pol = -12 if is_interpreter else -50
    for key, val in neg["policy"].items():
        if val != expected_pol:
            raise ValueError(f"{label}: policy.{key} expected {expected_pol}, got {val}")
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

    field_count = api.nova_layout_info(-4)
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
    payload = json.dumps({"calls": calls, "brotli": brotli_cfg, "isInterpreter": is_interpreter})
    out = execute(cwd, log_path, "node", SCRIPT_DIR / "wasm_runner.cjs", js_path, wasm_path, payload=payload)
    data = json.loads(out)
    replay.verify(label, cases, data["results"])
    assert_common_checks(label, data["layout"], data["negativeChecks"], expected_ptr_size=4, is_interpreter=is_interpreter)
    data["checksPassed"] = len(cases)
    del data["results"]
    return data


def run(baseline_dir: Path, dascript_dir: Path, out_dir: Path, skip_build: bool) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    log_path = out_dir / "commands.log"

    # 1. Consume verified TASK-001-00 baseline (never skip).
    baseline_manifest_digest, das_lock, sessions = replay.consume(baseline_dir, "daScript")
    baseline_manifest = replay.read(baseline_dir / "manifest.json")
    baseline_lock = replay.read(baseline_dir / "baseline.lock.json")
    baseline_wasm_raw = baseline_manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    baseline_wasm_br = baseline_manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]

    # Verify locked daScript commit and clean unpatched tree.
    actual_commit = execute(dascript_dir, log_path, "git", "rev-parse", "HEAD").strip()
    if actual_commit != das_lock["commit"]:
        raise ValueError(f"daScript commit mismatch: expected {das_lock['commit']}, got {actual_commit}")
    dirty = execute(dascript_dir, log_path, "git", "status", "--porcelain").strip()
    if dirty:
        raise ValueError(f"daScript checkout is modified (expected unpatched):\n{dirty}")

    native_dir = out_dir / "native"
    wasm_dir = out_dir / "wasm"
    gen_dir = out_dir / "standalone_gen"

    if not skip_build:
        execute(
            out_dir, log_path, "cmake", "-S", SCRIPT_DIR, "-B", native_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=gcc", "-DCMAKE_CXX_COMPILER=g++",
            f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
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
        )
        execute(
            out_dir, log_path, "cmake", "-S", SCRIPT_DIR, "-B", native_dir, "-G", "Ninja",
            f"-DNOVA_STANDALONE_GEN_DIR={gen_dir.as_posix()}",
        )
        execute(out_dir, log_path, "cmake", "--build", native_dir, "--target", "nova_script_nano")

        execute(
            out_dir, log_path, "emcmake", "cmake", "-S", SCRIPT_DIR, "-B", wasm_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
            f"-DNOVA_STANDALONE_GEN_DIR={gen_dir.as_posix()}",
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
    )
    wasm_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_script_public_check.dir/public_header_check.cpp.o",
    )
    nat_nano_deps = execute(
        out_dir, log_path, "ninja", "-C", native_dir, "-t", "deps",
        "CMakeFiles/nova_script_nano.dir/standalone_bridge.cpp.obj",
    )
    wasm_nano_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_script_nano.dir/standalone_bridge.cpp.o",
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

    report = {
        "schema": 1,
        "task": "TASK-001-01",
        "test": "TEST-001-01",
        "host": platform.platform(),
        "python": platform.python_version(),
        "tools": {
            name: execute(out_dir, log_path, name, "--version").splitlines()[0]
            for name in ("cmake", "ninja", "g++", "em++", "node")
        },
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
    save_json(out_dir / "manifest.json", report)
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


if __name__ == "__main__":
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
    args = parser.parse_args()
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out = (args.output or Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-01" / stamp).resolve()
    if out.is_relative_to(SCRIPT_DIR):
        sys.exit("use an out-of-source evidence directory")
    run(args.baseline.resolve(), args.dascript.resolve(), out, args.skip_build)
