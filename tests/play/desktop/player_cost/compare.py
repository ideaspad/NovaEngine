"""Recheck a pinned player_cost pair and compare only the common action span."""
import argparse
import csv
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run
from display_timing import distribution, intervals, require


def bounds(trace, fall):
    first, last = ("launch-down", "retry") if fall else ("zh-down", "settled")
    steps = trace["steps"]
    names = [s["name"] for s in steps]
    require(names.count(first) == names.count(last) == 1, "ambiguous actions")
    left, right = names.index(first), names.index(last)
    require(left < right, "reversed actions")
    actions = [(s["name"], s["op"], s.get("logical")) for s in steps[left:right + 1]]
    return round(steps[left]["start"] * 1e9), steps[right]["observedNs"], actions


def sample(stamps, start, end):
    require(start < end, "empty span")
    values = [s for s in stamps if start <= s <= end]
    require(len(values) >= 2, "insufficient observations")
    return dict(headMs=(values[0] - start) / 1e6, tailMs=(end - values[-1]) / 1e6,
                **distribution(intervals(values)))


def runtime_window(folder, start, end):
    # Cumulative counters sampled about every 250 ms. Enclose the entire operation.
    raw = (folder / "counters.jsonl").read_bytes()
    header, *rows, footer = map(json.loads, raw.splitlines())
    require(footer["lost"] == 0, "lost samples")
    hz = header["frequency"]
    lower = [s for s in rows if s["end"] * 10**9 <= start * hz][-1]
    upper = next(s for s in rows if s["begin"] * 10**9 >= end * hz)

    def delta(key):
        key = "dotnet.gc." + key
        return upper["values"][key] - lower["values"][key]

    return dict(leadMs=(start - lower["begin"] * 1e9 / hz) / 1e6,
                tailMs=(upper["end"] * 1e9 / hz - end) / 1e6,
                allocatedBytes=delta("heap.total_allocated"), pauseMs=delta("pause.time") * 1000,
                collections=[delta(f"collections/gc.heap.generation=gen{i}") for i in range(3)])


def observations(folder, trace, start, end):
    report = json.loads((folder / "report.json").read_bytes())
    require(report["presentMon"] and not report["presentMonError"], "no PresentMon data")
    freq = json.loads((folder / "observer.json").read_bytes())["frequency"]
    calls, displays, dropped = [], [], 0
    with (folder / "present.csv").open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            stamp = int(row["QPCTime"]) * 10**9 // freq
            calls.append(stamp)
            if row["Dropped"] == "1":
                dropped += start <= stamp <= end
            elif report["presentMon"]["osDisplay"]:
                displays.append(stamp + round(float(row["msUntilDisplayed"]) * 1e6))
    data = dict(presentCall=sample(calls, start, end), dropped=dropped)
    if trace["divisor"] == 1 and displays:
        data["osDisplay"] = sample(displays, start, end)
    compositor = report.get("compositor") or {}
    if compositor.get("composition") and not compositor.get("error") and not compositor.get("interrupted"):
        frames = json.loads((folder / "compositor.json").read_bytes())["frames"]
        data["composition"] = sample([t for t, _ in frames], start, end)
    client = report.get("clientObservations") or {}
    if client and not client.get("error") and not client.get("interrupted"):
        frames = json.loads((folder / "client.json").read_bytes())["frames"]
        changes = [t for i, (_, t, h) in enumerate(frames) if i and h != frames[i - 1][2]]
        data["clientChange"] = sample(changes, start, end)
    require(set(data) & {"osDisplay", "composition", "clientChange"}, "no visible observation")
    return data


def compare(out, pin):
    report = run.routes.pinned(out / "report.json", pin)
    require(report["schema"] == "nova.play.player-cost.v1", "wrong schema")
    fall = report["game"] == "Starfall"
    cases = ("a8", "b8") if fall else ("baseline", "cold")
    result = {}
    for case, version in zip(cases, "AB", strict=True):
        capture = (out / "captures" if fall else out) / case / "capture.json"
        folder = out / "meters" / case
        meter = run.counters(folder, capture)
        require(meter == report["meters"][case] and meter["version"] == version, "different case")
        trace = run.routes.pinned(capture, meter["capturePin"])
        start, end, actions = bounds(trace, fall)
        identity = (actions, trace["canvas"], trace["size"])
        if version == "A":
            baseline = identity
        require(identity == baseline, "different workload")
        result[version] = dict(case=case, actions=len(actions), elapsedMs=(end - start) / 1e6,
                               processPeakBytes=meter["peakWorkingSetBytes"],
                               managed=runtime_window(folder / "runtime", start, end),
                               **observations(folder / "display", trace, start, end))
    require(result["A"].keys() == result["B"].keys(), "different observation methods")
    return dict(game=report["game"], reportPin=pin, cases=result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(allow_abbrev=False, description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--report-pin", required=True)
    args = parser.parse_args()
    print(json.dumps(compare(args.out, args.report_pin), indent=2, allow_nan=False))
