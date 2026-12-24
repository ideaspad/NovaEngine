"""Offline diagnostics only. Never changes the project's performance gate."""
import argparse
from fractions import Fraction
import json
import os
from pathlib import Path
import stat
import sys

sys.dont_write_bytecode = True

import batches
import compare
import cpu
import domains
import identity
import latency
import package
import present
import resident
import startup
from common import (
    MAX_JSON_BYTES,
    MAX_WASM_BROTLI_BYTES,
    canonical_sha256,
    count,
    decode_json,
    exact_fraction,
    flag,
    is_reparse_point,
    read_safe_file,
    reject_dishonest_fields,
    safe_child_file,
    safe_existing_dir,
    sha256_bytes,
    unique_object,
)

ANALYZERS = {m.__name__: m.analyze for m in (
    package, startup, resident, domains, present, cpu, batches, latency, compare, identity
)}
EXPECTED_SITE_WASM = frozenset({"nova_budget_2d_aot.wasm", "nova_budget_2d_nvprog.wasm"})
REQUIRED_SITE_METRICS = (
    "tier_a_wasm_brotli_bytes",
    "tier_a_first_load_brotli_bytes",
    "tier_b_wasm_brotli_bytes",
    "tier_b_first_load_brotli_bytes",
)
MAX_SITE_REGRESSION_PCT = Fraction(10, 1)


def decode(raw):
    return decode_json(raw)


def sha(data):
    return sha256_bytes(data)


def _site_tolerance(max_regression_pct) -> Fraction:
    pct = exact_fraction(max_regression_pct)
    if pct > MAX_SITE_REGRESSION_PCT:
        raise ValueError(f"max_regression_pct {max_regression_pct} exceeds 10% project ceiling")
    return pct / 100


def _scan_site_wasm(site: Path) -> set[str]:
    site_resolved = site.resolve()
    found = set()
    stack = [site]
    while stack:
        current = stack.pop()
        with os.scandir(current) as entries:
            for entry in entries:
                entry_path = Path(entry.path)
                rel = entry_path.relative_to(site).as_posix()
                if is_reparse_point(entry_path):
                    raise ValueError(f"symlink or NTFS junction not allowed in site: {rel}")
                st = os.lstat(entry_path)
                if not entry_path.resolve().is_relative_to(site_resolved):
                    raise ValueError(f"site entry escapes site root: {rel}")
                if stat.S_ISDIR(st.st_mode):
                    if entry.name.lower().endswith(".wasm"):
                        raise ValueError(f"unexpected WASM directory in site: {rel}")
                    stack.append(entry_path)
                elif stat.S_ISREG(st.st_mode):
                    if entry.name.lower().endswith(".wasm"):
                        found.add(rel)
                else:
                    raise ValueError(f"unsupported non-regular file in site: {rel}")
    return found


def _load_site_metrics(baseline_path) -> tuple[bytes, dict]:
    rules = read_safe_file(baseline_path, max_bytes=MAX_JSON_BYTES, what="baseline")
    doc = decode(rules)
    if type(doc) is not dict:
        raise ValueError("baseline must be a JSON object")
    reject_dishonest_fields(doc, context="baseline")
    if "schema_version" in doc:
        if type(doc["schema_version"]) is not int or doc["schema_version"] != 1:
            raise ValueError("unsupported baseline schema_version")
    if "scope_honesty" in doc:
        honesty = doc["scope_honesty"]
        if type(honesty) is not dict:
            raise ValueError("baseline scope_honesty must be an object")
        if "extrapolated" in honesty and honesty["extrapolated"] is not False:
            raise ValueError("baseline cannot claim extrapolated results")
        if "physical_wechat_verified" in honesty and honesty["physical_wechat_verified"] is not False:
            raise ValueError("baseline cannot claim retired physical_wechat_verified")
        for key in ("desktop_verified", "physical_mobile_verified", "android_native_dev_shell_verified"):
            if key in honesty:
                flag(honesty[key])
    suites = doc.get("suites")
    if type(suites) is not dict:
        raise ValueError("baseline missing suites object")
    suite = suites.get("wasm_budget_2d")
    if type(suite) is not dict:
        raise ValueError("baseline missing suites.wasm_budget_2d object")
    reject_dishonest_fields(suite, context="suites.wasm_budget_2d")
    metrics = suite.get("metrics")
    if type(metrics) is not dict:
        raise ValueError("baseline missing suites.wasm_budget_2d.metrics object")
    for metric in REQUIRED_SITE_METRICS:
        rule = metrics.get(metric)
        if type(rule) is not dict:
            raise ValueError(f"missing or malformed metric rule {metric}")
        reject_dishonest_fields(rule, context=metric)
        if "required" in rule and flag(rule["required"]) is not True:
            raise ValueError(f"metric {metric} cannot be marked non-required")
        if rule.get("unit") != "B" or rule.get("direction") != "lower_is_better":
            raise ValueError(f"unexpected metric definition for {metric}")
        count(rule.get("baseline"))
        hard_max = count(rule.get("hard_max"))
        if hard_max > MAX_WASM_BROTLI_BYTES:
            raise ValueError(f"{metric} hard_max {hard_max} exceeds {MAX_WASM_BROTLI_BYTES} B ceiling")
        _site_tolerance(rule.get("max_regression_pct"))
    return rules, metrics


