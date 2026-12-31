"""Offline RFFX-03 cost analysis. No device or asset reads.

Raw timestamps stay in the per-run LE streams. Distributions are exact nearest
ranks of integer tick differences, converted to microseconds after ranking.
The GPU span and CPU intervals overlap. Never add them to estimate frame cost.
"""
from collections import Counter, namedtuple
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import struct

FIELDS = ("tick phase clockUs eventId duplicate requested accepted dropped live leftLive fxQuads fxPixels "
          "records drawCalls frame device epoch mount completion submitted presented readback status "
          "beginQpc stepQpc readQpc composeQpc drawBeginQpc drawQpc pollQpc endQpc allocated gc0 gc1 gc2").split()
STAMP_FIELDS = "frame device epoch completion begin end frequency state pendingPolls pollQpc".split()
PROCESS = "qpc workingSet peakWorkingSet privateBytes handles managedBytes heapSize allocated gc0 gc1 gc2 cpuTicks".split()
POINTS = ("before", "after", "final")
Frame = namedtuple("Frame", FIELDS)
Stamp = namedtuple("Stamp", STAMP_FIELDS)
FRAME = struct.Struct(f"<{len(FIELDS)}Q")
STAMP = struct.Struct(f"<{len(STAMP_FIELDS)}Q")
WORK = struct.Struct("<13Q")
FIRST_CYCLE = ((12, 768), (12, 432), (11, 176), (4, 14), (0, 0))
STATES = ("ready", "pendingTimeout", "unsupported", "expired", "lost", "invalid", "overflow")
RANKS = (50, 95, 99, 100)
CPU = ("step", "read", "stepAndRead", "compose", "preDraw", "draw", "poll", "postPoll",
       "frame", "startInterval", "drawReturnInterval")


