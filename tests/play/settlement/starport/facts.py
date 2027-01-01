"""Expected transitions come from the independent operation table, never from the displayed text."""
import math

from cases import Flight, check_draw, number, require, sprites
from scenarios import plan


def verify(records):
    seen, points = set(), {}
    previous = remembered = None
    for step, row in zip(plan(), records, strict=True):
        name, action = step["name"], step["action"]
        case, label = name.split("/")
        if label == "open":
            if case == "reopen":
                require(previous["locked"] and previous["switchPending"] and previous["after"] == row["before"],
                        name + " must leave a pending receipt in a matching pose")
            owner = row["instance"]
            require(owner > 0 and owner not in seen, name + " reused owner")
            seen.add(owner)
            state = Flight()
            frame = shown = 0
            locked = landed = waiting = False
            prior = dict(height=0, launched=False, chinese=False)
        frame += 1
        require(row["step"] == step and row["instance"] == owner and row["frame"] == frame, name + " event")
        require(row["before"] == prior and row["lockedBefore"] == locked and row["landedBefore"] == landed,
                name + " wrong pre-state")
        # The fixture specifies which intended taps never enter the game.
        denied = (label == "immediate" and case != "free") or label in ("post-resume", "still-blocked")
        hit = 1 if action in ("switch", "remember") else 2 if action in ("lift", "land") else 0
        click = 0 if denied else hit
        require(row["eligible"] == (not state.launched and not locked and not waiting), name + " eligibility")
        require(row["hit"] == hit and row["denied"] == denied and row["clicked"] == click
                and row["edges"] == (2 if click else 0), name + " input")
        require(row["inputVersion"] == (0 if action == "resume" else shown), name + " input version")
        require(row["stale"] == (remembered if action == "stale" else None), name + " old session")
        if action == "remember":
            remembered = owner
        waiting = step["receipt"] != "accept"
        if not waiting:
            shown = frame
        elif click:
            # A changed language invalidates the old hit targets on display failure.
            shown = 0
        require(row["confirmed"] == (not waiting) and row["status"] == ("NotPresented" if waiting else "Ok")
                and row["submitted"] == (step["receipt"] != "fail-submit") and row["presentedVersion"] == shown,
                name + " receipt")
        state.launched ^= click == 2
        state.chinese ^= click == 1
        state.tick("idle", 0 if action == "resume" else step["ms"] * 1_000_000)
        pose = row["after"]
        require(abs(pose["height"] - state.height) < .00001 and pose["launched"] == state.launched
                and pose["chinese"] == state.chinese and abs(row["time"] - state.ns / 1e9) < .00001, name + " pose")
        require(row["plume"] == state.plume(), name + " plume")
        check_draw(dict(step=dict(width=1080, height=1800), rows=row["rows"]), state, "idle", {})
        if label == "touchdown":
            landed, locked = True, case != "free"
        if label in ("ground-language", "shown-again"):
            locked = False
        require(row["switchPending"] == (label in ("switch-accepted", "still-hidden")), name + " switch receipt")
        if label in ("still-hidden", "shown-again"):
            require(row["before"] == pose and row["rows"] == previous["rows"], name + " changed during retry")
        require(row["locked"] == locked and row["landed"] == landed
                and row["canLaunch"] == (not locked and not waiting and not state.launched), name + " lock")
        if label == "near":
            require(abs(pose["height"] - .04) < .00001 and not pose["launched"], name + " still descending")
        if label in ("reverse", "late-language") or name == "same/touchdown":
            require(abs(prior["height"] - .04) < .00001, name + " wrong timing")
        if label in ("near", "touchdown", "unconfirmed", "immediate", "reverse", "third", "old-switch", "pause",
                     "switch-accepted", "still-hidden", "shown-again", "just-redraw"):
            drawn = sprites(row)
            center = number(drawn[4][5]) + 144
            elevation = 1800 * .51 + 6 * math.sin(3 * row["time"]) - center
            if label == "near":
                require(abs(elevation - 1.68192) < .01, name + " elevation excluding idle motion")
            points[name] = dict(instance=owner, frame=frame, height=pose["height"], landed=landed, locked=locked,
                                centerY=center, elevation=elevation, label=drawn[11][8], live=row["plume"]["live"])
        prior = pose
        previous = row
    return dict(sessions=len(seen), points=points)


def check(rows):
    result = verify(rows)
    failures = {}
    for name, patch in (
            ("reverse/near", dict(landed=True)),
            ("same/touchdown", dict(locked=False)),
            ("late/pause", dict(locked=False)),
            ("late/post-resume", dict(clicked=2)),
            ("fail-submit/unconfirmed", dict(landed=True)),
            ("fail-present/unconfirmed", dict(confirmed=True)),
            ("same/old-switch", dict(locked=False)),
            ("switch-submit/switch-accepted", dict(switchPending=False)),
            ("switch-present/still-hidden", dict(locked=False)),
            ("switch-present/shown-again", dict(locked=True)),
            ("switch-submit/shown-again", dict(clicked=1)),
            ("no-switch/just-redraw", dict(locked=False)),
            ("reopen/open", dict(switchPending=True)),
            ("reopen/first", dict(denied=True))):
        index = next(i for i, item in enumerate(rows) if item["step"]["name"] == name)
        altered = list(rows)
        altered[index] = {**rows[index], **patch}
        try:
            verify(altered)
        except ValueError as error:
            require(str(error).startswith(name + " "), name + " wrong rejection")
            failures[name] = str(error)
        else:
            raise ValueError("Undetected broken transition " + name)
    return dict(rejected=failures, **result)
