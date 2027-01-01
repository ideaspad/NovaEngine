"""Offline alignment of one game handoff with its native submission and visible observation."""
from pathlib import Path
from runpy import run_path

SUMMARY = run_path(str(Path(__file__).resolve().parents[1] / "performance/summarize.py"))
require = SUMMARY["require"]
LABELS = ("update", "navigate", "request", "provider", "advanced", "endFrame", "build", "verify",
          "readHangar", "readDone", "verified", "published", "handoff", "missionDraw", "missionDrawDone",
          "navigationDrawDone", "updated", "presented")


def split(clock, meter, trace, index):
    row = meter["rows"][index]
    frequency = meter["frequency"]
    ticks = clock["stamps"]
    require(clock["schema"] == "nova.starfall.launch-clock.v1" and type(clock["pid"]) is int
            and clock["pid"] == meter["pid"] == trace["pid"] and clock["startUtc"] == meter["startUtc"]
            and clock["frequency"] == frequency and type(clock["completion"]) is int
            and clock["completion"] == row["Completion"], "different process, clock or completion")
    require(clock["position"] == len(ticks) == len(LABELS) and all(type(v) is int and v > 0 for v in ticks)
            and ticks == sorted(ticks) and row["Update"] <= ticks[0] <= ticks[-2] <= row["Submit"]
            and row["Surface"] <= ticks[-1] <= row["Presented"], "markers outside launch frame")
    points = dict(zip(LABELS, ticks, strict=True))

    def interval(a, b):
        return (points[b]-points[a]) * 10**9 // frequency

    return dict(index=index, completion=row["Completion"], stamps=points,
                segmentsNs={a: interval(a, b) for a, b in zip(LABELS[:-2], LABELS[1:-1])},
                spansNs=dict(update=interval("update", "updated"), endFrame=interval("endFrame", "published"),
                             verify=interval("verify", "verified"), readHangar=interval("readHangar", "readDone"),
                             missionDraw=interval("missionDraw", "missionDrawDone")))


def delta(a, b):
    return round((b - a) * 10**9)


def visible(steps, match, row, freq):
    if match is None:
        return None
    up = steps["launch-up"]
    sample = steps[match]
    require(sample["op"] == "capture" and sample["start"] >= up["time"]
            and sample["time"] >= row["Submit"]/freq, "visible flight predates input or submission")
    return dict(name=match, afterReleaseNs=delta(up["time"], sample["time"]),
                afterSubmitNs=delta(row["Submit"]/freq, sample["time"]),
                afterNativeReturnNs=delta(row["Draw"]/freq, sample["time"]),
                captureNs=delta(sample["start"], sample["time"]))


def analyze(clock, meter, trace, match):
    detail = SUMMARY["evaluate_detailed"](meter, trace)
    events = detail["inputs"]
    require(not detail["incompleteInputs"] and [e["name"] for e in events[:2]] == ["launch-down", "launch-up"],
            "missing launch gesture")
    launch = detail["inputFrames"]["launch-up"]
    index = launch["index"]
    rows, freq = meter["rows"], meter["frequency"]
    row = rows[index]
    require(0 < index < len(rows)-1 and index == events[1]["frameIndex"]
            and rows[index-1]["Completion"] < row["Completion"] < rows[index+1]["Completion"],
            "missing adjacent submissions")
    steps = {s["name"]: s for s in trace["steps"]}
    up, obs = steps["launch-up"], trace["observations"][0]
    frame = split(clock, meter, trace, index)
    return dict(frame=frame, launch=launch, visible=visible(steps, match, row, freq), inputs=events,
                startup=detail["startup"], firstFrame=detail["firstFrame"], whole=detail["whole"],
                timelineNs=dict(send=delta(up["start"], up["time"]),
                                sendStartToFrame=delta(up["start"], row["Start"]/freq),
                                releaseToFrame=delta(up["time"], row["Start"]/freq),
                                previousEndToFrame=delta(rows[index-1]["End"]/freq, row["Start"]/freq),
                                releaseToSubmit=delta(up["time"], row["Submit"]/freq),
                                releaseToPresented=delta(up["time"], frame["stamps"]["presented"]/freq),
                                previousFrame=delta(rows[index-1]["Start"]/freq, rows[index-1]["End"]/freq),
                                gapAfter=delta(row["End"]/freq, rows[index+1]["Start"]/freq),
                                firstObservation=delta(obs["start"], obs["time"])))
