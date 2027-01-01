"""PLCASE-02. Frozen Starport input and observation tables. No game, SDK or trace imports."""
import argparse
import json
import math
from fractions import Fraction


SIZES = ((1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853))
STEP = 100_000_000
LABELS = {
    ("en", False): ("STARPORT", "中文", "LAUNCH", [7, 9, 11]),
    ("en", True): ("STARPORT", "中文", "LAND", [7, 9, 12]),
    ("zh", False): ("星港", "EN", "升空", [8, 10, 13]),
    ("zh", True): ("星港", "EN", "降落", [8, 10, 14]),
}


def card(width, height, trial=False):
    """Integer pixel centers for real clicks, measured from the viewport's top left."""
    y = (17 * height + 10) // 20
    return {
        "viewport": [width, height],
        "left": [(width + 2) // 4, y],
        "right": [(3 * width + 2) // 4, y],
        "groundY": 51 * height / 100,
        "airY": (33 if trial else 31) * height / 100,
        "bobPx": min(width / 180, height / 300),
    }


def _frames(width, height, trial):
    layout = card(width, height, trial)
    left, right = layout["left"], layout["right"]
    y = left[1]
    scale = min(Fraction(width, 1080), Fraction(height, 1800))
    elapsed = {}
    frames = []

    # Independent checkpoints from the descent example. One 100 ms interval
    # covers 6/25 of the travel parameter. A negative sign means descending.
    # The observations are specified per input, never inferred by replaying hits.
    def add(name, progress=0, language="en", point=None, dt=0, *,
            edge=None, actor=1, frame_height=height, plume="empty"):
        session = f"{width}x{height}/{case}/{actor}"
        elapsed[session] = elapsed.get(session, 0) + dt
        s = min(width / 1080, frame_height / 1800)
        phase = ("ground" if progress == 0 else "descending" if progress < 0 else
                 "air" if progress == 25 else "ascending")
        title, switch, action, slots = LABELS[language, progress > 0]
        # Integral of the unit-area easing velocity 6p(1-p), at fixed rational p.
        k = abs(progress)
        lift = (75 - 2 * k) * k * k / 25**3
        above_floor = frame_height * (18 if trial else 20) / 100 * lift
        bob = 6 * s * math.sin(3 * elapsed[session] / 1e9)
        x, py = point or (0, 0)
        frames.append({
            "input": {"session": session, "step": name, "width": width, "height": frame_height,
                      "dtNs": dt, "edge": edge or ("tap" if point else "idle"), "x": x, "y": py},
            "phase": phase, "labels": [title, switch, action], "slots": slots,
            "aboveFloorPx": above_floor, "centerY": frame_height * .51 - above_floor + bob,
            "plume": plume,
        })

    case = "hits"
    add("initial")
    add("gap", point=[width // 2, y])
    add("unpositioned", point=right, edge="unpositioned")
    add("drag-start", point=left, edge="down")
    add("drag-across", point=right, edge="up")
    add("press", point=right, edge="down")
    add("lost-capture")
    add("late-release", point=right, edge="up")
    add("old-layout", point=right, edge="down")
    # This pixel remains inside the resized button. The old capture must expire.
    add("new-layout-release", point=right, edge="up", frame_height=height - 1)
    add("restored-layout")
    top = math.ceil(Fraction(17 * height, 20) - 76 * scale)
    bottom = math.ceil(Fraction(17 * height, 20) + 76 * scale)
    for control, cx in (("left", Fraction(width, 4)), ("right", Fraction(3 * width, 4))):
        start, end = math.ceil(cx - 189 * scale), math.ceil(cx + 189 * scale)
        for i, pixel in enumerate(((start - 1, y), (end, y), (int(cx), top - 1), (int(cx), bottom))):
            add(f"{control}-miss-{i}", language="zh" if control == "right" else "en", point=pixel)
        if control == "left":
            add("first-included", language="zh", point=[start, top])
            add("last-included", point=[end - 1, bottom - 1])
            add("valid-press", point=left, edge="down")
            add("valid-release", language="zh", point=left, edge="up")
        else:
            add("unchanged-width", language="zh",
                point=[math.floor(cx + 200 * scale + Fraction(1, 2)), y])
            add("recover-launch", 6, "zh", [start, top], STEP, plume="live")
            add("recover-land", 0, "zh", [end - 1, bottom - 1], STEP, plume="residual")

    for case in ("round-trip", "late-switch", "late-reverse", "exhaust"):
        add("initial", plume="empty")
        add("ground-zh", language="zh", point=left, plume="empty")
        add("launch", 6, "zh", right, STEP, plume="live")
        for i, p in enumerate((12, 18, 24, 25), 2):
            add(f"rise-{i}", p, "zh", dt=STEP, plume="live")
        if case == "exhaust":
            # Integer nanoseconds, 240 frames in exactly two seconds.
            for i in range(1, 241):
                add(f"hz120-{i}", 25, "zh", dt=8_333_333 + int(i % 3 == 0),
                    plume="steady" if i > 120 else "live")
            continue
        add("second-instance", actor=2, plume="empty")
        add("still-in-flight", 25, "zh", plume="live")
        add("air-en", 25, "en", left, plume="live")
        add("land-1", -19, point=right, dt=STEP, plume="residual")
        for i, p in enumerate((-13, -7, -1), 2):
            add(f"land-{i}", p, dt=STEP, plume="residual")
        # Both edges fit the 400 ms checkpoint. Neither tap advances the clock.
        if case == "late-reverse":
            add("reverse-at-400", 1, point=right, plume="residual")
            add("new-ascent", 7, dt=STEP, plume="live")
            continue
        if case == "late-switch":
            add("switch-at-400", -1, "zh", left, plume="residual")
            add("first-ground", 0, "zh", dt=STEP, plume="empty")
            continue
        add("first-ground", dt=STEP, plume="empty")
        add("relaunch", 6, point=right, dt=STEP, plume="live")
        add("rising", 12, dt=STEP, plume="live")
        add("reverse-up", -6, point=right, dt=STEP, plume="residual")
        add("reverse-down", 12, point=right, dt=STEP, plume="live")
    return frames


def routes(trial=False, full=True):
    result = {
        "format": "starport.routes.v1", "game": "starport", "baseline": "1dcaa0d",
        "liftPercent": 18 if trial else 20,
        "cards": [card(w, h, trial) for w, h in SIZES],
        "taps": ["left", "right", "wait-air", "left", "right", "wait-ground", "right"],
    }
    if full:
        result["frames"] = [row for w, h in SIZES for row in _frames(w, h, trial)]
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trial", action="store_true", help="PLFIRST-02, 18%% lift")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--full", action="store_true", help="Include frame-by-frame input and expected output")
    mode.add_argument("--viewport", nargs=2, metavar=("WIDTH", "HEIGHT"), type=int,
                      help="Click card for a player viewport in pixels")
    args = parser.parse_args()
    plan = routes(args.trial, args.full)
    if args.viewport:
        if min(args.viewport) <= 0:
            parser.error("viewport dimensions must be positive")
        plan["cards"] = [card(*args.viewport, args.trial)]
    print(json.dumps(plan, ensure_ascii=False, allow_nan=False))
