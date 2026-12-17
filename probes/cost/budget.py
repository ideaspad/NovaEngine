"""Read-only COST replay. Exit 1 for a missed desktop target, 2 for bad input."""
import argparse
import hashlib
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def judge(key, wasm, rounds):
    require(type(wasm) is int and wasm > 0, "invalid WASM size")
    names = [f"{key}-cold-{i:02d}" for i in range(1, 21)]
    require([row["name"] for row in rounds] == names, "expected 20 distinct rounds")
    misses = []
    for row in rounds:
        ms = row["ms"]
        require("error" not in row and type(ms) in (int, float) and math.isfinite(ms)
                and ms > 0, "invalid process timing " + row["name"])
        if ms >= 1500:
            misses.append(row["name"])
    return dict(wasmBytes=wasm, wasmPass=wasm <= 1200000, processUnder1500=20-len(misses),
                processMisses=misses, processPass=not misses)


def read(path):
    return json.loads(path.read_bytes())


def replay(cost, joined):
    import brotli
    summary = read(cost / "summary.json")
    seal = (joined / "seal.json").read_bytes()
    require(summary["seal"] == hashlib.sha256(seal).hexdigest(), "seal mismatch")
    require(summary["physicalWechat"] == "unverified", "expected desktop data")
    files = json.loads(seal)["files"]
    table = read(cost / "packages.json")["table"]
    result = {}
    for key in ("C11", "C41"):
        record = summary["variants"][key]
        name = key + ".wasm"
        packed = (joined / "compressed" / (name + ".br")).read_bytes()
        try:
            payload = brotli.decompress(packed)
        except brotli.error as exc:
            raise ValueError("bad Brotli data " + key) from exc
        require(hashlib.sha256(payload).hexdigest() == files[name], "unsealed WASM " + key)
        require(table[key]["wasm"] == len(packed), "size mismatch " + key)
        metric = judge(key, len(packed), record["rounds"])
        for row in record["rounds"]:
            folder = cost / row["name"]
            require(read(folder / "plan.json") == {"key": key}, "plan mismatch")
            raw = read(folder / "raw.json")
            data = raw["result"]
            require(not raw.get("failure") and data["instances"] == 1 and not data["errors"]
                    and data["leaks"] == 0, "failed session " + row["name"])
            require([f for f in raw["initialRequests"] if f.endswith(".wasm")] == [name],
                    "unexpected WASM request " + row["name"])
            require(raw["processToFeedbackMs"] == row["ms"] and
                    row["withinReference"] is (row["ms"] < 1500), "timing mismatch " + row["name"])
        require(record["cold"]["completed"] == 20 and
                record["cold"]["under1500"] == metric["processUnder1500"], "summary mismatch")
        result[key] = metric
    return dict(chromeColdSamples="complete", variants=result,
                desktopSizeAndCold="pass" if all(m["wasmPass"] and m["processPass"]
                                                for m in result.values()) else "fail",
                physicalWechat="unverified", gameResidentBytes=None, combinedBudget="blocked")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cost", type=Path, required=True)
    parser.add_argument("--joined", type=Path, required=True)
    args = parser.parse_args()
    try:
        report = replay(args.cost, args.joined)
    except (OSError, KeyError, TypeError, ValueError, ImportError, ArithmeticError) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2))
    raise SystemExit(int(report["desktopSizeAndCold"] == "fail"))
