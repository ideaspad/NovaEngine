"""Current industrial-suite report contracts. All paths are relative to one run."""
import json
import math
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True


MAX_INT64 = (1 << 63) - 1
CANONICAL_UINT_RE = re.compile(r"^(?:0|[1-9][0-9]{0,18})$")
RETIRED_KEYS = {"native", "windows-x64-mingw", "vulkan", "vulkanVsWebgl2Parity", "desktop", "mock"}
DISHONEST_FLAGS = (
    "blocked", "blockers", "skipped", "untested", "failures",
    "mock", "simulated", "extrapolated", "physicalDeviceExecuted",
)
CONTRADICTORY_LOG_PREFIXES = (
    "RESULT FAIL", "RESULT BLOCKED", "ALL FAIL",
    "CHECK02_VERIFY_FAIL", "CHECK04 VERIFY FAIL",
    "FAIL sust04_crash_diag", "FAIL soak_2d_lifecycle",
    "BUD-02 FAIL", "WIRE-03 FAIL", "WIRE-05 FAIL",
)

CONFIGS = {"wasm": "", "wasm_address": "address", "wasm_undefined": "undefined"}
PROFILES = {"wasm32_release", "wasm32_asan", "wasm32_ubsan"}
PARITY_SUITES = {"check03_bundle_peak", "shader_runtime", "data01_cook_runtime"}
COMPARISONS = {
    "wire03_rendergraph_2d": {"gl_reference_vs_retry"},
    "wire05_shader_prewarm": {"gl_cold_vs_warm", "gl_cold_vs_rebuilt_driver",
                              "gl_cold_vs_rebuilt_build", "gl_cold_vs_retry"},
}
INDUSTRIAL_METRICS = PARITY_SUITES | set(COMPARISONS) | {
    "check02_asset_evict", "check04_job_gameplay", "soak_2d_lifecycle",
    "sust01_container_san", "sust04_crash_diag", "wire07_generated_bindings",
    "data03_ui_autobind", "bud02_memory_attribution",
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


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
    require(isinstance(text, str) and "\x00" not in text, "JSON payload must be a NUL-free string")
    data = json.loads(
        text,
        parse_constant=_reject_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    require(isinstance(data, dict), "JSON root must be an object")
    return data


def _safe_dir(path, label: str = "run_dir") -> Path:
    require(isinstance(path, (Path, str)) and bool(str(path)) and "\x00" not in str(path),
            f"{label} contains invalid characters")
    directory = Path(path)
    require(not _is_reparse(directory) and directory.is_dir(),
            f"{label} must be an existing non-symlink directory")
    return directory


def _safe_single_run_subdir(base_dir: Path) -> Path:
    base_resolved = base_dir.resolve()
    matches = sorted(base_dir.glob("run-*"))
    require(len(matches) == 1, f"expected exactly one run-* directory, found {len(matches)}")
    sub = matches[0]
    require(not _is_reparse(sub) and sub.is_dir(), f"run-* entry must be a non-symlink directory: {sub}")
    require(sub.resolve().parent == base_resolved, f"run-* directory escapes run root: {sub}")
    return sub


def _safe_child_file(base_dir: Path, filename: str) -> Path:
    require(isinstance(filename, str) and bool(filename) and "\x00" not in filename
            and "/" not in filename and "\\" not in filename and filename not in (".", ".."),
            f"invalid report filename: {filename!r}")
    target = base_dir / filename
    require(not _is_reparse(target) and target.is_file(), f"report file missing or symlinked: {target}")
    require(target.resolve().is_relative_to(base_dir.resolve()), f"report file escapes run directory: {target}")
    return target


def _strict_int(value, *, min_val: int = 0, max_val: int = MAX_INT64, label: str = "value") -> int:
    require(type(value) is int and min_val <= value <= max_val,
            f"{label}: expected int in [{min_val}, {max_val}], got {value!r}")
    return value


def _strict_int_or_digits(value, *, min_val: int = 0, max_val: int = MAX_INT64, label: str = "value") -> int:
    if type(value) is int:
        parsed = value
    elif type(value) is str and CANONICAL_UINT_RE.fullmatch(value):
        parsed = int(value)
    else:
        raise ValueError(f"{label}: expected canonical non-negative integer, got {value!r}")
    require(min_val <= parsed <= max_val, f"{label}: integer {parsed} outside [{min_val}, {max_val}]")
    return parsed


def _nonempty_str(value) -> bool:
    return type(value) is str and bool(value.strip()) and "\x00" not in value


def exact(rows, expected, label):
    require(isinstance(rows, dict) and set(rows) == set(expected),
            f"{label}: expected {sorted(expected)}, got {list(rows) if isinstance(rows, dict) else 'invalid'}")


def _check_honest_report(data: dict, log: str) -> None:
    require(not any(k in RETIRED_KEYS or k.startswith(("native", "windows-", "vulkan")) for k in data),
            "retired platform evidence")
    if "status" in data:
        require(data["status"] == "PASS", f"non-PASS status: {data['status']!r}")
    if "result" in data:
        require(data["result"] == "PASS", f"non-PASS result: {data['result']!r}")
    for flag in DISHONEST_FLAGS:
        if flag in data:
            require(not data[flag], f"dishonest or blocked field {flag!r} set")
    require(not any(line.startswith(CONTRADICTORY_LOG_PREFIXES) for line in log.splitlines()),
            "contradictory failure or blocked marker in log")


def check_sanitizers(data, *, compact=False):
    probes = data["sanitizer_selfcheck"]
    exact(probes, {"emscripten_wasm32"}, "sanitizer target")
    modes = probes["emscripten_wasm32"]
    exact(modes, {"address", "undefined", "leak"}, "sanitizer modes")
    for mode, probe in modes.items():
        require(isinstance(probe, dict), f"invalid sanitizer probe for {mode}")
        code = probe["defect_exit" if compact else "defect_exit_code"]
        diagnostic = probe["diagnostic" if compact else "matched_diagnostic"]
        require(probe["status"] == "LIVE"
                and type(code) is int and code != 0 and abs(code) <= MAX_INT64
                and _nonempty_str(diagnostic),
                f"missing live WASM {mode} control")
        if mode != "leak":
            clean = probe["clean_exit" if compact else "clean_exit_code"]
            _strict_int(clean, min_val=0, max_val=0, label=f"{mode} clean_exit")
        else:
            require("LeakSanitizer: detected memory leaks" in diagnostic,
                    "missing live WASM leak control")


def check_containers(data, log):
    checks, signature = data["baseline_checks"], data["baseline_overall_hash"]
    exact(data["runs"], PROFILES, "container builds")
    _strict_int(checks, min_val=1, label="baseline_checks")
    _strict_int(data["zero_stl"]["violations"], min_val=0, max_val=0, label="zero_stl.violations")
    require(data["result"] == "PASS" and _nonempty_str(signature)
            and data["blockers"] == []
            and f"RESULT PASS targets=3 checks={checks} leaks=0 hash={signature}" in log,
            "missing container pass or baseline")
    faults = {
        "wasm32_asan": ("asan_hbo", "asan_uaf", "asan_nova_uaf"),
        "wasm32_ubsan": ("ub_overflow", "ub_shift", "ub_null"),
        "wasm32_lsan": ("lsan_leak",),
    }
    exact(data["wasm_probes"], faults, "container probes")
    for target, cases in faults.items():
        probe = data["wasm_probes"][target]
        require(isinstance(probe, dict) and isinstance(probe.get("modes"), dict), f"{target} malformed probe")
        modes = probe["modes"]
        require(probe["status"] == data[target + "_status"] == "LIVE", f"{target} not live")
        if target != "wasm32_lsan":
            require(isinstance(modes.get("clean"), dict) and modes["clean"]["ok"] is True,
                    f"{target} clean run failed")
            _strict_int(modes["clean"]["exit"], min_val=0, max_val=0, label=f"{target} clean exit")
        for case in cases:
            hit = modes[case]
            require(isinstance(hit, dict) and hit["caught"] is True
                    and type(hit["defect_exit"]) is int and hit["defect_exit"] != 0
                    and abs(hit["defect_exit"]) <= MAX_INT64
                    and _nonempty_str(hit["diagnostic"])
                    and (case != "lsan_leak" or "LeakSanitizer: detected memory leaks" in hit["diagnostic"]),
                    f"{target} negative control missing for {case}")
    for target, run in data["runs"].items():
        require(isinstance(run, dict) and isinstance(run.get("alloc"), dict), f"{target} malformed run")
        alloc = run["alloc"]
        _strict_int(run["checks"], min_val=checks, max_val=checks, label=f"{target}.checks")
        total_allocs = _strict_int_or_digits(alloc["total_allocs"], min_val=1, label=f"{target}.total_allocs")
        total_frees = _strict_int_or_digits(alloc["total_frees"], min_val=1, label=f"{target}.total_frees")
        require(run["overall_hash"] == signature
                and all(alloc[key] == "0" for key in ("active_count", "active_bytes", "invalid_deallocs",
                                                       "unexpected_cross", "align_violations"))
                and total_allocs == total_frees and alloc["total_allocs"] == alloc["total_frees"],
                f"{target} container parity or allocator check failed")


def validate(name, data, log):
    _check_honest_report(data, log)
    if name == "check02_asset_evict":
        exact(data["runs"], CONFIGS, "eviction builds")
        require(_nonempty_str(data["baseline_digest"]) and "CHECK02_VERIFY_PASS" in log, "missing eviction summary")
        for cfg, row in data["runs"].items():
            m = row["metrics"]
            s1, s2, ps = m["CHECK02_S1_STAGING"], m["CHECK02_S2_EVICT4096_FULL"], m["CHECK02_PASS"]
            _strict_int_or_digits(s2["scan_passes"], min_val=1, max_val=1, label=f"{cfg}.scan_passes")
            _strict_int_or_digits(s2["slot_scans"], min_val=4096, max_val=4096, label=f"{cfg}.slot_scans")
            for k in ("natural_transient_delta", "sync_transient_delta", "race_overshoot", "wasted_allocs"):
                _strict_int_or_digits(s1[k], min_val=0, max_val=0, label=f"{cfg}.{k}")
            _strict_int_or_digits(ps["leaks"], min_val=0, max_val=0, label=f"{cfg}.leaks")
            _strict_int_or_digits(ps["checks"], min_val=1, label=f"{cfg}.checks")
            require(ps["digest"] == data["baseline_digest"], f"{cfg} eviction hard gate failed")
    elif name in PARITY_SUITES:
        check_sanitizers(data, compact=True)
        suite = data["suite"]
        exact(data["builds"], CONFIGS, "builds")
        exact(suite["configs"], CONFIGS, "executed configs")
        require(suite["parity_byte_identical"] is True
                and _nonempty_str(suite["parity_digest"])
                and _nonempty_str(suite["parity_stdout_sha256"])
                and "ALL PASS:" in log, "missing byte parity")
        for cfg, row in suite["configs"].items():
            build = data["builds"][cfg]
            _strict_int(row["checks"], min_val=1, label=f"{cfg}.checks")
            _strict_int(row["failures"], min_val=0, max_val=0, label=f"{cfg}.failures")
            _strict_int(row["leaks"], min_val=0, max_val=0, label=f"{cfg}.leaks")
            require(build["wasm"] is True and build["sanitizer"] == CONFIGS[cfg]
                    and row["digest"] == suite["parity_digest"] and row["stdout_sha256"] == suite["parity_stdout_sha256"],
                    f"{cfg} mismatched build or parity")
        if name == "data01_cook_runtime":
            exact(data["baker"]["profiles"], {"web_webgl2"}, "baker profiles")
            require(isinstance(data["baker"]["profiles"]["web_webgl2"], dict)
                    and bool(data["baker"]["profiles"]["web_webgl2"]), "empty web_webgl2 baker profile")
    elif name == "check04_job_gameplay":
        parity, run = data["repeat_parity"], data["wasm32_inline"]
        require("cross_target_parity" not in data and parity["bit_identical_all_60_ticks"] is True
                and _nonempty_str(parity["traj_hash"]) and _nonempty_str(parity["step_digest_sha256"])
                and "CHECK04 VERIFY PASS:" in log, "60-tick WASM repeat mismatch")
        _strict_int(run["step_digest_count"], min_val=60, max_val=60, label="step_digest_count")
        for key in ("final_score", "final_alive"):
            val = _strict_int(parity[key], min_val=0, label=f"repeat_parity.{key}")
            _strict_int(run[key], min_val=val, max_val=val, label=f"wasm32_inline.{key}")
        require(all(parity[k] == run[k] for k in ("traj_hash", "step_digest_sha256")),
                "60-tick WASM repeat mismatch")
    elif name == "soak_2d_lifecycle":
        check_sanitizers(data)
        exact(data["profiles"], PROFILES, "soak profiles")
        signature = data["parity_signature"]
        _strict_int_or_digits(signature["checks"], min_val=1, label="parity_signature.checks")
        require(data["status"] == "PASS" and data["cross_target_parity"] is True
                and _nonempty_str(signature["overall_sha256"])
                and "PASS soak_2d_lifecycle" in log, "missing soak parity")
        for cfg, run in data["profiles"].items():
            suites = run["suites"]
            ps = suites["NOVA_SOAK_2D_LIFECYCLE_PASS"]
            require(ps["checks"] == signature["checks"] and ps["overall_sha256"] == signature["overall_sha256"]
                    and ps["failures"] == ps["leaks"] == "0", f"{cfg} soak parity failed")
            s2 = suites.get("SUITE_S2_ZERO_GROWTH")
            require(isinstance(s2, dict), f"{cfg} missing S2 suite")
            _strict_int_or_digits(s2["rounds"], min_val=100, label=f"{cfg}.s2.rounds")
            require(s2["delta_steady_bytes"] == "0"
                    and s2["delta_steady_blocks"] == "0" and s2.get("monotonic_growth_rounds") == "0"
                    and s2.get("max_post_teardown_bytes") == "0"
                    and s2.get("tracker_leaks") == "0" and s2["exit_live_bytes"] == "0",
                    f"{cfg} S2 100-round monotonic zero-growth check failed")
            s4 = suites.get("SUITE_S4_EXT_VIEW_GEN_TRACKER")
            require(isinstance(s4, dict), f"{cfg} missing S4 suite")
            _strict_int_or_digits(s4["frames"], min_val=70000, label=f"{cfg}.s4.frames")
            _strict_int_or_digits(s4["stale_checked"], min_val=30, label=f"{cfg}.s4.stale_checked")
            _strict_int_or_digits(s4["first_slot"], min_val=0, label=f"{cfg}.s4.first_slot")
            _strict_int_or_digits(s4["post_rollover_slot"], min_val=0, label=f"{cfg}.s4.post_rollover_slot")
            require(s4["steady_rebuilds"] == "0"
                    and s4["max_gen"] == "65535" and s4["rollover_cycle"] == "65536"
                    and s4["post_rollover_slot"] != s4["first_slot"]
                    and s4["stale_false_hits"] == "0" and s4["stale_rejected"] == s4["stale_checked"]
                    and s4["cross_epoch_rejected"] == "1"
                    and s4["tracker_leaks"] == "0" and s4["tracker_delta_bytes"] == "0"
                    and s4["tracker_delta_blocks"] == "0" and s4["exit_live_bytes"] == "0",
                    f"{cfg} S4 >=70k view gen / ResourceStateTracker check failed")
    elif name == "sust01_container_san":
        check_containers(data, log)
    elif name == "sust04_crash_diag":
        check_sanitizers(data)
        parity = data["session_parity"]
        expected = {"wasm_dev", "wasm_ship", "wasm_dev_ubsan", "wasm_dev_asan"}
        exact(data["builds"], expected, "diagnostic builds")
        exact(data["bench_profiles"], {"wasm_dev", "wasm_ship"}, "bench profiles")
        exact(data["cross_process_scenarios"], expected, "crash scenarios")
        exact(parity["profiles"], expected, "diagnostic sessions")
        require(data["status"] == "PASS" and _nonempty_str(parity["dev_digest"])
                and _nonempty_str(parity["ship_digest"])
                and _nonempty_str(data["bench_workload_checksum"]) and "PASS sust04_crash_diag" in log,
                "session parity or crash restart attribution failed")
        for cfg, run in parity["profiles"].items():
            _strict_int_or_digits(run["checks"], min_val=1, label=f"{cfg}.checks")
            scenario = data["cross_process_scenarios"][cfg]
            require(run["digest"] == parity["ship_digest" if cfg == "wasm_ship" else "dev_digest"]
                    and run["failures"] == run["leaks"] == "0"
                    and isinstance(scenario, dict) and bool(scenario)
                    and scenario.get("status", "PASS") == "PASS"
                    and scenario.get("recover", True) is True, f"{cfg} session mismatch")
    elif name in COMPARISONS:
        exact(data["comparisons"], COMPARISONS[name], "WebGL2 comparisons")
        marker = "WIRE-03 PASS:" if name == "wire03_rendergraph_2d" else "WIRE-05 PASS"
        require(data["result"] == "PASS" and isinstance(data["webgl2"], dict) and bool(data["webgl2"]) and marker in log,
                "WebGL2 readback mismatch")
        if "glError" in data["webgl2"]:
            _strict_int(data["webgl2"]["glError"], min_val=0, max_val=0, label="webgl2.glError")
        if "lost" in data["webgl2"]:
            require(data["webgl2"]["lost"] is False, "WebGL2 context lost")
        for comp_name, m in data["comparisons"].items():
            require(isinstance(m, dict), f"{comp_name} malformed comparison")
            _strict_int(m["maxChannel"], min_val=0, max_val=0, label=f"{comp_name}.maxChannel")
            _strict_int(m["pixels"], min_val=0, max_val=0, label=f"{comp_name}.pixels")
    elif name == "wire07_generated_bindings":
        exact(data["targets"], {"wasm"}, "generated binding targets")
        wasm = data["targets"]["wasm"]
        checks = _strict_int(data["checks"], min_val=1, label="checks")
        _strict_int(wasm["checks"], min_val=checks, max_val=checks, label="wasm.checks")
        _strict_int(data["leaks"], min_val=0, max_val=0, label="leaks")
        _strict_int(wasm["leaks"], min_val=0, max_val=0, label="wasm.leaks")
        _strict_int(wasm["failures"], min_val=0, max_val=0, label="wasm.failures")
        require(data["workItem"] == "WIRE-07" and data["deterministic"] is True
                and _nonempty_str(data["overallHash"]) and data["overallHash"] == wasm["overallHash"]
                and "PASS tests/wire07_generated_bindings" in log,
                "schema/script/UI determinism failed")
        exact(data["wasmSanitizers"], {"address", "undefined"}, "binding sanitizer profiles")
        for mode, probe in data["wasmSanitizers"].items():
            require(isinstance(probe, dict) and probe["schemaToolSelfTest"] == probe["uiRmlUiProbeStatus"] == "PASS",
                    f"{mode} schema or UI probe failed")
            _strict_int(probe["schemaToolGateExit"], min_val=2, max_val=2, label=f"{mode}.schemaToolGateExit")
    elif name == "data03_ui_autobind":
        web = data["webgl2"]
        verified = web["verified"]
        require(isinstance(web, dict) and isinstance(verified, dict), "malformed data03 webgl2 section")
        require(data["result"] == "PASS" and data["workItem"] == "DATA-03" and "RESULT PASS" in log
                and web["lost"] is False, "dirty refresh or bad-binding recovery failed")
        _strict_int(web["glError"], min_val=0, max_val=0, label="glError")
        _strict_int(verified["checks"], min_val=1, label="verified.checks")
        _strict_int(verified["failures"], min_val=0, max_val=0, label="verified.failures")
        _strict_int(verified["dirtyRefresh"]["leftDiffPixels"], min_val=1, label="leftDiffPixels")
        _strict_int(verified["dirtyRefresh"]["rightDiffPixels"], min_val=0, max_val=0, label="rightDiffPixels")
        _strict_int(verified["badBindingNegatives"]["postBadBindFullDiffPixels"], min_val=0, max_val=0,
                    label="postBadBindFullDiffPixels")
        _strict_int(verified["recoveryClick"]["clicks"], min_val=1, max_val=1, label="recoveryClick.clicks")
    elif name == "bud02_memory_attribution":
        comps = data["comparisons"]
        exact(comps, {"gl_a_vs_neg_a", "gl_b_vs_neg_b", "gl_bundle_a_vs_bundle_b"}, "OOM comparisons")
        controls = data["missing_counter_never_zero_selftest"]
        summary = data["webgl2_summary"]
        require(data["result"] == "PASS" and isinstance(summary, dict) and bool(summary)
                and isinstance(controls, dict) and bool(controls)
                and all(isinstance(case, dict) and case["rejected"] is True for case in controls.values())
                and "BUD-02 ALL PASS" in log,
                "timeline attribution or OOM rollback check failed")
        for key, val in summary.items():
            if key.endswith("_bytes"):
                if val is not None:
                    min_b = 1 if key == "t3_wasm_linear_memory_bytes" else 0
                    _strict_int(val, min_val=min_b, label=f"webgl2_summary.{key}")
            elif type(val) is int:
                _strict_int(val, min_val=0, label=f"webgl2_summary.{key}")
            elif type(val) is float:
                require(math.isfinite(val) and 0 <= val <= MAX_INT64, f"webgl2_summary.{key} non-finite or out of range")
        _strict_int(comps["gl_a_vs_neg_a"]["pixels"], min_val=0, max_val=0, label="gl_a_vs_neg_a.pixels")
        _strict_int(comps["gl_b_vs_neg_b"]["pixels"], min_val=0, max_val=0, label="gl_b_vs_neg_b.pixels")
        _strict_int(comps["gl_bundle_a_vs_bundle_b"]["pixels"], min_val=10000, label="gl_bundle_a_vs_bundle_b.pixels")
    else:
        raise ValueError("unknown industrial suite")


def industrial_metrics(name, run_dir, log, track=Path):
    if not isinstance(name, str) or "\x00" in name or name not in INDUSTRIAL_METRICS:
        raise ValueError(f"{name}: unknown industrial suite")
    if not isinstance(log, str) or "\x00" in log:
        raise ValueError(f"{name}: invalid log")
    try:
        base_dir = _safe_dir(run_dir)
        if name in COMPARISONS or name == "data03_ui_autobind":
            sub = _safe_single_run_subdir(base_dir)
            filename = "data03_summary.json" if name == "data03_ui_autobind" else "report.json"
            path = _safe_child_file(sub, filename)
            expected_root = sub.resolve()
        else:
            path = _safe_child_file(base_dir, "summary.json")
            expected_root = base_dir.resolve()
        tracked = track(path)
        require(not _is_reparse(tracked) and tracked.is_file()
                and tracked.resolve().is_relative_to(expected_root),
                f"redirected or missing report: {tracked}")
        data = _strict_loads(tracked.read_text(encoding="utf-8"))
        validate(name, data, log)
        return data
    except (ValueError, OSError, KeyError, TypeError, AttributeError, UnicodeDecodeError) as exc:
        raise ValueError(f"{name}: invalid report: {exc}") from exc

