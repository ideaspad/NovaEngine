"""PLRACE-01/02. Map frozen operator cards to player gestures and observations."""
from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
import runpy


CASES = ("5", "6", "7", "8", "death", "pause")
POINTS = {"Launch": (480, 490), "PlayAgain": (480, 366), "Claim": (757, 366)}
PINS = {
    "expected.json": "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e",
    "actions.json": "2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02",
}
SIZE = (960, 540)
BURST_SAMPLES = tuple((f"burst-{i}", i / 20) for i in range(1, 21))


def require(value, reason):
    if not value:
        raise ValueError(reason)


def load_cards(folder=None):
    """A new checkout can reconstruct exactly what the reviewers sealed before development."""
    if folder is None:
        oracle = Path(__file__).resolve().parents[1] / "oracle"
        expected = runpy.run_path(str(oracle / "freeze.py"))["encoded"]()
        cards = runpy.run_path(str(oracle / "cards.py"))["cards"]
        rows = list(cards(json.loads(expected)))
        actions = (json.dumps(rows, separators=(",", ":"), sort_keys=True) + "\n").encode()
    else:
        expected = (folder / "expected.json").read_bytes()
        actions = (folder / "actions.json").read_bytes()
    for raw, name in zip((expected, actions), PINS):
        require(sha256(raw).hexdigest() == PINS[name], f"changed frozen input {name}")
    source = json.loads(expected)["starfall"]
    plans = [source["plans"][key] for key in source["required"]] + [source["pauseReference"]]
    rows = [x for x in json.loads(actions) if x["game"] == "Starfall"]
    return dict(zip(CASES, zip(rows, plans, strict=True), strict=True))


@dataclass(frozen=True)
class Event:
    name: str
    after: str = ""
    delay: float = 0
    point: tuple | None = None
    interrupt: bool = False

    def deadline(self, stamps):
        return stamps[self.after] + self.delay

    def check_time(self, stamps, instant):
        if self.after:
            delta = instant - self.deadline(stamps)
            require(-.005 <= delta <= .36, f"missed {self.name} by {delta:.3f}s")

    def steps(self):
        if self.point is None:
            yield ("capture", self.name)
        else:
            yield ("down", self.name + "-down")
            if self.interrupt:
                yield ("minimize", "minimize-1")
                yield ("restore", "restore-1")
            yield ("up", self.name + "-up")


def itinerary(card, *, reopened=False):
    """A separate cold-start attempt on the original 6-gem save tests no additional credit.

    All deadlines use monotonic seconds. The first steering gesture follows proof that the
    board has opened. Keep down and up apart so that the real window can draw the held state.
    """
    require(tuple(card["viewport"]) == SIZE, "unexpected Starfall viewport")
    steps = card["steps"]
    require(steps[0] == {"tap": "Launch"} and steps[-1] == {"tap": "PlayAgain"}, "card endpoints")
    yield Event("hangar")
    yield Event("launch", point=POINTS["Launch"])
    yield Event("entry", "launch", .12)
    anchor, base, wave = "launch", 0., 0
    for i, step in enumerate(steps):
        if "atBattleStep" not in step:
            continue
        time = step["atBattleStep"] / 100
        xy = tuple(step["tap"])
        if xy == (902, 45):
            yield Event("pause", anchor, time - base, xy)
            yield Event("paused", "pause", .15)
            yield Event("frozen", "pause", .85)
        elif xy == (480, 366):
            yield Event("resume", "pause", steps[i-1]["waitMs"] / 1000, xy)
            anchor, base = "resume", time
            yield Event("resumed", anchor, .15)
        else:
            wave += 1
            since = time - base
            yield Event(f"lane-{wave}", anchor, since, xy)
            yield Event(f"steered-{wave}", anchor, since + .8)
            if wave < 8 and steps[i+1].get("waitFor") == "result-panel":
                # Fatal collision. No live HUD after the fourth hit.
                yield Event("final-hud", anchor, since + 1.72)
            else:
                yield Event(f"crossed-{wave}", anchor, since + 2.32)
    require(wave in (4, 8), "unexpected number of waves")
    if wave == 8:
        yield Event("final-hud", anchor, 24.72 - base)
    win = {"tap": "Claim"} in steps
    yield Event("won" if win else "lost", anchor, (25 if wave == 8 else 11) + .48 - base)
    if win:
        # The owned button has no action. Press the same point after a cold launch
        # to confirm the original receipt and prove no additional burst or credit.
        yield Event("claim", point=POINTS["Claim"])
        # An in-process save may leave the last presented pressed frame on
        # screen. Observe the transition, expansion, expiry and settled panel.
        for name, seconds in BURST_SAMPLES:
            yield Event(name, "claim", seconds)
        yield Event("owned", "claim", steps[-2]["waitMs"] / 1000 + .7)
    if reopened:
        yield Event("return", point=(480, 490))
        yield Event("returned", "return", .75)
        yield Event("interrupted-launch", point=POINTS["Launch"], interrupt=True)
        yield Event("late-release", "interrupted-launch", .25)
        yield Event("relaunch", point=POINTS["Launch"])
        yield Event("fresh", "relaunch", .75)
    else:
        yield Event("play-again", point=POINTS["PlayAgain"])
        yield Event("retry", "play-again", .75)
