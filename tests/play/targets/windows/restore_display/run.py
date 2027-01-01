"""PLPORT-01. Relate restore requests to the same process's archived DXGI display events."""
import argparse
from bisect import bisect_left
import json
from functools import cache
from pathlib import Path, PureWindowsPath
from runpy import run_path
import sys

WINDOWS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(WINDOWS / "intervals"))
import tails

aggregate = tails.aggregate
timing = tails.budget.display_timing
require, pin, parse, ns = tails.require, tails.pin, tails.parse, tails.ns


def after(calls, displayed, start, stop):
    """The first display by timestamp may belong to a call already in flight."""
    i = bisect_left(calls, start, key=lambda item: item[0])
    j = bisect_left(displayed, start, key=lambda item: item[0])
    limit = bisect_left(calls, stop, lo=i, key=lambda item: item[0])
    previous = calls[i-1][3] if i else None
    first = calls[i][3] if i < limit else None
    observed = displayed[j][3] if j < len(displayed) and displayed[j][0] < stop else None
    dropped = 0
    while i < limit and calls[i][3]["dropped"]:
        dropped += 1
        i += 1
    fresh = calls[i][3] if i < limit and calls[i][3]["displayedNs"] < stop else None
    return dict(previousCall=previous, firstCall=first, firstDisplay=observed,
                firstDisplayFromEarlierCall=observed["presentNs"] < start if observed else None,
                initialDrops=dropped, firstNewDisplay=fresh,
                firstCallDelayNs=first["presentNs"] - start if first else None,
                firstNewDisplayDelayNs=fresh["displayedNs"] - start if fresh else None)


def observations(trace, activity, window):
    """Use the raw operation times, including warm-up and the last completed cycle."""
    steps, idle = trace["steps"], trace["idle"]
    previous = ns(trace["ready"])
    indexes = []
    for i, step in enumerate(steps):
        require("error" not in step and previous <= ns(step["start"]) <= ns(step["time"]),
                "unordered or failed step")
        previous = ns(step["time"])
        if step["op"] in ("minimize", "restore"):
            indexes.append(i)
    count = activity["restores"]
    require(count == len(activity["pauses"]) == len(idle)-1 > 0 and len(indexes) == count*2
            and previous <= ns(trace["closeTime"]), "unpaired focus or suspension")
    for n, paused in enumerate(activity["pauses"]):
        a, b = indexes[2*n:2*n+2]
        end = indexes[2*n+2] if n+1 < count else len(steps)
        loss, back, focus = steps[a], steps[b], idle[n+1]
        require(b == a+1 and loss["op"] == "minimize" and back["op"] == "restore"
                and loss["name"] == f"minimize-{n+1}" and back["name"] == f"restore-{n+1}"
                and loss["minimized"] is True and loss["foreground"] is False
                and loss["heldBefore"] is False and back["minimized"] is False
                and back["foreground"] is True and back["heldAfter"] is False,
                "unexpected held input or focus transition")
        require(paused == dict(start=loss["start"], minimized=loss["time"],
                              restoring=back["start"], end=back["time"]), "changed pause")
        begin, hidden, request, restored = map(ns, (loss["start"], loss["time"], back["start"], back["time"]))
        foreground, focused = ns(focus["foregroundAt"]), ns(focus["focusedAt"])
        stop = ns(steps[end]["start"] if end < len(steps) else trace["closeTime"])
        require(begin <= hidden < request <= foreground <= focused <= restored < stop,
                "focus outside restore")
        phase = "warmup" if request < window[0] else "measurement" if request < window[1] else "tail"
        yield dict(index=n+1, phase=phase, minimizeNs=begin, minimizedNs=hidden, requestNs=request,
                   foregroundNs=foreground, focusedNs=focused, restoredNs=restored, stopNs=stop), steps[b+1:end]


