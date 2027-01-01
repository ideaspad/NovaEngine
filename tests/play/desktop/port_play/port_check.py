"""Exercise and replay a Starport preview. Only use input from the frozen operation cards."""
from __future__ import annotations

from functools import lru_cache
from hashlib import sha256
from pathlib import Path
import math
import sys


HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1] / "flow/flights_port"


def _flight_tools():
    # The Starfall suite uses some of the same top-level module names.
    names = ("itinerary", "review", "screen", "inspect_plume", "verify_plume", "check_screenshots")
    previous = {n: sys.modules.pop(n) for n in names if n in sys.modules}
    sys.path.insert(0, str(PORT))
    try:
        import itinerary
        import review
        return itinerary, review
    finally:
        sys.path.pop(0)
        for name in names:
            sys.modules.pop(name, None)
        sys.modules.update(previous)


cards, check = _flight_tools()
Step, Route, MS100, require = cards.Step, cards.Route, cards.MS100, cards.require
SIZE = "1080x1800"
CANVAS, DIVISOR = (1080, 1800), cards.SIZES[SIZE]
LEFT, RIGHT = (270, 1530), (810, 1530)
# The frozen Switch and SwitchZh artwork in the installed A uses a 35x7 and
# a 23x11 grid respectively. Hash the row-major 0/1 mask (including spacing).
SWITCH = ("7041b95bfcad27746227ff549a83c7f59d744b94c8aae09cd834d629e7427ff7",
          "98c942dc2c1f79bf73076c901c7f57ea65a4f05a3a8389c0492207c8ddd4b7e6")
DENIALS = {"denied", "still-locked"}


@lru_cache(maxsize=1)
def _original():
    return cards.group(SIZE, cards.load())


def route(version, case="normal"):
    """B and repaired D share the landing rule. Their receipts remain distinct."""
    gated = version in ("B", "D")
    require(version == "A" or gated, "expected A, B or D")
    require(case in (("normal", "quick", "reverse-stop", "restart") if gated else
                     ("normal", "language", "quick")), "unknown version or case")
    switch, reverse = _original()
    stop = case == "reverse-stop"
    steps = list(reverse.steps if stop else switch.steps)
    if stop:
        require(steps[-1].height == 7 and steps[-1].flying, "late reverse reference drift")
        cards._tap(steps, "after-reverse", RIGHT, "flight", 1, False, False, MS100)
        steps.append(Step("first-ground", 0, False, False, MS100, sample=True))
    elif version == "A" and case == "normal":
        return switch
    else:
        steps = steps[:next(i for i, s in enumerate(steps) if s.name == "first-ground") + 1]

    zh = not stop
    if gated:
        if case == "restart":
            # A release for a language press from the killed window has no
            # matching capture here. It cannot unlock this instance.
            steps.append(Step("old-window-up", 0, True, False, mouse=("late", *LEFT), sample=True))
        cards._tap(steps, "denied", RIGHT, "flight", 0, zh, False, MS100)
        if stop:
            steps.append(Step("pending-language", 0, zh, False, mouse=("down", *LEFT)))
            return Route(case, SIZE, tuple(steps))
        if case != "quick":
            steps.extend([Step("hold", 0, zh, False, mouse=("down", *LEFT)),
                          Step("resume", 0, zh, False, sample=True, focus=True),
                          Step("old-button-up", 0, zh, False, mouse=("late", *LEFT), sample=True)])
            cards._tap(steps, "still-locked", RIGHT, "flight", 0, zh, False, MS100)

    if gated or case == "language":
        zh = not zh
        cards._tap(steps, "ground-switch", LEFT, "language", 0, zh, False)
        steps.append(Step("no-auto-launch", 0, zh, False, MS100, sample=True))
    cards._tap(steps, "relaunch", RIGHT, "flight", 6, zh, True, MS100)
    if case != "quick":
        for i, h in enumerate((12, 18, 24, 25), 2):
            steps.append(Step(f"second-rise-{i}", h, zh, True, MS100, sample=i == 5))
        cards._tap(steps, "second-descent", RIGHT, "flight", 19, zh, False, MS100)
        for i, h in enumerate((13, 7, 1, 0), 2):
            steps.append(Step(f"second-land-{i}", h, zh, False, MS100, sample=i == 5))
        cards._tap(steps, "unrestricted", RIGHT, "flight", 6, zh, True, MS100)
    return Route(case, SIZE, tuple(steps))


def drive(client, version, *, started=False, case="normal", publish=None):
    """Drive an already opened flow/driver/window.Window, leave closing to the caller."""
    require(client.canvas == CANVAS and client.divisor == DIVISOR and client.passive,
            "use a passive 1080x1800 preview at divisor 2")
    require(client.seq == int(started), "initial frame count")
    for step in route(version, case).steps[int(started):]:
        if step.name == "air-en-down" and publish is not None:
            require(version == "A", "only stage from A")
            publish()
        if step.focus:
            client.cancel("focus")
        client.frame(step.name, MS100 if step.focus else step.ns, mouse=step.mouse, sample=step.sample)


