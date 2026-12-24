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
import os
from pathlib import Path
import stat
import sys
from typing import Any

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")


DEFAULT_BASELINE = Path(__file__).resolve().parent / "perf_baseline.json"
SUPPORTED_SUITES = ("wasm_budget_2d", "check02_asset_evict")
CHECK02_PROFILES = {"wasm", "wasm_undefined", "wasm_address"}
TIERS = {"tier_a", "tier_b"}
VALID_DIRECTIONS = frozenset({"lower_is_better", "higher_is_better"})
MAX_JSON_BYTES = 16 * 1024 * 1024
_REPARSE_TAGS = tuple(
    tag for tag in (
        getattr(stat, "IO_REPARSE_TAG_SYMLINK", None),
        getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", None),
    ) if tag is not None
)


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"invalid non-standard JSON constant {token!r}")


def _parse_finite_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float {token!r}")
    return value


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def parse_strict_json(
    raw: bytes | str,
    *,
    max_bytes: int = MAX_JSON_BYTES,
    label: str = "JSON",
    allow_utf8_bom: bool = False,
) -> Any:
    if not isinstance(max_bytes, int) or isinstance(max_bytes, bool) or max_bytes <= 0:
        raise ValueError(f"{label}: invalid max_bytes {max_bytes!r}")
    if isinstance(raw, bytes):
        if len(raw) > max_bytes:
            raise ValueError(f"{label}: payload exceeds {max_bytes} bytes ({len(raw)} bytes)")
        encoding = "utf-8-sig" if allow_utf8_bom else "utf-8"
        try:
            text = raw.decode(encoding)
        except UnicodeDecodeError as exc:
            raise ValueError(f"{label}: invalid UTF-8: {exc}") from exc
    elif isinstance(raw, str):
        raw_len = len(raw.encode("utf-8"))
        if raw_len > max_bytes:
            raise ValueError(f"{label}: payload exceeds {max_bytes} bytes ({raw_len} bytes)")
        text = raw.lstrip("\ufeff") if allow_utf8_bom else raw
    else:
        raise ValueError(f"{label}: expected bytes or str payload")
    try:
        return json.loads(
            text,
            parse_constant=_reject_json_constant,
            parse_float=_parse_finite_float,
            object_pairs_hook=_reject_duplicate_keys,
        )
    except json.JSONDecodeError as exc:
        raise ValueError(f"{label}: malformed JSON: {exc}") from exc


