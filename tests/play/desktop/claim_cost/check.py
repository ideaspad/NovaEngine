"""Replay a Windows Starfall soak and align the first flight and claim to QPC."""
from argparse import ArgumentParser
from bisect import bisect_left
import csv
from hashlib import sha256
from io import StringIO
import json
from math import isfinite
from pathlib import Path
from runpy import run_path


DESKTOP = Path(__file__).resolve().parents[1]
PERF = run_path(str(DESKTOP / "performance/summarize.py"))
DISPLAY = run_path(str(DESKTOP / "display_timing/display_timing.py"))
require = PERF["require"]
SECOND = 1_000_000_000


def ns(value):
    require(type(value) in (float, int) and isfinite(value) and value >= 0, "bad clock")
    return round(value * SECOND)


def gap(stamps, lo, hi, origin):
    """Whole adjacent intervals overlapping the window, including stalls across either edge."""
    pairs = [(a, b) for a, b in zip(stamps, stamps[1:]) if a < hi and b > lo]
    if not pairs:
        return None
    a, b = max(pairs, key=lambda pair: pair[1] - pair[0])
    return dict(intervals=len(pairs), maximumNs=b-a, startOffsetNs=a-origin, endOffsetNs=b-origin,
                covered=pairs[0][0] <= lo and pairs[-1][1] >= hi)


class Presentation:
    def __init__(self, raw, frequency, close, pm):
        self.calls, self.entries, self.displays = [], [], []
        for i, row in enumerate(csv.DictReader(StringIO(raw.decode("utf-8-sig")))):
            at = int(row["QPCTime"]) * SECOND // frequency
            if at >= close:
                continue
            stamp = DISPLAY["display_stamp"](row, at)
            if stamp is not None:
                self.displays.append(stamp)
            duration = float(row["msInPresentAPI"])
            require(isfinite(duration) and duration >= 0, "invalid Present API duration")
            self.calls.append(at)
            self.entries.append(dict(csvIndex=i, presentNs=at, dropped=row["Dropped"] == "1",
                                     displayNs=stamp, apiNs=round(duration * 1e6)))
        require(len(self.calls) == pm["rows"] and all(a < b for a, b in zip(self.calls, self.calls[1:]))
                and sum(x["dropped"] for x in self.entries) == pm["dropped"]
                and len(self.displays) == pm["rows"] - pm["unknown"] - pm["dropped"],
                "inconsistent Present stream")
        if pm["osDisplay"] is None or pm["unknown"]:
            self.displays = []

    def between(self, lo, hi):
        return self.entries[bisect_left(self.calls, lo):bisect_left(self.calls, hi)]

    def window(self, lo, hi, origin):
        entries = self.between(lo, hi)
        return dict(calls=len(entries), dropped=sum(e["dropped"] for e in entries),
                    longestApi=max(entries, key=lambda e: e["apiNs"], default=None),
                    callGap=gap(self.calls, lo, hi, origin), displayGap=gap(self.displays, lo, hi, origin))