def _protocol():
    path = Path(__file__).resolve().with_name("protocol.py")
    spec = importlib.util.spec_from_file_location("cost_protocol", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


PLAN = _protocol()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def quantiles(hist, frequency):
    """Exact nearest rank for integer counters. Missing data has no distribution."""
    count = sum(hist.values())
    if not count:
        return None
    require(frequency > 0, "missing frequency")
    result = {"samples": count}
    rank = total = 0
    for value, n in sorted(hist.items()):
        total += n
        while rank < len(RANKS) and total * 100 >= RANKS[rank] * count:
            field = "max" if RANKS[rank] == 100 else "p" + str(RANKS[rank])
            result[field] = round(value * 1_000_000 / frequency, 6)
            rank += 1
    return result


def metadata(folder, spec):
    doc = json.loads((folder / "evidence.json").read_bytes())
    timed = spec["target"] == "timed"
    expected = dict(version=1, mode="cost", variant=spec["side"], timed=timed, closed=True, fields=FIELDS,
                    stampFields=STAMP_FIELDS, vendor=PLAN.ADAPTER[0], adapter=PLAN.ADAPTER[1],
                    width=PLAN.SIZE[0], height=PLAN.SIZE[1], warmup=spec["warmup"], duration=spec["seconds"])
    for key, value in expected.items():
        require(doc[key] == value and type(doc[key]) is type(value), f"unexpected {key}")
    for key in ("processId", "frequency", "frames", "warmupFrames", "begin", "warmupStart", "warmupEnd",
                "sampleStart", "sampleEnd", "end"):
        require(type(doc[key]) is int and doc[key] > 0, f"invalid {key}")
    for point in POINTS:
        for key in PROCESS:
            value = doc[point][key]
            valid = type(value) is int and (
                -(1 << 63) <= value < 1 << 63 if key == "managedBytes" else value >= 0)
            require(valid, f"invalid {point}.{key}")
    freq = doc["frequency"]
    require(doc["begin"] <= doc["warmupStart"] <= doc["warmupEnd"] <= doc["before"]["qpc"]
            <= doc["sampleStart"] < doc["sampleEnd"] <= doc["after"]["qpc"] <= doc["final"]["qpc"]
            <= doc["end"], "process timestamp order")
    require(doc["warmupEnd"] - doc["warmupStart"] >= doc["warmup"] * freq and
            doc["sampleEnd"] - doc["sampleStart"] >= doc["duration"] * freq, "short run")
    for key in ("gc0", "gc1", "gc2", "allocated", "cpuTicks", "peakWorkingSet"):
        require(doc["before"][key] <= doc["after"][key] <= doc["final"][key], f"process {key} regressed")
    for n, steps, reads, stamps in (("warmupFrames", "warmupStepCalls", "warmupReadCalls", "warmupStamps"),
                                     ("frames", "stepCalls", "readCalls", "stamps")):
        require(doc[n] % 5 == 0, "unfinished cycle")
        require(all(type(doc[k]) is int for k in (steps, reads, stamps)), "invalid counter type")
        require(doc[steps] == doc[reads] == 2 * doc[n], "step/read call count")
        require(doc[stamps] == (doc[n] if timed else 0), "unaccounted GPU stamps")
    for filename, size in (("frames.bin", FRAME.size * doc["frames"]), ("stamps.bin", STAMP.size * doc["stamps"])):
        require((folder / filename).stat().st_size == size, f"{filename} length")
    return doc


def records(stream, layout, record_type, digest):
    while chunk := stream.read(layout.size * 4096):
        digest.update(chunk)
        for values in layout.iter_unpack(chunk):
            yield record_type(*values)


class Round:
    def __init__(self, doc):
        self.doc = doc
        self.last = self.first = None
        self.cpu = {name: Counter() for name in CPU}
        self.gpu = Counter()
        self.pending = Counter()
        self.alloc = Counter()
        self.gpu_frequency = self.last_end = self.last_poll = 0
        self.work = sha256()
        self.phases = [Counter() for _ in range(5)]
        self.static = None

    def add(self, frame, stamp, index):
        f = frame
        phase = index % 5
        event = index // 5 + 1 if phase < 2 else 0
        births = PLAN.REQUESTED[phase]
        if (f.tick != index + 1 or f.phase != phase or f.clockUs != f.tick * PLAN.STEP_US or
                f.eventId != event or f.duplicate != PLAN.DUPLICATE[phase] or
                f.requested != births or f.accepted != births or f.dropped or
                f.live != PLAN.LIVE[phase] or f.leftLive):
            raise ValueError(f"workload or expiry at frame {index + 1}")
        if (f.frame != self.doc["warmupFrames"] + index + 1 or
                not (f.device and f.epoch and f.mount and f.completion) or
                f.submitted != 1 or f.presented != 1 or f.readback or f.status or
                f.drawCalls != 5 or f.records < 5 or f.fxQuads > f.live or f.fxQuads > f.records or
                ((index < 5 or phase < 2) and (f.fxQuads, f.fxPixels) != FIRST_CYCLE[phase]) or
                not f.fxQuads <= f.fxPixels <= f.fxQuads * (8 - 2*phase)**2):
            raise ValueError(f"submission or coverage at frame {index + 1}")
        if self.first is None:
            self.first = f
            self.static = f.records - f.fxQuads
            require(self.static >= 5, "missing card records")
        prev = self.last
        if prev:
            if (f.device != prev.device or f.epoch != prev.epoch or f.mount != prev.mount or
                    f.completion <= prev.completion or f.records - f.fxQuads != self.static):
                raise ValueError(f"device, completion or static workload changed at frame {index + 1}")
            if (f.allocated < prev.allocated or f.gc0 < prev.gc0 or f.gc1 < prev.gc1 or f.gc2 < prev.gc2):
                raise ValueError(f"counter regression at frame {index + 1}")
        if not ((prev.endQpc if prev else self.doc["sampleStart"]) <= f.beginQpc <= f.stepQpc <= f.readQpc <=
                f.composeQpc <= f.drawBeginQpc <= f.drawQpc <= f.pollQpc <= f.endQpc <= self.doc["sampleEnd"]):
            raise ValueError(f"QPC order at frame {index + 1}")
        self.work.update(WORK.pack(*f[:13]))
        counts = self.phases[phase]
        counts["frames"] += 1
        counts["fxQuads"] += f.fxQuads
        counts["minQuads"] = min(counts.get("minQuads", f.fxQuads), f.fxQuads)
        counts["maxQuads"] = max(counts["maxQuads"], f.fxQuads)
        counts["fullyClipped"] += int(f.live > 0 and not f.fxQuads)
        counts["fxPixels"] += f.fxPixels
        counts["records"] += f.records
        counts["drawCalls"] += f.drawCalls
        counts["accepted"] += f.accepted
        counts["live"] += f.live
        if stamp is not None:
            self.observe(f, stamp, counts)
        cpu = self.cpu
        cpu["step"][f.stepQpc - f.beginQpc] += 1
        cpu["read"][f.readQpc - f.stepQpc] += 1
        cpu["stepAndRead"][f.readQpc - f.beginQpc] += 1
        cpu["compose"][f.composeQpc - f.readQpc] += 1
        cpu["preDraw"][f.drawBeginQpc - f.composeQpc] += 1
        cpu["draw"][f.drawQpc - f.drawBeginQpc] += 1
        cpu["poll"][f.pollQpc - f.drawQpc] += 1
        cpu["postPoll"][f.endQpc - f.pollQpc] += 1
        cpu["frame"][f.endQpc - f.beginQpc] += 1
        if prev:
            cpu["startInterval"][f.beginQpc - prev.beginQpc] += 1
            cpu["drawReturnInterval"][f.drawQpc - prev.drawQpc] += 1
            self.alloc[f.allocated - prev.allocated] += 1
        self.last = f

    def observe(self, frame, stamp, counts):
        s = stamp
        if ((s.frame, s.device, s.epoch, s.completion) !=
                (frame.frame, frame.device, frame.epoch, frame.completion) or
                not max(frame.drawBeginQpc, self.last_poll) <= s.pollQpc <= self.doc["end"]):
            raise ValueError(f"unmatched GPU stamp at frame {frame.frame}")
        self.last_poll = s.pollQpc
        self.pending[s.pendingPolls] += 1
        require(s.state < len(STATES), "unknown GPU state")
        if s.state:
            counts[STATES[s.state]] += 1
            return
        if not (0 < s.begin < s.end and s.frequency > 0):
            raise ValueError(f"invalid ready stamp at frame {frame.frame}")
        if (self.gpu_frequency and self.gpu_frequency != s.frequency) or s.begin < self.last_end:
            counts["clockRegression"] += 1
            return
        self.gpu_frequency = s.frequency
        self.last_end = s.end
        counts["ready"] += 1
        self.gpu[s.end - s.begin] += 1

    def summary(self):
        timed = self.doc["timed"]
        n = self.last.tick
        phases = []
        for i, counts in enumerate(self.phases):
            states = {name: counts[name] for name in (*STATES, "clockRegression")}
            phase = {name: counts[name] for name in ("frames", "fxQuads", "fxPixels", "records",
                                                       "drawCalls", "accepted", "live", "minQuads",
                                                       "maxQuads", "fullyClipped")}
            phases.append(dict(phase, phase=i, gpuStates=states if timed else None,
                               missing=counts["frames"] - counts["ready"] if timed else None))
        frequency = self.doc["frequency"]
        ready = sum(self.gpu.values())
        return dict(frames=n, cycles=n // 5, tail=n % 5, workloadSha256=self.work.hexdigest(),
                    firstFrame=self.first.frame, lastFrame=self.last.frame, phases=phases,
                    cpuUs={field: quantiles(hist, frequency) for field, hist in self.cpu.items()},
                    threadAllocDeltaBytes=quantiles(self.alloc, 1_000_000),
                    gpu=dict(timed=timed, frequency=self.gpu_frequency or None, complete=timed and ready == n,
                             ready=ready if timed else None, missing=n-ready if timed else None,
                             coverage=ready / n if timed else None, pendingPolls=quantiles(self.pending, 1_000_000),
                             intervalUs=quantiles(self.gpu, self.gpu_frequency)))


def scan(folder, spec, doc, cutoffs):
    values = Round(doc)
    frame_hash, stamp_hash = sha256(), sha256()
    prefixes = {}
    with (folder / "frames.bin").open("rb") as stream, (folder / "stamps.bin").open("rb") as timing:
        frames = records(stream, FRAME, Frame, frame_hash)
        stamps = records(timing, STAMP, Stamp, stamp_hash)
        for i, frame in enumerate(frames):
            stamp = next(stamps, None) if doc["timed"] else None
            if doc["timed"] and stamp is None:
                raise ValueError(f"missing stamp for frame {frame.frame}")
            values.add(frame, stamp, i)
            if i + 1 in cutoffs:
                prefixes[i + 1] = values.summary()
        require(next(stamps, None) is None and values.last.tick == doc["frames"], "stream length changed")
    result = prefixes.get(doc["frames"]) or values.summary()

    # The signed estimate is distinct from heap size and precise allocation counters.
    # A negative reading remains in the evidence but cannot be a subtraction operand.
    missing = [dict(point=point, qpc=doc[point]["qpc"], raw=doc[point]["managedBytes"],
                    reason="negative GC.GetTotalMemory(false) estimate")
               for point in POINTS if doc[point]["managedBytes"] < 0]

    def delta(start, end):
        fields = ("workingSet", "privateBytes", "handles", "heapSize", "allocated",
                  "gc0", "gc1", "gc2", "cpuTicks")
        changes = {key: doc[end][key] - doc[start][key] for key in fields}
        initial, final = doc[start]["managedBytes"], doc[end]["managedBytes"]
        changes["managedBytes"] = final - initial if min(initial, final) >= 0 else None
        return changes

    result = dict(result, schedule=spec, evidence=doc, rawSha256={"frames.bin": frame_hash.hexdigest(),
                  "stamps.bin": stamp_hash.hexdigest(),
                  "evidence.json": sha256((folder / "evidence.json").read_bytes()).hexdigest()},
                  managedEstimate=dict(complete=not missing, missing=missing),
                  processDelta=delta("before", "after"), afterDisposeDelta=delta("before", "final"),
                  durationSeconds=(doc["sampleEnd"] - doc["sampleStart"]) / doc["frequency"])
    return result, prefixes


def measure(folder: Path, spec: dict) -> dict:
    """Check one completed run, independent of whether the later runs have started."""
    return scan(folder, spec, metadata(folder, spec), set())[0]


def difference(left, right):
    return {k: round(right[k] - left[k], 6) for k in ("p50", "p95", "p99", "max")}


def compare(left, right, runs, prefixes):
    length = min(runs[left]["cycles"], runs[right]["cycles"]) * 5
    a, b = prefixes[left][length], prefixes[right][length]
    aligned = a["workloadSha256"] == b["workloadSha256"]
    gpu_ok = aligned and runs[left]["gpu"]["complete"] and runs[right]["gpu"]["complete"]
    return dict(reference=left, compared=right, frames=length, sameWorkload=aligned,
                excluded={k: runs[k]["frames"] - length for k in (left, right)},
                cpuDeltaUs={k: difference(a["cpuUs"][k], b["cpuUs"][k]) for k in CPU} if aligned else None,
                gpuDeltaUs=difference(a["gpu"]["intervalUs"], b["gpu"]["intervalUs"]) if gpu_ok else None)


def verify(root: Path) -> dict:
    schedule = json.loads((root / "schedule.json").read_bytes())
    profile = schedule["profile"]
    specs = PLAN.schedule(profile)
    require(json.dumps(schedule["runs"], sort_keys=True) == json.dumps(specs, sort_keys=True),
            "incomplete or reordered protocol")
    folders = {s["name"]: root / "runs" / s["name"] for s in specs}
    docs = {s["name"]: metadata(folders[s["name"]], s) for s in specs}
    for key in ("buildId", "contentRevision", "frequency"):
        require(len({doc[key] for doc in docs.values()}) == 1, f"changed {key} across runs")

    # Prefix snapshots are taken in the same streaming pass as full-run statistics.
    # This preserves unequal tails in the evidence without letting them bias a pair.
    pairs = [(f"{kind}-A", f"{kind}-B") for kind in ("pair1", "pair2", "pair3", "control", "steady")]
    controls = [(f"control-{s['side']}", s["name"]) for s in specs if s["kind"] == "pair"]
    cutoffs = {name: set() for name in folders}
    for a, b in pairs + controls:
        common = min(docs[a]["frames"], docs[b]["frames"]) // 5 * 5
        cutoffs[a].add(common)
        cutoffs[b].add(common)
    runs, prefixes = {}, {}
    for spec in specs:
        name = spec["name"]
        try:
            runs[name], prefixes[name] = scan(folders[name], spec, docs[name], cutoffs[name])
        except ValueError as exc:
            raise ValueError(f"{name}: {exc}") from exc
    comparisons = [compare(a, b, runs, prefixes) for a, b in pairs]
    overhead = [compare(a, b, runs, prefixes) for a, b in controls]
    # JSON object keys are strings; make offline replay identical after roundtrip.
    portions = {name: {str(n): part for n, part in values.items()} for name, values in prefixes.items()}
    complete = all(run["gpu"]["complete"] for run in runs.values() if run["gpu"]["timed"])
    aligned = all(p["sameWorkload"] for p in comparisons + overhead)
    gaps = [dict(run=name, **gap) for name, r in runs.items() for gap in r["managedEstimate"]["missing"]]
    return dict(profile=profile, runs=runs, prefixes=portions, pairs=comparisons, timedMinusPlain=overhead,
                managedEstimateComplete=not gaps, managedEstimateGaps=gaps,
                gpuComplete=complete, workloadMatched=aligned, fullComparison=profile == "full" and complete and aligned,
                winner=None)
