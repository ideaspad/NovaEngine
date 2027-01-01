"""Timed Starport pack actions and evidence, independent of the updated application."""
from dataclasses import replace
from hashlib import sha256
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
FLOW = HERE.parents[1] / "flow"
sys.path.insert(0, str(FLOW / "player_port"))
from review import expanded, movement, timeline
from scenarios import Event, plan
from visual import View, close, require

CASES = ("baseline", "staged", "cold", "reverse", "interrupted", "reopen")
CANVAS = (1080, 1800)
# Foreground cells of the two SWITCH labels in the frozen A artwork,
# read left-to-right from the top row (one byte per cell, 0 or 1).
SWITCH = {
    "zh": (23, 11, 4, "ae0dfb00eece5bbffbb51ce6cf25c4d673239e49a8b50b925f36c0f267d076e9"),
    "en": (35, 7, 6, "144b157b5c2580b9527fc00d598140f1178aa8c4e938c00d7d3a297eed743aaa"),
}


def route(case, controls):
    require(case in CASES, "unknown flight")
    left, right = controls
    # The A player cannot distinguish a turn in descent from a new launch
    # after landing. Leave room for Win32 dispatch in the same 390–460 ms
    # observation window. Crossing touchdown must cancel a stale down edge.
    original = [replace(e, delay=.35) if e.name == "late-down" else e
                for e in plan("reverse" if case == "reverse" else "route", controls)]
    if case == "reverse":
        return original
    if case == "baseline":
        # A second, separate A session is necessary: switch after touchdown
        # here and contrast it with the direct relaunch after staging.
        i = next(i for i, e in enumerate(original) if e.name == "relaunch-down")
        return [*original[:i], Event("pad-down", "down", left),
                Event("pad-up", "up", left, "pad-down", .04),
                Event("changed", "capture", ("en", False, "ground"), delay=.18),
                Event("idle", "capture", ("en", False, "ground"), delay=.5),
                *(replace(e, value=("en", *e.value[1:])) if e.op == "capture" else e for e in original[i:])]
    if case == "staged":
        # Stage the separate candidate after 'ground', before suspending A.
        return [original[0], Event("staged", "minimize"),
                Event("resumed", "capture", original[0].value, delay=.25), *original[1:]]

    events = []
    if case == "interrupted":
        # Switch in flight and halfway down to test the English denial too.
        # Reverse the initial language order but keep the two launch edges.
        for event in original:
            if event.name == "relaunch-down":
                break
            if event.name in ("zh-down", "zh-up", "chinese"):
                continue
            if event.op == "capture" and event.name != "ground":
                language, *rest = event.value
                event = replace(event, value=("zh" if language == "en" else "en", *rest))
            if event.name == "closing":
                continue
            if event.name == "late-down":
                events.append(Event("mid-down", "down", left, "land-up", .17))
            elif event.name == "late-up":
                events.extend([Event("mid-up", "up", left, "mid-down", .04),
                               Event("closing", "capture", ("en", False, "between"), "land-up", .29)])
            else:
                events.append(event)
        language, switched = "en", "zh"
    else:
        events = original[:next(i for i, e in enumerate(original) if e.name == "relaunch-down")]
        language, switched = "zh", "en"

    def tap(name, control):
        events.extend((Event(name+"-down", "down", control), Event(name+"-up", "up", control, name+"-down", .04)))

    def shot(name, lang, active=False, pose="ground", delay=.18):
        events.append(Event(name, "capture", (lang, active, pose), delay=delay))

    # Capture a visible press, release it, and require both a grounded
    # rocket and the correct hint. A dropped input alone cannot pass.
    events.extend((Event("blocked-down", "down", right),
                   Event("held", "capture", (language, False, "ground", True), delay=.14),
                   Event("blocked-up", "up", right, delay=.04)))
    shot("denied", language)
    shot("still-down", language, delay=.32)
    if case == "interrupted":
        return events
    if case == "cold":
        events.append(Event("suspend", "minimize"))
        shot("back", language)
        tap("again", right)
        shot("denied-again", language)

    tap("unlock", left)
    shot("changed", switched)
    shot("idle", switched, delay=.5)
    tap("fresh", right)
    shot("liftoff", switched, True, "between")
    shot("high", switched, True, "air", .55)
    tap("descend", right)
    shot("returning", switched, False, "between")
    shot("second-landing", switched, delay=.52)
    shot("second-quiet", switched)
    tap("last", right)
    shot("rising", switched, True, "between")
    shot("flying", switched, True, "air", .55)
    return events


def switch_prompt(view, rgb, language, visible):
    """Sample cell centres in the left prompt, separate from the rocket and button."""
    width, height, cell, pin = SWITCH[language]
    require(view.divisor <= cell and (view.width, view.height) == CANVAS, "unsupported prompt scale")
    pitch = view.size[0]
    pixels = []
    for r in range(height):
        for c in range(width):
            x = 270 + (c - width // 2) * cell
            y = 1378 + (r - height // 2) * cell
            index = 3 * ((y // view.divisor) * pitch + x // view.divisor)
            pixels.append(index)
    bits = bytes(close(rgb, i, (23, 36, 77)) for i in pixels)
    plate = sum(close(rgb, i, (76, 228, 202)) for i in pixels)
    if visible:
        require(sha256(bits).hexdigest() == pin and plate + sum(bits) == len(bits),
                f"wrong {language} SWITCH prompt")
    else:
        require(plate < len(bits) // 4, "unexpected prompt above language control")
    return dict(visible=visible, plate=plate, ink=sum(bits))


def read_flight(folder, trace, controls, case):
    view = View(*CANVAS, trace["divisor"])
    require(tuple(trace["size"]) == view.size and tuple(trace["canvas"]) == CANVAS, "unexpected player size")
    events = route(case, controls)
    timings = timeline(trace, events, view)
    frames = {}
    for (name, op, event), row in zip(expanded(events), trace["steps"], strict=True):
        if op != "capture":
            continue
        data = (folder / (name + ".ppm")).read_bytes()
        require(row["file"] == name + ".ppm" and row["sha256"] == sha256(data).hexdigest(), "wrong picture")
        try:
            frame = view.inspect(data, *event.value)
            if name in ("ground", "changed", "idle", "denied", "still-down", "denied-again", "flying"):
                wanted = name in ("denied", "still-down", "denied-again")
                frame["prompt"] = switch_prompt(view, view.rgb(data), frame["language"], wanted)
            frames[name] = dict(**frame, sha256=row["sha256"], time=row["time"])
        except ValueError as exc:
            raise ValueError(f"{case}/{name}: {exc}") from exc
    movement(case if case in ("reverse", "interrupted") else "route", frames, CANVAS[1])
    if case == "interrupted":
        require(frames["closing"]["centerY"] > frames["descent"]["centerY"] + 7.2, "no mid-descent travel")
    return dict(timings=timings, frames=frames)
