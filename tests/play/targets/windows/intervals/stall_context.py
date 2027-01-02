"""Relate long, verified Windows display intervals to API calls and bracketing CLR reads."""
import argparse
from bisect import bisect_left, bisect_right
import csv
from io import StringIO
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tails

require, pin, parse = tails.require, tails.pin, tails.parse


def read_clock(row, frequency):
    values = row["values"]
    return dict(beginNs=row["begin"] * tails.SECOND // frequency, endNs=row["end"] * tails.SECOND // frequency,
                allocated=values["dotnet.gc.heap.total_allocated"], pause=values["dotnet.gc.pause.time"],
                gc=[values["dotnet.gc.collections/gc.heap.generation=gen" + str(i)] for i in range(3)])


def bracket(samples, segment, start, stop):
    """Do not assign a sample delta to one frame or borrow across a suspension."""
    lo, hi = segment
    i = bisect_right(samples, start, key=lambda row: row["endNs"]) - 1
    j = bisect_left(samples, stop, key=lambda row: row["beginNs"])
    if i < 0 or j == len(samples) or samples[i]["beginNs"] < lo or samples[j]["endNs"] > hi:
        return None
    a, b = samples[i], samples[j]
    gc = [y-x for x, y in zip(a["gc"], b["gc"], strict=True)]
    pause, alloc = b["pause"] - a["pause"], b["allocated"] - a["allocated"]
    require(len(gc) == 3 and min(gc) >= 0 and math.isfinite(pause) and pause >= 0 and alloc >= 0,
            "invalid cumulative counter delta")
    return dict(before=a, after=b, readingsBetween=j-i-1, pauseMs=pause*1000, allocatedBytes=alloc,
                collections=gc)


def calls_between(gap, rows, frequency, pid):
    first, last = gap["first"], gap["last"]
    a, b = first["record"], last["record"]
    require(1 <= a < b <= len(rows) and b-a-1 == gap["interveningRecords"], "bad data record range")
    calls = []
    for number in range(a, b+1):
        row = rows[number-1]
        stamp = int(row["QPCTime"]) * tails.SECOND // frequency
        shown = tails.budget.display_timing.display_stamp(row, stamp)
        api = float(row["msInPresentAPI"]) * 1e6
        require(int(row["ProcessID"]) == pid and math.isfinite(api) and api >= 0,
                "wrong process or API duration")
        if number in (a, b):
            endpoint = first if number == a else last
            require(shown is not None and shown == endpoint["displayedNs"]
                    and stamp == endpoint["presentNs"] and row["PresentMode"] == endpoint["mode"],
                    "different display endpoint")
        else:
            require(row["Dropped"] == "1" and shown is None, "omitted display")
        require(not calls or calls[-1]["presentNs"] < stamp, "unordered calls")
        calls.append(dict(record=number, presentNs=stamp, apiNs=round(api), displayedNs=shown,
                          mode=row["PresentMode"], dropped=row["Dropped"] == "1"))
    return calls


def explain(gap, rows, frequency, pid, active, samples):
    calls = calls_between(gap, rows, frequency, pid)
    first, last = calls[0], calls[-1]
    segment = active[gap["foregroundIndex"]]
    start, end = first["displayedNs"], last["displayedNs"]
    require(segment[0] <= start < end <= segment[1] and end-start == gap["intervalNs"],
            "not one active interval")
    gaps = [b["presentNs"] - a["presentNs"] for a, b in zip(calls, calls[1:])]
    longest = gaps.index(max(gaps))
    return dict(gap, calls=calls, largestCallSpacingNs=gaps[longest],
                largestSpacingAfterRecord=calls[longest]["record"], maxApiNs=max(v["apiNs"] for v in calls),
                earlierSubmission=first["presentNs"] < segment[0],
                runtime=bracket(samples, segment, first["presentNs"], end))


def inspect(directory, expected):
    series = tails.analyze(directory, expected, include_slow=True)
    raw = (directory / "report.json").read_bytes()
    require(pin(raw) == expected, "changed source report")
    inventory = parse(raw)["inventory"]
    runtime = tails.budget.collect.verify(directory / "runtime", inventory["runtime/report.json"],
                                          directory / "play/capture.json", inventory["play/capture.json"],
                                          profile="pack" if series["route"].endswith("_pack") else "preview")
    data = (directory / "runtime/counters.jsonl").read_bytes()
    require(pin(data) == runtime["streamPin"] == inventory["runtime/counters.jsonl"], "changed counter log")
    readings = [tails.budget.collect.decode(line) for line in data.splitlines()]
    header = readings[0]
    hz = header["frequency"]
    require(header == runtime["process"] and hz == series["frequency"] and header["pid"] == series["pid"],
            "different runtime process or clock")
    samples = [read_clock(row, hz) for row in readings if "values" in row]
    require(samples and all(x["beginNs"] <= x["endNs"] for x in samples)
            and all(a["endNs"] <= b["beginNs"] for a, b in zip(samples, samples[1:])), "invalid CLR samples")
    raw = (directory / "display/present.csv").read_bytes()
    require(pin(raw) == series["csvPin"], "changed presentation rows")
    rows = list(csv.DictReader(StringIO(raw.decode("utf-8-sig"))))
    stream = series["streams"]["osDisplay"]
    stats = stream["statistics"]
    details = [explain(gap, rows, hz, series["pid"], series["foregroundNs"], samples)
               for gap in stream["longest"]]
    require(sum(d["intervalNs"] > 100_000_000 for d in details) == stats["over100ms"], "missing long gaps")
    return dict(schema="nova.play.windows.stall-context.v1", reportPin=expected, publicPin=series["publicPin"],
                route=series["route"], version=series["version"], window=series["window"],
                pid=series["pid"], frequency=hz, csvPin=series["csvPin"], streamPin=runtime["streamPin"],
                foregroundNs=series["foregroundNs"], windowNs=series["windowNs"], statistics=stats, gaps=details)


def main():
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("--source", type=Path, required=True)
    cli.add_argument("--pin", required=True)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--check")
    args = cli.parse_args()
    source, out = args.source.resolve(strict=True), args.out.resolve()
    require(not out.is_relative_to(source) and not out.is_relative_to(tails.aggregate.ROOT),
            "choose a separate external file")
    result = inspect(source, args.pin)
    data = tails.aggregate.encode(result)
    if args.check is None:
        with out.open("xb") as file:
            file.write(data)
    else:
        require(args.check == pin(data) and out.read_bytes() == data, "different stall context")
    print(json.dumps(dict(pin=pin(data), reportPin=args.pin, over100ms=result["statistics"]["over100ms"])))


if __name__ == "__main__":
    main()
