"""Re-evaluate the player from its isolated records. No live installation is read."""
from hashlib import sha256
import json
import math
from pathlib import Path
import sys

from scenarios import plan
from visual import View, require

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "player"))
from verify_player import verify as verify_window


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def check_identity(folder, raw, pins):
    validated = verify_window(folder)
    trace = json.loads(raw)
    require(validated["pin"] == sha256(raw).hexdigest() and trace["health"]["application"] == "starport"
            and all(trace[k] == value for k, value in pins.items()), "mismatched installed Starport player")
    return trace, validated["pin"]


def expanded(events):
    for event in events:
        if event.op in ("minimize", "background"):
            yield "minimize-1", "minimize", event
            yield "restore-1", "restore", None
        else:
            yield event.name, event.op, event


def timeline(trace, events, view):
    """Bind intended edges and scheduled deadlines to the actual client trace."""
    required = list(expanded(events))
    require(len(required) == len(trace["steps"]), "omitted or repeated input")
    times, held, end = {}, False, trace["ready"]
    for (name, op, event), row in zip(required, trace["steps"], strict=True):
        start, now = row["start"], row["time"]
        require((row["name"], row["op"]) == (name, op) and end <= start <= now
                and math.isfinite(now) and "error" not in row, f"wrong event at {name}")
        if event and event.after:
            shift = start - times[event.after] - event.delay
            require(-.002 <= shift <= .08, f"missed real-time sample {name}: {shift:.3f} s")
        elif event and event.delay:
            require(start - end >= event.delay - .002, f"early observation at {name}")
        if op in ("up", "down"):
            d = view.divisor
            client = tuple((n + d // 2) // d for n in event.value)
            actual = tuple(n * d for n in client)
            require(held == (op == "up" and name not in ("capture-late", "focus-late")),
                    f"unpaired pointer at {name}")
            require(tuple(row["point"]) == event.value and tuple(row["client"]) == client
                    and tuple(row["logical"]) == actual and row["heldBefore"] is held
                    and row["message"] == (0x201 if op == "down" else 0x202)
                    and row["flags"] == int(op == "down"), f"wrong pointer at {name}")
            held = op == "down"
            require(row["heldAfter"] is held, f"wrong capture after {name}")
        elif op == "minimize":
            require(row["minimized"] and not row["foreground"] and row["heldBefore"] is held, "no focus loss")
        elif op == "restore":
            require(not row["minimized"] and row["foreground"] and not row["heldAfter"], "stale restored press")
            held = False
        elif op == "cancel":
            require(held and row["heldBefore"] and not row["heldAfter"] and row["message"] == 0x1f, "no cancel")
            held = False
        times[name] = end = now
    require(not held, "unfinished input")
    timings = {}
    if "late-up" in times:
        measured = times["late-up"] - times["land-up"]
        require(.39 <= measured <= .46, f"missed late command at {measured:.3f} s")
        timings["releaseMsAfterLandCommand"] = round(1000 * measured, 3)
    if "settled" in times:
        gap = times["settled"] - times["landed"]
        require(gap >= .08, "no sustained observation of return to pad")
        timings["quietSampleGapMs"] = round(1000 * gap, 3)
    return timings


def movement(case, frames, height):
    def lower(name, above):
        require(frames[name]["centerY"] > frames[above]["centerY"] + .004 * height,
                f"wrong direction between {above} and {name}")
    if case in ("route", "reverse"):
        lower("closing", "descent")
        lower("closing", "liftoff" if case == "route" else "turning")
    if case == "motion":
        lower("returning", "climb")
        lower("changed-while-falling", "descent")
        lower("falling", "rising")
    if "air-4" in frames:
        visible = [frames[f"air-{n}"] for n in range(1, 5)]
        require(len({tuple(sample["wings"]) for sample in visible}) > 1
                and len({sample["sha256"] for sample in visible}) == 4, "frozen airborne pictures")


def review(folder, case, canvas, controls, pins):
    path = folder / "capture.json"
    trace, capture_pin = check_identity(folder, path.read_bytes(), pins)
    view = View(*canvas, trace["divisor"])
    require(tuple(trace["size"]) == view.size and tuple(trace["canvas"]) == canvas, "canvas mismatch")
    events = plan(case, controls)
    timings = timeline(trace, events, view)
    frames = {}
    for (name, op, event), row in zip(expanded(events), trace["steps"], strict=True):
        if op != "capture":
            continue
        try:
            require(row["file"] == name + ".ppm", "wrong image path")
            picture = (folder / row["file"]).read_bytes()
            require(len(picture) == row["bytes"] and sha256(picture).hexdigest() == row["sha256"],
                    "missing original frame")
            frames[name] = dict(file=row["file"], sha256=row["sha256"], time=row["time"],
                                **view.inspect(picture, *event.value))
        except ValueError as exc:
            raise ValueError(f"{case}/{name}: {exc}") from exc
    movement(case, frames, canvas[1])
    require(digest(path) == capture_pin, "capture changed during evaluation")
    result = dict(captureSha256=capture_pin, healthSha256=trace["healthPin"],
                  pid=trace["pid"], size=trace["size"], steps=len(trace["steps"]),
                  timings=timings, frames=frames)
    if case == "instances":
        for key in ("second", "restart"):
            sub = folder.parent / key
            result[key] = review(sub, key, canvas, controls, pins)
            other = json.loads((sub / "capture.json").read_bytes())
            if key == "second":
                span = {s["op"]: s for s in trace["steps"]}
                require(trace["pid"] != other["pid"] and trace["local"] != other["local"]
                        and span["minimize"]["time"] < other["start"] < other["end"] < span["restore"]["start"],
                        "second window was not an independent concurrent instance")
            else:
                require(trace["end"] < other["start"] and trace["local"] == other["local"],
                        "restart did not reopen the first profile")
    return result
