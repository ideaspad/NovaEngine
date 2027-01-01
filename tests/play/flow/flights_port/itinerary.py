"""Expand the sealed Starport A operation cards. No game, SDK or device imports."""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
import runpy


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SIZES = {"1080x1800": 2, "1080x2400": 3, "720x1600": 2, "768x1024": 2, "393x853": 1}
CASES = (*SIZES, "plume", "steady", "isolation")
ORACLE = "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e"
ACTIONS = "2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02"
MS100 = 100_000_000


def require(condition, message):
    if not condition:
        raise ValueError(message)


def load(folder=None):
    if folder is None:
        # Rebuild the two byte-identical inputs on a clean checkout.
        scripts = HERE.parent / "oracle"
        raw = runpy.run_path(str(scripts / "freeze.py"))["encoded"]()
        cards = runpy.run_path(str(scripts / "cards.py"))["cards"](json.loads(raw))
        actions = (json.dumps(list(cards), separators=(",", ":"), sort_keys=True) + "\n").encode()
    else:
        raw = (folder / "expected.json").read_bytes()
        actions = (folder / "actions.json").read_bytes()
    require(sha256(raw).hexdigest() == ORACLE and sha256(actions).hexdigest() == ACTIONS,
            "Expected the original PLCASE-02 installed A oracle and action cards")
    reference = json.loads(raw)["starport"]["reference"]
    return reference, [row for row in json.loads(actions) if row["game"] == "Starport"]


@dataclass(frozen=True)
class Step:
    name: str
    # Independent reference position in twenty-fifths of the travel parameter.
    height: float
    zh: bool
    flying: bool
    ns: int = 0
    mouse: tuple[str, int, int] | None = None
    action: str = ""
    sample: bool = False
    focus: bool = False

    @property
    def slots(self):
        return (8, 10, 13 + self.flying) if self.zh else (7, 9, 11 + self.flying)


@dataclass(frozen=True)
class Route:
    key: str
    size: str
    steps: tuple[Step, ...]

    @property
    def canvas(self):
        return tuple(map(int, self.size.split("x")))


def _tap(plan, name, at, action, altitude, chinese, flying, ns=0, sample=True):
    prior = plan[-1]
    plan.append(Step(name + "-down", prior.height, prior.zh, prior.flying, mouse=("down", *at)))
    plan.append(Step(name, altitude, chinese, flying, ns, ("up", *at), action, sample))


def _flight(size, card):
    plan = [Step("initial", 0, False, False, sample=True)]
    _tap(plan, "ground-zh", card["left"], "language", 0, True, False)
    _tap(plan, "launch", card["right"], "flight", 6, True, True, MS100)
    for i, height in enumerate((12, 18, 24, 25), 2):
        plan.append(Step(f"rise-{i}", height, True, True, MS100, sample=i == 5))
    require(all(x % SIZES[size] == 0 for p in (card["left"], card["right"]) for x in p),
            "operator pixel is not represented by the client")
    return plan