def _is_symlink_or_junction(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return False
    isjunction = getattr(os.path, "isjunction", None)
    if isjunction is not None:
        try:
            if isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_tag = getattr(st, "st_reparse_tag", 0)
    return bool(reparse_tag and reparse_tag in _REPARSE_TAGS)


def _check_no_traversal_or_nul(path: Path, *, label: str) -> None:
    if "\x00" in str(path):
        raise ValueError(f"{label}: path contains NUL byte")
    if ".." in path.parts:
        raise ValueError(f"{label}: path traversal '..' is not allowed: {path}")
    if path.drive and not path.root:
        raise ValueError(f"{label}: drive-relative path is not allowed: {path}")


def _reject_symlink_or_junction_path(path: Path, *, label: str) -> None:
    _check_no_traversal_or_nul(path, label=label)
    anchored = path if path.is_absolute() else Path(os.path.abspath(path))
    cur = anchored
    while True:
        if _is_symlink_or_junction(cur):
            raise ValueError(f"{label}: symlink or junction is not allowed: {cur}")
        parent = cur.parent
        if parent == cur:
            break
        cur = parent


def _guard_existing_ancestors_within(path: Path, root: Path, *, label: str) -> None:
    cur = path.parent
    reached_root = False
    for _ in range(len(path.parts) + 1):
        try:
            if cur.resolve(strict=True) == root:
                reached_root = True
                break
        except OSError as exc:
            raise ValueError(f"{label}: path outside expected root {root}: {path}") from exc
        if cur == cur.parent:
            break
        cur = cur.parent
    if not reached_root:
        raise ValueError(f"{label}: path escapes expected root {root}: {path}")


def _read_strict_json_file(
    path: Path,
    *,
    label: str,
    max_bytes: int = MAX_JSON_BYTES,
    allow_utf8_bom: bool = False,
    root: Path | None = None,
) -> tuple[Any, bytes]:
    path = Path(path)
    _reject_symlink_or_junction_path(path, label=label)
    if root is not None:
        _guard_existing_ancestors_within(path, root, label=label)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{label}: file not accessible: {path}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{label}: expected a regular file: {path}")
    if root is not None and not path.resolve(strict=True).is_relative_to(root):
        raise ValueError(f"{label}: path escapes expected root {root}: {path}")
    if st.st_size > max_bytes:
        raise ValueError(f"{label}: file exceeds {max_bytes} bytes ({st.st_size} bytes)")
    raw = path.read_bytes()
    if len(raw) > max_bytes:
        raise ValueError(f"{label}: file exceeds {max_bytes} bytes ({len(raw)} bytes)")
    parsed = parse_strict_json(raw, max_bytes=max_bytes, label=label, allow_utf8_bom=allow_utf8_bom)
    return parsed, raw


def _guard_writable_output(path: Path, *, label: str) -> Path:
    path = Path(path)
    _reject_symlink_or_junction_path(path, label=label)
    if path.exists():
        st = os.lstat(path)
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"{label}: output target must be a regular file: {path}")
    cur = path.parent
    while not cur.exists() and cur != cur.parent:
        cur = cur.parent
    if cur.exists():
        st_parent = os.lstat(cur)
        if not stat.S_ISDIR(st_parent.st_mode):
            raise ValueError(f"{label}: parent is not a directory: {cur}")
    return path


def _is_non_empty_str(value: Any) -> bool:
    return isinstance(value, str) and bool(value.strip())


def _to_number(value: Any) -> float | None:
    if isinstance(value, bool) or value is None:
        return None
    if isinstance(value, (int, float)):
        try:
            num = float(value)
        except OverflowError:
            return None
    elif isinstance(value, str):
        text = value.strip()
        if not text or "_" in text:
            return None
        try:
            num = float(text)
        except (ValueError, OverflowError):
            return None
    else:
        return None
    if not math.isfinite(num):
        return None
    return num


