"""Independent, CPU-only verification for a single displayed Starfall A session."""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path
import re
import runpy
import struct


ORACLE = Path(__file__).resolve().parents[1] / "oracle"
PLFIRST = runpy.run_path(str(ORACLE.parents[1] / "acceptance/frames.py"))
PINS = {
    "expected.json": "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e",
    "actions.json": "2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02",
}
CARDS = ("five", "six", "seven", "eight", "death", "pause")
TICK = 10_000_000
LAUNCH, RETRY, CLAIM = (480, 490), (480, 366), (757, 366)
WIDTH, HEIGHT = 960, 540


def require(test, message):
    if not test:
        raise ValueError(str(message))


def digest(data):
    return sha256(data).hexdigest()


def read(data, name):
    require(digest(data) == PINS[name], f"unexpected oracle {name}")
    return json.loads(data)


def oracle(folder=None):
    # Neither input comes from the game. Rebuild only through the pinned PLCASE tables.
    freeze = runpy.run_path(str(ORACLE / "freeze.py"))
    cards = runpy.run_path(str(ORACLE / "cards.py"))
    source = read((folder / "expected.json").read_bytes() if folder else freeze["encoded"](), "expected.json")
    inputs = read((folder / "actions.json").read_bytes() if folder else
                  (json.dumps(list(cards["cards"](source)), separators=(",", ":"),
                              sort_keys=True, allow_nan=False) + "\n").encode(), "actions.json")
    case = source["starfall"]
    plans = [case["plans"][r] for r in case["required"]] + [case["pauseReference"]]
    table = {name: (card["steps"], plan) for name, card, plan in
             zip(CARDS, (c for c in inputs if c["game"] == "Starfall"), plans, strict=True)}
    middle = case["plans"]["midpoint"]
    table["midpoint"] = (list(cards["flight"](middle)), middle)
    return table


def ledger(raw, expected=None):
    doc = json.loads(raw)
    core = dict(version=1, kind="ledger", app="starfall", player="local", activity="flight")
    ticket = [] if expected is None else [dict(requestId=expected["id"], won=True, crystals=expected["gems"],
                                               minimum=6, state="claimed")]
    if expected is not None:
        require(re.fullmatch("[0-9a-f]{32}", expected["id"]) and expected["gems"] in (6, 7, 8), "bad receipt")
    value = dict(**core, data=dict(balance=len(ticket), requests=ticket), checksum="")
    value["checksum"] = digest(json.dumps(value, separators=(",", ":")).encode())
    require(doc == value and raw == json.dumps(value, separators=(",", ":")).encode(),
            "ledger does not match the local account, original win and request")
    return digest(raw)


def rows(frame):
    words = frame["rows"]
    require(0 < len(words) <= 1280 and len(words) == frame["receipt"]["records"] * 10,
            "missing or extra draw records")
    return [words[index:index+10] for index in range(0, len(words), 10)]


def panel(frame, result):
    visible = rows(frame)
    def unique(tag, texture, rgba):
        selected = [r for r in visible if r[7] == tag]
        require(len(selected) == 1 and selected[0][8] == texture and selected[0][6] == rgba,
                f"wrong sprite {tag}")
    white = 0xffffffff
    unique(3001, 9 if result["won"] else 10, white)
    unique(3006, 11, white)
    for i in range(6):
        unique(3010+i, 2, white if i < result["lit"] else 0x637b9fc0)
    bonus = [r[7] for r in visible if 3016 <= r[7] < 3020]
    require(bonus == list(range(3016, 3016 + result["stars"])), "wrong number of panel bonus stars")
    for tag in bonus:
        unique(tag, 5, 0xffd16bff)
    return dict(lit=result["lit"], stars=len(bonus))


def effect(frame, live, *, birth=False, dispersed=False):
    badge = frame["observation"]["state"]["badge"]
    fx = badge["effect"]
    active = [r for r in rows(frame) if 3500 <= r[7] < 3512]
    require(badge["credit"] is birth and
            fx["requested"] == fx["accepted"] == (12 if birth else 0) and
            fx["live"] == fx["drawn"] == len(active) == live and
            fx["clipped"] == fx["budgetDropped"] == fx["dropped"] == 0, "wrong credit or burst count")
    require([r[7] for r in active] == list(range(3500, 3500 + live)) and
            all(r[8] == 5 and r[6] & 255 for r in active), "undrawn burst")
    if birth or dispersed:
        centers = set()
        for row in active:
            w, _, x, _, h, y = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
            require(0 < w and 0 < h and 0 <= x <= WIDTH-w and 0 <= y <= HEIGHT-h, "burst outside viewport")
            centers.add((round(x+w/2, 2), round(y+h/2, 2)))
        if birth:
            require(fx["eventId"] == 1 and centers == {(712, 171)}, "wrong burst origin")
        if dispersed:
            require(len(centers) > 1, "burst did not move")


