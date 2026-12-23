"""Recompute optional suite metrics from native reports. Never import archived code."""
from hashlib import sha256
import json
import math
import re


P23 = "tests/presentation/integration/verify.py"
P24 = "tests/presentation/P24/verify.py"
VFX = "tests/vfx_stress/verify.py"
MULTIWORLD = "tests/stress_multiworld/verify.py"
RELOAD = "tests/stress_hot_reload/verify.py"
P23_KEYS = ("zeroStl", "p21OpTableParity", "cppAssemblyTests", "v00Exports", "td019LiveSlang", "liveRuntimeE2E")


def check(ok, message):
    if not ok:
        raise ValueError(message)


def positive(value):
    return type(value) is int and value > 0


def p23(report):
    check(report["suite"] == "p23_presentation_integration"
          and report["allChecksExecuted"] is True and report["skippedChecks"] == []
          and all(report[key] == len(P23_KEYS) for key in ("totalChecks", "executedChecks", "passedChecks"))
          and all(report[key]["status"] == "PASS" for key in P23_KEYS),
          "P23 requires all six checks, including Slang and runtime")
    check(positive(report["zeroStl"]["checkedFiles"]) and report["zeroStl"]["violations"] == []
          and report["p21OpTableParity"]["returncode"] == 0, "P23 audit or bridge mismatch")
    export, slang, live = report["v00Exports"], report["td019LiveSlang"], report["liveRuntimeE2E"]
    check("PASS nova_p23_assembly_tests" in report["cppAssemblyTests"]["output"]
          and positive(export["emptyArtifactCount"]) and all(export[k] is True for k in
              ("emptyDeterministicMatch", "singleNodeOk", "fourNodeOk", "badDepRecoveryOk"))
          and slang["projectMaterialCount"] == 2 and slang["tamperRejected"] is True
          and len(slang["distinctPipelineKeys"]) == len(set(slang["distinctPipelineKeys"])) == 2
          and positive(live["catalogBytes"]) and positive(live["payloadBytes"])
          and "PASS nova_p23_live_runtime_e2e" in live["output"], "P23 incomplete execution evidence")
    return dict(passed=len(P23_KEYS), report=report)


def p24(report, log):
    tests = report["unitTests"]
    count = tests["testsRun"]
    check(report["package"] == "P24" and report["status"] == "PASS"
          and tests["ok"] is True and positive(count)
          and all(type(tests[k]) is int and tests[k] == 0 for k in ("errors", "failures", "skipped"))
          and re.findall(r"^Ran (\d+) tests? in [\d.]+s\s*$", log, re.M) == [str(count)]
          and log.strip().endswith("\nOK"), "P24 incomplete contract test run")
    # The aggregator passes only --output. No live capture is supplied to this invocation.
    check(report["liveArtifactChecks"] == {} and report["liveComputeHardwareVerified"] is False
          and report.get("releaseAccepted") is False,
          "P24 contract test requires no live artifacts and explicit release rejection")
    return dict(passed=count, scope="P24 contracts only", live_compute_verified=False)


def vfx(text):
    digests, samples = [], []
    for idx in (1, 2):
        lines = text(f"wasm_run_{idx}.log").rstrip("\n").splitlines()
        det = "\n".join(line for line in lines if not line.startswith("STRESS_G4_PERF "))
        digests.append(sha256(det.encode()).hexdigest())
        for prefix, pattern in (
            ("STRESS_G1", r".*hot_allocs=0 oom_cases=3 hash=[0-9a-f]{16}"),
            ("STRESS_G2", r".*hash2d=[0-9a-f]{16}"),
            ("STRESS_G3", r"pause_parity=1 ui_isolated=1 ws_ribbon_max_jump=\d+\.\d+ hash=[0-9a-f]{16}"),
            ("STRESS_G4_STATE", r"particles=100000 steps=60 hot_allocs=0 hot_frees=0 .*hash=[0-9a-f]{16}"),
            ("VFX_STRESS_SUMMARY", r"groups=4 checks=([1-9]\d*) failures=0 leaks=0"),
        ):
            row, = (line for line in lines if line.startswith(prefix + " "))
            match = re.fullmatch(prefix + " " + pattern, row)
            check(match, f"VFX {prefix} invalid")
        checks = int(match[1])
        line, = (line for line in lines if line.startswith("STRESS_G4_PERF "))
        names = ("min_ms", "p50_ms", "p95_ms", "p99_ms", "max_ms", "mean_ms", "mpps")
        perf = re.fullmatch("STRESS_G4_PERF " + " ".join(k + r"=(\d+\.\d+)" for k in names), line)
        check(perf, "VFX incomplete performance sample")
        values = list(map(float, perf.groups()))
        check(all(math.isfinite(v) and v > 0 for v in values) and values[:5] == sorted(values[:5]),
              "VFX invalid performance sample")
        samples.append(dict(zip(names, values, strict=True)))
    first = samples[0]
    summary = (f"PASS wasm32 deterministic SHA256={digests[0]}\n"
               f"wasm_100k   p50={first['p50_ms']:.3f}ms p95={first['p95_ms']:.3f}ms "
               f"mean={first['mean_ms']:.3f}ms mpps={first['mpps']:.2f}\n")
    check(digests[0] == digests[1] and text("result.txt") == summary, "VFX replay or summary mismatch")
    return dict(checks_per_run=checks, deterministic_sha256=digests[0], samples=samples)