def measure_site(site, baseline):
    """Reproduce first-load accounting in tests/wasm_budget_2d/verify.py."""
    site_dir = safe_existing_dir(site, what="site")
    rules, metrics = _load_site_metrics(baseline)
    import brotli
    found = _scan_site_wasm(site_dir)
    if found != EXPECTED_SITE_WASM:
        raise ValueError(f"unexpected WASM inventory difference: {sorted(EXPECTED_SITE_WASM ^ found)}")
    baseline_hash = sha(rules)
    report = {
        "baseline_sha256": baseline_hash,
        "brotli": brotli.__version__,
        "quality": 11,
        "lgwin": 22,
        "scope_honesty": {
            "offline_compression_only": True,
            "target_hardware_verified": False,
            "physical_mobile_verified": False,
            "physical_wechat_verified": False,
            "extrapolated": False,
        },
        "tiers": {},
    }
    ok = True
    digest_tiers = {}
    for tier, target in (("tier_a", "aot"), ("tier_b", "nvprog")):
        stem = "nova_budget_2d_" + target
        names = [stem + ".wasm", stem + ".js", "host_runtime.js", "host.html"]
        if tier == "tier_b":
            names.append("A.nvprog")
        files = []
        for name in names:
            child = safe_child_file(site_dir, name, what=f"site file {name}")
            raw = read_safe_file(child, what=f"site file {name}")
            if not raw or (name.endswith(".wasm") and not raw.startswith(b"\0asm\1\0\0\0")):
                raise ValueError(f"missing data or invalid WASM header in {name}")
            compressed = brotli.compress(raw, quality=11, lgwin=22)
            if brotli.decompress(compressed) != raw:
                raise ValueError(f"Brotli round-trip mismatch in {name}")
            size = len(compressed)
            files.append(dict(name=name, br_bytes=size, first_screen=True, sha256=sha(raw)))
        totals = package.analyze(dict(required_wasm=[names[0]], files=files))
        ok &= flag(totals["passed"])
        results = {}
        for key, value in (("wasm", totals["wasm_bytes"]), ("first_load", totals["first_bytes"])):
            metric = f"{tier}_{key}_brotli_bytes"
            rule = metrics[metric]
            # Compression is offline. This comparison makes no device performance claims.
            attrs = dict(device="offline", workload="wasm_budget_2d", tier=tier, metric=metric, unit="B")
            tolerance = _site_tolerance(rule["max_regression_pct"])
            comparison = compare.analyze_values(
                attrs,
                Fraction(count(rule["baseline"])),
                Fraction(value),
                Fraction(count(rule["hard_max"])),
                tolerance,
            )
            results[key] = dict(value=value, rule=rule, **comparison)
            ok &= comparison["passed"]
        report["tiers"][tier] = dict(first_load_files=files, comparisons=results)
        digest_tiers[tier] = {
            "files": [{"name": f["name"], "br_bytes": f["br_bytes"], "sha256": f["sha256"]} for f in files],
            "comparisons": {k: v["comparison_sha256"] for k, v in results.items()},
        }
    report["site_sha256"] = canonical_sha256({
        "baseline_sha256": baseline_hash,
        "quality": 11,
        "lgwin": 22,
        "tiers": digest_tiers,
    })
    return dict(report, passed=ok)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=[*ANALYZERS, "site"])
    parser.add_argument("input", type=str, help="sample JSON or the budget harness site directory")
    parser.add_argument("--baseline", type=str, default=None, help="ci/perf_baseline.json, required for site")
    args = parser.parse_args(argv)
    try:
        if args.kind == "site":
            if args.baseline is None:
                parser.error("site requires --baseline")
            result = measure_site(args.input, args.baseline)
        else:
            if args.baseline is not None:
                parser.error("--baseline applies only to site")
            raw = read_safe_file(args.input, max_bytes=MAX_JSON_BYTES, what="input")
            data = decode(raw)
            if type(data) is not dict:
                raise ValueError("expected a JSON object")
            reject_dishonest_fields(data, context=args.kind)
            result = ANALYZERS[args.kind](data)
            if type(result) is not dict:
                raise ValueError("analyzer must return an object")
            result["input_sha256"] = sha(raw)
        passed = flag(result.get("passed"))
        output = dict(scope="offline_diagnostic", analysis=args.kind, result=result)
        print(json.dumps(output, allow_nan=False, indent=2, sort_keys=True))
        return 0 if passed else 1
    except (OSError, ImportError, ValueError, KeyError, ArithmeticError, TypeError, RecursionError) as exc:
        print(f"{args.kind}: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
