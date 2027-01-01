"""Validate CPU observations against independently scheduled input and expected HUD states."""

from copy import deepcopy

from .routes import IDENTITY, POINTS, plan, routes

RECORD = {**IDENTITY, "format": "starfall.commands.v1"}


def cases():
    yield from (plan(route) for route in routes())
    yield plan("midpoint")
    yield plan("LRLRLRLR", pause=True)


def schedule(case):
    """Sample each side of a crossing, including the fourth hit and the 25 s deadline."""
    yield "title", 0, None
    samples = []
    for cross in case["crossings"]:
        samples.extend([(cross["step"] - 1, "before"), (cross["step"], "cross")])
    end = case["result"]["step"]
    if end == 2500:
        samples.extend([(2499, "before"), (2500, "end")])
    for action in case["actions"]:
        name, step = action["action"], action["step"]
        if name == "PAUSE":
            samples.append((step, "playing"))
        if name == "RESUME":
            samples.append((step, "frozen"))
        samples.append((step, name))
        if name in ("L", "R"):
            samples.append((step + 20, "steered"))
    for step, name in sorted(samples, key=lambda item: item[0]):
        yield name, step, POINTS.get(name)


def inputs(case):
    """No results, model state or impact choices are supplied to the game."""
    delay = 0
    session = case["route"] + ("-pause" if case["pause"] else "")
    for index, (name, step, point) in enumerate(schedule(case), 1):
        if name == "frozen":
            delay = next(a["waitMs"] for a in case["actions"] if a["action"] == "RESUME")
        ms = 10 * step + delay
        # Every scripted observation adds one zero-time frame after its elapsed ticks.
        yield {"session": session, "frame": ms // 10 + index, "ms": ms,
               "action": name if point else "", "xy": list(point or ())}


def require(row, **expected):
    for key, value in expected.items():
        if key not in row or type(row[key]) is not type(value) or row[key] != value:
            raise ValueError(f"{key}: expected {value!r}, observed {row.get(key)!r}")


def validate(case, record, trial=False):
    """Reject the first wrong input, reused frame, bad observation or mismatched game."""
    require(record, **RECORD, route=case["route"], pause=case["pause"], trial=trial)
    scheduled = list(schedule(case))
    rows = record["frames"]
    if len(rows) != len(scheduled):
        raise ValueError(f"frames: expected {len(scheduled)}, observed {len(rows)}")
    previous_ship = frozen = None
    gems, lives, shield, x = 0, 3, True, 336
    kills = 0
    target = x
    end = case["result"]
    for index, ((name, step, _), sent, row) in enumerate(zip(scheduled, inputs(case), rows, strict=True), 1):
        try:
            require(row, input=sent)
            if name == "title":
                require(row, panel=7, button=8, accent=0xff7a45ff if trial else 0x53e5dbff, ship=0)
                continue
            if name in ("L", "R"):
                target = POINTS[name][0]
            elif name == "steered":
                x = target
            elif name == "cross":
                state = next(w for w in case["crossings"] if w["step"] == step)
                gems, lives, shield, x = (state[k] for k in ("gems", "lives", "shield", "x"))
            elif name == "before" and case["route"] == "midpoint" and step == 199:
                # Nine of twenty 14.4 px increments from the left lane.
                x = 336 + 9 * 14.4
            elif name == "PLAY_AGAIN":
                step, gems, lives, shield, x, kills = 0, 0, 3, True, 336, 0
            finished = step == end["step"]
            paused = name in ("PAUSE", "frozen")
            model = row["model"]
            destroyed = model["destroyed"]
            if type(destroyed) is not int or not kills <= destroyed <= min(8, step // 300 + 1):
                raise ValueError(f"invalid destroyed count {destroyed!r}")
            if name in ("LAUNCH", "PAUSE", "frozen", "RESUME", "PLAY_AGAIN") and destroyed != kills:
                raise ValueError("unexpected kill on transition")
            kills = destroyed
            require(model, step=step, gems=gems, lives=lives, shield=shield,
                    won=finished and end["won"], lost=finished and not end["won"],
                    pickups=gems, blocks=int(not shield), damage=3 - lives,
                    kills=kills, score=gems * 100 + kills * 50)
            require(row, lit=min(gems, 6), stars=max(gems - 6, 0))
            if finished:
                require(row, panel=9 if end["won"] else 10, button=11, ship=0)
                if gems == 8 and kills != 8:
                    raise ValueError("perfect route must destroy all eight drones")
                continue
            if paused:
                require(row, panel=15, button=13, accent=0xffd16bff)
            else:
                require(row, panel=0, button=12, accent=0x53e5dbff, lives=lives,
                        shield=shield, progress=step)
            if type(row["ship"]) is not int or row["ship"] <= 0:
                raise ValueError("missing ship")
            if name == "PLAY_AGAIN":
                if row["ship"] == previous_ship:
                    raise ValueError("reused ship on retry")
            elif previous_ship is not None:
                require(row, ship=previous_ship)
            previous_ship = row["ship"]
            if not abs(row["shipX"] - x) < 0.001:
                raise ValueError(f"shipX: expected {x}, observed {row['shipX']}")
            if name == "playing":
                frozen = row["flight"]
                if not isinstance(frozen, str) or len(frozen) != 64:
                    raise ValueError("missing flight commands")
            elif name in ("PAUSE", "frozen", "RESUME"):
                require(row, flight=frozen)
        except (KeyError, TypeError, ValueError) as exc:
            raise ValueError(f"{case['route']} sample {index} {name} step {step}: {exc}") from exc


def rejection_tests(case, record, trial):
    """Challenge the verifier on copies of the pause run. Never send mutations to a game."""
    frozen = next(i for i, (name, _, _) in enumerate(schedule(case)) if name == "frozen")
    frames = record["frames"]
    changes = {
        "mixedGame": (("game",), "starport"),
        "mixedBaseline": (("baseline",), "other"),
        "wrongCrystalCount": (("frames", -2, "model", "gems"), 7),
        "wrongStars": (("frames", -2, "stars"), 1),
        "falseScore": (("frames", -2, "model", "score"), 1250),
        "injectedInput": (("frames", 1, "input", "score"), 100),
        "wrongLane": (("frames", 2, "input", "xy"), [624, 446]),
        "reusedFrame": (("frames", frozen), frames[frozen - 1]),
        "wrongSession": (("frames", frozen, "input", "session"), "LRLRLRLR"),
        "pauseMoved": (("frames", frozen, "flight"), frames[1]["flight"]),
        "resumeJumped": (("frames", frozen + 1, "progress"), 350),
        "oldShip": (("frames", -1, "ship"), frames[1]["ship"]),
    }
    failures = {}
    for label, (keys, value) in changes.items():
        changed = deepcopy(record)
        parent = changed
        for key in keys[:-1]:
            parent = parent[key]
        parent[keys[-1]] = value
        try:
            validate(case, changed, trial)
        except ValueError as exc:
            failures[label] = str(exc)
        else:
            raise ValueError(f"accepted invalid observation: {label}")
    validate(case, record, trial)
    return failures