def _parse_optional_nonneg_limit(spec: dict[str, Any], key: str, *, context: str) -> float | None:
    if key not in spec or spec[key] is None:
        return None
    value = spec[key]
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{context}: invalid {key}={value!r}")
    num = _to_number(value)
    if num is None or num < 0:
        raise ValueError(f"{context}: invalid {key}={value!r}")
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
        or any(not isinstance(data[key][tier], dict) for tier in TIERS)
        for key in ("sizes", "linkerMaps")
    ):
        raise ValueError("wasm_budget_2d requires a successful tier_a / tier_b summary")
    chrome = data.get("chrome")
    scope = data.get("scopeHonesty")
    if (not isinstance(chrome, dict) or set(chrome) != TIERS
            or not isinstance(scope, dict)
            or any(not isinstance(row, dict) or _dig(row, "ok") is not True for row in chrome.values())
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
    if not _is_non_empty_str(digest):
        raise ValueError("check02_asset_evict missing valid baseline_digest")
    for profile in sorted(CHECK02_PROFILES):
        run = runs[profile]
        passed = _dig(run, "metrics", "CHECK02_PASS")
        checks = _to_number(_dig(passed, "checks"))
        if (_dig(passed, "digest") != digest or checks is None or checks <= 0):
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


def _validate_metric_spec(suite_name: str, metric_name: str, spec: Any, *, require_mandatory: bool) -> None:
    context = f"baseline metric '{suite_name}.{metric_name}'"
    if not isinstance(spec, dict):
        raise ValueError(f"invalid {context}")
    if require_mandatory and spec.get("required") is not True:
        raise ValueError(f"invalid mandatory {context}")
    if "required" in spec and not isinstance(spec["required"], bool):
        raise ValueError(f"{context}: 'required' must be boolean")
    raw_baseline = spec.get("baseline")
    if isinstance(raw_baseline, bool) or not isinstance(raw_baseline, (int, float)):
        raise ValueError(f"invalid mandatory {context}")
    baseline = _to_number(raw_baseline)
    if baseline is None or baseline < 0:
        raise ValueError(f"invalid mandatory {context}")
    direction = spec.get("direction", "lower_is_better")
    if not isinstance(direction, str) or direction not in VALID_DIRECTIONS:
        raise ValueError(f"{context}: unsupported direction {direction!r}")
    if "zero_overshoot" in spec and not isinstance(spec["zero_overshoot"], bool):
        raise ValueError(f"{context}: 'zero_overshoot' must be boolean")
    zero_overshoot = bool(spec.get("zero_overshoot", False))
    hard_min = _parse_optional_nonneg_limit(spec, "hard_min", context=context)
    hard_max = _parse_optional_nonneg_limit(spec, "hard_max", context=context)
    _parse_optional_nonneg_limit(spec, "max_regression_pct", context=context)
    _parse_optional_nonneg_limit(spec, "min_abs_margin", context=context)
    if hard_min is not None and hard_max is not None and hard_min > hard_max:
        raise ValueError(f"{context}: hard_min ({hard_min}) exceeds hard_max ({hard_max})")
    if hard_max is not None and baseline > hard_max:
        raise ValueError(f"{context}: baseline ({baseline}) exceeds hard_max ({hard_max})")
    if hard_min is not None and baseline < hard_min:
        raise ValueError(f"{context}: baseline ({baseline}) below hard_min ({hard_min})")
    if zero_overshoot and baseline > 0:
        raise ValueError(f"{context}: zero_overshoot metric cannot have baseline > 0")


def load_baseline(path: Path = DEFAULT_BASELINE) -> dict[str, Any]:
    data, _ = _read_strict_json_file(Path(path), label=f"baseline {path}", max_bytes=MAX_JSON_BYTES)
    if not isinstance(data, dict) or data.get("schema_version") != 1 or not isinstance(data.get("suites"), dict):
        raise ValueError(f"invalid baseline schema in {path}")
    if set(data["suites"]) != set(SUPPORTED_SUITES):
        raise ValueError(f"unexpected baseline suite inventory in {path}")
    for suite_name in sorted(data["suites"]):
        suite_cfg = data["suites"][suite_name]
        if not isinstance(suite_cfg, dict) or not isinstance(suite_cfg.get("metrics"), dict) or not suite_cfg["metrics"]:
            raise ValueError(f"baseline suite '{suite_name}' has invalid metrics definition")
        if set(suite_cfg["metrics"]) != REQUIRED_METRICS[suite_name]:
            raise ValueError(f"unexpected baseline metrics for {suite_name}")
        for metric_name in sorted(suite_cfg["metrics"]):
            _validate_metric_spec(suite_name, metric_name, suite_cfg["metrics"][metric_name], require_mandatory=True)
    return data


def _effective_upper_limit(spec: dict[str, Any], *, context: str = "metric") -> tuple[float | None, float | None]:
    """Return (regression_limit, hard_max) for lower_is_better metrics."""
    baseline = float(spec["baseline"])
    hard_max = _parse_optional_nonneg_limit(spec, "hard_max", context=context)
    reg_limit: float | None = None
    pct = _parse_optional_nonneg_limit(spec, "max_regression_pct", context=context)
    if pct is not None:
        rel_cap = baseline * (1.0 + pct / 100.0)
        abs_margin = _parse_optional_nonneg_limit(spec, "min_abs_margin", context=context)
        reg_limit = max(rel_cap, baseline + abs_margin) if abs_margin is not None else rel_cap
    return reg_limit, hard_max


def evaluate_metric(suite_name: str, metric_name: str, spec: dict[str, Any], raw_value: Any) -> dict[str, Any]:
    _validate_metric_spec(suite_name, metric_name, spec, require_mandatory=False)
    context = f"{suite_name}.{metric_name}"
    unit = str(spec.get("unit", ""))
    baseline = float(spec["baseline"])
    direction = str(spec.get("direction", "lower_is_better"))
    required = bool(spec.get("required", True))
    zero_overshoot = bool(spec.get("zero_overshoot", False))
    hard_min = _parse_optional_nonneg_limit(spec, "hard_min", context=context)
    reg_limit, hard_max = _effective_upper_limit(spec, context=context)
    if direction == "higher_is_better":
        pct = _parse_optional_nonneg_limit(spec, "max_regression_pct", context=context)
        reg_limit = baseline * (1.0 - pct / 100.0) if pct is not None else None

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
    elif direction == "higher_is_better" and reg_limit is not None and measured < reg_limit:
        reasons.append(f"REGRESSION_EXCEEDED({measured:.4g} < {reg_limit:.4g})")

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
    if not isinstance(measured_by_suite, dict):
        raise ValueError("measured_by_suite must be a mapping")
    suites_cfg: dict[str, Any] = baseline_cfg["suites"]
    rows: list[dict[str, Any]] = []
    missing_suites: list[str] = []
    unknown_suites: list[str] = sorted(s for s in measured_by_suite if s not in suites_cfg)
    unknown_metrics: list[str] = []

    target_suites = sorted(suites_cfg.keys()) if require_all_suites else sorted(
        s for s in suites_cfg if s in measured_by_suite
    )

    for suite_name in target_suites:
        expected = suites_cfg[suite_name]["metrics"]
        if suite_name not in measured_by_suite or not isinstance(measured_by_suite[suite_name], dict):
            missing_suites.append(suite_name)
            for metric_name in sorted(expected):
                rows.append(evaluate_metric(suite_name, metric_name, expected[metric_name], None))
            continue
        suite_metrics = measured_by_suite[suite_name]
        unknown_metrics.extend(f"{suite_name}.{key}" for key in sorted(suite_metrics.keys() - expected.keys()))
        for metric_name in sorted(expected):
            rows.append(evaluate_metric(suite_name, metric_name, expected[metric_name], suite_metrics.get(metric_name)))

    missing_suites.sort()
    unknown_metrics.sort()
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
        suite: {m: spec["baseline"] for m, spec in sorted(cfg["metrics"].items())}
        for suite, cfg in sorted(baseline_cfg["suites"].items())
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
            "check02_p50_regression",
            "check02_zero_overshoot",
            "missing_required_metric",
            "wasm_budget_hard_cap",
        ],
    }
    return pass_report


