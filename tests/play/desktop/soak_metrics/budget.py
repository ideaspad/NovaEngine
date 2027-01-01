"""Offline, threshold-free measurements for one timed Windows soak run."""
from bisect import bisect_left, bisect_right
import csv
from datetime import datetime
from io import StringIO
import math
from pathlib import Path
import sys

DESKTOP = Path(__file__).resolve().parents[1]
for directory in ("runtime_counters", "display_timing", "soak_resources", "output_timing"):
    sys.path.insert(0, str(DESKTOP / directory))

import collect
import display_timing
import output_timing
import resources
from collect import parse, pin, require

SECOND = 1_000_000_000


def ns(value):
    require(type(value) in (int, float) and math.isfinite(value) and value >= 0, "invalid time")
    return round(value * SECOND)


def windows(start, warmup, duration, foreground):
    begin = ns(start) + ns(warmup)
    end = begin + ns(duration)
    require(begin < end, "empty measurement")
    active = []
    previous = -1
    for item in foreground:
        a, b = ns(item["start"]), ns(item["end"])
        require(previous <= a < b, "overlapping or unordered foreground")
        previous = b
        a, b = max(begin, a), min(end, b)
        if a < b:
            if active and active[-1][1] == a:
                active[-1][1] = b
            else:
                active.append([a, b])
    return [begin, end], active


def span(ranges):
    return sum(b - a for a, b in ranges)


def select(rows, ranges, *, frames=False):
    """Rows are (beginNs, endNs, uninterrupted group, payload). No interpolation."""
    stamps = [r[0] for r in rows]
    selected, pairs, edges, breaks = [], [], [], []
    for a, b in ranges:
        items = [r for r in rows[bisect_left(stamps, a):bisect_right(stamps, b)] if r[1] <= b]
        if not items:
            edges.append(b - a)
            continue
        edges.extend((items[0][0] - a, b - items[-1][0]))
        selected.extend(r[3] for r in items)
        for x, y in zip(items, items[1:]):
            if x[2] == y[2]:
                pairs.append((y[0] - x[0], x[3], y[3]))
            else:
                breaks.append(y[0] - x[0])
    gaps = [p[0] for p in pairs]
    stats = display_timing.distribution(gaps) or dict(
        intervals=0, p50Ms=None, p95Ms=None, p99Ms=None, maxMs=None, over16_67ms=0, over33_33ms=0)
    total = span(ranges)
    stats.update(samples=len(selected), excludedPairs=max(0, len(selected) - 1 - len(pairs)),
                 observedMs=sum(gaps) / 1e6, uncoveredMs=(total - sum(gaps)) / 1e6,
                 edgeMs=sum(edges) / 1e6, breakMs=sum(breaks) / 1e6,
                 maxUncoveredMs=max(edges + breaks, default=0) / 1e6)
    if frames:
        stats.update(fps=len(selected) * SECOND / total if total else None,
                     observedFps=len(gaps) * SECOND / sum(gaps) if gaps else None,
                     over50ms=sum(t > 50_000_000 for t in gaps),
                     over100ms=sum(t > 100_000_000 for t in gaps))
        for key in ("over16_67ms", "over33_33ms", "over50ms", "over100ms"):
            stats[key + "Fraction"] = stats[key] / len(gaps) if gaps else None
    return stats, selected, pairs


def present(path, trace, frequency, screen):
    pm = screen["presentMon"]
    if pm is None:
        return None, None
    raw = path.read_bytes()
    require(display_timing.digest(raw) == screen["files"]["present.csv"], "changed present CSV")
    calls = []
    # The display report verifies the visible path for the recorded player profile.
    displays = [] if pm["osDisplay"] is not None and pm["unknown"] == 0 else None
    close = ns(trace["closeTime"])
    drops = missing = 0
    with StringIO(raw.decode("utf-8-sig")) as stream:
        for row in csv.DictReader(stream):
            t = int(row["QPCTime"]) * SECOND // frequency
            if t >= close:
                continue
            dropped = row["Dropped"] == "1"
            stamp = display_timing.display_stamp(row, t)
            unknown = not dropped and stamp is None
            drops += dropped
            missing += unknown
            calls.append((t, t, 0, (dropped, unknown)))
            if displays is not None and stamp is not None:
                displays.append((stamp, stamp, 0, None))
    require(len(calls) == pm["rows"] and drops == pm["dropped"] and missing == pm["unknown"],
            "inconsistent presentation counts")
    if displays is not None:
        require(len(displays) == pm["osDisplay"]["intervals"] + 1
                and all(a[0] < b[0] for a, b in zip(displays, displays[1:])), "inconsistent display sequence")
    return calls, displays


