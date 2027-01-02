"""Fixed action prefixes in the previously verified PLPORT-01 half-hour runs."""
from bisect import bisect_left, bisect_right
from collections import Counter

# The action-window driver imports the same verifier before loading this module.
from tails import budget, ns, require


# First observation, last action, completed input sequences, taps, captures, interruptions.
# The Starport endpoint is button release, not the later landing animation.
PREFIXES = {
    "starfall": ("hangar", "r72-5-result", 72, 601, 83, 8),
    "starport": ("port-0001-pad", "port-0347-land-up", 347, 1388, 78, 10),
}


def prefix(game, steps, window, foreground):
    first, last, _, taps, captures, pauses = PREFIXES[game]
    names = [step["name"] for step in steps]
    require(names and names[0] == first and names.count(first) == names.count(last) == 1,
            "missing or ambiguous soak endpoint")
    chosen = steps[:names.index(last) + 1]
    counts = Counter(s["op"] for s in chosen)
    require(counts == dict(down=taps, up=taps, capture=captures, minimize=pauses, restore=pauses)
            and len(set(names[:len(chosen)])) == len(chosen), "different soak workload")
    require(chosen[0]["op"] == "capture" and chosen[-1]["op"] == ("capture" if game == "starfall" else "up"),
            "different endpoint operation")
    start, end = ns(chosen[0]["start"]), ns(chosen[-1]["time"])
    require(window[0] <= start < end <= window[1], "outside original soak window")

    actions, spans = [], []
    previous, visible, held = start, start, None
    for step in chosen:
        begin, finish = ns(step["start"]), ns(step["time"])
        require(previous <= begin <= finish, "out-of-order soak action")
        previous = finish
        op, name, xy = step["op"], step["name"], step.get("logical")
        if op in ("down", "up"):
            require(visible is not None and isinstance(xy, list) and len(xy) == 2
                    and all(type(v) is int for v in xy), "invalid or hidden click")
            if op == "down":
                require(held is None and name.endswith("-down"), "unexpected press")
                held = (name.removesuffix("-down") + "-up", xy)
            else:
                require(held == (name, xy), "unpaired release")
                held = None
        else:
            require(held is None and xy is None, "interrupted click")
            if op == "minimize":
                require(visible is not None and visible < begin and name == f"minimize-{len(spans)+1}",
                        "unexpected minimize")
                spans.append([visible, begin])
                visible = None
            elif op == "restore":
                require(visible is None and name == f"restore-{len(spans)}" and finish > spans[-1][1],
                        "unexpected restore")
                visible = finish
            else:
                require(op == "capture" and visible is not None, "invalid or hidden capture")
        actions.append([op, name, xy])
    require(visible is not None and visible < end and held is None, "incomplete soak sequence")
    spans.append([visible, end])
    clipped = [[max(a, start), min(b, end)] for a, b in foreground if b > start and a < end]
    require(spans == clipped, "different foreground boundaries")
    return spans, actions


def measure(stream, rows, spans):
    # Select each segment separately. Never time an interval across a minimize/restore.
    stats, events, _ = budget.select(rows, spans, frames=True)
    require(stats["excludedPairs"] == len(spans) - 1, "missing foreground coverage")
    t = "presentNs" if stream == "presentCall" else "displayedNs"
    stamps = [e[t] for e in events]
    segments = []
    for begin, end in spans:
        lo, hi = bisect_left(stamps, begin), bisect_right(stamps, end)
        require(hi - lo >= 2, "missing intervals for " + stream)
        segments.append(dict(firstRecord=events[lo]["record"], lastRecord=events[hi-1]["record"],
                             samples=hi-lo, headMs=(stamps[lo]-begin)/1e6, tailMs=(end-stamps[hi-1])/1e6))
    stats["segments"] = segments
    if stream == "presentCall":
        stats.update(dropped=sum(p["dropped"] for p in events), unknown=0)
    return stats
