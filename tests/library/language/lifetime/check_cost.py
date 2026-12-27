"""Validate LBLANG-03 V04 samples and summarize independent runs, without a VM.

Use --input <work>/cost --output <work>/report.json --source capture.
Synthetic inputs use the same matrix with fewer samples. The runner owns the
executable identity and the host, callback, sentinel and lifetime assertions.
"""

import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import sys


LANES = ("native", "managed")
ROUNDS = range(1, 4)
SIZES = (0, 1, 2, 256)
GROUP_HEADER = (
    "mode,pairs,frequency,warmup,samples,calls,crossings,records,payloadBytes,allocatedBytes,gc0,gc1,gc2"
)
SAMPLE_HEADER = "mode,pairs,index,ticks,calls,required,written,verifiedBytes"
STATS = {"p50": 50, "p95": 95, "p99": 99, "max": 100}
MAX_TICK = (1 << 63) - 1
SHA256 = re.compile("[0-9a-f]{64}")


def require(valid, message):
    if not valid:
        raise ValueError(message)


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON field {key}")
        result[key] = value
    return result


def integer(value, low=0, high=MAX_TICK):
    return type(value) is int and low <= value <= high


def number(text, field):
    if not (1 <= len(text) <= 19 and text.isascii() and text.isdecimal() and int(text) <= MAX_TICK):
        raise ValueError(f"{field} must be a non-negative 64-bit counter")
    return int(text)


def validate_loads(rows):
    """Keep each cold start, deliberate rejection, retry and final load separate."""
    keys = {"round", "attempt", "name", "status", "stage", "detail", "empty", "ticks", "frequency"}
    require(type(rows) is list and len(rows) == 4 * len(ROUNDS), "expected four HLOADs per round")
    for i, row in enumerate(rows):
        where = f"HLOAD #{i + 1}"
        require(type(row) is dict and row.keys() == keys, f"{where}: wrong fields")
        require(all(integer(row[k]) for k in keys - {"name", "detail"}), f"{where}: expected integer counters")
        require(integer(row["detail"], -(1 << 31), (1 << 31) - 1), f"{where}: bad int32 detail")
        attempt = i % 4 + 1
        require((row["round"], row["attempt"]) == (i // 4 + 1, attempt), f"{where}: load order")
        fail = attempt == 2
        expected = ("MissingEntry", 10, 7, 1) if fail else ("Enter", 0, 0, 0)
        observed = tuple(row[k] for k in ("name", "status", "stage", "empty"))
        require(observed == expected and (row["detail"] != 0) == fail, f"{where}: load result")
        require(row["frequency"] == rows[0]["frequency"] > 0, f"{where}: QPC frequency")
        row["ns"] = row["ticks"] * 1_000_000_000 / row["frequency"]


def manifest(root, source):
    path = root / "capture.json"
    raw = path.read_bytes()
    doc = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_keys)
    keys = {"schema", "source", "buildId", "runtime", "rounds", "warmup", "samples",
            "files", "nativeAllocationScope", "loads"}
    require(type(doc) is dict and doc.keys() == keys, "capture.json: wrong fields")
    require(doc["schema"] == "nova-lifetime-1" and doc["source"] == source, "schema or source mismatch")
    require(isinstance(doc["buildId"], str) and SHA256.fullmatch(doc["buildId"]), "invalid buildId")
    require(isinstance(doc["runtime"], str) and re.fullmatch(r"10\.[0-9]+\.[0-9]+", doc["runtime"]),
            "expected CoreCLR 10 runtime version")
    require(integer(doc["rounds"], 3, 3), "expected three independent rounds")
    if source == "capture":
        require(integer(doc["samples"], 10000, 10000) and integer(doc["warmup"], 2000, 2000),
                "capture requires 2000 warmups and 10000 samples per group")
    else:
        require(integer(doc["samples"], 1, 9999) and integer(doc["warmup"], 0, 2000),
                "synthetic requires a reduced sample count")
    scope = doc["nativeAllocationScope"]
    require(scope is None or (isinstance(scope, str) and re.fullmatch(r"[!-~]+", scope) and scope != "NA"),
            "nativeAllocationScope must be null or a named scope")
    expected = {f"{lane}-{n}/{file}.csv" for lane in LANES for n in ROUNDS for file in ("samples", "groups")}
    files = doc["files"]
    require(type(files) is dict and files.keys() == expected, "expected exactly twelve CSV digests")
    require(all(isinstance(v, str) and SHA256.fullmatch(v) for v in files.values()), "invalid CSV SHA-256")
    require({p.relative_to(root).as_posix() for p in root.rglob("*.csv")} == expected, "CSV inventory mismatch")
    validate_loads(doc["loads"])
    return doc, hashlib.sha256(raw).hexdigest()


def lines(root, doc, name, header):
    # Parse exactly the bytes hashed. These columns never contain quotes or embedded delimiters.
    path = root / name
    require(path.resolve() == path, f"{name}: indirect file")
    raw = path.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == doc["files"][name], f"{name}: SHA-256 mismatch")
    text = raw.decode("ascii").replace("\r\n", "\n")
    require("\r" not in text, f"{name}: invalid line ending")
    stream = io.StringIO(text)
    require(stream.readline().removesuffix("\n") == header, f"{name}: header mismatch")
    return stream