def next_click(steps, expected, point, end, divisor):
    if expected is None:
        require(not steps, "unexpected operation after last battle")
        return None
    require(len(steps) >= 2, "missing next click")
    down, up = steps[:2]
    client = [(v + divisor//2)//divisor for v in point]
    for step, press in ((down, True), (up, False)):
        op = "down" if press else "up"
        require(step["name"] == expected + "-" + op and step["op"] == op
                and step["message"] == (513 if press else 514) and step["flags"] == int(press)
                and step["heldBefore"] is (not press) and step["heldAfter"] is press
                and tuple(step["point"]) == point and step["client"] == client
                and step["logical"] == [v*divisor for v in client], "different post-restore click")
    require(up["time"] == end, "click not bound to this round")
    return dict(name=expected, point=point, client=client, downStartNs=ns(down["start"]),
                downNs=ns(down["time"]), upStartNs=ns(up["start"]), upNs=ns(up["time"]))


@cache
def switch_point(cards, canvas):
    return cards()[canvas][0]


def visible(folder, game, workload, activity, divisor, number, steps):
    """Recheck the first archived post-restore image with the original game's pixel tests."""
    require(steps and steps[0]["op"] == "capture", "missing pre-input image")
    shot = steps[0]
    rounds = activity["rounds"]
    if game == "starfall":
        i = number * workload["INTERVAL"]
        route = workload["ROUTES"][i % len(workload["ROUTES"])]
        label = f"r{i+1}-{route}-restored"
    else:
        i = number * workload["RESTORE_EVERY"]
        label = f"port-{i+1:04}-high"
    require(i < len(rounds) and shot["name"] == label and shot["file"] == label + ".ppm",
            "wrong restored frame")
    path = folder / (label + ".ppm")
    require(path.stat().st_size == shot["bytes"], "wrong image length")
    if game == "starfall":
        outcome = rounds[i]
        require(divisor == 1 and outcome["route"] == route, "wrong flight round")
        image = workload["pixels"]["Frame"](folder, shot, workload["SIZE"])
        badge = workload["panel"](image, outcome)
        visual = dict(won=outcome["won"], gems=outcome["gems"], badge=badge)
        name, end = None, None
        if i+1 < len(rounds):
            name = f"r{i+2}-{rounds[i+1]['route']}-start"
            end = rounds[i+1]["start"]
        point = workload["POINTS"]["PlayAgain"]
    else:
        data = path.read_bytes()
        require(pin(data) == shot["sha256"] and rounds[i]["restored"] and rounds[i]["sampled"],
                "different rocket sample")
        canvas = workload["CANVAS"]
        visual = workload["View"](*canvas, divisor).inspect(data, "zh", True, "air")
        require(activity["frames"][label] == dict(time=shot["time"], sha256=shot["sha256"], **visual),
                "changed restored rocket")
        name = f"port-{i+1:04}-en"
        point, end = switch_point(workload["cards"], canvas), rounds[i]["airSwitchUp"]
    # The desktop reader stamps the synchronized pixels before copying the
    # buffer back to Python. The wrapper's return can be measurably later.
    observed = shot.get("observedNs")
    require(type(observed) is int and ns(shot["pixelStart"]) <= observed <= ns(shot["time"])
            and shot["start"] <= shot["flushed"] <= shot["pixelStart"] <= shot["time"]
            <= shot["checked"] <= shot["buffered"] and (len(steps) == 1 or shot["buffered"] <= steps[1]["start"]),
            "invalid capture timing")
    frame = dict(name=label, sha256=shot["sha256"], pixelStartNs=ns(shot["pixelStart"]),
                 observedNs=observed, endNs=ns(shot["time"]), visual=visual)
    return frame, next_click(steps[1:], name, point, end, divisor)


def series(trace, meta, screen, raw, inventory, row):
    profile = trace["profile"]
    game = trace["health"]["application"]
    require(trace["argv"] == [str(PureWindowsPath(trace["app"]) / (game.capitalize() + ".exe"))],
            "unexpected launch")
    # Use the already verified Windows basename even when reviewing on a different OS.
    client = dict(trace, argv=[PureWindowsPath(trace["argv"][0]).name])
    timing.verify_profile(client, profile, meta)
    cmd = meta["command"]
    require(meta["presentMon"] == timing.PRESENTMON and meta["exitCode"] == 0
            and cmd[4].startswith("Nova-PM-")
            and cmd == timing.command(cmd[0], trace["pid"], cmd[4], PureWindowsPath(cmd[-1]).parent)
            and ns(trace["ready"]) <= meta["startNs"] < ns(trace["closeTime"])
            and all(meta[key] == trace[key] for key in
                    ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor"))
            and trace["healthPin"] == inventory["play/health.json"], "different observer")
    require(screen["schema"] == "nova.player.display.v1" and screen.get("profile", "pack") == profile
            and screen["game"] == game and screen["version"] == row["version"]
            and all(screen[k] == trace[k] for k in ("pid", "hwnd", "size", "divisor"))
            and screen["suspensionsNs"] == timing.suspensions(trace)
            and screen["presentMonError"] is None and screen["physicalDisplay"] is None
            and screen.get("visible") == row["visible"], "different display report")
    require(screen["files"]["capture.json"] == inventory["play/capture.json"]
            and screen["files"]["observer.json"] == inventory["display/observer.json"]
            and screen["files"]["present.csv"] == pin(raw) == inventory["display/present.csv"],
            "unbound display observations")
    binding = row["visible"]
    require((game == "starfall" and trace["divisor"] == 1 and not binding and "visible" not in meta)
            or (game == "starport" and binding and meta["visible"] ==
                {k: v for k, v in binding.items() if k != "pixels"}), "missing or mixed display chain")
    hz = meta["frequency"]
    require(type(hz) is int and hz > 0, "invalid observer frequency")
    pm = timing._read_csv(raw, client, hz, meta["startNs"], binding)
    require(pm == screen["presentMon"] and pm["unknown"] == 0 and pm["osDisplay"],
            "incomplete or inconsistent system display timing")
    calls, displayed = tails.records(raw, hz, trace["pid"], int(pm["swapChain"], 16), ns(trace["closeTime"]))
    require(len(calls) == pm["rows"] and len(displayed) == len(calls)-pm["dropped"]
            and len(displayed) == pm["osDisplay"]["intervals"]+1, "inconsistent stream lengths")
    return calls, displayed


def analyze(source, expected):
    origin = source / "report.json"
    raw = origin.read_bytes()
    require(pin(raw) == expected, "wrong source pin")
    report = parse(raw)
    result, inventory = report["result"], report["inventory"]
    plan, activity = result["plan"], result["workload"]
    row = aggregate.load(origin, expected, plan["publicPin"], {}, [])
    require(not row["presentMonError"] and row["foreground"]["osDisplay"], "no display evidence")

    def read(name):
        data = (source / name).read_bytes()
        require(pin(data) == inventory[name], "changed evidence: " + name)
        return data

    trace = parse(read("play/capture.json"))
    meta = parse(read("display/observer.json"))
    screen = parse(read("display/report.json"))
    calls, displayed = series(trace, meta, screen, read("display/present.csv"), inventory, row)
    period = result["period"]
    window, active = tails.budget.windows(period["start"], period["warmup"], period["duration"],
                                          activity["foreground"])
    require(window == result["performance"]["windowNs"] and active == result["performance"]["foregroundNs"],
            "different measurement period")
    for name, stream in (("presentCall", calls), ("osDisplay", displayed)):
        tails.summarize(name, stream, active, window, row["foreground"][name], trace["steps"])

    workload = run_path(str(tails.PLAY / "desktop" / ("soak_" + row["route"].split("_")[0]) / "workload.py"))
    reviews = []
    for event, steps in observations(trace, activity, window):
        request, stop = event["requestNs"], event["stopNs"]
        require(calls[0][0] < event["minimizeNs"], "no preceding observation")
        first = after(calls, displayed, request, stop)
        focus = after(calls, displayed, event["focusedNs"], stop)
        frame, click = visible(source / "play", screen["game"], workload, activity,
                               trace["divisor"], event["index"]-1, steps)
        shown = first["firstNewDisplay"]
        delta = frame["pixelStartNs"] - shown["displayedNs"] if shown else None
        reviews.append(dict(event, fromRequest=first, fromFocus=focus, capture=frame, nextClick=click,
                            captureStartMinusFirstNewDisplayNs=delta))
    pm = screen["presentMon"]
    return dict(schema="nova.play.windows.restore-display.v1", reportPin=expected, publicPin=plan["publicPin"],
                route=row["route"], version=row["version"], window=row["window"], windowNs=window,
                pid=trace["pid"], hwnd=trace["hwnd"], healthPin=trace["healthPin"], frequency=meta["frequency"],
                displayPins=screen["files"], swapChain=pm["swapChain"], rows=pm["rows"], tailRows=pm["tailRows"],
                dropped=pm["dropped"], unknown=pm["unknown"], physicalDisplay=None, restores=reviews)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--check")
    args = parser.parse_args()
    root, out = args.source.resolve(strict=True), args.out.resolve()
    require(not out.is_relative_to(root) and not out.is_relative_to(aggregate.ROOT),
            "choose a separate external output")
    value = analyze(root, args.pin)
    raw = aggregate.encode(value)
    if args.check is None:
        with out.open("xb") as file:
            file.write(raw)
    else:
        require(pin(raw) == args.check and out.read_bytes() == raw, "different restore review")
    rows = value["restores"]
    print(json.dumps(dict(pin=pin(raw), reportPin=args.pin, restores=len(rows),
                          displayed=sum(r["fromRequest"]["firstNewDisplay"] is not None for r in rows),
                          clicks=sum(r["nextClick"] is not None for r in rows))))


if __name__ == "__main__":
    main()
