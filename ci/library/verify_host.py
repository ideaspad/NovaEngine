"""Run or replay the SPEC-010 offline host checks. No browser, GPU or device is started."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
LIBRARY = ROOT / "tests/library"
sys.path[:0] = [str(ROOT), str(LIBRARY / "audit")]
try:
    from scripts.library.check_lib_readiness import AUDITOR_SPECS
    from historical_inputs import ANDROID_ENV, WEB_ENV
    from run_historical_regressions import ANDROID_CASES, WEB_CASES
finally:
    del sys.path[:2]

SCHEMA = "nova.library.host.v1"
WEB = "tests/library/platform/web"
GATES = ("engineering", "release")
HISTORY = {"web": WEB_ENV, "android": ANDROID_ENV}
HISTORY_SUITES = {"lib-platform-web": ("web", "platform/web"),
                  "lib-platform-mobile_web": ("web", "platform/mobile_web"),
                  "lib-platform-android": ("android", "platform/android"), "lib-audit": ("android", "audit")}

# Reviewed discovery roots and import names, independent of what remains on disk.
# Additions are discovered automatically. Renames and removals need review here.
REQUIRED_MODULES = {
    "scripts": """library.test_lib_evidence library.test_lib_readiness library.test_lib_stl test_agent_claims
        test_board test_check_docs test_container_em_cache test_ctest_discovery test_domain_readiness
        test_foundation_links test_library_plan test_nova_vendor_lock test_publish_recovery test_shader_runtime_map
        test_static_rml test_work_plan""",
    "project-builder": "test_platform_windows",
    "final-review": "test_final_review",
    "lib-assets": """test_android_target_cook test_delivery_shipping_strip test_ios_target_cook
        test_source_edits test_source_index""",
    "lib-audit": """test_abi_parity test_android_shipping_history test_binary_surface test_cmake_exports
        test_deterministic_builds test_doc_code_sync test_fault_coverage test_historical_inputs test_include_hygiene
        test_legacy_callers test_legacy_retirement_plan test_prepare_release_targets test_public_surface
        test_release_bundle_manifest test_shipping_isolation test_subpath_relocation test_symbol_visibility
        test_third_party_boundaries test_web_package_replay""",
    "lib-build": """test_cmake_relocation test_delivery test_distribution test_import_graph test_incremental_catalog
        test_project_publication test_schema_changes test_source_mapping test_startup_packs""",
    "lib-embed": "test_cmake_work test_stress_compiler",
    "lib-language": "test_csharp_generator test_managed_abi_layouts test_windows_toolchain",
    "lib-language-web": "test_managed_web_contract",
    "lib-managed-android": """test_check_probe_apk test_device_replay test_managed_android_probe_contract
        test_shipping_path_map""",
    "lib-managed-ios": "test_probe",
    "lib-managed-web": "test_receipt",
    "lib-managed-windows": "test_run_probe",
    "lib-platform": """test_android_builder_unit test_cross_platform_manifests test_deployment test_desktop_resources
        test_desktop_sdk test_gc_probe test_ios_builder_unit test_matrix test_package test_verify_host""",
    "lib-platform-android": """cost.test_replay repeat.test_verify_repeat runtime_provenance.test_verify
        test_android_matrix test_android_platform test_assembly_store test_backend_compilation test_build_matrix
        test_device_matrix test_exception test_gles3_log test_log_schemas test_managed_footprint test_run_device
        test_sdk_relocation test_vulkan_caps test_vulkan_log""",
    "lib-platform-ios": """test_build_sdk test_device_matrix test_handoff_source test_host_compiler test_host_events
        test_host_objcxx test_ios_end_to_end_offline test_ios_matrix test_ios_platform test_mac_handoff_bundle
        test_managed_publish test_managed_scene test_metal_embed test_metal_shaders test_native_entry
        test_resource_profiles test_run_device""",
    "lib-platform-mobile_web": """test_android_chrome test_cdp_capture test_chrome_session test_desktop_handoff
        test_device_http test_device_http_runner test_drive_chrome test_ios_safari test_mobile_matrix test_mobile_web
        test_preflight test_safari_replay test_screenshots test_touch_rotation_lifecycle test_webgl2_capabilities""",
    "lib-platform-web": """test_build test_link_evidence test_rebuilt_matrix test_web_sdk_parity
        test_web_shipping_isolation""",
    "lib-platform-windows": "runtime_provenance.test_verify test_evidence",
    "lib-trace": "test_sources test_watch",
    "lib-trace-updates": """test_assignments test_distribution test_install test_overlay test_suggestions test_traffic""",
}

# Named consumer checks must still run when other cases in their module survive.
# These are host checks only. Physical execution is tracked by the release gate.
REQUIRED_CASES = {
    "scripts": (
        "library.test_lib_readiness.SyntheticReadinessTests.test_each_auditor_failure_fails_engineering_and_blocks_release",
    ),
    "project-builder": ("test_platform_windows.WindowsBuildTest.test_coreclr_link_and_import_isolation",),
    "final-review": ("test_final_review.ArchiveTests.test_archive_checks_release_summary_against_ledger",),
    "lib-assets": ("test_source_edits.Authoring.test_group_copy_rewrites_by_identity",),
    "lib-audit": (
        "test_abi_parity.RealRepoParityTests.test_real_repo_passes_all_checks",
        "test_public_surface.TestLiveRepoAudit.test_real_repo_passes_with_zero_violations",
        "test_release_bundle_manifest.ReleaseBundleManifestTest.test_04_unsigned_or_unrun_device_evidence_blocks_release",
    ),
    "lib-build": (
        "test_delivery.Delivery.test_relocate_without_project_or_cache",
        "test_distribution.InstalledDistribution.test_relocate_and_verify_both_targets_and_profiles",
    ),
    "lib-embed": ("test_cmake_work.InstalledDriverTests.test_detached_consumer_restores_after_failure_without_checkout",),
    "lib-language": ("test_csharp_generator.TestDeterministicEmission.test_real_library_metadata_integration_across_all_platforms",),
    "lib-language-web": ("test_managed_web_contract.DiagnosticAndRenderBoundaryTests.test_preflight_diagnostic_boundary_positive_negative_and_restore",),
    "lib-managed-android": ("test_device_replay.ProbeReplayTests.test_physical_eligibility_fails_before_install_and_during_replay",),
    "lib-managed-ios": ("test_probe.ProbeDirectoryChecksTests.test_valid_probe_dir_passes_offline_only",),
    "lib-managed-web": ("test_receipt.TestReceipt.test_offline_replay_binds_manifest_response_and_android_probe",),
    "lib-managed-windows": ("test_run_probe.WindowsProbeTests.test_ninja_uses_configured_compiler_and_release_layout",),
    "lib-platform": (
        "test_matrix.MatrixTest.test_dropped_and_duplicated_rows",
        "test_verify_host.HostRegressionTests.test_replay_never_executes_commands_and_rejects_tampered_or_missing_logs",
    ),
    "lib-platform-android": ("test_run_device.AndroidDeviceRunnerTests.test_refuses_emulators_and_non_arm64_before_install",),
    "lib-platform-ios": ("test_ios_end_to_end_offline.IosOfflineEndToEndTests.test_01_full_offline_ios_end_to_end_pipeline",),
    "lib-platform-mobile_web": ("test_mobile_matrix.ChromeMatrixTests.test_driver_input_page_and_screenshot_binding",),
    "lib-platform-web": ("test_web_sdk_parity.LiveRepoWebSdkParityTests.test_live_repo_passes_with_zero_findings",),
    "lib-platform-windows": ("test_evidence.Offline.test_shipping_isolation",),
    "lib-trace": ("test_sources.TraceSources.test_same_slice_distinct_scene_components",),
    "lib-trace-updates": ("test_install.SdkManifest.test_publish_after_repair",),
}

CPU_CONTRACTS = {
    "runtime-stress": "../embed/run_runtime_stress_contracts.py",
    "world-stress": "../world/run_world_stress_contracts.py",
    "android-schema": "android/check_log_schemas.py",
    "android-host": "android/run_host_contracts.py",
    "android-activity": "android/run_native_activity_contracts.py",
    "android-recovery": "android/run_window_recovery.py",
    "vulkan-development": "android/run_vulkan_readback.py",
    "vulkan-shipping": "android/run_vulkan_readback.py",
    "ios-host": "ios/run_ios_host_contracts.py",
    "ios-metal": "ios/run_metal_contracts.py",
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def historical_selection(env):
    result = {}
    for target, keys in HISTORY.items():
        selected = [key for key in keys if key in env]
        if not selected:
            result[target] = {"source": "default"}
            continue
        require(all(env.get(key, "").strip() for key in keys), f"incomplete {target} history configuration: {keys}")
        pins = [env[key] for key in keys[1::2]]
        require(all(re.fullmatch("[0-9a-f]{64}", pin) for pin in pins), f"invalid {target} history pin")
        result[target] = {"source": "rebuilt", "pins": pins}
    return result


def discovery_root(folder):
    # unittest recurses through packages. A separate discovery starting in
    # android/cost, for example, would count those tests twice.
    while folder != LIBRARY and (folder / "__init__.py").is_file():
        folder = folder.parent
    return folder


def historical_cases():
    # Require exactly one owner for every case, even if its entire source file
    # disappeared and unittest would otherwise report a successful shorter run.
    result = {name: [] for name in HISTORY_SUITES}
    for target, cases in (("web", WEB_CASES), ("android", ANDROID_CASES)):
        require(cases and len(set(cases)) == len(cases), f"empty or repeated {target} history cases")
        for case in cases:
            module = case.split(".", 1)[0] + ".py"
            owners = [name for name, (kind, folder) in HISTORY_SUITES.items()
                      if kind == target and (LIBRARY / folder / module).is_file()]
            require(len(owners) == 1, f"missing or ambiguous historical test {case}")
            result[owners[0]].append(case)
    return result


def plan(python, node, pngjs, out):
    suites = [
        ("scripts", "scripts", "test_*.py"),
        ("project-builder", "tools/project_builder", "test_platform_windows.py"),
        ("final-review", "tests/final-review", "test_final_review.py"),
    ]
    # These test folders are separate import roots. Starting discovery one
    # level higher silently misses folders without __init__.py.
    surface = LIBRARY / "trace/surface/test_host.py"
    folders = sorted({discovery_root(p.parent) for p in LIBRARY.rglob("test_*.py") if p != surface})
    require(folders and surface.is_file(), "missing library tests")
    for folder in folders:
        name = "lib-" + folder.relative_to(LIBRARY).as_posix().replace("/", "-")
        suites.append((name, folder.relative_to(ROOT).as_posix(), "test_*.py"))
    roots = {name: ROOT / directory for name, directory, _ in suites}
    require(len(roots) == len(suites), "duplicate unittest suite")
    missing = (REQUIRED_MODULES.keys() | REQUIRED_CASES.keys() | historical_cases().keys()) - roots.keys()
    require(not missing, f"missing required suites: {sorted(missing)}")
    for name, modules in REQUIRED_MODULES.items():
        for module in modules.split():
            path = roots[name].joinpath(*module.split(".")).with_suffix(".py")
            require(path.is_file(), f"{name} missing required test file {path}")

    for tool in ("cmake", "ninja", "dotnet", "git", "node"):
        yield tool, [node if tool == "node" else tool, "--version"]
    yield "docs", [*python, "scripts/check_docs.py"]
    for name, directory, pattern in suites:
        yield name, [*python, "-m", "unittest", "discover", "-s", directory, "-p", pattern, "-v"]
    for name, script in CPU_CONTRACTS.items():
        extra = ["--shipping"] if name == "vulkan-shipping" else []
        script_path = (LIBRARY / "platform" / script).resolve().relative_to(ROOT)
        yield name, [*python, script_path.as_posix(), "--json", *extra]
    yield "surface", [*python, surface.relative_to(ROOT).as_posix(), "--node", node]
    yield "web-shell", [node, f"{WEB}/test_shell.mjs"]
    yield "web-controls", [node, f"{WEB}/test_verify.cjs", "--pngjs", str(pngjs),
                           "--output", str(out / "web-controls")]
    for gate in GATES:
        yield gate, [*python, "scripts/library/check_lib_readiness.py", "--root", ".",
                     "--gate-mode", gate, "--json"]


def gate_result(name, code, log):
    report = json.loads(log)
    checks = report["checks"]
    expected = [spec.id for spec in AUDITOR_SPECS]
    require(report["schema"] == "nova.library.readiness.dashboard.v1"
            and report["engineering_gate"] == "PASS"
            and report["checks_passed"] == report["checks_total"] == len(expected)
            and [entry["id"] for entry in checks] == expected
            and all(entry["ok"] is True and entry["status"] == "PASS"
                    and entry["returncode"] == 0 and entry["error"] is None for entry in checks),
            "incomplete or failing engineering gate")
    status = report["product_release_gate"]
    reasons = report["release_blocker_reasons"]
    blockers = []
    for items, ids in (("physical_device_blockers", "physical_device_blocker_ids"),
                       ("downstream_audit_blockers", "downstream_audit_blocker_ids"),
                       ("open_packages", "open_package_ids")):
        require(isinstance(report[items], list) and [row["id"] for row in report[items]] == report[ids],
                f"inconsistent {items}")
        blockers.extend(report[ids])
    legacy = report["legacy_gate_blockers"]
    require(blockers == report["release_blocker_ids"] and isinstance(legacy, list)
            and all(isinstance(s, str) and s.strip() for s in blockers + legacy),
            "inconsistent blocker list")
    require(status in ("BLOCKED", "READY_FOR_FINAL_REVIEW") and isinstance(reasons, list)
            and all(isinstance(s, str) and s.strip() for s in reasons)
            and bool(reasons) == (status == "BLOCKED") and (reasons or not (blockers or legacy)),
            "inconsistent release status")
    expected_code = 2 if name == "release" and status == "BLOCKED" else 0
    require(code == expected_code, f"{name} returned {code}, expected {expected_code}")
    return {key: report[key] for key in (
        "checks_passed", "engineering_gate", "product_release_gate", "release_blocker_reasons",
        "physical_device_blocker_ids", "downstream_audit_blocker_ids", "open_package_ids", "legacy_gate_blockers",
    )}


def check_history(name, log, history):
    if name not in HISTORY_SUITES:
        return
    target, _ = HISTORY_SUITES[name]
    for case in historical_cases()[name]:
        require(log.count(f"({case})") == 1, f"{name} missing or duplicate historical test {case}")
    events = [json.loads(line) for line in log.splitlines() if line.startswith('{"inputs": "rebuilt"')]
    selected = history[target]
    if selected == {"source": "default"}:
        require(not events, f"{name} unexpectedly selected rebuilt history")
        return
    require(len(events) == 1 and events[0]["suite"] == target
            and events[0]["originalFrozenBytesVerified"] is False and events[0]["deviceExecution"] == "not_run"
            and set(events[0]["selection"]) == set(HISTORY[target])
            and historical_selection(events[0]["selection"])[target] == selected, f"{name} history mismatch")


def cpu_result(name, report):
    if name == "runtime-stress":
        stats = report["metrics"]
        require(report["ok"] is True and report["stlAudit"]["violations"] == 0 and stats["tests"] > 0
                and stats["assertions"] > 0 and stats["liveAllocs"] == stats["liveBytes"] == stats["liveSlots"] == 0,
                "runtime stress failed")
        return {"assertions": stats["assertions"]}
    if name == "world-stress":
        require(report["ok"] is True and report["publicHeaderIsolation"] is True
                and report["stl"]["violations"] == 0 and report["runs"], "world stress failed")
        return {"assertions": sum(item["assertions"] for item in report["runs"])}
    if name == "android-schema":
        require(report["ok"] is True and report["findingCount"] == 0 and report["cppSourcesScanned"] > 0
                and report["pythonVerifiersScanned"] > 0, "Android log schema mismatch")
        return {"sources": report["cppSourcesScanned"]}
    if name == "ios-host":
        require(report["ok"] is True and report["iosDeviceExecuted"] is False and report["macosExecuted"] is False
                and report["status"] == "HOST_CONTRACT_ONLY / MAC-HANDOFF-REQUIRED"
                and len(report["cppRuns"]) == 3 and len(report["c11Probes"]) == 2
                and all(p["returncode"] == 0 for p in report["c11Probes"])
                and len(report["negativeShippingProbes"]) == 4
                and all(p["returncode"] != 0 for p in report["negativeShippingProbes"]), "incomplete iOS host checks")
        return {"assertions": sum(case["assertions"] for case in report["cppRuns"])}
    if name == "ios-metal":
        controls = report["hostCompileAndRun"]
        require(report["status"] == "PASS" and report["iosDeviceExecuted"] is False and report["macOsExecuted"] is False
                and controls["explicitRunRc"] == 0 and controls["negativeMissingShaderRc"] == 10
                and "NOVA_IOS_CAPTURE_COMMANDS PASS" in controls["metalCaptureHostOutput"], "incomplete Metal controls")
        return {"scope": report["scope"]}
    count = report["totalAssertions"]
    require(report["status"] == "PASSED" and type(count) is int and count > 0, f"empty or failed {name} checks")
    if name.startswith("vulkan-"):
        checks = report["checks"]
        require(report["shipping"] is (name == "vulkan-shipping") and report["stlViolations"] == 0
                and set(checks) == {"classic", "modern", "enhanced"} and sum(checks.values()) == count,
                "incorrect Vulkan variant or assertion coverage")
    else:
        require(report["stlAudit"]["violations"] == 0, f"{name} STL violations")
    return {"assertions": count}


def evaluate(name, code, data, history=None):
    log = data.decode("utf-8", errors="replace").replace("\r\n", "\n")
    if name in GATES:
        return {"gate": gate_result(name, code, log)}
    require(code == 0 and log.strip(), f"{name} returned {code} or empty output")
    if name in CPU_CONTRACTS:
        return cpu_result(name, json.loads(log))
    if name.startswith("lib-") or name in ("scripts", "project-builder", "final-review"):
        # unittest may exit zero on a skip, expected failure or empty suite.
        # Some tests print buffered JSON after unittest writes its result.
        runs = re.findall(r"^Ran (\d+) tests? in [0-9.]+s\n\n([^\n]+)$", log, re.M)
        require(len(runs) == 1 and int(runs[0][0]) > 0 and runs[0][1] == "OK",
                f"{name} has missing, skipped or unsuccessful tests")
        tests = []
        for method, case in re.findall(r"^(test_\w+) \(([\w.]+)\)", log, re.M):
            require(case.endswith("." + method), f"{name} inconsistent test name {method} ({case})")
            tests.append(case)
        require(len(set(tests)) == len(tests) == int(runs[0][0]), f"{name} missing or repeated test names")
        modules = {case.rsplit(".", 2)[0] for case in tests}
        missing = set(REQUIRED_MODULES.get(name, "").split()) - modules
        require(not missing, f"{name} missing required test modules: {sorted(missing)}")
        missing = set(REQUIRED_CASES.get(name, ())) - set(tests)
        require(not missing, f"{name} missing required test cases: {sorted(missing)}")
        check_history(name, log, history)
        return {"tests": len(tests), "testListSha256": digest("\n".join(sorted(tests)).encode())}
    patterns = {
        "surface": (r"surface observer: ([1-9]\d*) changes rejected and restored",),
        "web-shell": (r"Web shell control flow passed ([1-9]\d*)",),
        "web-controls": (r"([1-9]\d*) invented counterexamples rejected, no browser launched",
                         r"([1-9]\d*) port-record prefixes deferred, publication, malformed data, timeout and disconnect checked"),
    }
    if name in patterns:
        groups = [re.search("^" + pattern + "$", log, re.M) for pattern in patterns[name]]
        require(all(groups), f"{name} missing control results")
        return {"controls": [int(group[1]) for group in groups]}
    return {}


def summarize(steps):
    failures = [name for name, step in steps.items() if "error" in step]
    if not failures and steps["engineering"]["gate"] != steps["release"]["gate"]:
        failures.append("gate-disagreement")
    return {
        "tests": sum(step.get("tests", 0) for step in steps.values()),
        "libraryTests": sum(step.get("tests", 0) for name, step in steps.items() if name.startswith("lib-")),
        "failedSteps": failures,
        "status": "FAILED" if failures else "PASSED_HOST_ONLY",
        "deviceExecution": "not_run",
        "readiness": steps["release"].get("gate"),
    }


def run(out, pngjs):
    node = shutil.which("node")
    require(node and (pngjs / "package.json").is_file(), "Node and an installed pngjs directory required")
    require(not out.is_relative_to(ROOT), "choose a new directory outside the checkout")
    history = historical_selection(os.environ)
    out.mkdir(parents=True)
    temp = out / "中文 临时"
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp),
               PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1")
    env.pop("PYTHONOPTIMIZE", None)
    mode = "-B" if __debug__ else "-OB"
    steps = {}
    for name, command in plan([sys.executable, mode], node, pngjs, out):
        require(name not in steps, f"duplicate check {name}")
        start = time.monotonic()
        try:
            proc = subprocess.run(command, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            code, data = proc.returncode, proc.stdout
        except OSError as exc:
            code, data = -1, str(exc).encode("utf-8")
        (out / (name + ".log")).write_bytes(data)
        step = {"command": command, "exit": code, "sha256": digest(data),
                "seconds": round(time.monotonic() - start, 3)}
        try:
            step.update(evaluate(name, code, data, history))
        except (TypeError, ValueError, KeyError) as exc:
            step["error"] = str(exc)
        steps[name] = step
        print(name, step.get("error", step.get("tests", step.get("assertions", "OK"))), flush=True)
    report = {"schema": SCHEMA, "python": sys.version, "mode": mode, "history": history,
              "paths": {"interpreter": sys.executable, "node": node, "pngjs": str(pngjs), "out": str(out)},
              "steps": steps, "summary": summarize(steps)}
    data = (json.dumps(report, indent=2, ensure_ascii=False) + "\n").encode()
    (out / "report.json").write_bytes(data)
    print("report.json sha256", digest(data))
    return report["summary"]


def verify(out, pin):
    """Check the independently pinned report and its logs. Never run a recorded command."""
    data = (out / "report.json").read_bytes()
    require(digest(data) == pin, "host report digest mismatch")
    report = json.loads(data)
    require(report["schema"] == SCHEMA and report["mode"] in ("-B", "-OB"), "invalid host report")
    require(isinstance(report["python"], str) and report["python"].strip(), "missing Python version")
    steps, paths = report["steps"], report["paths"]
    require(all(isinstance(paths[key], str) and paths[key].strip() for key in ("interpreter", "node", "pngjs", "out")),
            "incomplete tool paths")
    expected = dict(plan([paths["interpreter"], report["mode"]], paths["node"], paths["pngjs"], Path(paths["out"])))
    require(list(steps) == list(expected), "different test plan or missing steps")
    checked = {}
    for name, step in steps.items():
        require(step["command"] == expected[name], f"{name} command mismatch")
        raw = (out / (name + ".log")).read_bytes()
        require(digest(raw) == step["sha256"], f"{name} log digest mismatch")
        result = evaluate(name, step["exit"], raw, report["history"])
        require(all(step.get(key) == value for key, value in result.items()), f"{name} result mismatch")
        checked[name] = result
    summary = summarize(checked)
    require(summary == report["summary"] and not summary["failedSteps"], "inconsistent or failing host report")
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--out", type=Path, help="new output directory outside the repository")
    operation.add_argument("--verify", nargs=2, metavar=("DIRECTORY", "REPORT_SHA256"))
    parser.add_argument("--pngjs", type=Path, help="absolute or relative path to the pngjs 7 package directory")
    args = parser.parse_args(argv)
    if bool(args.out) != bool(args.pngjs):
        parser.error("--pngjs is required for --out and unused with --verify")
    try:
        if args.verify:
            summary = verify(Path(args.verify[0]), args.verify[1])
        else:
            summary = run(args.out.resolve(), args.pngjs.resolve())
        print(json.dumps(summary, ensure_ascii=False))
        return 1 if summary["failedSteps"] else 0
    except (ValueError, OSError, KeyError, TypeError) as exc:
        print(f"Host check failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
