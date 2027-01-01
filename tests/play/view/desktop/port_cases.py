"""Starport. Drive the original game clock, compare display versions, and inspect raw pixels."""
from __future__ import annotations

import math
import shutil
import sys
from fractions import Fraction

from build import VIEW, require
from capture import Changes
from window import Window

sys.path.insert(0, str(VIEW / "plume"))
sys.path.insert(0, str(VIEW / "starport"))
from inspect_plume import window_frame
from routes import SIZES

# Exact integer sampling. Preserve the design edge on narrow clients.
DIVISORS = (2, 3, 2, 2, 1)


def run(args):
    if args.case in ("list", "text"):
        from controls import exercise
        require(args.profile == "preview", "UI controls require the preview declarations")
        return exercise(args)
    if args.case == "cold":
        return cold_start(args)
    require(args.case in ("order", "plume", "port"), args.case)
    change = None
    if args.case == "port":
        require(args.profile == "preview", "use a disposable preview to change the width")
        shutil.copytree(args.source, args.work)
        args.session = args.work
        change = Changes(args)
    out = []
    for i, ((w, h), d) in enumerate(zip(SIZES, DIVISORS, strict=True)):
        if args.size is not None and args.size != i:
            continue
        s = min(Fraction(w, 1080), Fraction(h, 1800))
        edge = math.floor(Fraction(3 * w, 4) + 200 * s + Fraction(1, 2))
        end = math.ceil(Fraction(3 * w, 4) + 210 * s)
        y = (17 * h + 10) // 20
        preferred = round(Fraction(w, 4) - 41 * s) if args.case == "order" else edge
        phase = preferred % d, y % d
        title = f"Starport / {args.case} / {w}x{h}"
        folder = args.out / f"{w}x{h}"
        with Window(args, folder, args.work if change else args.source, "Port", title, (w, h), d, phase) as win:
            if change:
                from ui_case import resize
                data = resize(win, change, edge, end, y)
            elif args.case == "order":
                from ui_case import order
                data = order(win, s, y)
            else:
                data = plume(win, y)
            out.append(dict(w=w, h=h, divisor=d, phase=phase, pid=win.pid, frames=win.seq, **data))
    return out


def cold_start(args):
    """A visible host background is not a successfully presented game layout."""
    from ui_case import tap
    with Window(args, args.out / "client", args.source, "Port", "Starport / Start", (432, 720)) as win:
        point = (324, 612)
        shell = win.frame("shell", op="shell")
        last = None
        for name, direction, reject in (("first-reject", "down", True), ("first-failed", "up", False),
                                        ("second-failed", "down", False)):
            f = win.frame(name, mouse=(direction, *point), reject=reject, op="" if reject else "withhold")
            v, c = f["view"], f["confirmation"]
            require(not v["clicked"] and not v["launched"] and not v["holding"] and
                    c["status"] == "NotPresented" and c["presentedVersion"] == c["presentedSubmission"] == 0 and
                    c["active"] is None and f["screen"] == shell["screen"], (name, v, c))
            last = f
        shown = win.frame("first-layout")
        require(shown["confirmation"]["status"] == "Ok" and shown["sha256"] == last["sha256"] and
                shown["screen"] != shell["screen"] and shown["view"]["drawn"]["width"] == 378, "no retry")
        stale = win.frame("old-release", mouse=("up", *point))
        require(not stale["view"]["clicked"] and not stale["view"]["launched"], "unexpected launch")
        launch = tap(win, "launch", point, 2, elapsed=125_000_000)
        require(launch["view"]["launched"] and launch["view"]["height"] > 0, "failed to restart")
        return dict(frames=win.seq, failed=[2, 3, 4], first=shown["number"], launch=launch["number"])


def plume(win, y):
    w, h = win.canvas
    left, right = win.snap(w / 4, y), win.snap(3 * w / 4, y)

    def tap(label, point, chinese, launched):
        first, second = win.tap(label, point)
        v = second["view"]
        require(first["view"]["clicked"] == 0 and v["clicked"] == (1 if point == left else 2) and
                (v["chinese"], v["launched"]) == (chinese, launched), (label, v))
        return second

    win.frame("ground")
    tap("chinese", left, True, False)
    tap("launch", right, True, True)
    readings, samples = [], []
    for n in range(1, 241):
        # Integer partitions sum to exactly two seconds. Every step draws and
        # presents, even when no screenshot or persistent readback is requested.
        dt = n * 1_000_000_000 // 120 - (n - 1) * 1_000_000_000 // 120
        f = win.frame(f"flight-{n}", dt, sample=n in (1, 30, 60, 121, 160, 200, 240))
        v = f["view"]
        require(v["launched"] and v["chinese"] and v["plume"]["steps"] == n and
                v["plume"]["elapsedNs"] == n * 1_000_000_000 // 120, "clock mismatch")
        record = window_frame(win.work, f, w, h, steady=n > 120)
        readings.append(record)
        if "expected" in record:
            samples.append(dict(step=n, **record))
    top = f["view"]
    plume = top["plume"]
    require(len(samples) == 4 and top["height"] == 1 and
            (plume["requested"], plume["emitted"], plume["dropped"], plume["capacity"]) == (184, 184, 0, 48),
            "steady flight mismatch")
    switched = tap("english", left, False, True)
    land = tap("land", right, False, False)
    require(switched["view"]["plume"] == plume and land["view"]["height"] == 1, "instant landing")
    remain = []
    for n in range(1, 5):
        f = win.frame(f"fall-{n}", 125_000_000)
        v = f["view"]
        require(not v["launched"] and not v["chinese"] and v["plume"]["requested"] == 184,
                "extra emission during descent")
        remain.append(v["plume"]["live"])
    require(v["height"] == 0 and remain[-1] == 0 and remain[0] > 0, "descent or expiry")
    return dict(peak=max(r["live"] for r in readings), minimum=[min(r[k] for r in readings[120:])
                for k in ("left", "right")], samples=samples, remaining=remain, atHeight=plume)