def counters(rows, ranges, kind):
    stats, data, pairs = select(rows, ranges)

    def delta(key):
        return sum(b[key] - a[key] for _, a, b in pairs) if pairs else None

    if kind == "runtime":
        prefix = "dotnet.gc."
        tag = "/gc.heap.generation="
        gens = ("gen0", "gen1", "gen2")
        pause = prefix + "pause.time"
        heaps = [sum(d[prefix + "last_collection.heap.size" + tag + g] for g in gens + ("loh", "poh"))
                 for d in data]
        stats.update(allocatedBytes=delta(prefix + "heap.total_allocated"),
                     pauseMs=delta(pause) * 1000 if pairs else None,
                     maxIntervalPauseMs=max(((b[pause]-a[pause])*1000 for _, a, b in pairs), default=None),
                     collections={g: delta(prefix + "collections" + tag + g) for g in gens},
                     maxObservedLastGcHeapBytes=max(heaps, default=None),
                     maxObservedLastGcCommitBytes=max((d[prefix + "last_collection.memory.committed_size"]
                                                       for d in data), default=None))
        return stats
    if kind == "process":
        keys = ("workingSetBytes", "privateBytes", "handles", "threads", "gdi", "user")
        stats["cpuNs"] = (delta("kernel100ns") + delta("user100ns")) * 100 if pairs else None
    else:
        keys = ("temperatureC", "powerW", "graphicsMHz", "memoryMHz", "utilizationPercent", "fanPercent",
                "hwThermalUs", "swThermalUs", "powerCapUs")
        for key in ("hwThermal", "swThermal", "powerCap", "idle"):
            stats[key] = dict(active=sum(d.get(key) is True for d in data),
                              missing=sum(d.get(key) is None for d in data))
    for key in keys:
        if not data:
            stats[key] = None
            continue
        reading = resources.stats(data, key)
        # A change during a pause must not count as foreground drift.
        valid = pairs and all(a.get(key) is not None and b.get(key) is not None for _, a, b in pairs)
        reading["delta"] = delta(key) if valid else None
        if key.endswith("Us") and valid and any(a[key] > b[key] for _, a, b in pairs):
            reading.update(delta=None, counterReset=True)
        stats[key] = reading
    return stats


def measurements(ranges, calls, displays, output, process, gpu, failed, runtime):
    result = dict(durationMs=span(ranges) / 1e6)
    for key, rows in (("presentCall", calls), ("osDisplay", displays), ("output", output)):
        if rows is None:
            result[key] = None
            continue
        stats, data, _ = select(rows, ranges, frames=True)
        if key == "presentCall":
            stats.update(dropped=sum(d for d, u in data), unknown=sum(u for d, u in data))
        result[key] = stats
    for key, rows in (("process", process), ("gpu", gpu), ("runtime", runtime)):
        result[key] = counters(rows, ranges, key)
    result["gpu"]["failedQueries"] = sum(any(a <= t <= e <= b for a, b in ranges) for t, e in failed)
    return result


