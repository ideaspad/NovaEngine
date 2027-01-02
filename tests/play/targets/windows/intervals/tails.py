"""PLPORT-01. Trace foreground interval tails back to a replayed PresentMon export."""
import argparse
from bisect import bisect_left, bisect_right
import csv
import json
from heapq import nlargest
from io import StringIO
from pathlib import Path
import sys

PLAY = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(Path(__file__).resolve().parent.parent / "comparison"),
                str(PLAY / "desktop/soak_metrics")]
import aggregate
import budget

require, pin, parse = aggregate.require, aggregate.pin, aggregate.parse
ns, SECOND = budget.ns, budget.SECOND
TOP = 5


def records(raw, frequency, pid, chain, close):
    """Keep 1-based data record IDs, including dropped calls. No synthetic display stamps."""
    require(type(frequency) is int and frequency > 0, "bad QPC frequency")
    calls, displayed = [], []
    previous = -1
    for i, row in enumerate(csv.DictReader(StringIO(raw.decode("utf-8-sig"))), 1):
        require(None not in row and None not in row.values() and int(row["ProcessID"]) == pid
                and row["Runtime"] == "DXGI", "mixed or incomplete presentation record")
        stamp = int(row["QPCTime"]) * SECOND // frequency
        require(stamp > previous, "out-of-order QPC")
        previous = stamp
        if stamp >= close:
            continue
        require(int(row["SwapChainAddress"], 16) == chain > 0, "wrong swap chain")
        shown = budget.display_timing.display_stamp(row, stamp)
        dropped = row["Dropped"] == "1"
        require(shown is not None or dropped, "no timestamp on a non-dropped call")
        point = dict(record=i, presentNs=stamp, displayedNs=shown, dropped=dropped, mode=row["PresentMode"])
        calls.append((stamp, stamp, 0, point))
        if not dropped:
            require(not displayed or shown > displayed[-1][0], "out-of-order display")
            displayed.append((shown, shown, 0, point))
    return calls, displayed


def summarize(stream, samples, active, window, expected, events, *, include_slow=False):
    """Recompute the entire measured stream before selecting intervals to inspect."""
    actual, selected, pairs = budget.select(samples, active, frames=True)
    if stream == "presentCall":
        actual.update(dropped=sum(p["dropped"] for p in selected), unknown=0)
    require(actual == expected, "not the original foreground statistics")
    key = "presentNs" if stream == "presentCall" else "displayedNs"
    start, end = window
    times = [ns(s["time"]) for s in events]
    require(times == sorted(times), "unordered action timeline")
    lefts = [a for a, _ in active]
    blocks = [[] for _ in range((end - start + 60 * SECOND - 1) // (60 * SECOND))]
    for pair in pairs:
        # Assign once by interval start. Never cut a pair crossing a minute boundary.
        blocks[(pair[1][key] - start) // (60 * SECOND)].append(pair[0])

    def detail(pair):
        length, before, after = pair
        a, b = before[key], after[key]
        group = bisect_right(lefts, a) - 1
        require(group >= 0 and b <= active[group][1], "crossed foreground boundary")
        lo, hi = active[group]
        # Only include actual completed operations. A nearby event does not imply causation.
        i, j = bisect_left(times, a), bisect_right(times, b)
        adjacent = [dict(name=events[k]["name"], op=events[k]["op"], endOffsetNs=times[k]-a)
                    for k in range(max(0, i-1), min(len(times), j+1)) if lo <= times[k] <= hi]
        return dict(foregroundIndex=group, offsetNs=a-start, intervalNs=length,
                    first=before, last=after, interveningRecords=after["record"]-before["record"]-1,
                    adjacent=adjacent)

    count = max(TOP, actual["over100ms"]) if include_slow else TOP
    return dict(statistics=actual,
                minutes=[dict(minute=i+1, intervals=len(gaps), topNs=max(gaps, default=None),
                              over50ms=sum(v > 50_000_000 for v in gaps),
                              over100ms=sum(v > 100_000_000 for v in gaps)) for i, gaps in enumerate(blocks)],
                longest=[detail(p) for p in nlargest(count, pairs, key=lambda item: item[0])])


def analyze(directory, report_pin, *, include_slow=False):
    directory = directory.resolve(strict=True)
    path = directory / "report.json"
    raw = path.read_bytes()
    require(pin(raw) == report_pin, "wrong report pin")
    report = parse(raw)
    result = report["result"]
    plan = result["plan"]
    # Reuse the signed-off matrix reader, including the profile-specific visible chain.
    row = aggregate.load(path, report_pin, plan["publicPin"], {}, [])
    fg = row["foreground"]
    require(not row["presentMonError"] and fg["osDisplay"] and fg["presentCall"]
            and fg["osDisplay"]["intervals"] > 0, "missing full display series")

    def data(name):
        item = (directory / name).read_bytes()
        require(pin(item) == report["inventory"][name], "changed raw input " + name)
        return item

    trace = parse(data("play/capture.json"))
    observer = parse(data("display/observer.json"))
    screen = parse(data("display/report.json"))
    csv_bytes = data("display/present.csv")
    pm = screen["presentMon"]
    require(trace["pid"] == observer["pid"] == screen["pid"] and not pm["unknown"]
            and pin(csv_bytes) == screen["files"]["present.csv"], "missing or mismatched observer")
    period = result["period"]
    window, active = budget.windows(period["start"], period["warmup"], period["duration"],
                                    result["workload"]["foreground"])
    perf = result["performance"]
    require(window == perf["windowNs"] and active == perf["foregroundNs"], "changed measurement ranges")
    calls, displays = records(csv_bytes, observer["frequency"], trace["pid"],
                              int(pm["swapChain"], 16), ns(trace["closeTime"]))
    require(len(calls) == pm["rows"] and len(displays) == len(calls)-pm["dropped"], "row count mismatch")
    streams = {name: summarize(name, rows, active, window, fg[name], trace["steps"],
                               include_slow=include_slow)
               for name, rows in (("presentCall", calls), ("osDisplay", displays))}
    return dict(schema="nova.play.windows.intervals.v1", route=row["route"], version=row["version"],
                window=row["window"], publicPin=plan["publicPin"], reportPin=report_pin, pid=trace["pid"],
                csvPin=pin(csv_bytes), frequency=observer["frequency"], windowNs=window, foregroundNs=active,
                streams=streams)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--check")
    args = parser.parse_args()
    root, out = args.source.resolve(strict=True), args.out.resolve()
    require(not out.is_relative_to(root) and not out.is_relative_to(aggregate.ROOT),
            "choose a separate external file")
    result = analyze(root, args.pin)
    raw = aggregate.encode(result)
    if args.check is None:
        with out.open("xb") as f:
            f.write(raw)
    else:
        require(args.check == pin(raw) and out.read_bytes() == raw, "different interval review")
    print(json.dumps(dict(pin=pin(raw), reportPin=args.pin)))


if __name__ == "__main__":
    main()
