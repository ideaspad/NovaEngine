"""Supplement the replayed PLPORT-01 budget and soak matrix with fixed action windows."""
import argparse
from collections import Counter
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "intervals")]
import tails
import soak_rounds

aggregate, budget = tails.aggregate, tails.budget
parse, pin, require, ns = tails.parse, tails.pin, tails.require, tails.ns
BOUNDS = {
    "starfall": ("r2-death-start-down", "r6-5-lane-8-up", 86, 4),
    "starport": ("port-0007-zh-down", "port-0029-land-up", 190, 6),
}


def action_window(game, steps, window, foreground):
    first, last, count, captures = BOUNDS[game]
    names = [step["name"] for step in steps]
    require(names.count(first) == names.count(last) == 1, "missing or ambiguous action boundary")
    chosen = steps[names.index(first):names.index(last)+1]
    require(len(chosen) == count and len({s["name"] for s in chosen}) == count
            and sum(s["op"] == "capture" for s in chosen) == captures, "unexpected action count")
    start, end = ns(chosen[0]["start"]), ns(chosen[-1]["time"])
    require(window[0] <= start < end <= window[1], "outside original budget")
    require(sum(a <= start and end <= b for a, b in foreground) == 1, "not one foreground segment")
    operations = []
    previous, held = start, None
    for step in chosen:
        op, name, xy = step["op"], step["name"], step.get("logical")
        require(previous <= ns(step["start"]) <= ns(step["time"]), "out-of-order action")
        previous = ns(step["time"])
        if op == "capture":
            require(held is None and xy is None, "unexpected capture")
        else:
            require(isinstance(xy, list) and len(xy) == 2 and all(type(v) is int for v in xy),
                    "missing logical coordinates")
            if op == "down":
                require(held is None and name.endswith("-down"), "unexpected press")
                held = (name.removesuffix("-down") + "-up", xy)
            else:
                require(op == "up" and held == (name, xy), "unpaired release or interruption")
                held = None
        operations.append([op, name, xy])
    require(held is None and chosen[0]["op"] == "down" and chosen[-1]["op"] == "up", "bad endpoints")
    return [start, end], operations


def match(games, game, actions):
    group = games.setdefault(game, dict(actions=actions, actionsPin=pin(aggregate.encode(actions))))
    require(group["actions"] == actions, "different actions in " + game)
    return group["actionsPin"]


def measure(stream, rows, bounds):
    stats, events, _ = budget.select(rows, [bounds], frames=True)
    require(stats["intervals"] > 0, "missing intervals for " + stream)
    key = "presentNs" if stream == "presentCall" else "displayedNs"
    stats.update(firstRecord=events[0]["record"], lastRecord=events[-1]["record"],
                 headMs=(events[0][key] - bounds[0]) / 1e6, tailMs=(bounds[1] - events[-1][key]) / 1e6)
    if stream == "presentCall":
        stats.update(dropped=sum(e["dropped"] for e in events), unknown=0)
    return stats


