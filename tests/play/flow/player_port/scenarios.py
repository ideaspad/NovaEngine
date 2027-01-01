"""Frozen PLCASE controls, expressed as timed edges and client observations."""
from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path

from visual import require


ORACLE = Path(__file__).resolve().parents[1] / "oracle"
PINS = {"expected.json": "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e",
        "actions.json": "2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02"}
CASES = ("route", "reverse", "motion", "focus", "instances")


def cards(directory=None):
    if directory is None:
        raw = run_path(str(ORACLE / "freeze.py"))["encoded"]()
        inputs = list(run_path(str(ORACLE / "cards.py"))["cards"](json.loads(raw)))
        actions = (json.dumps(inputs, separators=(",", ":"), allow_nan=False, sort_keys=True) + "\n").encode()
    else:
        raw = (directory / "expected.json").read_bytes()
        actions = (directory / "actions.json").read_bytes()
    for blob, pin in zip((raw, actions), PINS.values(), strict=True):
        require(sha256(blob).hexdigest() == pin, "wrong PLCASE starting point")
    reference = json.loads(raw)["starport"]["reference"]["cards"]
    result = {}
    for card in reference:
        size = tuple(card["viewport"])
        found = [row["steps"] for row in json.loads(actions)
                 if row["game"] == "Starport" and row["viewport"] == list(size)]
        left, right = card["left"], card["right"]
        for sequence, suffix in zip(found, ([left, right], [right]), strict=True):
            taps = [item["tap"] for item in sequence if "tap" in item]
            require(taps == [left, right, left, right, *suffix], "unrecognized flight card")
        result[size] = (tuple(left), tuple(right))
    return result


@dataclass(frozen=True)
class Event:
    name: str
    op: str
    value: tuple = ()
    after: str = ""
    delay: float = 0


def plan(case, controls):
    """Offsets specify wall-clock samples. They do not set the simulation clock."""
    left, right = controls
    events = []

    def shot(name, lang="en", airborne=False, pose="ground", after="", at=.16):
        events.append(Event(name, "capture", (lang, airborne, pose), after, at))

    def tap(name, point, after="", at=.0):
        events.append(Event(name + "-down", "down", point, after, at))
        events.append(Event(name + "-up", "up", point, name + "-down", .04))

    shot("ground", at=.35)
    if case == "restart":
        return events
    if case == "focus":
        tap("gap", ((left[0] + right[0]) // 2, left[1]))
        shot("miss")
        events.extend((Event("drag", "down", left), Event("cross", "up", right, delay=.08)))
        shot("dragged")
        for kind in ("capture", "focus"):
            events.append(Event(kind + "-hold", "down", right))
            # A lost down would also make the late up harmless. Check the
            # visible pressed state, then its removal *before* the late up.
            events.append(Event(kind + "-pressed", "capture", ("en", False, "ground", True), delay=.16))
            events.append(Event(kind + "-loss", "cancel" if kind == "capture" else "minimize"))
            shot(kind + "-cleared")
            events.append(Event(kind + "-late", "up", right, delay=.05))
            shot(kind + "-unchanged", at=.32)
        tap("fresh", right)
        shot("recovered", "en", True, "air", at=.7)
        return events
    if case == "second":
        tap("launch", right)
        shot("independent", "en", True, "air", at=.7)
        return events

    tap("zh", left)
    shot("chinese", "zh")
    tap("launch", right)
    shot("climb", "zh", True, "between", "launch-up", .17)
    if case == "motion":
        # Reverse well before the highest point. Verify direction, not text alone.
        tap("turn-down", right, "launch-up", .21)
        shot("returning", "zh", False, "between", "turn-down-up", .16)
        shot("back-on-pad", "zh", after="turn-down-up", at=.65)
        tap("launch-again", right)
        shot("air-1", "zh", True, "air", at=.7)
    else:
        for n, t in enumerate((.55, .7, .85, 1.0), 1):
            shot(f"air-{n}", "zh", True, "air", "launch-up", t)
    if case == "instances":
        events.append(Event("second-player", "background"))
        shot("restored", "zh", True, "air", at=.45)
        return events

    tap("en", left)
    shot("english", "en", True, "air")
    tap("land", right)
    if case == "motion":
        shot("descent", "en", False, "between", "land-up", .105)
        tap("mid-switch", left, "land-up", .15)
        shot("changed-while-falling", "zh", False, "between", "land-up", .27)
        # A separate mid-descent reverse has more clearance than the late card.
        shot("landed", "zh", after="land-up", at=.64)
        tap("depart", right)
        shot("high", "zh", True, "air", at=.7)
        tap("fall", right)
        shot("falling", "zh", False, "between", "fall-up", .16)
        tap("turn-up", right, "fall-up", .205)
        shot("rising", "zh", True, "between", "turn-up-up", .155)
        shot("returned-high", "zh", True, "air", at=.62)
        return events

    require(case in ("route", "reverse"), "unknown card")
    shot("descent", "en", False, "between", "land-up", .145)
    shot("closing", "en", False, "between", "land-up", .26)
    # Aim for the frozen 400 ms release. There is no deterministic step port
    # here. The measured time and the visible trajectory remain separate.
    if case == "reverse":
        tap("late", right, "land-up", .36)
        shot("turning", "en", True, "between", "late-up", .22)
        shot("high", "en", True, "air", at=.58)
    else:
        tap("late", left, "land-up", .36)
        shot("landed", "zh", after="land-up", at=.52)
        # Late descent can share the same cockpit row as touchdown. Check a
        # second quiet frame before trying to launch, without intervening input.
        shot("settled", "zh", after="land-up", at=.66)
        tap("relaunch", right)
        shot("liftoff", "zh", True, "between", "relaunch-up", .22)
        shot("high", "zh", True, "air", at=.58)
    return events