def _pair(size, card, reverse, frozen, frames):
    plan = _flight(size, card)
    _tap(plan, "air-en", card["left"], "language", 25, False, True)
    _tap(plan, "land-1", card["right"], "flight", 19, False, False, MS100)
    for n, h in enumerate((13, 7, 1), 2):
        plan.append(Step(f"land-{n}", h, False, False, MS100, sample=n == 4))
    if reverse:
        _tap(plan, "reverse-at-400", card["right"], "flight", 1, False, True)
        plan.append(Step("new-ascent", 7, False, True, MS100, sample=True))
    else:
        _tap(plan, "switch-at-400", card["left"], "language", 1, True, False)
        plan.append(Step("first-ground", 0, True, False, MS100, sample=True))
        _tap(plan, "relaunch", card["right"], "flight", 6, True, True, MS100)
    # A tap and its following 100 ms can occupy the same release frame. At
    # 400 ms both edges are zero-time; the wait follows the displayed action.
    inputs = []
    for step in plan:
        if step.action:
            inputs.append(dict(tap=list(step.mouse[1:])))
        if step.ns:
            inputs.append(dict(waitMs=step.ns // 1_000_000))
    require(inputs == frozen["steps"] and frozen["viewport"] == card["viewport"], "action card drift")
    kind = "late-reverse" if reverse else "late-switch"
    checks = {f["input"]["step"]: f for f in frames if f["input"]["session"] == size + "/" + kind + "/1"}
    for step in plan:
        if step.name.endswith("-down") or step.name == "relaunch":
            continue
        expected = checks[step.name]
        d = expected["input"]
        require(d["dtNs"] == step.ns and (not step.action or (d["x"], d["y"]) == step.mouse[1:])
                and list(step.slots) == expected["slots"], "oracle input differs at " + step.name)
        k = step.height
        expected_lift = card["viewport"][1] * (75 - 2*k) * k*k / (5 * 25**3)
        require(abs(expected_lift - expected["aboveFloorPx"]) < 1e-8, "travel reference drift")
    if not reverse:
        # Continue the same flight and exercise both early reversals.
        plan.append(Step("rising", 12, True, True, MS100))
        _tap(plan, "reverse-up", card["right"], "flight", 6, True, False, MS100)
        _tap(plan, "reverse-down", card["right"], "flight", 12, True, True, MS100)
    return Route(size + "-" + kind, size, tuple(plan))


def _plume(size, card, frames, *, warm):
    # Keep the five 100 ms steps from PLCASE, and also compare a separate
    # uninterrupted 120 Hz flight from the first instant of thrust.
    if warm:
        plan = _flight(size, card)
    else:
        plan = _flight(size, card)[:3]
        _tap(plan, "launch", card["right"], "flight", 0, True, True)
    reference = [x for x in frames if x["input"]["session"] == size + "/exhaust/1"
                 and x["input"]["step"].startswith("hz120-")]
    for index, row in enumerate(reference, 1):
        dt = row["input"]["dtNs"]
        require(row["input"]["step"] == f"hz120-{index}" and
                dt == index * 10**9 // 120 - (index - 1) * 10**9 // 120, "exhaust clock")
        height = 25 if warm else min(25, index / 2)
        plan.append(Step(f"hz120-{index}", height, True, True, dt, sample=index in (1, 60, 121, 160, 200, 240)))
    require(len(reference) == 240, "240 visible airborne frames required")
    return Route("plume" if warm else size + "-steady", size, tuple(plan))


def _isolation(size, card):
    right, left = card["right"], card["left"]
    pilot = _flight(size, card)
    pilot += [
        Step("before-second", 25, True, True, sample=True),
        Step("after-second", 25, True, True, sample=True),
        Step("land-hold", 25, True, True, mouse=("down", *right)),
        Step("restore", 25, True, True, focus=True, sample=True),
        Step("old-release", 25, True, True, mouse=("late", *right), sample=True),
    ]
    _tap(pilot, "new-land", right, "flight", 19, True, False, MS100)
    for i, h in enumerate((13, 7, 1, 0), 2):
        pilot.append(Step(f"landing-{i}", h, True, False, MS100, sample=i in (4, 5)))
    guest = (Step("initial", 0, False, False, sample=True),
             Step("idle", 0, False, False, MS100, sample=True))
    restart = [guest[0], Step("previous-release", 0, False, False, mouse=("late", *right), sample=True)]
    gap = [card["viewport"][0] // 2, left[1]]
    _tap(restart, "gap", gap, "", 0, False, False)
    restart += [Step("drag-start", 0, False, False, mouse=("down", *left)),
                Step("drag-across", 0, False, False, mouse=("up", *right), sample=True)]
    _tap(restart, "valid", left, "language", 0, True, False)
    return (Route("pilot", size, tuple(pilot)), Route("guest", size, guest),
            Route("restart", size, tuple(restart)))


def group(case, inputs):
    base, cards = inputs
    if case in SIZES:
        i = list(SIZES).index(case)
        return tuple(_pair(case, base["cards"][i], bool(j), cards[2*i+j], base["frames"]) for j in (0, 1))
    # The smallest viewport presents every logical pixel. No integer reduction
    # is involved in the 240-frame or focus/instance evidence.
    if case == "plume":
        return (_plume("393x853", base["cards"][-1], base["frames"], warm=True),)
    if case == "steady":
        return tuple(_plume(size, card, base["frames"], warm=False)
                     for size, card in zip(SIZES, base["cards"], strict=True))
    require(case == "isolation", "unknown Starport case")
    return _isolation("393x853", base["cards"][-1])
