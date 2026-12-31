"""RFUI-03. Recompute QPC distributions and process resource samples offline."""
import argparse
from hashlib import sha256
from pathlib import Path

from oracle import number, records, require, same, save


ORDER = ("p1-legacy", "p1-candidate", "p2-candidate", "p2-legacy",
         "p3-legacy", "p3-candidate", "steady-legacy", "steady-candidate")
HZ = 60
PROFILES = {"trial": ((1, 2), (0, 3)), "full": ((30, 120), (0, 1800))}
MEMORY = ("workingSet", "private", "peakWorkingSet", "peakCommit")


def distribution(samples, frequency):
    """Rank integer QPC ticks first. Convert to microseconds only after selecting exact nearest ranks."""
    if not samples:
        return None
    ordered = sorted(samples)
    ranks = (("p50", 50), ("p95", 95), ("p99", 99), ("max", 100))
    ticks = {label: ordered[(len(ordered) * rank - 1) // 100] for label, rank in ranks}
    return {"samples": len(ordered), "ticks": ticks,
            "us": {k: round(v * 1_000_000 / frequency, 6) for k, v in ticks.items()}}


def memory(values, previous, where):
    require(type(values) is list and len(values) == len(MEMORY), f"{where}: expected four byte counters")
    sample = {key: number(value, f"{where}.{key}", 1) for key, value in zip(MEMORY, values)}
    require(sample["peakWorkingSet"] >= sample["workingSet"], f"{where}: invalid peak working set")
    for key in ("peakWorkingSet", "peakCommit"):
        require(not previous or sample[key] >= previous[key], f"{where}: {key} decreased")
    return sample


def take(rows, path, kind, fields, label):
    line, row = next(rows, (None, None))
    where = f"{path.name}:{line} {label}"
    require(type(row) is dict and row.get("kind") == kind, f"{where}: missing or out-of-order {kind}")
    require(row.keys() == set(fields.split()) | {"kind"}, f"{where}: wrong fields")
    return row, where


def timing(steps, base, limit, frequency, label):
    late_begin = late_end = 0
    phases = {"layout": [], "dispatch": [], "combined": []}
    for i, (begin, layout, end) in enumerate(steps):
        elapsed = (begin - base) * HZ
        require(elapsed >= i * frequency, f"{label} step {i} started too early")
        require(end <= limit, f"{label} step {i} exceeded phase bounds")
        deadline = (i + 1) * frequency
        late_begin += elapsed > deadline
        late_end += (end - base) * HZ > deadline
        phases["layout"].append(layout - begin)
        phases["dispatch"].append(end - layout)
        phases["combined"].append(end - begin)
    # A late start implies a late finish. Count that step just once.
    return {"samples": len(steps), "lateBegin": late_begin, "lateEnd": late_end, "overdueSteps": late_end,
            "durations": {k: distribution(v, frequency) for k, v in phases.items()}}


def measure(path, side, steady, profile=None):
    checksum = sha256()
    rows = records(path, checksum)
    start, where = take(rows, path, "start", "backend warmup sample hz freq start open first before ready", "header")
    same(start["backend"], side, where)
    same(start["hz"], HZ, where)
    warmup = number(start["warmup"], where + ".warmup")
    duration = number(start["sample"], where + ".sample", 1)
    mode = next((name for name, spec in PROFILES.items() if spec[int(steady)] == (warmup, duration)), None)
    require(mode and (profile is None or mode == profile), f"{where}: mixed or invalid profile")
    frequency = number(start["freq"], where + ".freq", 1)
    require(frequency <= 10_000_000_000, f"{where}: frequency exceeds driver range")
    origin, opened, first = (number(start[key], where + "." + key, 1) for key in ("start", "open", "first"))
    require(origin <= opened <= first, f"{where}: startup order")
    before = memory(start["before"], None, where + ".before")
    ready = memory(start["ready"], before, where + ".ready")
    previous = ready
    last = first
    steps = []
    curve = []
    for second in range(1, warmup + duration + 1):
        for _ in range(HZ):
            i = len(steps)
            step, where = take(rows, path, "step", "i width x y action begin layout end", f"step {i}")
            wanted = (i, 80 if i % 2 else 120, 760, 270, 0 if i % 2 else 1017)
            actual = tuple(step[key] for key in ("i", "width", "x", "y", "action"))
            require(actual == wanted and all(type(v) is int for v in actual),
                    f"{where}: expected {wanted}, got {actual}")
            begin, layout, end = (number(step[key], where + "." + key, 1) for key in ("begin", "layout", "end"))
            require(last <= begin <= layout <= end, f"{where}: QPC order")
            steps.append((begin, layout, end))
            last = end
        point, where = take(rows, path, "memory", "second tick values", f"second {second}")
        same(point["second"], second, where)
        tick = number(point["tick"], where + ".tick", 1)
        require(tick >= last, f"{where}: memory sample before last step")
        previous = memory(point["values"], previous, where)
        curve.append([second, tick, *point["values"]])
        last = tick


    stop, where = take(rows, path, "stop", "warm measure finish closed after", "footer")
    require(next(rows, None) is None, f"{where}: records after stop")
    warm, measure_start, finish, closed = (number(stop[k], where + "." + k, 1)
                                           for k in ("warm", "measure", "finish", "closed"))
    require(first <= warm <= measure_start <= finish <= closed and last <= finish, f"{where}: footer order")
    require(measure_start - warm >= warmup * frequency and finish - measure_start >= duration * frequency,
            f"{where}: short warmup or measurement")
    require(not warmup or curve[warmup - 1][1] <= measure_start, f"{where}: warmup memory outside warmup")
    after = memory(stop["after"], previous, where + ".after")
    warm_stats = timing(steps[:warmup * HZ], warm, measure_start, frequency, path.name + " warmup")
    sample_stats = timing(steps[warmup * HZ:], measure_start, finish, frequency, path.name + " sample")
    sample_stats["missing"] = duration * HZ - sample_stats["samples"]
    periods = {"open": opened - origin, "firstLayout": first - opened,
               "startToFirstLayout": first - origin, "finishToClosed": closed - finish}
    # Process peaks span the entire process. The sampled peaks below exclude warmup.
    values = {"before": before, "ready": ready, "afterClose": after,
              "sampledMax": {name: max(r[i + 2] for r in curve[warmup:]) for i, name in enumerate(MEMORY[:2])},
              "closedMinusBefore": {k: after[k] - before[k] for k in MEMORY[:2]},
              "closedMinusLastSample": {k: after[k] - previous[k] for k in MEMORY[:2]},
              "columns": ["second", "tick", *MEMORY], "curve": curve}
    return {"backend": side, "profile": mode, "sha256": checksum.hexdigest(), "qpcFrequency": frequency,
            "start": origin, "closed": closed, "warmupSeconds": warmup, "sampleSeconds": duration,
            "actualWarmupTicks": measure_start - warm, "actualSampleTicks": finish - measure_start,
            "onceTicks": periods, "onceUs": {k: round(v * 1_000_000 / frequency, 6) for k, v in periods.items()},
            "warmup": warm_stats, "sample": sample_stats, "memoryBytes": values}


def analyze(root):
    root = Path(root)
    same(sorted(p.stem for p in root.glob("*.jsonl")), sorted(ORDER), "CPU run inventory")
    profile = None
    frequency = None
    previous = 0
    runs = {}
    for name in ORDER:
        group, side = name.split("-")
        data = measure(root / (name + ".jsonl"), side, group == "steady", profile)
        require(data["start"] >= previous, f"{name}: overlapping or reordered runs")
        require(frequency is None or data["qpcFrequency"] == frequency, f"{name}: changed QPC frequency")
        previous, frequency, profile = data["closed"], data["qpcFrequency"], data["profile"]
        runs[name] = data
    return {"task": "RFUI-03-ORACLE", "passed": True, "trial": profile == "trial", "profile": profile,
            "order": list(ORDER), "hz": HZ, "runs": runs, "percentiles": "Nearest rank of elapsed QPC ticks.",
            "workloadComparable": False, "winner": None, "budget": None,
            "limits": ["Windows CPU wall intervals only. No device presentation, OS input or download measurement.",
                       "RmlUi DOM and event queue differ from native control updates and direct dispatch.",
                       "Process memory includes runtime and driver overhead. No approved limit for this comparison."]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    save(args.out, analyze, args.root)