def claim(frame, gems):
    obs = frame["observation"]
    badge = obs["state"]["badge"]
    action = obs["decision"]
    require(action and action["target"] == "badge" and action["action"] == "claim" and
            action["accepted"] is True and action["measure"] == "balance" and
            action["before"] == 0 and action["after"] == 1 and action["feedback"] is True and
            badge["requestId"] == action["request"] and badge["status"] == "claimed" and
            badge["balance"] == badge["requests"] == 1, "wrong or unlinked claim")
    effect(frame, 12, birth=True)
    return dict(id=action["request"], gems=gems)


def image(work, frame):
    def path(root, name):
        file = (root / name).resolve(strict=True)
        require(file.is_relative_to(root.resolve()), "image outside the recorded session")
        return file
    raw = path(work / "output", frame["filename"]).read_bytes()
    file = path(work, frame["file"])
    screen = PLFIRST["Frame"](file.parent, dict(file=file.name, sha256=frame["screen"]), (WIDTH, HEIGHT))
    require(digest(raw) == frame["sha256"] and len(raw) == 4 * WIDTH * HEIGHT, "changed image or dimensions")
    rgb = bytearray(3 * WIDTH * HEIGHT)
    for i in range(3):
        rgb[i::3] = raw[i::4]
    require(screen.pixels == rgb, "client and GPU pixels differ")
    # These measurements come from the visible client, independently of draw
    # tags. The operator card separately fixes gems and outcome on the timeline.
    state = frame["observation"]["state"]
    if state["scene"] == "Flight":
        PLFIRST["crystals"](screen, state["gems"])
        if state["screen"] in ("Won", "Lost"):
            accent = PLFIRST["GREEN"] if state["screen"] == "Won" else (255, 102, 136)
            screen.check("result accent", (424, 308, 536, 314), accent, 672, 672)
    return rgb


def changes(before, after, box):
    x1, y1, x2, y2 = box
    changed = sum(before[i:i+3] != after[i:i+3] for y in range(y1, y2)
                  for i in range((y*WIDTH+x1)*3, (y*WIDTH+x2)*3, 3))
    require(changed > 0, f"no RGB change in {box}")
    return changed


def badge_plate(rgb, owned):
    # Interior of the button above the word, away from the bevel and icon.
    # The active face is gold, the persisted receipt face is mint.
    for x in (726, 757, 810):
        offset = 3 * (343 * WIDTH + x)
        red, green, blue = rgb[offset:offset+3]
        require((green > blue > red if owned else red > green > blue)
                and max(red, green) > 200, "wrong visible badge state")


def combat(state, tick, expected, x, screen="Playing"):
    require(state["screen"] == screen and state["scene"] == "Flight" and state["ticks"] == tick,
            f"expected {screen} tick {tick}, observed {state['screen']} at {state['ticks']}")
    require(state["gems"] == expected["gems"] and state["lives"] == expected["lives"]
            and state["shield"] is expected["shield"] and abs(state["x"]-x) < .01,
            f"wrong crossing, injected reward, damage or steering at tick {tick}")
    kills = state["kills"]
    require(type(kills) is int and 0 <= kills <= min(8, tick//300+1)
            and state["score"] == 100*state["gems"] + 50*kills, f"wrong score at tick {tick}")


def battle_timeline(steps, plan):
    """Partition time before any action. Inputs, steering and results are independent of runtime replies."""
    tick = lane_since = 0
    x = target = 336
    encounters = {r["step"]: r for r in plan["crossings"]}
    end = plan["result"]["step"]
    current = plan["retry"]
    for row in steps[1:]:
        if "atBattleStep" in row or "waitFor" in row:
            goal = row.get("atBattleStep", end)
            while tick < goal:
                until = min(tick+15, goal, *(i for i in (*encounters, lane_since+20)
                                             if tick < i))
                dt = until - tick
                tick = until
                x = min(x+dt*14.4, target) if target > x else max(x-dt*14.4, target)
                if tick in encounters:
                    current = encounters[tick]
                    require(abs(x-current["x"]) < .01, "operator card diverges from independent crossing")
                yield dict(tick=tick, dt=dt*TICK, x=x, expected=current, crossing=tick in encounters)
            if "waitFor" in row:
                return
            point = tuple(row["tap"])
            if point[1] == 446:
                lane_since = tick
                target = point[0]
            yield dict(tick=tick, point=point, x=x, expected=current)
        elif "waitMs" in row:
            yield dict(tick=tick, wait=row["waitMs"], x=x, expected=current)
    raise ValueError("incomplete flight card")
