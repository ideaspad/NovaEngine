"""Cross-check two full FX campaigns after the normal verifier has accepted each.

Match versions of the same algorithm. Keep measurements of GPU time separate
from CPU time, and report unmatched tails without projecting costs onto them.
"""

from hashlib import sha256

from effects.compare import metrics, run


def _inputs(before, after):
    for key in ("buildId", "contentRevision", "runner", "dotnet", "gpu"):
        run.require(before[key] == after[key], f"different {key}")
    fixture = "fixture/summary.json"
    run.require(before["reports"][fixture] == after["reports"][fixture], "different fixture")
    changes = {}
    for mode in run.TARGETS:
        left, right = before["apps"][mode], after["apps"][mode]
        run.require(left.keys() == right.keys(), "different file set")
        delta = {key for key, value in left.items() if right[key] != value}
        managed = {"Nova.Composition.dll", "Nova.Ui.dll"}
        run.require(delta <= managed | run.NATIVE and delta & managed, f"unexpected changes in {mode}")
        changes[mode] = sorted(delta)
    return changes


def _read(root, pin):
    report = run.read(root / "summary.json", pin)
    run.require(report["task"] == "RFFX-03" and report["profile"] == "full"
                and report["fullComparison"] is True and report["gpuComplete"] is True,
                "need a complete formal campaign")
    prepared = run.read(root / "prepared.json", report["prepared"])
    results = run.read(root / "metrics.json", report["reports"]["metrics.json"])
    machine = run.read(root / "machine.json", report["reports"]["machine.json"])
    return prepared, results["runs"], machine


def _elapsed(folder, record):
    """Partition the whole process sampling window, including unmatched frames.

    All counts use unrounded QPC ticks. A start interval covers the previous
    CPU frame and the gap before the next start. The last CPU frame contributes
    to elapsed time, but has no following start. No GPU work is inferred here.
    """
    meta = record["evidence"]
    hz, start, stop = meta["frequency"], meta["sampleStart"], meta["sampleEnd"]
    run.require(hz > 0 and stop > start, "invalid sample clock")
    names = ("beginQpc", "readQpc", "composeQpc", "drawBeginQpc", "drawQpc", "endQpc")
    begin, read, compose, submit, returned, end = map(metrics.FIELDS.index, names)
    digest = sha256()
    over = {limit: dict(intervals=0, frameOnly=0, gapOnly=0, both=0, combined=0)
            for limit in (16, 100)}
    smallest = min(over) * hz
    groups = {(False, False): "combined", (True, False): "frameOnly",
              (False, True): "gapOnly", (True, True): "both"}
    first = previous = None
    count = frame_ticks = draw_ticks = compose_ticks = 0
    peak = None
    with (folder / "frames.bin").open("rb") as stream:
        while chunk := stream.read(metrics.FRAME.size * 4096):
            digest.update(chunk)
            run.require(len(chunk) % metrics.FRAME.size == 0, "partial CPU record")
            for row in metrics.FRAME.iter_unpack(chunk):
                a, b = row[begin], row[end]
                if not (start <= a <= row[read] <= row[compose] <= row[submit] <= row[returned] <= b <= stop):
                    raise ValueError("invalid CPU span")
                if previous is None:
                    first = a
                else:
                    gap = a - previous[end]
                    if gap < 0:
                        raise ValueError("overlapping CPU spans")
                    interval = a - previous[begin]
                    prior = interval - gap
                    if peak is None or interval > peak["ticks"]:
                        peak = dict(afterTick=count, ticks=interval, frameTicks=prior, gapTicks=gap)
                    if interval * 1000 > smallest:
                        for limit, bins in over.items():
                            if interval * 1000 > limit * hz:
                                slow_frame, slow_gap = prior * 1000 > limit * hz, gap * 1000 > limit * hz
                                bins[groups[slow_frame, slow_gap]] += 1
                                bins["intervals"] += 1
                frame_ticks += b - a
                compose_ticks += row[compose] - row[read]
                draw_ticks += row[returned] - row[submit]
                previous = row
                count += 1

    run.require(count == record["frames"] and count > 0 and
                digest.hexdigest() == record["rawSha256"]["frames.bin"], "changed CPU data")
    spans = dict(compose=compose_ticks, draw=draw_ticks, other=frame_ticks - compose_ticks - draw_ticks,
                 before=first - start, between=previous[end] - first - frame_ticks, after=stop - previous[end])
    run.require(sum(spans.values()) == stop - start and min(spans.values()) >= 0, "lost CPU time")
    return dict(frames=count, frequency=hz, elapsedTicks=stop - start, ticks=spans,
                maxStartInterval=peak, startIntervalsOverMs=over)


def _prefix(root, spec, record, count):
    # Reuse the formal reader for the chosen number of complete five-step
    # cycles. Recompute the full run as well so that a modified tail fails.
    folder = root / "runs" / spec["name"]
    data = metrics.metadata(folder, spec)
    complete, prefixes = metrics.scan(folder, spec, data, {count})
    run.require(run.encode(complete) == run.encode(record), "changed full run " + spec["name"])
    sample = prefixes[count]
    run.require(sample["tail"] == 0 and sample["frames"] == count, "incomplete cycle")
    allocation = sample["threadAllocDeltaBytes"]
    run.require(allocation["samples"] == count - 1, "wrong inter-frame count")
    timed = spec["target"] == "timed"
    gpu = sample["gpu"]
    run.require(gpu["timed"] is timed and (gpu["ready"] == count if timed else gpu["ready"] is None),
                "incomplete GPU timing")
    return dict(excluded=record["frames"] - count, work=sample["workloadSha256"],
                cpuUs={key: sample["cpuUs"][key] for key in ("stepAndRead", "compose", "frame", "startInterval")},
                gpuUs=gpu["intervalUs"], threadAllocDeltaBytes=allocation, wholeRun=_elapsed(folder, record))


def pair(before, after, spec, left, right):
    count = min(left["frames"], right["frames"])
    run.require(count > 0 and count % 5 == 0, "missing complete cycles")
    a = _prefix(before, spec, left, count)
    b = _prefix(after, spec, right, count)
    run.require(a["work"] == b["work"], "different workload " + spec["name"])
    return dict(frames=count, side=spec["side"], before=a, after=b)


def compare(before, before_pin, after, after_pin):
    """Reject either incomplete archive before creating a comparison, even in isolation."""
    run.require(before_pin != after_pin, "expected two distinct archives")
    run.verify(before, before_pin)
    run.verify(after, after_pin)
    old, left, machine = _read(before, before_pin)
    new, right, other = _read(after, after_pin)
    for key in ("arch", "cpu", "desktopHz", "frequency", "logicalCpus", "system"):
        run.require(machine[key] == other[key], f"different host {key}")
    changes = _inputs(old, new)
    schedule = metrics.PLAN.schedule("full")
    run.require(left.keys() == right.keys() == {s["name"] for s in schedule}, "different schedule")
    rows = {s["name"]: pair(before, after, s, left[s["name"]], right[s["name"]]) for s in schedule}
    return dict(before=before_pin, after=after_pin, changedFiles=changes, pairs=rows,
                framesPerVersion=sum(row["frames"] for row in rows.values()))