def sample_group(stream, mode, pairs, count, where):
    calls = 0 if mode == "clock" else max(pairs, 1) if mode == "scalar" else 1
    size = pairs * 8
    totals = [0, 0, 0, 0]
    ticks = []
    for index in range(count):
        row = stream.readline().removesuffix("\n").split(",")
        if len(row) != 8 or row[:3] != [mode, str(pairs), str(index)]:
            raise ValueError(f"{where} sample {index}: missing, misordered or malformed")
        try:
            ticks.append(number(row[3], "ticks"))
            actual = (number(row[4], "calls"), number(row[5], "required"),
                      number(row[6], "written"), number(row[7], "verifiedBytes"))
        except ValueError as error:
            raise ValueError(f"{where} sample {index}: {error}") from error
        if actual != (calls, size, pairs, size):
            raise ValueError(f"{where} sample {index}: calls/required/written/verifiedBytes {actual}")
        for i, value in enumerate(actual):
            totals[i] += value
    ticks.sort()
    # Nearest rank, as in tests/industrial_budget/common.py. Preserve timer quantization.
    stats = {key: ticks[(percent * count - 1) // 100] for key, percent in STATS.items()}
    return totals, stats, ticks.count(0)


def read_run(root, doc, lane, n):
    folder = f"{lane}-{n}"
    group_file = lines(root, doc, f"{folder}/groups.csv", GROUP_HEADER)
    samples = lines(root, doc, f"{folder}/samples.csv", SAMPLE_HEADER)
    modes = ("scalar", "batch") if n % 2 else ("batch", "scalar")
    order = [("clock", 0)] + [(mode, pairs) for pairs in SIZES for mode in modes]
    columns = GROUP_HEADER.split(",")
    result = []
    for mode, pairs in order:
        where = f"{folder} {mode}/{pairs}"
        row = group_file.readline().removesuffix("\n").split(",")
        require(len(row) == len(columns) and row[:2] == [mode, str(pairs)], f"{where}: group order or width")
        group = {"lane": lane, "round": n, "mode": mode, "pairs": pairs}
        for key, value in zip(columns[2:], row[2:]):
            missing = lane == "native" and (key.startswith("gc") or
                                           (key == "allocatedBytes" and doc["nativeAllocationScope"] is None))
            if missing:
                require(value == "NA", f"{where}: {key} outside observation scope, expected NA")
                group[key] = None
            else:
                group[key] = number(value, f"{where} {key}")
        frequency = group["frequency"]
        require(frequency > 0 and (not result or result[0]["frequency"] == frequency),
                f"{where}: invalid or changed timer frequency")
        require(group["samples"] == doc["samples"] and group["warmup"] == doc["warmup"],
                f"{where}: unexpected warmup or sample count")
        totals, ticks, zeros = sample_group(samples, mode, pairs, group["samples"], where)
        calls, required, records, payload = totals
        for key, value in (("calls", calls), ("records", records), ("payloadBytes", payload),
                           ("crossings", calls if lane == "managed" else 0)):
            require(group[key] == value, f"{where}: {key} mismatch, got {group[key]}, expected {value}")
        group.update(requiredBytes=required, rawTick=ticks, zeroTicks=zeros,
                     tickNs=1_000_000_000 / frequency,
                     ns={k: v * 1_000_000_000 / frequency for k, v in ticks.items()})
        if mode != "clock":
            clock = result[0]["rawTick"]
            group["nearClock"] = {k: v <= max(1, clock[k]) for k, v in ticks.items()}
        result.append(group)
    require(not group_file.readline() and not samples.readline(), f"{folder}: trailing groups or samples")
    return result


def compare(a, b):
    """Compare distributions from the same round, never unrelated individual samples."""
    delta, relative = {}, {}
    for stat in STATS:
        base = a["rawTick"][stat] * b["frequency"]
        other = b["rawTick"][stat] * a["frequency"]
        delta[stat] = (other - base) * 1_000_000_000 / (a["frequency"] * b["frequency"])
        relative[stat] = (other - base) * 100 / base if base else None
    return {"round": a["round"], "pairs": a["pairs"], "baseline": a["lane"] + "/" + a["mode"],
            "other": b["lane"] + "/" + b["mode"], "deltaNs": delta, "changePercent": relative,
            "nearClock": {k: a["nearClock"][k] or b["nearClock"][k] for k in STATS}}


def report(root, source):
    doc, digest = manifest(root, source)
    groups = [group for n in ROUNDS for lane in LANES for group in read_run(root, doc, lane, n)]
    for lane in LANES:
        frequencies = {g["frequency"] for g in groups if g["lane"] == lane}
        require(len(frequencies) == 1, f"{lane}: timer frequency changed between rounds")
        if lane == "native":
            require(doc["loads"][0]["frequency"] in frequencies, "host and native QPC frequency mismatch")
    index = {(g["round"], g["lane"], g["mode"], g["pairs"]): g for g in groups}
    comparisons = []
    for n in ROUNDS:
        for size in SIZES:
            for mode in ("scalar", "batch"):
                comparisons.append(compare(index[n, "native", mode, size], index[n, "managed", mode, size]))
            for lane in LANES:
                comparisons.append(compare(index[n, lane, "scalar", size], index[n, lane, "batch", size]))
    return {
        **doc, "schema": "nova-lifetime-report-1", "manifestSha256": digest,
        "groups": groups, "comparisons": comparisons,
        "units": {
            "rawTick": "integer timer ticks per logical batch, nearest rank, no clock subtraction",
            "frequency": "ticks/s", "tickNs": "ns/tick", "ns": "ns per logical batch or per HLOAD",
            "nearClock": "at most one tick or the matching clock percentile on either side; avoid ranking",
            "loads": "separate QPC samples in order: cold, missing entry, retry, final observation",
            "payloadBytes": "total verified output bytes; excludes other copies and unused capacity",
            "allocatedBytes": "group delta; managed current thread only, native per nativeAllocationScope",
            "gc": "managed collection count delta by generation, not pause time",
            "crossings": "synchronous managed-to-native Batch calls only",
            "null": "unmeasured counter or undefined percentage for a zero baseline",
            "changePercent": "100 * (other - baseline) / baseline for corresponding percentiles",
        },
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--source", choices=("capture", "synthetic"), required=True)
    args = parser.parse_args()
    try:
        data = report(args.input.resolve(), args.source)
        encoded = json.dumps(data, ensure_ascii=True, indent=2, allow_nan=False) + "\n"
        with args.output.open("x", encoding="utf-8") as stream:
            stream.write(encoded)
    except (OSError, ValueError, RecursionError) as error:
        print(f"check_cost rejected: {error}", file=sys.stderr)
        return 1
    print(f"source={args.source} groups={len(data['groups'])} samples={data['samples']} "
          f"loads={len(data['loads'])} report={args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
