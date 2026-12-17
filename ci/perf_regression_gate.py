"""Automated Performance & Budget Regression Gate (ADR-0021 Core WASM).

Evaluates real suite JSON artifacts against ci/perf_baseline.json:
  - wasm_budget_2d: Nano AOT & .nvprog Brotli <= 1,200,000 B hard cap, zero compiler symbols, regression %
  - check02_asset_evict: WASM 4,096-item LRU scan_passes == 1, slot_scans <= 4,096, overshoot == 0 B, P50 latency

Fails closed (non-zero exit) on:
  - missing required suite (when --require-all-suites) or missing required metric
  - non-numeric / boolean / negative / NaN / Inf metric values
  - hard budget exceeded (actual > hard_max or actual < hard_min)
  - zero-overshoot guard violation (overshoot / transient delta / wasted allocs / leaks > 0)
  - performance regression exceeding baseline tolerance
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
from hashlib import sha256
import json
import math
from pathlib import Path
import sys
from typing import Any


DEFAULT_BASELINE = Path(__file__).resolve().parent / "perf_baseline.json"
SUPPORTED_SUITES = ("wasm_budget_2d", "check02_asset_evict")
CHECK02_PROFILES = {"wasm", "wasm_undefined", "wasm_address"}
TIERS = {"tier_a", "tier_b"}


def _to_number(value: Any) -> float | None:
    if isinstance(value, bool) or value is None:
        return None
    if isinstance(value, (int, float)):
        num = float(value)
    elif isinstance(value, str):
        text = value.strip()
        if not text:
            return None
        try:
            num = float(text)
        except ValueError:
            return None
    else:
        return None
    if not math.isfinite(num):
        return None
    return num


def _dig(obj: Any, *keys: str) -> Any:
    cur = obj
    for key in keys:
        if not isinstance(cur, dict) or key not in cur:
            return None
        cur = cur[key]
    return cur


def extract_wasm_budget_2d(data: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(data, dict):
        raise ValueError("wasm_budget_2d artifact must be a JSON object")
    if data.get("ok") is not True or any(
        not isinstance(data.get(key), dict) or set(data[key]) != TIERS
        for key in ("sizes", "linkerMaps")
    ):
        raise ValueError("wasm_budget_2d requires a successful tier_a / tier_b summary")
    chrome = data.get("chrome")
    scope = data.get("scopeHonesty")
    if (not isinstance(chrome, dict) or set(chrome) != TIERS
            or any(_dig(row, "ok") is not True for row in chrome.values())
            or _dig(scope, "desktopChromeWebGL2Verified") is not True
            or _dig(scope, "mobileBrowserWebGL2Verified") is not False):
        raise ValueError("wasm_budget_2d requires both desktop Chrome tiers without claiming mobile evidence")
    return {
        "tier_a_wasm_brotli_bytes": _dig(data, "sizes", "tier_a", "wasm", "brotliBytes"),
        "tier_a_first_load_brotli_bytes": _dig(data, "sizes", "tier_a", "firstLoadBrotliBytes"),
        "tier_b_wasm_brotli_bytes": _dig(data, "sizes", "tier_b", "wasm", "brotliBytes"),
        "tier_b_first_load_brotli_bytes": _dig(data, "sizes", "tier_b", "firstLoadBrotliBytes"),
        "tier_a_forbidden_compiler_symbols": _dig(data, "linkerMaps", "tier_a", "totalHits"),
        "tier_b_forbidden_compiler_symbols": _dig(data, "linkerMaps", "tier_b", "totalHits"),
    }


def extract_check02_asset_evict(data: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(data, dict):
        raise ValueError("check02_asset_evict artifact must be a JSON object")
    runs = data.get("runs")
    if not isinstance(runs, dict) or set(runs) != CHECK02_PROFILES:
        raise ValueError("check02_asset_evict requires exactly wasm, wasm_undefined, wasm_address")
    digest = data.get("baseline_digest")
    for profile, run in runs.items():
        passed = _dig(run, "metrics", "CHECK02_PASS")
        if (not digest or _dig(passed, "digest") != digest
                or (_to_number(_dig(passed, "checks")) or 0) <= 0):
            raise ValueError(f"check02_asset_evict {profile} empty run or digest mismatch")
    # Sanitizer timings do not participate in the release performance baseline.
    metrics = runs["wasm"]["metrics"]
    s1 = _dig(metrics, "CHECK02_S1_STAGING")
    s2 = _dig(metrics, "CHECK02_S2_EVICT4096_FULL")
    return {
        "wasm_scan_passes": _dig(s2, "scan_passes"),
        "wasm_slot_scans": _dig(s2, "slot_scans"),
        "wasm_natural_transient_delta_bytes": _dig(s1, "natural_transient_delta"),
        "wasm_sync_transient_delta_bytes": _dig(s1, "sync_transient_delta"),
        "wasm_race_overshoot_bytes": _dig(s1, "race_overshoot"),
        "wasm_wasted_allocs": _dig(s1, "wasted_allocs"),
        "wasm_leaks": _dig(metrics, "CHECK02_PASS", "leaks"),
        "wasm_evict4096_p50_us": _dig(s2, "p50_us"),
    }


EXTRACTORS = {
    "wasm_budget_2d": extract_wasm_budget_2d,
    "check02_asset_evict": extract_check02_asset_evict,
}
REQUIRED_METRICS = {
    "wasm_budget_2d": {f"{tier}_{suffix}" for tier in TIERS for suffix in (
        "wasm_brotli_bytes", "first_load_brotli_bytes", "forbidden_compiler_symbols",
    )},
    "check02_asset_evict": {f"wasm_{suffix}" for suffix in (
        "scan_passes", "slot_scans", "natural_transient_delta_bytes", "sync_transient_delta_bytes",
        "race_overshoot_bytes", "wasted_allocs", "leaks", "evict4096_p50_us",
    )},
}


def load_baseline(path: Path = DEFAULT_BASELINE) -> dict[str, Any]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema_version") != 1 or not isinstance(data.get("suites"), dict):
        raise ValueError(f"invalid baseline schema in {path}")
    if set(data["suites"]) != set(SUPPORTED_SUITES):
        raise ValueError(f"unexpected baseline suite inventory in {path}")
    for suite_name, suite_cfg in data["suites"].items():
        if not isinstance(suite_cfg, dict) or not isinstance(suite_cfg.get("metrics"), dict) or not suite_cfg["metrics"]:
            raise ValueError(f"baseline suite '{suite_name}' has invalid metrics definition")
        if set(suite_cfg["metrics"]) != REQUIRED_METRICS[suite_name]:
            raise ValueError(f"unexpected baseline metrics for {suite_name}")
        for metric_name, spec in suite_cfg["metrics"].items():
            if (not isinstance(spec, dict) or spec.get("required") is not True
                    or _to_number(spec.get("baseline")) is None):
                raise ValueError(f"invalid mandatory baseline metric '{suite_name}.{metric_name}'")
    return data


def _effective_upper_limit(spec: dict[str, Any]) -> tuple[float | None, float | None]:
    """Return (regression_limit, hard_max) for lower_is_better metrics."""
    baseline = float(spec["baseline"])
    hard_max = _to_number(spec.get("hard_max"))
    reg_limit: float | None = None
    pct = _to_number(spec.get("max_regression_pct"))
    if pct is not None:
        rel_cap = baseline * (1.0 + pct / 100.0)
        abs_margin = _to_number(spec.get("min_abs_margin"))
        reg_limit = max(rel_cap, baseline + abs_margin) if abs_margin is not None else rel_cap
    return reg_limit, hard_max


def evaluate_metric(suite_name: str, metric_name: str, spec: dict[str, Any], raw_value: Any) -> dict[str, Any]:
    unit = str(spec.get("unit", ""))
    baseline = float(spec["baseline"])
    direction = str(spec.get("direction", "lower_is_better"))
    required = bool(spec.get("required", True))
    zero_overshoot = bool(spec.get("zero_overshoot", False))
    hard_min = _to_number(spec.get("hard_min"))
    reg_limit, hard_max = _effective_upper_limit(spec)

    row: dict[str, Any] = {
        "suite": suite_name,
        "metric": metric_name,
        "unit": unit,
        "direction": direction,
        "baseline": baseline,
        "measured": None,
        "delta": None,
        "delta_pct": None,
        "regression_limit": round(reg_limit, 6) if reg_limit is not None else None,
        "hard_min": hard_min,
        "hard_max": hard_max,
        "zero_overshoot": zero_overshoot,
        "status": "PASS",
        "reasons": [],
    }

    if raw_value is None:
        if required:
            row["status"] = "FAIL"
            row["reasons"].append("MISSING_METRIC")
        else:
            row["status"] = "SKIPPED"
        return row

    measured = _to_number(raw_value)
    if measured is None or measured < 0:
        row["status"] = "FAIL"
        row["reasons"].append("INVALID_VALUE")
        return row

    delta = measured - baseline
    delta_pct = (delta / baseline * 100.0) if baseline != 0 else (0.0 if measured == 0 else None)
    row["measured"] = round(measured, 6)
    row["delta"] = round(delta, 6)
    row["delta_pct"] = round(delta_pct, 2) if delta_pct is not None else None

    reasons: list[str] = []
    if zero_overshoot and measured > 0:
        reasons.append(f"OVERSHOOT_VIOLATION({measured} > 0)")
    if hard_max is not None and measured > hard_max:
        reasons.append(f"BUDGET_EXCEEDED({measured} > {hard_max})")
    if hard_min is not None and measured < hard_min:
        reasons.append(f"BELOW_HARD_MIN({measured} < {hard_min})")
    if direction == "lower_is_better" and reg_limit is not None and measured > reg_limit:
        reasons.append(f"REGRESSION_EXCEEDED({measured:.4g} > {reg_limit:.4g})")
    elif direction == "higher_is_better":
        pct = _to_number(spec.get("max_regression_pct"))
        if pct is not None:
            lower_limit = baseline * (1.0 - pct / 100.0)
            row["regression_limit"] = round(lower_limit, 6)
            if measured < lower_limit:
                reasons.append(f"REGRESSION_EXCEEDED({measured:.4g} < {lower_limit:.4g})")

    if reasons:
        row["status"] = "FAIL"
        row["reasons"] = reasons
    return row


def evaluate(
    baseline_cfg: dict[str, Any],
    measured_by_suite: dict[str, dict[str, Any]],
    *,
    require_all_suites: bool = False,
) -> dict[str, Any]:
    suites_cfg: dict[str, Any] = baseline_cfg["suites"]
    rows: list[dict[str, Any]] = []
    missing_suites: list[str] = []
    unknown_suites: list[str] = sorted(s for s in measured_by_suite if s not in suites_cfg)
    unknown_metrics: list[str] = []

    target_suites = list(suites_cfg.keys()) if require_all_suites else [
        s for s in suites_cfg if s in measured_by_suite
    ]

    for suite_name in target_suites:
        if suite_name not in measured_by_suite:
            missing_suites.append(suite_name)
            for metric_name, spec in suites_cfg[suite_name]["metrics"].items():
                rows.append(evaluate_metric(suite_name, metric_name, spec, None))
            continue
        suite_metrics = measured_by_suite[suite_name]
        if not isinstance(suite_metrics, dict):
            missing_suites.append(suite_name)
            for metric_name, spec in suites_cfg[suite_name]["metrics"].items():
                rows.append(evaluate_metric(suite_name, metric_name, spec, None))
            continue
        expected = suites_cfg[suite_name]["metrics"]
        unknown_metrics.extend(f"{suite_name}.{key}" for key in sorted(suite_metrics.keys() - expected.keys()))
        for metric_name, spec in expected.items():
            rows.append(evaluate_metric(suite_name, metric_name, spec, suite_metrics.get(metric_name)))

    failed_rows = [r for r in rows if r["status"] != "PASS"]
    ok = bool(rows) and not (failed_rows or missing_suites or unknown_suites or unknown_metrics)

    return {
        "schema_version": 1,
        "ok": ok,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "evaluated_suites": target_suites,
        "missing_suites": missing_suites,
        "unknown_suites": unknown_suites,
        "unknown_metrics": unknown_metrics,
        "total_metrics": len(rows),
        "passed_metrics": sum(1 for r in rows if r["status"] == "PASS"),
        "failed_metrics": len(failed_rows),
        "scope_honesty": baseline_cfg.get("scope_honesty", {}),
        "rows": rows,
        "failures": [
            {
                "suite": r["suite"],
                "metric": r["metric"],
                "measured": r["measured"],
                "baseline": r["baseline"],
                "reasons": r["reasons"],
            }
            for r in failed_rows
        ],
    }


def render_markdown(report: dict[str, Any]) -> str:
    status_word = "PASS" if report["ok"] else "FAIL"
    lines = [
        "# NovaEngine Automated Performance Regression Gate Report",
        "",
        f"- **Result**: `{status_word}` ({report['passed_metrics']}/{report['total_metrics']} metrics passed)",
        f"- **Evaluated Suites**: `{', '.join(report['evaluated_suites']) or 'none'}`",
        f"- **Generated (UTC)**: `{report['generated_utc']}`",
    ]
    if report.get("missing_suites"):
        lines.append(f"- **Missing Required Suites**: `{', '.join(report['missing_suites'])}`")
    if report.get("unknown_suites"):
        lines.append(f"- **Unknown Suites**: `{', '.join(report['unknown_suites'])}`")
    if report.get("unknown_metrics"):
        lines.append(f"- **Unknown Metrics**: `{', '.join(report['unknown_metrics'])}`")
    note = report.get("scope_honesty", {}).get("note")
    if note:
        lines.append(f"- **Scope Note**: {note}")
    lines += [
        "",
        "| Suite | Metric | Unit | Baseline | Measured | Delta | Delta % | Limit / Hard Cap | Status |",
        "| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | :---: |",
    ]
    for r in report["rows"]:
        measured_s = "MISSING" if r["measured"] is None else f"{r['measured']:g}"
        delta_s = "—" if r["delta"] is None else f"{r['delta']:+g}"
        pct_s = "—" if r["delta_pct"] is None else f"{r['delta_pct']:+.2f}%"
        caps: list[str] = []
        if r["regression_limit"] is not None:
            caps.append(f"reg<={r['regression_limit']:g}")
        if r["hard_max"] is not None:
            caps.append(f"max<={r['hard_max']:g}")
        if r["hard_min"] is not None:
            caps.append(f"min>={r['hard_min']:g}")
        cap_s = ", ".join(caps) if caps else "—"
        status_s = "PASS" if r["status"] == "PASS" else f"FAIL ({'; '.join(r['reasons'])})"
        lines.append(
            f"| `{r['suite']}` | `{r['metric']}` | {r['unit']} | {r['baseline']:g} | "
            f"{measured_s} | {delta_s} | {pct_s} | {cap_s} | {status_s} |"
        )
    if report["failures"]:
        lines += ["", "## Failure Details", ""]
        for fail in report["failures"]:
            lines.append(
                f"- `{fail['suite']}.{fail['metric']}`: measured=`{fail['measured']}` "
                f"baseline=`{fail['baseline']}` reasons=`{', '.join(fail['reasons'])}`"
            )
    return "\n".join(lines) + "\n"


def run_self_test(baseline_cfg: dict[str, Any]) -> dict[str, Any]:
    """Verify baseline schema & built-in positive/negative regression controls."""
    exact: dict[str, dict[str, Any]] = {
        suite: {m: spec["baseline"] for m, spec in cfg["metrics"].items()}
        for suite, cfg in baseline_cfg["suites"].items()
    }
    pass_report = evaluate(baseline_cfg, exact, require_all_suites=True)
    if not pass_report["ok"]:
        raise RuntimeError(f"self-test baseline exact match failed: {pass_report['failures']}")

    # Negative 1: WASM budget exceeds 1,200,000 B hard cap
    over_budget = {k: dict(v) for k, v in exact.items()}
    over_budget["wasm_budget_2d"]["tier_b_first_load_brotli_bytes"] = 1_200_001
    rep_budget = evaluate(baseline_cfg, over_budget, require_all_suites=True)
    if rep_budget["ok"] or not any(
        "BUDGET_EXCEEDED" in " ".join(f["reasons"]) for f in rep_budget["failures"]
    ):
        raise RuntimeError("self-test failed to reject >1.2MB WASM budget")

    # Negative 2: Zero-overshoot guard (check02 wasm race_overshoot > 0)
    overshoot = {k: dict(v) for k, v in exact.items()}
    overshoot["check02_asset_evict"]["wasm_race_overshoot_bytes"] = 16545
    rep_over = evaluate(baseline_cfg, overshoot, require_all_suites=True)
    if rep_over["ok"] or not any(
        "OVERSHOOT_VIOLATION" in " ".join(f["reasons"]) for f in rep_over["failures"]
    ):
        raise RuntimeError("self-test failed to reject check02 overshoot > 0")

    # Negative 3: Performance regression exceeds tolerance (check02 evict4096 P50 latency)
    regressed = {k: dict(v) for k, v in exact.items()}
    regressed["check02_asset_evict"]["wasm_evict4096_p50_us"] = 2500.0
    rep_reg = evaluate(baseline_cfg, regressed, require_all_suites=True)
    if rep_reg["ok"] or not any(
        "REGRESSION_EXCEEDED" in " ".join(f["reasons"]) for f in rep_reg["failures"]
    ):
        raise RuntimeError("self-test failed to intercept check02 P50 latency regression")

    # Negative 4: Missing required metric rejected fail-closed
    missing = {k: dict(v) for k, v in exact.items()}
    missing["check02_asset_evict"].pop("wasm_slot_scans")
    rep_miss = evaluate(baseline_cfg, missing, require_all_suites=True)
    if rep_miss["ok"] or not any(
        "MISSING_METRIC" in " ".join(f["reasons"]) for f in rep_miss["failures"]
    ):
        raise RuntimeError("self-test failed to reject missing required metric")

    pass_report["self_test"] = {
        "ok": True,
        "negative_controls_verified": [
            "wasm_budget_hard_cap",
            "check02_zero_overshoot",
            "check02_p50_regression",
            "missing_required_metric",
        ],
    }
    return pass_report


def _batch_root(path: Path) -> Path:
    # Nightly writes <batch>/<suite>/summary.json, final-review adds run/.
    parent = path.resolve().parent
    if path.name != "summary.json":
        return parent
    return parent.parent.parent if parent.name == "run" else parent.parent


def _load_artifacts(paths: dict[str, Path]) -> tuple[dict, dict]:
    roots = {_batch_root(path) for path in paths.values()}
    if len(roots) > 1:
        raise ValueError("performance artifacts come from different batch directories")
    plan = nightly = None
    if roots:
        root = roots.pop()
        if (root / "plan.json").exists() or any(p.parent.name == "run" for p in paths.values()):
            plan = json.loads((root / "plan.json").read_bytes())
            if not isinstance(plan, dict) or not plan.get("revision") or not plan.get("batch_id"):
                raise ValueError("missing final-review revision or batch_id")
        elif (root / "performance_inputs.json").is_file():
            nightly = json.loads((root / "performance_inputs.json").read_text(encoding="utf-8-sig"))
            if (not isinstance(nightly, dict) or not nightly.get("revision") or not nightly.get("batch_id")
                    or set(nightly.get("sha256", {})) != set(SUPPORTED_SUITES)):
                raise ValueError("incomplete nightly performance identity")
    artifacts = {}
    sources = {}
    for suite, path in paths.items():
        raw = path.read_bytes()
        artifacts[suite] = json.loads(raw)
        if not isinstance(artifacts[suite], dict):
            raise ValueError(f"invalid performance artifact for {suite}")
        sources[suite] = {"path": str(path.resolve()), "sha256": sha256(raw).hexdigest()}
        if plan is not None:
            if path.resolve() != root / suite / "run" / "summary.json":
                raise ValueError(f"unexpected final-review artifact path for {suite}")
            audit = json.loads((root / suite / "audit.json").read_bytes())
            if not isinstance(audit, dict) or audit.get("summary_sha256") != sources[suite]["sha256"]:
                raise ValueError(f"final-review summary_sha256 mismatch for {suite}")
            for key in ("revision", "batch_id"):
                if audit.get(key) != plan[key] or artifacts[suite].get(key, plan[key]) != plan[key]:
                    raise ValueError(f"final-review {key} mismatch for {suite}")
                sources[suite][key] = plan[key]
        elif nightly is not None:
            if (path.resolve() != root / suite / "summary.json"
                    or nightly["sha256"][suite] != sources[suite]["sha256"]):
                raise ValueError(f"foreign nightly file or sha256 mismatch for {suite}")
            for key in ("revision", "batch_id"):
                if artifacts[suite].get(key, nightly[key]) != nightly[key]:
                    raise ValueError(f"nightly {key} mismatch for {suite}")
                sources[suite][key] = nightly[key]
    for key in ("revision", "batch_id", "build_id"):
        if any(key in data for data in artifacts.values()):
            values = [data.get(key) for data in artifacts.values()]
            if not all(values) or any(value != values[0] for value in values):
                raise ValueError(f"missing or inconsistent performance artifact {key}")
    if len(paths) > 1 and plan is None and nightly is None:
        raise ValueError("combined measurements require performance_inputs.json or final-review plan and audits")
    return {suite: EXTRACTORS[suite](data) for suite, data in artifacts.items()}, sources


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE,
                        help="Path to perf_baseline.json (default: ci/perf_baseline.json)")
    parser.add_argument("--wasm-budget", type=Path, default=None,
                        help="Path to tests/wasm_budget_2d summary.json")
    parser.add_argument("--check02", type=Path, default=None,
                        help="Path to tests/check02_asset_evict summary.json")
    parser.add_argument("--metrics-json", type=Path, default=None,
                        help="Path to pre-extracted {suite: {metric: value}} JSON")
    parser.add_argument("--require-all-suites", action="store_true",
                        help="Fail if any suite defined in baseline is missing")
    parser.add_argument("--self-test", action="store_true",
                        help="Validate baseline schema and built-in positive/negative regression controls")
    parser.add_argument("--report-md", type=Path, default=None,
                        help="Optional path to write Markdown trend comparison report")
    parser.add_argument("--report-json", type=Path, default=None,
                        help="Optional path to write structured JSON report")
    args = parser.parse_args(argv)

    baseline_cfg = load_baseline(args.baseline)

    paths = {name: path for name, path in (
        ("wasm_budget_2d", args.wasm_budget),
        ("check02_asset_evict", args.check02),
    ) if path is not None}
    if args.self_test and (paths or args.metrics_json or args.require_all_suites):
        parser.error("--self-test cannot replace a measured performance gate")
    if args.metrics_json and (paths or args.require_all_suites):
        parser.error("--metrics-json cannot replace or be combined with measured suite artifacts")
    if args.self_test:
        report = run_self_test(baseline_cfg)
    else:
        if args.metrics_json is not None:
            raw = args.metrics_json.read_bytes()
            measured = json.loads(raw)
            if not isinstance(measured, dict):
                parser.error("--metrics-json must contain a JSON object")
            sources = {"metrics_json": {"path": str(args.metrics_json.resolve()), "sha256": sha256(raw).hexdigest()}}
        else:
            try:
                measured, sources = _load_artifacts(paths)
            except (OSError, ValueError) as exc:
                parser.error(str(exc))

        if not measured and not args.require_all_suites:
            parser.error("supply at least one suite artifact, --metrics-json, --require-all-suites, or --self-test")

        report = evaluate(baseline_cfg, measured, require_all_suites=args.require_all_suites)
        report["sources"] = sources

    md_text = render_markdown(report)
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(
            json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False) + "\n",
            encoding="utf-8",
        )
    if args.report_md is not None:
        args.report_md.parent.mkdir(parents=True, exist_ok=True)
        args.report_md.write_text(md_text, encoding="utf-8")

    status_tag = "PASS" if report["ok"] else "FAIL"
    print(
        f"[perf-gate] {status_tag} "
        f"suites={','.join(report['evaluated_suites'])} "
        f"passed={report['passed_metrics']}/{report['total_metrics']} "
        f"failed={report['failed_metrics']}",
        flush=True,
    )
    if not report["ok"]:
        for fail in report["failures"]:
            print(
                f"  FAIL {fail['suite']}.{fail['metric']}: "
                f"measured={fail['measured']} baseline={fail['baseline']} reasons={fail['reasons']}",
                file=sys.stderr,
                flush=True,
            )
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
