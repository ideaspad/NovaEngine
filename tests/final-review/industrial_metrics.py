"""Current industrial-suite report contracts. All paths are relative to one run."""
import json
from pathlib import Path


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


def exact(rows, expected, label):
    require(isinstance(rows, dict) and set(rows) == set(expected),
            f"{label}: expected {sorted(expected)}, got {list(rows) if isinstance(rows, dict) else 'invalid'}")


def check_sanitizers(data, *, compact=False):
    probes = data["sanitizer_selfcheck"]
    exact(probes, {"emscripten_wasm32"}, "sanitizer target")
    modes = probes["emscripten_wasm32"]
    exact(modes, {"address", "undefined", "leak"}, "sanitizer modes")
    for mode, probe in modes.items():
        code = probe["defect_exit" if compact else "defect_exit_code"]
        diagnostic = probe["diagnostic" if compact else "matched_diagnostic"]
        require(probe["status"] == "LIVE" and type(code) is int and code != 0 and diagnostic
                and (probe["clean_exit" if compact else "clean_exit_code"] == 0 if mode != "leak"
                     else "LeakSanitizer: detected memory leaks" in diagnostic),
                f"missing live WASM {mode} control")


def check_containers(data, log):
    checks, signature = data["baseline_checks"], data["baseline_overall_hash"]
    exact(data["runs"], PROFILES, "container builds")
    require(data["result"] == "PASS" and type(checks) is int and checks > 0 and signature
            and data["blockers"] == [] and data["zero_stl"]["violations"] == 0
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
        modes = probe["modes"]
        require(probe["status"] == data[target + "_status"] == "LIVE", f"{target} not live")
        if target != "wasm32_lsan":
            require(modes["clean"]["ok"] is True and modes["clean"]["exit"] == 0, f"{target} clean run failed")
        for case in cases:
            hit = modes[case]
            require(hit["caught"] is True and type(hit["defect_exit"]) is int and hit["defect_exit"] != 0
                    and hit["diagnostic"] and (case != "lsan_leak" or
                                               "LeakSanitizer: detected memory leaks" in hit["diagnostic"]),
                    f"{target} negative control missing for {case}")
    for target, run in data["runs"].items():
        alloc = run["alloc"]
        require(run["checks"] == checks and run["overall_hash"] == signature
                and all(alloc[key] == "0" for key in ("active_count", "active_bytes", "invalid_deallocs",
                                                       "unexpected_cross", "align_violations"))
                and int(alloc["total_allocs"]) > 0 and alloc["total_allocs"] == alloc["total_frees"],
                f"{target} container parity or allocator check failed")


def validate(name, data, log):
    require(not any(key.startswith(("native", "windows-", "vulkan")) for key in data),
            "retired platform evidence")
    if name == "check02_asset_evict":
        exact(data["runs"], CONFIGS, "eviction builds")
        require(data["baseline_digest"] and "CHECK02_VERIFY_PASS" in log, "missing eviction summary")
        for cfg, row in data["runs"].items():
            m = row["metrics"]
            s1, s2, ps = m["CHECK02_S1_STAGING"], m["CHECK02_S2_EVICT4096_FULL"], m["CHECK02_PASS"]
            require(int(s2["scan_passes"]) == 1 and int(s2["slot_scans"]) == 4096
                    and int(s1["natural_transient_delta"]) == 0 and int(s1["sync_transient_delta"]) == 0
                    and int(s1["race_overshoot"]) == 0 and int(s1["wasted_allocs"]) == 0
                    and int(ps["leaks"]) == 0 and int(ps["checks"]) > 0 and ps["digest"] == data["baseline_digest"],
                    f"{cfg} eviction hard gate failed")
    elif name in PARITY_SUITES:
        check_sanitizers(data, compact=True)
        suite = data["suite"]
        exact(data["builds"], CONFIGS, "builds")
        exact(suite["configs"], CONFIGS, "executed configs")
        require(suite["parity_byte_identical"] is True and suite["parity_digest"] and suite["parity_stdout_sha256"]
                and "ALL PASS:" in log, "missing byte parity")
        for cfg, row in suite["configs"].items():
            build = data["builds"][cfg]
            require(build["wasm"] is True and build["sanitizer"] == CONFIGS[cfg]
                    and row["checks"] > 0 and row["failures"] == row["leaks"] == 0
                    and row["digest"] == suite["parity_digest"] and row["stdout_sha256"] == suite["parity_stdout_sha256"],
                    f"{cfg} mismatched build or parity")
        if name == "data01_cook_runtime":
            exact(data["baker"]["profiles"], {"web_webgl2"}, "baker profiles")
    elif name == "check04_job_gameplay":
        parity, run = data["repeat_parity"], data["wasm32_inline"]
        require("cross_target_parity" not in data and parity["bit_identical_all_60_ticks"] is True
                and run["step_digest_count"] == 60 and parity["traj_hash"] and parity["step_digest_sha256"]
                and all(parity[k] == run[k] for k in ("traj_hash", "step_digest_sha256", "final_score", "final_alive"))
                and "CHECK04 VERIFY PASS:" in log, "60-tick WASM repeat mismatch")
    elif name == "soak_2d_lifecycle":
        check_sanitizers(data)
        exact(data["profiles"], PROFILES, "soak profiles")
        signature = data["parity_signature"]
        require(data["status"] == "PASS" and data["cross_target_parity"] is True
                and signature["overall_sha256"] and int(signature["checks"]) > 0
                and "PASS soak_2d_lifecycle" in log, "missing soak parity")
        for cfg, run in data["profiles"].items():
            suites = run["suites"]
            ps = suites["NOVA_SOAK_2D_LIFECYCLE_PASS"]
            require(ps["checks"] == signature["checks"] and ps["overall_sha256"] == signature["overall_sha256"]
                    and ps["failures"] == ps["leaks"] == "0", f"{cfg} soak parity failed")
            s2 = suites.get("SUITE_S2_ZERO_GROWTH")
            require(isinstance(s2, dict) and int(s2["rounds"]) >= 100 and s2["delta_steady_bytes"] == "0"
                    and s2["delta_steady_blocks"] == "0" and s2.get("monotonic_growth_rounds") == "0"
                    and s2.get("max_post_teardown_bytes") == "0"
                    and s2.get("tracker_leaks") == "0" and s2["exit_live_bytes"] == "0",
                    f"{cfg} S2 100-round monotonic zero-growth check failed")
            s4 = suites.get("SUITE_S4_EXT_VIEW_GEN_TRACKER")
            require(isinstance(s4, dict) and int(s4["frames"]) >= 70000 and s4["steady_rebuilds"] == "0"
                    and s4["max_gen"] == "65535" and s4["rollover_cycle"] == "65536"
                    and s4["post_rollover_slot"] != s4["first_slot"]
                    and s4["stale_false_hits"] == "0" and s4["stale_rejected"] == s4["stale_checked"]
                    and int(s4["stale_checked"]) >= 30 and s4["cross_epoch_rejected"] == "1"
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
        require(data["status"] == "PASS" and parity["dev_digest"] and parity["ship_digest"]
                and data["bench_workload_checksum"] and "PASS sust04_crash_diag" in log,
                "session parity or crash restart attribution failed")
        for cfg, run in parity["profiles"].items():
            require(run["digest"] == parity["ship_digest" if cfg == "wasm_ship" else "dev_digest"]
                    and int(run["checks"]) > 0 and run["failures"] == run["leaks"] == "0"
                    and data["cross_process_scenarios"][cfg], f"{cfg} session mismatch")
    elif name in COMPARISONS:
        exact(data["comparisons"], COMPARISONS[name], "WebGL2 comparisons")
        marker = "WIRE-03 PASS:" if name == "wire03_rendergraph_2d" else "WIRE-05 PASS"
        require(data["result"] == "PASS" and data["webgl2"] and marker in log
                and all(m["maxChannel"] == m["pixels"] == 0 for m in data["comparisons"].values()),
                "WebGL2 readback mismatch")
    elif name == "wire07_generated_bindings":
        exact(data["targets"], {"wasm"}, "generated binding targets")
        wasm = data["targets"]["wasm"]
        require(data["workItem"] == "WIRE-07" and data["deterministic"] is True
                and data["leaks"] == wasm["leaks"] == wasm["failures"] == 0
                and data["checks"] == wasm["checks"] > 0 and data["overallHash"] == wasm["overallHash"]
                and data["overallHash"] and "PASS tests/wire07_generated_bindings" in log,
                "schema/script/UI determinism failed")
        exact(data["wasmSanitizers"], {"address", "undefined"}, "binding sanitizer profiles")
        for mode, probe in data["wasmSanitizers"].items():
            require(probe["schemaToolSelfTest"] == probe["uiRmlUiProbeStatus"] == "PASS"
                    and probe["schemaToolGateExit"] == 2, f"{mode} schema or UI probe failed")
    elif name == "data03_ui_autobind":
        web = data["webgl2"]
        verified = web["verified"]
        require(data["result"] == "PASS" and data["workItem"] == "DATA-03" and "RESULT PASS" in log
                and web["glError"] == 0 and web["lost"] is False and verified["checks"] > 0
                and verified["failures"] == 0 and verified["dirtyRefresh"]["leftDiffPixels"] > 0
                and verified["dirtyRefresh"]["rightDiffPixels"] == 0
                and verified["badBindingNegatives"]["postBadBindFullDiffPixels"] == 0
                and verified["recoveryClick"]["clicks"] == 1, "dirty refresh or bad-binding recovery failed")
    elif name == "bud02_memory_attribution":
        comps = data["comparisons"]
        exact(comps, {"gl_a_vs_neg_a", "gl_b_vs_neg_b", "gl_bundle_a_vs_bundle_b"}, "OOM comparisons")
        controls = data["missing_counter_never_zero_selftest"]
        require(data["result"] == "PASS" and data["webgl2_summary"] and controls
                and all(case["rejected"] is True for case in controls.values())
                and comps["gl_a_vs_neg_a"]["pixels"] == comps["gl_b_vs_neg_b"]["pixels"] == 0
                and comps["gl_bundle_a_vs_bundle_b"]["pixels"] >= 10000 and "BUD-02 ALL PASS" in log,
                "timeline attribution or OOM rollback check failed")
    else:
        raise ValueError("unknown industrial suite")


def industrial_metrics(name, run_dir, log, track=Path):
    try:
        if name in COMPARISONS or name == "data03_ui_autobind":
            sub, = run_dir.glob("run-*")
            path = sub / ("data03_summary.json" if name == "data03_ui_autobind" else "report.json")
        else:
            path = run_dir / "summary.json"
        data = json.loads(track(path).read_text(encoding="utf-8"))
        validate(name, data, log)
        return data
    except (ValueError, OSError, KeyError, TypeError, AttributeError) as exc:
        raise ValueError(f"{name}: invalid report: {exc}") from exc
