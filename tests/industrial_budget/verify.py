"""Offline diagnostics only. Never changes the project's performance gate."""
import argparse
import hashlib
import json
from pathlib import Path
import sys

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
from common import count, number

ANALYZERS = {m.__name__: m.analyze for m in (
    package, startup, resident, domains, present, cpu, batches, latency, compare, identity
)}


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate key {key!r}")
        result[key] = value
    return result


def decode(raw):
    def reject(token):
        raise ValueError(f"invalid JSON number {token}")
    return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique_object,
                      parse_constant=reject)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def measure_site(site, baseline):
    """Reproduce first-load accounting in tests/wasm_budget_2d/verify.py."""
    import brotli
    rules = baseline.read_bytes()
    metrics = decode(rules)["suites"]["wasm_budget_2d"]["metrics"]
    expected = {"nova_budget_2d_aot.wasm", "nova_budget_2d_nvprog.wasm"}
    found = {p.relative_to(site).as_posix() for p in site.rglob("*") if p.suffix.lower() == ".wasm"}
    if found != expected:
        raise ValueError(f"unexpected WASM inventory difference: {sorted(expected ^ found)}")
    report = {"baseline_sha256": sha(rules), "brotli": brotli.__version__,
              "quality": 11, "lgwin": 22, "tiers": {}}
    ok = True
    for tier, target in (("tier_a", "aot"), ("tier_b", "nvprog")):
        stem = "nova_budget_2d_" + target
        names = [stem + ".wasm", stem + ".js", "host_runtime.js", "host.html"]
        if tier == "tier_b":
            names.append("A.nvprog")
        files = []
        for name in names:
            raw = (site / name).read_bytes()
            if not raw or (name.endswith(".wasm") and not raw.startswith(b"\0asm\1\0\0\0")):
                raise ValueError(f"missing data or invalid WASM header in {name}")
            size = len(brotli.compress(raw, quality=11, lgwin=22))
            files.append(dict(name=name, br_bytes=size, first_screen=True, sha256=sha(raw)))
        totals = package.analyze(dict(required_wasm=[names[0]], files=files))
        results = {}
        for key, value in (("wasm", totals["wasm_bytes"]), ("first_load", totals["first_bytes"])):
            metric = f"{tier}_{key}_brotli_bytes"
            rule = metrics[metric]
            if rule["unit"] != "B" or rule["direction"] != "lower_is_better":
                raise ValueError(f"unexpected metric definition for {metric}")
            # Compression is offline. This comparison makes no device performance claims.
            attrs = dict(device="offline", workload="wasm_budget_2d", tier=tier, metric=metric, unit="B")
            args = dict(baseline=dict(attrs, value=count(rule["baseline"])),
                        current=dict(attrs, value=value), limit=count(rule["hard_max"]),
                        tolerance=number(rule["max_regression_pct"]) / 100)
            results[key] = dict(value=value, rule=rule, **compare.analyze(args))
            ok &= results[key]["passed"]
        report["tiers"][tier] = dict(first_load_files=files, comparisons=results)
    return dict(report, passed=ok)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=[*ANALYZERS, "site"])
    parser.add_argument("input", type=Path, help="sample JSON or the budget harness site directory")
    parser.add_argument("--baseline", type=Path, help="ci/perf_baseline.json, required for site")
    args = parser.parse_args(argv)
    try:
        if args.kind == "site":
            if not args.baseline:
                parser.error("site requires --baseline")
            result = measure_site(args.input, args.baseline)
        else:
            if args.baseline:
                parser.error("--baseline applies only to site")
            raw = args.input.read_bytes()
            data = decode(raw)
            if not isinstance(data, dict):
                raise ValueError("expected a JSON object")
            result = ANALYZERS[args.kind](data)
            result["input_sha256"] = sha(raw)
        output = dict(scope="offline_diagnostic", analysis=args.kind, result=result)
        print(json.dumps(output, allow_nan=False, indent=2))
        return 0 if result["passed"] else 1
    except (OSError, ImportError, ValueError, KeyError, ArithmeticError, TypeError) as exc:
        print(f"{args.kind}: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