def multiworld(data, text):
    runs = data["runs"]
    san = data["sanitizer_selfcheck"]
    check(data["status"] == "PASS" and positive(data["total_checks"])
          and set(runs) == {"wasm32_release", "wasm32_address", "wasm32_undefined"}
          and san == json.loads(text("sanitizer_selfcheck.json"))
          and all(san["emscripten_wasm32"][k]["status"] == "LIVE" for k in ("address", "undefined")),
          "multiworld missing release or live sanitizer")
    rows = runs["wasm32_release"]["suites"]
    check(all(r["suites"] == rows for r in runs.values()), "multiworld cross-target drift")
    main = rows["SUITE_PRIMARY_500"]
    mutant = rows["SUITE_MUTANT_SENSITIVITY"]
    vfx_row, matrix = rows["SUITE_PERMUTED_VFX"], rows["SUITE_CROSS_MATRIX"]
    totals = rows["NOVA_STRESS_MULTIWORLD_PASS"]
    check(totals["failures"] == totals["leaks"] == "0" and int(totals["checks"]) == data["total_checks"]
          and int(totals["stale_rejected"]) == data["total_stale_rejected"]
          and main["teardowns"] == "5" and int(main["post_teardown_ticks"]) >= 500
          and vfx_row["teardowns"] == matrix["teardowns"] == "4"
          and mutant["repeat_match"] == mutant["mutant_diverged"] == "1", "multiworld count or parity")
    hashes = dict(primary_500_sha256=main["sha256"], mutant_sha256=mutant["mutant_sha256"],
                  permuted_vfx_sha256=vfx_row["sha256"], cross_matrix_sha256=matrix["sha256"],
                  overall_sha256=totals["overall_sha256"])
    check(data["hashes"] == hashes and all(re.fullmatch(r"[0-9a-f]{64}", h) for h in hashes.values()),
          "multiworld hash mismatch")
    return dict(checks_per_run=data["total_checks"], hashes=hashes, targets=sorted(runs))


def hot_reload(data, text):
    run = data["targets"]["wasm"]
    lines = run["deterministic_lines"]
    joined = "\n".join(lines)
    check(data["parity"] is True and positive(run["checks"]) and positive(run["contexts_created"])
          and run["contexts_created"] == run["contexts_destroyed"]
          and run["deterministic_sha256"] == data["deterministic_sha256"] == sha256(joined.encode()).hexdigest()
          and f"SUMMARY checks={run['checks']} active=0 bytes=0 leaked_ctx=0 clean=1" in lines
          and f"created_ctx={run['contexts_created']} destroyed_ctx={run['contexts_destroyed']} end_live_ctx=0 leaked_ctx=0" in joined
          and "PASS TORTURE_50 cycles=50 commits=150 " in joined
          and len([s for s in lines if s.startswith("PASS CYCLE_CHECKPOINT ")]) == 4,
          "reload repeat count, digest or context leak")
    for suffix, key in (("", "metrics"), ("_repeat", "repeat_metrics")):
        raw = text(f"verified/wasm/results{suffix}.log")
        output = [s.strip() for s in raw.splitlines() if s.strip()]
        marker, = (s for s in output if s.startswith("METRIC "))
        output.remove(marker)
        fields = marker.split()[1:]
        metrics = dict(token.split("=", 1) for token in fields)
        check("FAIL" not in raw and output == lines and len(metrics) == len(fields)
              and metrics == run[key] and metrics["target"] == "wasm32"
              and 0 < int(metrics["steady_bytes"]) <= int(metrics["w50_bytes"]) <= int(metrics["w1_bytes"])
              and int(metrics["wmax_bytes"]) == int(metrics["w1_bytes"]) <= int(metrics["global_peak_bytes"])
              and 0 < int(metrics["wasm_linear_w1"]) <= int(metrics["wasm_linear_w50"]) == int(metrics["wasm_linear_max"]),
              "reload missing or divergent raw measurements")
    return dict(checks_per_run=run["checks"], deterministic_sha256=run["deterministic_sha256"], rounds=2)


def extra_metrics(script, folder, track):
    def text(filename):
        return track(folder / filename).read_text(encoding="utf-8")

    if script == P23:
        return p23(json.loads(text("p23_integration_report.json")))
    if script == P24:
        return p24(json.loads(text("p24_verify_report.json")), text("unittest_output.txt"))
    if script == VFX:
        return vfx(text)
    data = json.loads(text("summary.json"))
    if script == MULTIWORLD:
        return multiworld(data, text)
    if script == RELOAD:
        return hot_reload(data, text)
    check(data.get("result") == "PASS" and not data.get("failures")
          and type(data.get("failed")) is int and data["failed"] == 0 and positive(data.get("passed"))
          and not data.get("skipped"), "additional suite needs explicit structured pass evidence")
    return data