def analyze(out, start, warmup, duration, foreground, *, visible=None):
    """Recompute one recording. Times and foreground boundaries are monotonic seconds."""
    out = Path(out)
    wall, active = windows(start, warmup, duration, foreground)
    capture = out / "play/capture.json"
    trace = parse(capture)
    profile = trace["profile"]
    display, runtime, resource, output = (out / k for k in ("display", "runtime", "resources", "output"))
    pins = {name: pin(out / name) for name in ("play/capture.json", "play/health.json", "display/report.json",
                                              "runtime/report.json", "resources/report.json")}
    screen = display_timing.report(display, capture, profile=profile, visible=visible)
    require(screen == parse(display / "report.json"), "changed display evidence")
    require((visible is not None) == ("visible" in screen), "unexpected visibility evidence")
    if visible is not None and profile == "preview":
        binding = screen["visible"]
        pixels = binding["pixels"]
        require(binding.get("directPreviewPin") and pixels.get("directPreview") == binding["directPreviewPin"]
                and pixels.get("surface") == binding["surfacePin"]
                and pixels.get("preview") == binding["buildPin"] == visible["pin"]
                and pixels.get("pin") == binding["pixelsPin"] == visible["pixels_pin"] and "pack" not in pixels,
                "inconsistent preview display evidence")
    extra = {"visible": screen["visible"]} if visible is not None else {}
    pauses = screen.get("suspensionsNs", [])
    require(all(b <= x or a >= y for a, b in active for x, y in pauses), "foreground overlaps suspension")
    paused = sum(max(0, min(wall[1], y) - max(wall[0], x)) for x, y in pauses)
    managed = collect.verify(runtime, pins["runtime/report.json"], capture, pins["play/capture.json"],
                             profile=profile)
    system = resources.verify(resource, pins["resources/report.json"])
    require(system["pid"] == trace["pid"] and system["exePin"] == trace["exePin"]
            and [system["exe"]] == trace["argv"]
            and datetime.fromisoformat(system["startUtc"]) == datetime.fromisoformat(trace["health"]["startUtc"]),
            "unrelated resource evidence")
    observer = parse(display / "observer.json")
    hz = observer["frequency"]
    require(hz == managed["process"]["frequency"], "inconsistent QPC frequency")
    require(observer["startNs"] <= wall[0] < wall[1] <= ns(trace["closeTime"])
            and all(record["beginNs"] <= wall[0] and wall[1] <= record["endNs"]
                    for record in (system, managed["workload"])), "window outside observation")
    calls, displays = present(display / "present.csv", trace, hz, screen)
    frames = output_meta = None
    if output.exists():
        replay = output_timing.report(output, capture, profile=profile)
        if (output / "report.json").exists():
            require(replay == parse(output / "report.json"), "changed output evidence")
            pins["output/report.json"] = pin(output / "report.json")
        pins["output/output.json"] = replay["outputPin"]
        raw = parse(output / "output.json")
        require(raw["frequency"] == hz, "different output clock")
        output_meta = dict(error=replay["error"], excludedWholeRun=replay["excluded"])
        frames = []
        edges = sorted(t for pair in pauses for t in pair)
        for group, before, qpc, after in raw["frames"]:
            t = qpc * SECOND // hz
            section = bisect_right(edges, t)
            if section % 2 == 0:
                frames.append((t, t, (group, section), None))
    proc, gpu, failed = [], [], []
    with (resource / "samples.jsonl").open("rb") as stream:
        for line in stream:
            row = collect.decode(line)
            a, b = row["startNs"], row["endNs"]
            if "process" in row:
                proc.append((a, b, 0, row["process"]))
            elif reading := resources.parse_gpu(row["gpu"]):
                gpu.append((a, b, len(failed), reading))
            else:
                failed.append((a, b))
    samples = []
    with (runtime / "counters.jsonl").open("rb") as stream:
        for line in stream:
            row = collect.decode(line)
            if "values" in row:
                samples.append((row["begin"]*SECOND//hz, row["end"]*SECOND//hz, 0, row["values"]))
    sources = calls, displays, frames, proc, gpu, failed, samples
    return dict(schema="nova.soak.metrics.v1", pins=pins, game=screen["game"], profile=profile,
                version=screen["version"], pid=trace["pid"], divisor=trace["divisor"],
                windowNs=wall, foregroundNs=active, nonForegroundMs=(span([wall])-span(active))/1e6,
                suspensionMs=paused/1e6, board={k: system["gpu"][k] for k in ("bus", "driver", "name")},
                presentMonError=screen["presentMonError"], outputObserver=output_meta, physicalDisplay=None,
                wall=measurements([wall], *sources), foreground=measurements(active, *sources), **extra)