def trial(path, row, sequence, games, *, soak=False):
    """Called only after aggregate.load has checked this report and its complete inventory."""
    raw = path.read_bytes()
    require(pin(raw) == row["reportPin"], "changed session report")
    report = parse(raw)
    result = report["result"]

    def data(name):
        content = (path.parent / name).read_bytes()
        require(pin(content) == report["inventory"][name], "changed " + name)
        return content

    trace = parse(data("play/capture.json"))
    observer = parse(data("display/observer.json"))
    screen = parse(data("display/report.json"))
    pm = screen["presentMon"]
    require(not row["presentMonError"] and pm and pm["osDisplay"] and not pm["unknown"]
            and trace["pid"] == observer["pid"] == screen["pid"], "missing or mixed display timing")
    period, perf = result["period"], result["performance"]
    window, active = budget.windows(period["start"], period["warmup"], period["duration"],
                                    result["workload"]["foreground"])
    require(window == perf["windowNs"] and active == perf["foregroundNs"], "changed foreground")
    game = aggregate.ROUTES[row["route"]][0]
    streams = {}
    if soak:
        spans, actions = soak_rounds.prefix(game, trace["steps"], window, active)
        bounds = [spans[0][0], spans[-1][1]]
        streams.update(throughRound=soak_rounds.PREFIXES[game][2], selectedForegroundNs=spans,
                       activeMs=budget.span(spans) / 1e6, originalWindowActionsPin=row["windowActionsPin"],
                       originalWindowActions=sum(window[0] <= ns(s["start"]) <= window[1] for s in trace["steps"]))
    else:
        bounds, actions = action_window(game, trace["steps"], window, active)
    actions_pin = match(games, game, actions)
    csv = data("display/present.csv")
    require(pin(csv) == screen["files"]["present.csv"], "wrong CSV")
    calls, visible = tails.records(csv, observer["frequency"], trace["pid"],
                                   int(pm["swapChain"], 16), ns(trace["closeTime"]))
    require(len(calls) == pm["rows"] and len(visible) == len(calls) - pm["dropped"], "wrong record count")
    for key, rows in (("presentCall", calls), ("osDisplay", visible)):
        tails.summarize(key, rows, active, window, row["foreground"][key], trace["steps"])
        streams[key] = soak_rounds.measure(key, rows, spans) if soak else measure(key, rows, bounds)
    return dict(route=row["route"], version=row["version"], round=sequence, reportPin=row["reportPin"],
                pid=trace["pid"], csvPin=screen["files"]["present.csv"], actionsPin=actions_pin,
                originalWindowNs=window, foregroundNs=active, actionWindowNs=bounds,
                durationMs=(bounds[1] - bounds[0]) / 1e6, **streams)


def run(index, index_pin, out, check=None, *, soak=False):
    index, out = index.resolve(strict=True), out.resolve()
    require(isinstance(index_pin, str) and len(index_pin) == 64, "missing index pin")
    require(not out.is_relative_to(aggregate.ROOT) and out != index, "use a separate external JSON file")
    trials, games, counts = [], {}, Counter()
    period = "soak" if soak else "budget"

    def inspect(path, row):
        if row["window"] == period:
            key = row["route"], row["version"]
            counts[key] += 1
            trials.append(trial(path, row, counts[key], games, soak=soak))

    # The callback receives the original verified path. It never invokes the live or replay drivers.
    matrix = aggregate.aggregate(index, not soak, out, index_pin=index_pin, replay=inspect)
    expected = {(route, version): (1 if soak else 3) for route in aggregate.ROUTES for version in ("A", "B")}
    size = matrix["reports"]
    if soak:
        require(size == 40 and counts == expected and matrix["completeMatrix"], "expected eight full soaks")
        schema = "nova.play.windows.soak-rounds.v1"
    else:
        require(size in (32, 40) and counts == expected
                and all(g["missing"] == ({"soak": 1} if size == 32 else {}) for g in matrix["matrix"]),
                "expected eight cold launch groups, 24 budgets and either zero or eight soak reports")
        schema = "nova.play.windows.action-window.v1"
    raw = aggregate.encode(dict(schema=schema, indexPin=index_pin,
                                publicPin=matrix["publicPin"], sourceReports=size, games=games, trials=trials,
                                physicalDisplay=None, releaseApproval=None))
    if check is None:
        with out.open("xb") as f:
            f.write(raw)
    else:
        require(check == pin(raw) and raw == out.read_bytes(), "different action window comparison")
    return dict(pin=pin(raw), sourceReports=size, trials=len(trials))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--index", type=Path, required=True)
    parser.add_argument("--index-pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--check")
    parser.add_argument("--soak", action="store_true", help="compare fixed prefixes across all eight 30-minute runs")
    args = parser.parse_args()
    print(json.dumps(run(args.index, args.index_pin, args.out, args.check, soak=args.soak)))