class Frames:
    def __init__(self, meter, detail, screen, hz):
        require(meter["schema"] == PERF["V2"] and meter["frequency"] == hz, "wrong meter or QPC frequency")
        self.meter, self.screen = meter, screen
        self.edges = {e["name"]: e["frameIndex"] for e in detail["inputs"]}
        require(len(self.edges) == len(meter["edges"]) and detail["incompleteInputs"] == 0,
                "missing or duplicate input")
        self.rows = meter["rows"]
        self.times = [{p: row[p] * SECOND // hz for p in PERF["POINTS"]} for row in self.rows]
        self.starts = [t["Start"] for t in self.times]

    def frame(self, i, origin):
        times = self.times[i]
        # PresentMon attaches after startup. Never assign an event to the
        # nearest frame if it falls outside the native submission bracket.
        events = self.screen.between(times["Submit"], times["Draw"] + 1)
        return dict(**PERF["_breakdown"](self.meter, i),
                    offsetNs={k: t-origin for k, t in times.items()}, presents=events)

    def sample(self, i, origin):
        item = self.frame(i, origin)
        times, work = item["offsetNs"], item["work"]
        return dict(index=i, completion=item["receipt"]["Completion"], startOffsetNs=times["Start"],
                    endOffsetNs=times["End"], workNs=work["wallNs"], gcPauseNs=work["gcPauseNs"],
                    gcCollections=work["gcCollections"], managedBytes=work["managedBytes"],
                    frameThreadBytes=work["frameThreadBytes"],
                    phasesNs={k: v["wallNs"] for k, v in item["phases"].items()}, presents=item["presents"])

    def window(self, lo, hi, origin, timeline=False):
        first = bisect_left(self.starts, lo)
        if first and self.times[first-1]["End"] > lo:
            first -= 1
        stop = bisect_left(self.starts, hi)
        selected = range(first, stop)
        result = dict(count=len(selected), startGap=gap(self.starts, lo, hi, origin),
                      covered=self.starts[0] <= lo and self.times[-1]["End"] >= hi)
        if not selected:
            return result

        def peak(a, b):
            index = max(selected, key=lambda i: self.rows[i][b]-self.rows[i][a])
            return dict(index=index, completion=self.rows[index]["Completion"],
                        startOffsetNs=self.times[index][a]-origin,
                        wallNs=(self.rows[index][b]-self.rows[index][a])*SECOND//self.meter["frequency"])

        worst = peak("Start", "End")
        phases = {a+"To"+b: peak(a, b) for a, b in zip(PERF["POINTS"], PERF["POINTS"][1:])}
        point = PERF["_frame_sample"]
        counters = PERF["_deltas"](point(self.meter, first, 0), point(self.meter, stop-1, 6),
                                   self.meter["frequency"])
        result.update(firstIndex=first, lastIndex=stop-1, phasePeaks=phases, counters=counters,
                      longest=self.frame(worst["index"], origin))
        if timeline:
            result["timeline"] = [self.sample(i, origin) for i in selected]
        return result


def analyze(trace, workload, pm, data, frequency, meter=None, detail=None):
    health = trace["health"]
    require(health["application"] == "starfall" and health["profile"] == "pack"
            and health["version"] in ("A", "B") and trace["divisor"] == 1
            and trace["pid"] == health["pid"], "expected Starfall pack")
    first = workload["rounds"][0]
    require(first["won"] and first["gems"] == 8 and first["button"] in ("CLAIM", "OWNED")
            and first["after"] == "OWNED", "unexpected first battle")
    require(pm and type(frequency) is int and frequency > 0, "missing QPC or PresentMon data")
    screen = Presentation(data, frequency, ns(trace["closeTime"]), pm)
    require((meter is None) == (detail is None), "incomplete meter")
    frames = Frames(meter, detail, screen, frequency) if meter is not None else None
    steps = {s["name"]: s for s in trace["steps"]}
    require(len(steps) == len(trace["steps"]), "duplicate action")
    origin = ns(trace["start"])
    boot = dict(requestNs=origin, requestToReadyNs=ns(trace["ready"])-origin,
                submission=health["submission"], firstFrame=None)
    if frames:
        require(frames.rows[0]["Completion"] == health["submission"], "wrong first frame")
        boot.update(firstFrame=frames.frame(0, origin), startup=detail["startup"],
                    requestToSurfaceNs=detail["launchRequestToSurfaceNs"],
                    mainToFirstSurface=detail["mainToFirstSurface"])

    def action(prefix, shot):
        down, up = [steps[prefix + "-" + k] for k in ("down", "up")]
        capture = steps[shot]
        zero, observed = ns(up["time"]), capture["observedNs"]
        require(ns(down["start"]) <= ns(down["time"]) <= ns(up["start"]) <= zero
                < ns(capture["start"]) <= observed <= ns(capture["time"]), "wrong action clock")

        def edge(step):
            start, end = ns(step["start"]), ns(step["time"])
            frame = frames.frame(frames.edges[step["name"]], zero) if frames else None
            return dict(name=step["name"], startOffsetNs=start-zero, returnOffsetNs=end-zero,
                        sendDurationNs=end-start, frame=frame)

        def window(lo, hi, timeline=False):
            return dict(startOffsetNs=lo-zero, endOffsetNs=hi-zero,
                        presentation=screen.window(lo, hi, zero),
                        frames=frames.window(lo, hi, zero, timeline) if frames else None)

        return dict(releaseNs=zero, down=edge(down), up=edge(up), observation=shot,
                    observationOffsetNs=observed-zero, observationPin=capture["sha256"],
                    after300ms=window(zero, zero+300_000_000), after750ms=window(zero, zero+750_000_000),
                    pressToObservation=window(ns(down["start"]), observed, timeline=True))

    launch = action("r1-8-start", "flight")
    claim = action("claim", "owned")
    launch.update(observedHud=workload["entry"], firstBattleFrameNs=None)
    claim.update(before=first["button"], after=first["after"], alreadyOwned=first["button"] == "OWNED",
                 firstOwnedNs=None, ownedWithin750ms=None, durableWriteNs=None)
    return dict(version=health["version"], pid=health["pid"], startUtc=health["startUtc"],
                modulePin=health["moduleSha256"], frequency=frequency, boot=boot, launch=launch, claim=claim)


def replay(source, pin, oracle):
    soak = run_path(str(DESKTOP / "soak/run.py"))
    result = soak["replay"](source, pin, oracle)
    plan = result["plan"]
    require(plan["route"] == "fall_pack", "wrong route")
    inventory = soak["pinned"](source / "report.json", pin)["inventory"]
    files = {}

    def raw(name):
        data = (source / name).read_bytes()
        files[name] = sha256(data).hexdigest()
        require(files[name] == inventory[name], "changed " + name)
        return data

    trace = json.loads(raw("play/capture.json"))
    probe = plan["kind"] == "diagnostic"
    meter = json.loads(raw("play/tmp/frame-meter.json")) if probe else None
    observer = json.loads(raw("display/observer.json"))
    display = json.loads(raw("display/report.json"))
    require(display["presentMon"] and not display["presentMonError"], "no valid PresentMon trace")
    summary = analyze(trace, result["workload"], display["presentMon"], raw("display/present.csv"),
                      observer["frequency"], meter, result["detailed"])
    return dict(schema="nova.starfall.claim-cost.v1", kind=plan["kind"], reportPin=pin,
                files=files, **summary)


def brief(action):
    window = action["after750ms"]
    pm = window["presentation"]
    result = dict(calls=pm["calls"], dropped=pm["dropped"], observedAfterMs=action["observationOffsetNs"]/1e6)
    if pm["displayGap"]:
        result["maxDisplayGapMs"] = pm["displayGap"]["maximumNs"]/1e6
    if frames := window["frames"]:
        result.update(releaseFrame=action["up"]["frame"]["index"], frames=frames["count"])
        if frames["count"]:
            frame = frames["longest"]
            result.update(peakFrame=frame["index"], peakStartMs=frame["offsetNs"]["Start"]/1e6,
                          workMs=frame["work"]["wallNs"]/1e6,
                          updateMs=frame["phases"]["UpdateToSubmit"]["wallNs"]/1e6,
                          nativeMs=frame["phases"]["SubmitToDraw"]["wallNs"]/1e6,
                          windowGcPauseMs=frames["counters"]["gcPauseNs"]/1e6)
    return result


def main():
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("source", "oracle", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    source, output, oracle = args.source.resolve(), args.out.resolve(), args.oracle.resolve()
    require(not output.exists() and not any(output.is_relative_to(d) for d in (source, oracle, DESKTOP.parents[2])),
            "expected a new external report")
    result = replay(source, args.pin, oracle)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(result, stream, allow_nan=False, indent=2)
        stream.write("\n")
    print(json.dumps(dict(pin=sha256(output.read_bytes()).hexdigest(), kind=result["kind"],
                          version=result["version"], launch=brief(result["launch"]), claim=brief(result["claim"]),
                          alreadyOwned=result["claim"]["alreadyOwned"], ownedWithin750ms=None)))


if __name__ == "__main__":
    main()
