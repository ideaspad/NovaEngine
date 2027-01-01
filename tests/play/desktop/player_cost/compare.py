"""Recheck a pinned player_cost pair and compare only the common action span."""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run
from display_timing import distribution, intervals, require

budget = run.load("paired_budget", run.DESKTOP / "soak_metrics/budget.py")


def bounds(trace, fall):
    first, last = ("launch-down", "retry") if fall else ("zh-down", "settled")
    steps = trace["steps"]
    names = [s["name"] for s in steps]
    require(names.count(first) == names.count(last) == 1, "ambiguous actions")
    left, right = names.index(first), names.index(last)
    require(left < right, "reversed actions")
    actions = [(s["name"], s["op"], s.get("logical")) for s in steps[left:right + 1]]
    return round(steps[left]["start"] * 1e9), steps[right]["observedNs"], actions


def sample(stamps, start, end, name="intervals"):
    require(start < end, "empty span")
    values = [s for s in stamps if start <= s <= end]
    require(len(values) >= 2, f"insufficient observations for {name}")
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


def observations(folder, trace, start, end, display_pin, visible=None):
    # counters() has replayed this exact report, including the per-process proof.
    report = run.routes.pinned(folder / "report.json", display_pin)
    require(report["presentMon"] and not report["presentMonError"],
            report["presentMonError"] or "no PresentMon data")
    require(("visible" in report) == (visible is not None), "different display evidence")
    require(all(end < a or start > b for a, b in report.get("suspensionsNs", [])),
            "workload crosses a suspension")
    def recorded(name):
        return run.routes.pinned(folder / name, report["files"][name])

    freq = recorded("observer.json")["frequency"]
    calls, displays = budget.present(folder / "present.csv", trace, freq, report)
    data = dict(presentCall=sample([t for t, *_ in calls], start, end, "presentCall"),
                dropped=sum(d for t, _, _, (d, _) in calls if start <= t <= end))
    if visible is not None:
        require(displays is not None, "no verified visible display intervals")
    if displays is not None and (trace["divisor"] == 1 or visible is not None):
        data["osDisplay"] = sample([t for t, *_ in displays], start, end, "osDisplay")
    if visible is not None:
        data["displayPin"] = display_pin
        return data
    compositor = report.get("compositor") or {}
    if compositor.get("composition") and not compositor.get("error") and not compositor.get("interrupted"):
        frames = recorded("compositor.json")["frames"]
        data["composition"] = sample([t for t, _ in frames], start, end, "composition")
    client = report.get("clientObservations") or {}
    if client and not client.get("error") and not client.get("interrupted"):
        frames = recorded("client.json")["frames"]
        changes = [t for i, (_, t, h) in enumerate(frames) if i and h != frames[i - 1][2]]
        data["clientChange"] = sample(changes, start, end, "clientChange")
    require(set(data) & {"osDisplay", "composition", "clientChange"}, "no visible observation")
    return data


def compare(out, pin, *, visible=None):
    report = run.routes.pinned(out / "report.json", pin)
    require(report["schema"] == "nova.play.player-cost.v1" and report["game"] in ("Starport", "Starfall"),
            "wrong schema or game")
    run.check_recording(report, visible)
    inputs = report["inputs"]
    extra = {}
    if visible is not None:
        run.check_build(report["game"], inputs, visible)
        require(report["route"]["inputs"] == inputs and set(report["route"]["cases"]) ==
                set(report["meters"]) == {"baseline", "staged", "cold"}, "different paired inputs or cases")
        extra = dict(visible=run.proof_pins(visible), physicalDisplay=None)
    fall = report["game"] == "Starfall"
    cases = ("a8", "b8") if fall else ("baseline", "cold")
    result = {}
    checks = [*zip(cases, "AB", strict=True)]
    if visible is not None:
        checks.insert(1, ("staged", "A"))
    for case, version in checks:
        capture = (out / "captures" if fall else out) / case / "capture.json"
        folder = out / "meters" / case
        meter = run.counters(folder, capture, visible=visible, inputs=inputs)
        require(meter == report["meters"][case] and meter["version"] == version, "different case")
        trace = run.routes.pinned(capture, meter["capturePin"])
        if visible is not None:
            row = report["route"]["cases"][case]
            require(row["version"] == version and row["capturePin"] == meter["capturePin"]
                    and row["pid"] == meter["pid"] and row["healthPin"] == trace["healthPin"],
                    "different recorded route")
            if case == "staged":
                continue
        start, end, actions = bounds(trace, fall)
        identity = (actions, trace["canvas"], trace["size"])
        if version == "A":
            baseline = identity
        require(identity == baseline, "different workload")
        result[version] = dict(case=case, actions=len(actions), elapsedMs=(end - start) / 1e6,
                               processPeakBytes=meter["peakWorkingSetBytes"],
                               managed=runtime_window(folder / "runtime", start, end),
                               **observations(folder / "display", trace, start, end, meter["displayPin"], visible))
    require(result["A"].keys() == result["B"].keys(), "different observation methods")
    return dict(game=report["game"], reportPin=pin, cases=result, **extra)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(allow_abbrev=False, description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--report-pin", required=True)
    run.add_visible_args(parser)
    args = parser.parse_args()
    print(json.dumps(compare(args.out, args.report_pin, visible=run.visible_proof(args)), indent=2, allow_nan=False))
