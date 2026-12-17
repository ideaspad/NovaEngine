"""Desktop WebGL2 draw/readback diagnostics. See docs/roadmap.md §4."""
from __future__ import annotations

import math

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
    for i, (a, b) in enumerate(zip(expected, trace)):
        if a != b:
            return i
    return None if len(trace) == len(expected) else min(len(trace), len(expected))


def summarize(times: list[float]) -> dict:
    """Use nearest ranks. Keep original sample order for tracing outliers."""
    ordered = sorted(times)
    count = len(times)
    over_cpu = [i for i, value in enumerate(times) if value >= 8]
    long = sum(v > 16.67 for v in times)
    very_long = sum(v > 33.33 for v in times)
    return {
        **{f"p{p}Ms": ordered[math.ceil(count * p / 100) - 1] for p in (50, 95, 99)},
        "maxMs": ordered[-1],
        "atLeast8MsIndices": over_cpu,
        "over16_67MsRatio": long / count,
        "over33_33MsRatio": very_long / count,
        "withinReference": not over_cpu and long / count <= 0.05 and very_long / count <= 0.001,
    }


def evaluate(rows: list[dict], *, endurance: bool = False) -> dict:
    """Only sampling integrity can pass here. Wall times include synchronous readback."""
    expected = (20000,) * 5 if endurance else TIERS
    count = 120 if endurance else 30
    samples = []
    errors = []
    if not isinstance(rows, list) or len(rows) != len(expected):
        errors.append("unexpected sample group count")
    for index, (sprites, row) in enumerate(zip(expected, rows if isinstance(rows, list) else []), 1):
        times = row.get("drawReadbackMs") if isinstance(row, dict) else None
        if (not isinstance(times, list) or len(times) != count
                or any(type(t) not in (int, float) or t < 0 or not math.isfinite(t) for t in times)
                or row.get("frames") != count or row.get("sprites") != sprites
                or row.get("glErrors") != 0 or (endurance and row.get("round") != index)):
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
            "sampleStatus": "invalid" if errors else "complete",
            "diagnosticStatus": "invalid" if errors else ("within_reference" if within else "over_reference"),
            "reference": {"eachMsBelow": 8, "maxRatioOver16_67Ms": 0.05, "maxRatioOver33_33Ms": 0.001},
            "samples": samples,
            "errors": errors,
            "missing": list(MISSING),
        },
    }


def functional_result(report: dict, require_performance: bool) -> int:
    ok = report["failed"] == 0
    print(f"RESULT {'PASS' if ok else 'FAIL'} {report['passed']}/{len(report['checks'])} "
          f"scope=functional performance={report['performanceStatus']} "
          f"draw_readback={report['performance']['diagnosticStatus']}", flush=True)
    if not ok:
        return 1
    return 2 if require_performance and report["performanceStatus"] != "pass" else 0