def _batch_root(path: Path) -> Path:
    # Nightly writes <batch>/<suite>/summary.json, final-review adds run/.
    _reject_symlink_or_junction_path(path, label="artifact")
    parent = path.parent
    if path.name != "summary.json":
        root = parent
    elif parent.name == "run":
        root = parent.parent.parent
    else:
        root = parent.parent
    _reject_symlink_or_junction_path(root, label="artifact batch root")
    return root.resolve()


def _load_artifacts(paths: dict[str, Path]) -> tuple[dict, dict]:
    roots = {_batch_root(Path(path)) for path in paths.values()}
    if len(roots) > 1:
        raise ValueError("performance artifacts come from different batch directories")
    plan = nightly = None
    root: Path | None = None
    if roots:
        root = roots.pop()
        plan_path = root / "plan.json"
        nightly_path = root / "performance_inputs.json"
        if (plan_path.exists() or _is_symlink_or_junction(plan_path)
                or any(Path(p).parent.name == "run" for p in paths.values())):
            plan, _ = _read_strict_json_file(plan_path, label="plan.json", root=root)
            if (not isinstance(plan, dict) or not _is_non_empty_str(plan.get("revision"))
                    or not _is_non_empty_str(plan.get("batch_id"))):
                raise ValueError("missing final-review revision or batch_id")
        elif nightly_path.exists() or _is_symlink_or_junction(nightly_path):
            nightly, _ = _read_strict_json_file(
                nightly_path,
                label="performance_inputs.json",
                allow_utf8_bom=True,
                root=root,
            )
            sha_map = nightly.get("sha256") if isinstance(nightly, dict) else None
            if (not isinstance(nightly, dict) or not _is_non_empty_str(nightly.get("revision"))
                    or not _is_non_empty_str(nightly.get("batch_id"))
                    or not isinstance(sha_map, dict)
                    or set(sha_map) != set(SUPPORTED_SUITES)
                    or any(not _is_non_empty_str(v) for v in sha_map.values())):
                raise ValueError("incomplete nightly performance identity")
    artifacts = {}
    sources = {}
    for suite in sorted(paths):
        path = Path(paths[suite])
        parsed, raw = _read_strict_json_file(path, label=f"{suite} artifact", root=root)
        if not isinstance(parsed, dict):
            raise ValueError(f"invalid performance artifact for {suite}")
        artifacts[suite] = parsed
        resolved_path = path.resolve(strict=True)
        sources[suite] = {"path": str(resolved_path), "sha256": sha256(raw).hexdigest()}
        if plan is not None:
            assert root is not None
            if resolved_path != root / suite / "run" / "summary.json":
                raise ValueError(f"unexpected final-review artifact path for {suite}")
            audit, _ = _read_strict_json_file(root / suite / "audit.json", label=f"{suite} audit.json", root=root)
            if not isinstance(audit, dict) or audit.get("summary_sha256") != sources[suite]["sha256"]:
                raise ValueError(f"final-review summary_sha256 mismatch for {suite}")
            for key in ("revision", "batch_id"):
                if audit.get(key) != plan[key] or artifacts[suite].get(key, plan[key]) != plan[key]:
                    raise ValueError(f"final-review {key} mismatch for {suite}")
                sources[suite][key] = plan[key]
        elif nightly is not None:
            assert root is not None
            if (resolved_path != root / suite / "summary.json"
                    or nightly["sha256"][suite] != sources[suite]["sha256"]):
                raise ValueError(f"foreign nightly file or sha256 mismatch for {suite}")
            for key in ("revision", "batch_id"):
                if artifacts[suite].get(key, nightly[key]) != nightly[key]:
                    raise ValueError(f"nightly {key} mismatch for {suite}")
                sources[suite][key] = nightly[key]
    for key in ("revision", "batch_id", "build_id"):
        if any(key in data for data in artifacts.values()):
            values = [data.get(key) for data in artifacts.values()]
            if not all(_is_non_empty_str(v) for v in values) or any(value != values[0] for value in values):
                raise ValueError(f"missing or inconsistent performance artifact {key}")
    if len(paths) > 1 and plan is None and nightly is None:
        raise ValueError("combined measurements require performance_inputs.json or final-review plan and audits")
    return {suite: EXTRACTORS[suite](artifacts[suite]) for suite in sorted(artifacts)}, sources


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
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

    try:
        baseline_cfg = load_baseline(args.baseline)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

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
            try:
                measured, raw = _read_strict_json_file(args.metrics_json, label="--metrics-json")
            except (OSError, ValueError) as exc:
                parser.error(str(exc))
            if not isinstance(measured, dict):
                parser.error("--metrics-json must contain a JSON object")
            sources = {"metrics_json": {"path": str(args.metrics_json.resolve(strict=True)), "sha256": sha256(raw).hexdigest()}}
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
        try:
            out_json = _guard_writable_output(args.report_json, label="--report-json")
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        out_json.parent.mkdir(parents=True, exist_ok=True)
        out_json.write_text(
            json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False, sort_keys=True) + "\n",
            encoding="utf-8",
        )
    if args.report_md is not None:
        try:
            out_md = _guard_writable_output(args.report_md, label="--report-md")
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        out_md.parent.mkdir(parents=True, exist_ok=True)
        out_md.write_text(md_text, encoding="utf-8")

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
