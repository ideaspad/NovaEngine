"""Long-run Starfall pack gestures. Only player_window and visible client pixels."""
from math import isfinite
from pathlib import Path
from runpy import run_path
import sys
from time import monotonic

FALL = Path(__file__).resolve().parents[2] / "flow/player_fall"
course = run_path(str(FALL / "course.py"))
# pixels imports the sibling course module. Do not replace another game's course.
old_course = sys.modules.pop("course", None)
sys.path.insert(0, str(FALL))
try:
    pixels = run_path(str(FALL / "pixels.py"))
finally:
    sys.path.pop(0)
    sys.modules.pop("course", None)
    if old_course is not None:
        sys.modules["course"] = old_course

require, SIZE = course["require"], course["SIZE"]
POINTS = course["POINTS"]
# Adjacent panels always differ, including at the wrap. An unchanged menu
# cannot be mistaken for a successful restart and a second completed round.
ROUTES = ("8", "death", "8", "7", "6", "5")
INTERVAL = 10
BACKGROUND = .8


def routes(oracle):
    cards = course["load_cards"](oracle)
    result = []
    for name in ROUTES:
        card, plan = cards[name]
        lanes = [e for e in course["itinerary"](card) if e.name.startswith("lane-")]
        require(len(lanes) == len(plan["crossings"]), "different route")
        result.append((name, lanes, plan))
    return result


def panel(image, outcome, initial=False):
    pixels["result"](image, outcome["won"], outcome["gems"])
    if initial:
        status = pixels["badge_state"](image)
        require(status in ("OWNED", "CLAIM"), "unsettled account")
        return status
    return pixels["badge"](image, "OWNED" if outcome["won"] else None)


def entry(image, plan):
    # Only the first battle samples an extra live HUD. Measure its own marker
    # instead of assuming the game simulation started at the mouse-up instant.
    elapsed = pixels["marker"](image)
    require(.25 <= elapsed < 2, "not in the opening wave")
    return pixels["flight"](image, elapsed, plan["retry"], plan["crossings"][0]["x"])


def drive(window, deadline, oracle):
    require(window.size == SIZE and window.divisor == 1, "expected 960x540")
    require(isfinite(deadline) and deadline - monotonic() <= 1800, "up to 30 minutes per session")
    plans = routes(oracle)
    window.wait(.65)
    pixels["hangar"](window.read("hangar"))
    i = 0
    while True:
        route, lanes, plan = plans[i % len(plans)]
        tag = f"r{i+1}-{route}-"
        anchor = window.tap(tag + "start", POINTS["Launch" if not i else "PlayAgain"])
        for lane in lanes:
            window.until(anchor + lane.delay + .55)
            window.tap(tag + lane.name, lane.point)
            if not i and lane.name == "lane-1":
                window.until(anchor + 1.2)
                entry(window.read("flight"), plan)
        outcome = plan["result"]
        window.until(anchor + outcome["step"] / 100 + 2)
        shot = window.read(tag + "result")
        panel(shot, outcome, initial=not i)
        if not i:
            # Already owned on a warm account. The same tap must leave OWNED.
            released = window.tap("claim", POINTS["Claim"])
            window.until(released + 1.5)
            shot = window.read("owned")
            panel(shot, outcome)
        if i % INTERVAL == 0:
            window.minimize(BACKGROUND)
            window.wait(.25)
            shot = window.read(tag + "restored")
            panel(shot, outcome)
        i += 1
        if shot.time >= deadline:
            return


class Playback:
    """Validate workload semantics after the runner's original verify_player check."""

    def __init__(self, folder, trace):
        require(tuple(trace["size"]) == SIZE and trace["divisor"] == 1, "wrong geometry")
        self.folder = Path(folder)
        self.steps = trace["steps"]
        require(self.steps, "no actions")
        self.index = self.captures = self.taps = 0
        self.pauses, self.foreground = [], []
        self.time = self.begin = self.steps[0]["start"]

    def take(self, op, name, due=None):
        require(self.index < len(self.steps), f"missing {name}")
        step = self.steps[self.index]
        start, end = step["start"], step["time"]
        require(step["op"] == op and step["name"] == name and "error" not in step,
                f"expected {op} {name}")
        require(isfinite(end) and 0 <= self.time <= start <= end, "nonmonotonic action")
        target = self.time if due is None else due
        require(target - .005 <= start <= end <= target + 2, f"missed {name}")
        self.time = end
        self.index += 1
        return step

    def capture(self, name, due=None):
        step = self.take("capture", name, due)
        require(step["file"] == name + ".ppm", "wrong frame")
        self.captures += 1
        return pixels["Frame"](self.folder, step, SIZE)

    def tap(self, name, point, due=None):
        for op in ("down", "up"):
            step = self.take(op, name + "-" + op, due if op == "down" else self.time + .04)
            require(tuple(step["point"]) == tuple(step["client"]) == tuple(step["logical"]) == point
                    and step["heldBefore"] is (op == "up") and step["heldAfter"] is (op == "down"),
                    f"wrong input {name}")
        self.taps += 1
        return self.time

    def suspend(self):
        suffix = str(len(self.pauses) + 1)
        hide = self.take("minimize", "minimize-" + suffix)
        show = self.take("restore", "restore-" + suffix, hide["time"] + BACKGROUND)
        require(hide["minimized"] is True and hide["foreground"] is False and hide["heldBefore"] is False
                and show["minimized"] is False and show["foreground"] is True and show["heldAfter"] is False,
                "missing background and foreground transition")
        self.foreground.append(dict(start=self.begin, end=hide["start"]))
        self.pauses.append(dict(start=hide["start"], minimized=hide["time"],
                                restoring=show["start"], end=show["time"]))
        self.begin = show["time"]


def verify(folder, trace, oracle):
    plans = routes(oracle)
    trial = Playback(folder, trace)
    pixels["hangar"](trial.capture("hangar"))
    rounds = []
    while trial.index < len(trial.steps):
        i = len(rounds)
        route, lanes, plan = plans[i % len(plans)]
        tag = f"r{i+1}-{route}-"
        start = trial.tap(tag + "start", POINTS["PlayAgain" if i else "Launch"])
        for lane in lanes:
            trial.tap(tag + lane.name, lane.point, start + lane.delay + .55)
            if not i and lane.name == "lane-1":
                hud = entry(trial.capture("flight", start + 1.2), plan)
        outcome = plan["result"]
        result = trial.capture(tag + "result", start + outcome["step"] / 100 + 2)
        state = panel(result, outcome, initial=not i)
        row = dict(route=route, start=start, result=trial.time, gems=outcome["gems"],
                   won=outcome["won"], lanes=len(lanes), button=state)
        if not i:
            released = trial.tap("claim", POINTS["Claim"])
            row["after"] = panel(trial.capture("owned", released + 1.5), outcome)
        if i % INTERVAL == 0:
            trial.suspend()
            panel(trial.capture(tag + "restored", trial.time + .25), outcome)
        rounds.append(row)
    require(rounds, "no completed battle")
    trial.foreground.append(dict(start=trial.begin, end=trial.time))
    return dict(cycles=len(rounds), taps=trial.taps, captures=trial.captures, restores=len(trial.pauses),
                foreground=trial.foreground, pauses=trial.pauses, rounds=rounds, entry=hud)
