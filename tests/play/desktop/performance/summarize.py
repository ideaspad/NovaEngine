"""Offline comparison. Frame starts, native returns and visible observations are distinct."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from subprocess import run
import sys

HERE = Path(__file__).resolve().parent
CLOCKS = ("Start", "Submit", "Draw", "Surface", "End")
TOTALS = ("Allocated", "UiAllocated", "PauseTicks", "Gen0", "Gen1", "Gen2")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def distribution(values):
    ordered = sorted(values)
    n = len(ordered)
    require(n and ordered[0] >= 0, "empty or negative interval")
    return dict(count=n, maximum=ordered[-1], **{
        f"p{p}": ordered[(p * n + 99) // 100 - 1] for p in (50, 95, 99)
    })


def intervals(rows, frequency, previous=None):
    n = len(rows)
    require(n >= 2, "at least two complete frames required")

    def duration(field, start_field=None):
        if start_field is None:
            ticks = [b[field] - a[field] for a, b in zip(rows, rows[1:])]
        else:
            ticks = [r[field] - r[start_field] for r in rows]
        return distribution([t * 1_000_000_000 // frequency for t in ticks])

    def delta(key):
        return rows[-1][key] - (previous[key] if previous is not None else 0)

    def per_frame(key, scale=1):
        initial = previous[key] if previous is not None else 0
        values = [initial] + [r[key] for r in rows]
        return distribution([(b - a) * scale for a, b in zip(values, values[1:])])

    return dict(frames=n, firstCompletion=rows[0]["Completion"], lastCompletion=rows[-1]["Completion"],
                managedBytes=delta("Allocated"), frameThreadBytes=delta("UiAllocated"),
                managedBytesPerFrame=per_frame("Allocated"), frameThreadBytesPerFrame=per_frame("UiAllocated"),
                gcPauseNs=delta("PauseTicks") * 100,
                gcPausePerFrameNs=per_frame("PauseTicks", 100),
                gcCollections=[delta(key) for key in TOTALS[3:]],
                workSpanNs=(rows[-1]["End"] - rows[0]["Start"]) * 1_000_000_000 // frequency,
                frameStartIntervalNs=duration("Start"), submitCallIntervalNs=duration("Submit"),
                nativeReturnIntervalNs=duration("Draw"), surfaceReturnIntervalNs=duration("Surface"),
                updateNs=duration("Submit", "Start"), submitToNativeReturnNs=duration("Draw", "Submit"),
                nativeToSurfaceReturnNs=duration("Surface", "Draw"), frameWorkNs=duration("End", "Start"))


V2 = "nova.diagnostic.frames.v2"
POINTS = ("Start", "Update", "Submit", "Draw", "Surface", "Presented", "End")
BOOT = ("Main", "ProbeReady", "Install", "Verified", "Created", "Started", "Window", "Play")
FIELDS = ("ThreadTicks", "ProcessTicks", "Cycles") + TOTALS + ("Qpc",)
ROW_V2 = set(POINTS + TOTALS + ("Frame", "Completion", "ClockNs", "ElapsedNs", "Device",
                             "Epoch", "Attempts", "Records", "DrawCalls"))


def _deltas(a, b, frequency):
    thread, process, cycles, allocated, ui, pause, gen0, gen1, gen2, ticks = [y-x for x, y in zip(a, b)]
    return dict(wallNs=ticks * 10**9 // frequency, threadCpuNs=thread*100, processCpuNs=process*100,
                threadCycles=cycles, managedBytes=allocated, frameThreadBytes=ui, gcPauseNs=pause*100,
                gcCollections=[gen0, gen1, gen2])


def _point(values, index):
    width = len(FIELDS)
    return values[index*width:(index+1)*width]


def _frame_sample(meter, index, stage):
    return _point(meter["samples"], index * len(POINTS) + stage)


def _breakdown(meter, index):
    row = meter["rows"][index]
    points = [_frame_sample(meter, index, i) for i in range(len(POINTS))]
    freq = meter["frequency"]
    phases = {a+"To"+b: _deltas(first, last, freq)
              for a, b, first, last in zip(POINTS, POINTS[1:], points, points[1:])}
    return dict(index=index, receipt=row, work=_deltas(points[0], points[-1], freq), phases=phases)


def _period(meter, first, stop):
    rows, frequency = meter["rows"], meter["frequency"]
    require(0 <= first < stop <= len(rows) and stop-first >= 2, "short measurement interval")
    period = intervals(rows[first:stop], frequency, rows[first-1] if first else None)
    start = _frame_sample(meter, first-1, 6) if first else _point(meter["startup"], len(BOOT)-1)
    finish = _frame_sample(meter, stop-1, 6)
    selected = range(first, stop)
    phase = {}
    for i, label in enumerate(POINTS[1:]):
        times = [_deltas(_frame_sample(meter, j, i), _frame_sample(meter, j, i+1), frequency)
                 for j in selected]
        phase[POINTS[i]+"To"+label] = {
            key: distribution([value[key] for value in times])
            for key in times[0] if key != "gcCollections"}
    peak = max(selected, key=lambda j: rows[j]["End"]-rows[j]["Start"])
    gaps = {}
    for key in ("Start", "Surface"):
        i = max(range(first+1, stop), key=lambda j: rows[j][key]-rows[j-1][key])
        gaps[key] = dict(fromIndex=i-1, toIndex=i,
                         intervalNs=(rows[i][key]-rows[i-1][key])*10**9//frequency,
                         betweenFramesNs=(rows[i]["Start"]-rows[i-1]["End"])*10**9//frequency)
    return dict(firstIndex=first, lastIndex=stop-1, period=period,
                counters=_deltas(start, finish, frequency), phases=phase, longest=_breakdown(meter, peak), longestGaps=gaps,
                gameElapsedNs=sum(rows[j]["ElapsedNs"] for j in selected),
                retries=sum(rows[j]["Attempts"]-1 for j in selected))


def _verify_samples(meter, partial):
    rows = meter["rows"]
    labels = tuple(meter["startupStages"])
    require(tuple(meter["sampleStages"]) == POINTS and tuple(meter["sampleFields"]) == FIELDS
            and labels == BOOT[:len(labels)] and labels and (labels == BOOT or partial and not rows),
            "different instrumentation")
    previous = None
    for data, n in ((meter["startup"], len(labels)), (meter["samples"], len(rows)*len(POINTS))):
        require(len(data) == n*len(FIELDS), "truncated counters")
        for i in range(n):
            current = _point(data, i)
            require(all(type(v) is int and v >= 0 for v in current)
                    and (previous is None or all(x <= y for x, y in zip(previous, current))), "counter regression")
            previous = current
    base = _point(meter["startup"], len(BOOT)-1)
    clock, frame, completion, end = 0, 0, 0, meter["startup"][-1]
    for i, row in enumerate(rows):
        require(set(row) == ROW_V2 and all(type(v) is int and v >= 0 for v in row.values())
                and row["ElapsedNs"] <= 500_000_000 and row["ClockNs"] == clock + row["ElapsedNs"]
                and row["Frame"] > frame and row["Completion"] > completion and row["Start"] > end
                and all(row[k] > 0 for k in ("Device", "Epoch", "Attempts", "Records", "DrawCalls")),
                "invalid game clock or receipt")
        require(all(row[key] == _frame_sample(meter, i, p)[-1] for p, key in enumerate(POINTS)),
                "stamp mismatch")
        last = _frame_sample(meter, i, 6)
        require(all(last[k] - base[k] == row[field] for k, field in enumerate(TOTALS, 3)),
                "different cumulative counters")
        clock, frame, completion, end = row["ClockNs"], row["Frame"], row["Completion"], row["End"]


def _inputs(meter, trace, partial):
    steps = [s for s in trace["steps"] if s["op"] in ("up", "down")]
    edges, rows, freq = meter["edges"], meter["rows"], meter["frequency"]
    require(len(edges) == len(steps) or partial and len(edges) <= len(steps), "missing or extra inputs")
    result, previous = [], 0
    for step, edge in zip(steps, edges):
        index = edge["FrameIndex"]
        require(type(index) is int and previous <= index and (index < len(rows) or partial and index == len(rows))
                and edge["Down"] is (step["op"] == "down")
                and type(edge["X"]) is int and type(edge["Y"]) is int
                and [edge["X"], edge["Y"]] == list(step["logical"]), "input mismatch")
        previous = index
        if index == len(rows):
            break
        row = rows[index]
        sent = step["start"] * freq
        require(sent <= row["Start"], "input occurred after frame")
        result.append(dict(name=step["name"], frameIndex=index, completion=row["Completion"],
                           gameClockNs=row["ClockNs"], inputToSurfaceNs=round((row["Surface"]-sent)*1e9/freq)))
    return result, len(steps) - len(result)


def evaluate_detailed(meter, trace, *, warmup=None, duration=None, origin=None, partial=False):
    """Evaluate raw v2 clocks only. The caller must validate the route and visual oracle."""
    rows, freq = meter["rows"], meter["frequency"]
    require(meter["schema"] == V2 and type(freq) is int and 0 < freq <= 10**10
            and meter["capacity"] == 32768 and len(rows) <= meter["capacity"]
            and meter["pid"] == trace["pid"] and type(meter["pid"]) is int and meter["pid"] > 0
            and all(type(meter[k]) is int and meter[k] > 0 for k in ("peakWorkingSetBytes", "peakPagedBytes")),
            "different process or probe")
    require(partial or (trace["ok"] is True and trace["exitCode"] == 0 and len(rows) >= 2),
            "incomplete process")
    _verify_samples(meter, partial)
    boot, labels = meter["startup"], meter["startupStages"]
    require(trace["start"] <= boot[len(FIELDS)-1] / freq <= boot[-1] / freq <= trace["end"]
            and (not rows or rows[-1]["End"] / freq <= trace["end"]), "outside process")
    if "health" in trace or not partial:
        health = trace["health"]
        require(health["pid"] == meter["pid"] and health["startUtc"] == meter["startUtc"]
                and health["profile"] == "pack" and rows and health["submission"] == rows[0]["Completion"]
                and rows[0]["Start"] / freq <= trace.get("ready", trace["end"]), "wrong process health")
    startup = {a+"To"+b: _deltas(_point(boot, i), _point(boot, i+1), freq)
               for i, (a, b) in enumerate(zip(labels, labels[1:]))}
    inputs, incomplete = _inputs(meter, trace, partial)
    report = dict(partial=partial, startup=startup, inputs=inputs, incompleteInputs=incomplete,
                  peakWorkingSetBytes=meter["peakWorkingSetBytes"], peakPagedBytes=meter["peakPagedBytes"])
    if rows:
        report["firstFrame"] = _breakdown(meter, 0)
        report["launchRequestToSurfaceNs"] = round((rows[0]["Surface"]/freq - trace["start"])*1e9)
        report["mainToFirstSurface"] = _deltas(_point(boot, 0), _frame_sample(meter, 0, 4), freq)
    if len(rows) > 1:
        report["whole"] = _period(meter, 0, len(rows))
    report["inputFrames"] = {item["name"]: _breakdown(meter, item["frameIndex"])
                             for item in inputs if item["name"].endswith(("launch-up", "claim-up", "land-up"))}
    for action in report["inputFrames"].values():
        # Always include the actual input frame, even when its long Update
        # overlaps the whole observation window or SendMessage returned late.
        index = action["index"]
        limit = rows[index]["Start"] + .3 * freq
        stop = index+1
        while stop < len(rows) and rows[stop]["Start"] < limit:
            stop += 1
        values = rows[index:stop]
        action["next300ms"] = dict(
            complete=rows[-1]["End"] >= limit,
            frameWorkNs=distribution([(r["End"]-r["Start"])*10**9//freq for r in values]),
            intervals=intervals(values, freq, rows[index-1] if index else None) if len(values) > 1 else None)
    if warmup is not None or duration is not None or origin is not None:
        require(not partial and warmup is not None and duration is not None and warmup >= 0 and duration > 0,
                "invalid warmup or duration")
        start = trace["ready"] if origin is None else origin
        t0, t1 = start + warmup, start + warmup + duration
        require(trace["ready"] <= start < t1 <= trace["closeTime"] and rows[-1]["End"]/freq >= t1,
                "incomplete plateau")
        indices = [i for i, r in enumerate(rows) if t0 <= r["Start"]/freq and r["End"]/freq <= t1]
        require(len(indices) >= 2, "empty plateau")
        report["plateau"] = dict(start=t0, stop=t1, **_period(meter, indices[0], indices[-1]+1))
    return report


def evaluate(meter, trace, case, game):
    freq = meter["frequency"]
    rows = meter["rows"]
    health = trace["health"]
    detailed = meter["schema"] == V2
    require((detailed or meter["schema"] == "nova.diagnostic.frames.v1") and trace["ok"] is True
            and health["profile"] == "pack" and type(meter["pid"]) is int and meter["pid"] > 0
            and trace["exitCode"] == 0 and health["application"] == game
            and meter["pid"] == trace["pid"] == health["pid"]
            and meter["startUtc"] == health["startUtc"],
            "different startup or unhealthy exit")
    require(type(freq) is int and 0 < freq <= 10**10 and 2 <= len(rows) <= meter["capacity"] == (32768 if detailed else 8192)
            and all(type(meter[k]) is int and meter[k] > 0 for k in ("peakWorkingSetBytes", "peakPagedBytes")),
            "invalid process measurements")
    previous = None
    for row in rows:
        require(set(row) == (ROW_V2 if detailed else set(CLOCKS + TOTALS + ("Completion",))) and
                all(type(v) is int and v >= 0 for v in row.values()), "invalid row")
        stamps = [row[k] for k in CLOCKS]
        require(stamps == sorted(stamps), "out-of-order frame clock")
        if previous is not None:
            require(previous["Completion"] < row["Completion"] and previous["End"] < row["Start"]
                    and all(previous[k] <= row[k] for k in TOTALS), "regressing counters")
        previous = row
    require(rows[0]["Completion"] == health["submission"] and
            trace["start"] < rows[0]["Start"] / freq < trace["ready"] and
            rows[-1]["End"] / freq <= trace["end"], "frame outside process or wrong health")
    whole = intervals(rows, freq)
    matched = None
    actions = []
    if case != "staged":
        begin, finish = ("launch-down", "retry") if game == "starfall" else ("zh-down", "settled")
        steps = trace["steps"]
        names = [item["name"] for item in steps]
        lo, hi = names.index(begin), names.index(finish)
        require(lo < hi, "invalid action interval")
        t0, t1 = steps[lo]["start"], steps[hi]["observedNs"] / 1e9
        actions = [(item["name"], item["op"], item.get("logical")) for item in steps[lo:hi+1]]
        subset = [i for i, row in enumerate(rows) if t0 <= row["Start"] / freq and row["End"] / freq <= t1]
        require(len(subset) >= 2 and subset[0] > 0 and subset[-1] - subset[0] + 1 == len(subset),
                "no comparable frames")
        matched = intervals([rows[i] for i in subset], freq, rows[subset[0]-1])
    details = {}
    if detailed:
        details["detail"] = evaluate_detailed(meter, trace)
        if matched is not None:
            details["detail"]["matched"] = _period(meter, subset[0], subset[-1]+1)
    return dict(pid=meter["pid"], version=health["version"], startUtc=health["startUtc"], **details,
                peakWorkingSetBytes=meter["peakWorkingSetBytes"], peakPagedBytes=meter["peakPagedBytes"],
                canvas=trace["canvas"], client=trace["size"], whole=whole, matched=matched, actions=actions)


def action_window(meter, stamp):
    """Observe frames intersecting 300 ms after SendMessage returns, including a frame in progress."""
    frequency = meter["frequency"]
    start = stamp * frequency
    rows = [r for r in meter["rows"] if r["End"] >= start and r["Start"] < start + .3 * frequency]
    require(rows, "no frames intersect action window")
    longest = max(rows, key=lambda r: r["End"] - r["Start"])
    return dict(frames=len(rows), completion=longest["Completion"],
                startOffsetNs=round((longest["Start"] - start) * 1e9 / frequency),
                frameWorkNs=(longest["End"] - longest["Start"]) * 10**9 // frequency,
                beforeSubmitNs=(longest["Submit"] - longest["Start"]) * 10**9 // frequency)


def generate(folder, pair_pin, probe_pin, action_report=None):
    raw = (folder / "pair.json").read_bytes()
    require(sha256(raw).hexdigest() == pair_pin, "pair changed")
    pair = json.loads(raw)
    require(pair["probePin"] == probe_pin, "wrong diagnostic build")
    game = pair["inputs"]["application"]
    fall = game == "starfall"
    names = ("a8", "b8") if fall else ("baseline", "staged", "cold")
    require(game in ("starfall", "starport") and list(pair["cases"]) == list(names), "wrong cases")
    results = {}
    for case in names:
        root = folder / "captures" / case if fall else folder / case
        events = (root / "capture.json").read_bytes()
        capture = json.loads(events)
        require(sha256(events).hexdigest() == pair["cases"][case]["capturePin"], "capture mismatch")
        raw_meter = (root / "tmp/frame-meter.json").read_bytes()
        require(sha256(raw_meter).hexdigest() == pair["cases"][case]["meterPin"], "counter mismatch")
        meter = json.loads(raw_meter)
        row = evaluate(meter, capture, case, game)
        row["meterPin"] = sha256(raw_meter).hexdigest()
        results[case] = row
        if action_report is not None and case != "staged":
            times = {s["name"]: s["time"] for s in capture["steps"]}
            actions = ("launch-up", "claim-up") if fall else ("launch-up", "land-up")
            detail = {action: action_window(meter, times[action]) for action in actions}
            if fall:
                detail["ownedAfterSeconds"] = pair["cases"][case]["outcome"]["ownedAfterSeconds"]
            action_report[case] = detail
    left, right = results[names[0]], results[names[-1]]
    require(left["version"] == "A" and right["version"] == "B" and
            all(left[k] == right[k] for k in ("actions", "canvas", "client")), "mismatched load")
    require(all(("detail" in r) == ("detail" in left) for r in results.values()), "mixed instrumentation")
    schema = "nova.frameprobe.summary.v2" if "detail" in left else "nova.frameprobe.summary.v1"
    return dict(schema=schema, probePin=probe_pin, pairPin=pair_pin,
                profile="diagnostic player", project=game, cases=results,
                unmeasured=["physicalDisplayInterval", "nativeAllocationBytes", "gpuMemory"])


def failed_capture(probe, probe_pin, folder, capture_pin, meter_pin):
    """Counter-only evidence. Never allow this path to issue a paired success report."""
    def checked(path, pin):
        data = path.read_bytes()
        require(sha256(data).hexdigest() == pin, "different " + path.name)
        return json.loads(data)

    inputs = checked(probe / "diagnostic.json", probe_pin)["inputs"]
    trace = checked(folder / "capture.json", capture_pin)
    meter = checked(folder / "tmp/frame-meter.json", meter_pin)
    require(trace["exePin"] == inputs["exePin"] and trace["manifestPin"] == inputs["A"]["manifestPin"]
            and trace["modulePin"] == inputs["A"]["modulePin"], "wrong diagnostic application")
    health = trace.get("health")
    if health is not None:
        version = health["version"]
        require(checked(folder / "health.json", trace["healthPin"]) == health and version in ("A", "B")
                and health["application"] == inputs["application"] and health["baselineSha256"] == inputs["baselinePin"]
                and health["moduleSha256"] == inputs[version]["modulePin"]
                and health["manifestSha256"] == inputs[version]["manifestPin"], "wrong failure identity")
    detail = evaluate_detailed(meter, trace, partial=True)
    return dict(schema="nova.frameprobe.failure.v2", accepted=False, project=inputs["application"],
                probePin=probe_pin, capturePin=capture_pin, meterPin=meter_pin,
                healthObserved=health is not None, error=trace.get("error"), closeError=trace.get("closeError"),
                exitCode=trace.get("exitCode"), detail=detail)


def main():
    parser = ArgumentParser(description=__doc__)
    for name in ("probe", "probe-pin", "out"):
        parser.add_argument("--" + name, required=True)
    kind = parser.add_mutually_exclusive_group(required=True)
    kind.add_argument("--report-pin")
    kind.add_argument("--failed-capture-pin")
    parser.add_argument("--failed-meter-pin")
    parser.add_argument("--oracle")
    parser.add_argument("--observe-actions", action="store_true", help="also print action-window outliers")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--save", type=Path)
    mode.add_argument("--check", help="summary SHA-256 from the recording team")
    args = parser.parse_args()
    observations = {} if args.observe_actions else None
    if args.failed_capture_pin:
        require(args.failed_meter_pin and not args.oracle and not args.observe_actions, "missing failure pins or invalid oracle")
        report = failed_capture(Path(args.probe), args.probe_pin, Path(args.out), args.failed_capture_pin,
                                args.failed_meter_pin)
    else:
        require(not args.failed_meter_pin, "failure evidence cannot be paired")
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", HERE / "pair.py", "replay",
               "--probe", args.probe, "--probe-pin", args.probe_pin, "--out", args.out, "--report-pin", args.report_pin]
        if args.oracle:
            cmd += ["--oracle", args.oracle]
        run(cmd, check=True)
        report = generate(Path(args.out), args.report_pin, args.probe_pin, observations)
    data = json.dumps(report, sort_keys=True, indent=2, allow_nan=False).encode()
    pin = sha256(data).hexdigest()
    if args.save:
        dest = args.save.resolve()
        require(not dest.is_relative_to(HERE.parents[3]) and not dest.is_relative_to(Path(args.probe).resolve())
                and not dest.is_relative_to(Path(args.out).resolve()), "choose a separate external report")
        with dest.open("xb") as stream:
            stream.write(data)
    else:
        require(args.check == pin, "different summary or raw counters")
    print(json.dumps(dict(ok=not args.failed_capture_pin, sha256=pin, project=report["project"], schema=report["schema"])))
    if observations is not None:
        print(json.dumps(dict(summaryPin=pin, overlaps300ms=observations), sort_keys=True))


if __name__ == "__main__":
    main()