def prompt(rgba, zh):
    """Require the actual label above the language button, not just a prompt tag."""
    width, height, cell = (23, 11, 4) if zh else (35, 7, 6)
    x0, y0 = 270 - width * cell // 2, 1378 - height * cell // 2
    mask = bytearray()
    for row in range(height):
        for col in range(width):
            # Check a sample shared by GPU and the even-phase visible client.
            x = (x0 + col * cell + cell // 2) & ~1
            y = (y0 + row * cell + cell // 2) & ~1
            i = 4 * (y * 1080 + x)
            rgb = rgba[i:i + 3]
            require(rgb in (b"\x17\x24\x4d", b"\x4c\xe4\xca"), "wrong switch prompt ink or backing")
            mask.append(49 if rgb == b"\x17\x24\x4d" else 48)
    require(sha256(mask).hexdigest() == SWITCH[zh], "missing or incorrect visible switch prompt")
    return "切换" if zh else "SWITCH"


def _rejected(step, previous, state, decision):
    # A missing pointer edge or stale gesture is not a gameplay refusal.
    before = previous["state"]
    down, = before["routes"]
    up, = state["routes"]
    target = previous["targets"][1]
    require(down["down"] and not up["down"] and not down["activated"] and up["activated"]
            and down["consumed"] and up["consumed"] and down["gesture"] == up["gesture"] > 0
            and up["pointer"] == down["pointer"] == 1
            and (up["x"], up["y"]) == (down["x"], down["y"]) == step.mouse[1:] == RIGHT
            and down["generation"] == up["generation"] == target["generation"]
            and before["holding"] == down["control"] == up["control"] == up["action"] == state["clicked"] == 2,
            "no paired click for denied flight")
    require(decision and state["decisions"] == [decision] and decision["action"] == decision["target"] == "flight"
            and decision["accepted"] is False and decision["feedback"] is True
            and decision["measure"] == "launched" and decision["before"] == decision["after"] == 0
            and decision["request"] == "" and decision["reason"] == "ground_switch_required"
            and state["lastFlightRequest"] == before["lastFlightRequest"] and before["grounded"]
            and before["landings"] == 1, "wrong or missing business denial")


class Flight(check.Flight):
    """Use the original particle, UI, gesture and image oracles for multi-landing sessions."""
    def __init__(self):
        super().__init__(CANVAS)
        self.landings = []
        self.show_prompt = False

    def observe(self, number, step, frame):
        observation, rows = frame["observation"], frame["rows"]
        state = observation["state"]
        previous = self.previous
        if previous:
            require(all(previous[k] == observation[k] > 0 for k in ("world", "load")) and
                    previous["state"]["activeRevision"] == state["activeRevision"], "world or revision changed")
            if previous["state"]["height"] > 0 and step.height == 0:
                self.landings.append(number)
            if step.ns == 0:
                require(previous["state"]["plume"] == state["plume"], "zero time advanced exhaust")

        self.clock += step.ns
        self.burning += step.ns if step.flying else 0
        self.steps += int(step.ns != 0)
        grounded = step.height == 0 and not step.flying
        require(state["presentedVersion"] == number and state["inputVersion"] == (0 if step.focus else number - 1)
                and state["presentedSubmission"] == frame["receipt"]["completion"], "unlinked presentation")
        require(state["chinese"] is step.zh and state["language"] == ("zh-CN" if step.zh else "en")
                and state["launched"] is step.flying and state["grounded"] is grounded
                and state["lastLanding"] == (self.landings[-1] if self.landings else 0)
                and state["landings"] == len(self.landings), "language, flight direction or landing")
        h = step.height
        lift = 360 * h * h * (75 - 2*h) / 25**3
        center = 918 - lift + 6 * math.sin(3 * self.clock / 1e9)
        require(abs(state["height"] - h/25) < 1e-5 and abs(state["time"] - self.clock / 1e9) < .00002
                and abs(state["rocketX"] - 540) < .01 and abs(state["rocketY"] - center) < .01
                and abs(state["nozzle"] - center - 111) < .01, "wrong position or clock")
        role = int(step.zh and grounded)
        placement = "18" if role else "16"
        active = state["active"]
        require(active["width"] == 378 and active["state"] == role and active["placement"] == placement
                and tuple(slot for slot in rows[8::10] if 7 <= slot <= 14) == step.slots, "wrong control artwork")
        check._targets(CANVAS, observation["targets"], rows, placement)
        check._ownership(step, state, previous)
        if step.action:
            self.show_prompt = step.name in DENIALS
        require(rows[8::10].count(15) == int(self.show_prompt)
                and rows[7::10].count(50) == int(self.show_prompt), "unexpected prompt presence")
        if step.name in DENIALS:
            _rejected(step, previous, state, observation["decision"])
        else:
            self.interaction(step, state, observation["decision"])
        measured = check.inspect_plume.meter(rows, *CANVAS, steady=False)
        require(abs(measured["shipY"] - center) < .01, "drawn rocket differs from requested trajectory")
        self.exhaust(state["plume"], rows, measured)
        self.previous = observation
        return dict(rocketY=measured["shipY"], aboveFloor=lift, particles=measured["live"], landings=len(self.landings),
                    chinese=step.zh, launched=step.flying, grounded=grounded)


def audit(folder, expected, *, case="normal"):
    """Replay one evidence directory. Checks the requested version, not an inferred selection."""
    sys.path.insert(0, str(HERE))
    try:
        import port_record
    finally:
        sys.path.pop(0)
    return port_record.audit(Path(folder), expected, route(expected[0], case))
