"""Operate the installed Starfall A preview. Never set an in-game variable."""
from flight_proof import (CLAIM, LAUNCH, RETRY, badge_plate, battle_timeline, changes, claim, combat,
                          effect, image, panel, require, rows)


def state(f):
    return f["observation"]["state"]


def scene(f):
    view = f["observation"]
    return view["world"], view["load"]


def hangar(f, dx):
    s = state(f)
    ships = {row["placement"]: row for row in s["items"]}
    require(s["scene"] == s["screen"] == "Hangar" and len(s["items"]) == 3 and
            set(ships) == {"16", "17", "18"}, "wrong hangar")
    for key, ship in ships.items():
        require(ship["speed"] == 40 and ship["x"] == 320 + dx and ship["dx"] == dx
                and any(row[7:9] == [2000+int(key), 1] for row in rows(f)), f"wrong ship {key}")


def entered(before, after):
    s = state(after)
    request = s["request"]
    require(scene(before)[0] == scene(after)[0] and scene(before)[1] != scene(after)[1]
            and s["generation"] > state(before)["generation"]
            and request["status"] == "committed" and request["committed"] == s["instance"]
            and request["before"] == state(before)["instance"], "bad scene handoff")


def recover(w, app, before):
    with w.withhold_template(app):
        rejected = w.tap("missing", LAUNCH)
        hangar(rejected, 20)
        old = state(rejected)["request"]
        require(old["status"] == "rejected" and old["committed"] is None and scene(rejected) == scene(before)
                and before["screen"] == rejected["screen"], "missing template replaced the hangar")
    w.step("old-down", mouse=("down", *LAUNCH))
    loaded = w.step("reload", f5=True, sample=True)
    hangar(loaded, 0)
    require(scene(loaded) != scene(before), "replacement did not retire the old instance")
    release = w.step("old-up", mouse=("up", *LAUNCH), sample=True)
    hangar(release, 0)
    require(scene(release) == scene(loaded), "late release entered the new scene")
    return release


def battle(w, steps, plan):
    """All taps and crossing times are taken from the pre-implementation card."""
    finish = plan["result"]
    samples = []
    last_kills = 0
    for action in battle_timeline(steps, plan):
        tick = action["tick"]
        screen = "Playing"
        if "point" in action:
            point = action["point"]
            if point[1] == 446:
                f = w.tap(f"lane-{tick}", point, sample=False)
                require(state(f)["lane"] == int(point[0] > 480), "lane command not consumed")
            else:
                operation = "pause" if point[1] == 45 else "resume"
                # A nonzero release delta must not move the simulation on a mode change.
                f = w.tap(operation, point, elapsed=25_000_000)
                screen = "Paused" if operation == "pause" else "Playing"
                require(state(f)["lane"] == 0, "pause click steered the ship")
        elif "wait" in action:
            require(action["wait"] == 1000, "unexpected pause card")
            original = w.last
            for i in range(2):
                f = w.step(f"frozen-{i}", 500_000_000, sample=True)
                combat(state(f), tick, action["expected"], action["x"], "Paused")
                require(f["screen"] == original["screen"], "picture moved during pause")
            screen = "Paused"
        else:
            end = tick == finish["step"]
            f = w.step(f"flight-{tick}", action["dt"], sample=action["crossing"] or end or tick == 20)
            if end:
                screen = "Won" if finish["won"] else "Lost"
            if action["crossing"]:
                samples.append({k: state(f)[k] for k in ("ticks", "x", "gems", "lives", "shield", "score", "kills")})
        s = state(f)
        combat(s, tick, action["expected"], action["x"], screen)
        require(s["kills"] >= last_kills, "reversed kill count")
        last_kills = s["kills"]
        effect(f, 0)
    require(len(samples) == len(plan["crossings"]), "incomplete route")
    end = w.last
    require(state(end)["ticks"] == finish["step"], "wrong finish time")
    ui = panel(end, finish)
    return dict(route=plan["route"], pause=plan["pause"], crossings=samples, panel=ui,
                **{k: state(end)[k] for k in ("ticks", "screen", "gems", "lives", "shield", "score", "kills")})


def actionable(f):
    return [t["action"] for t in f["observation"]["targets"] if t["id"] == "badge"]


def deny(w):
    with w.deny_writer():
        failed = w.tap("locked", CLAIM, elapsed=10_000_000)
        effect(failed, 0)
        require(state(failed)["badge"]["status"] == "pending" and actionable(failed) == ["check"]
                and state(failed)["badge"]["balance"] == -1 and failed["observation"]["decision"] is None,
                "blocked writer claimed to know an outcome")
        w.check_book("locked")
    restored = w.tap("check", CLAIM, elapsed=10_000_000)
    effect(restored, 0)
    require(actionable(restored) == ["claim"] and state(restored)["badge"]["balance"] == 0
            and restored["observation"]["decision"] is None,
            "checking an undelivered request must not credit it")
    w.check_book("checked")


def award(w, result, steps, prior, blocked):
    final = w.last
    won = result["screen"] == "Won"
    w.check_book("before", prior)
    eligible = won and prior is None
    require(actionable(final) == (["claim"] if eligible else []), "wrong claim availability")
    if won:
        original = image(w.folder, final)
        badge_plate(original, owned=prior is not None)
    if not eligible:
        ignored = w.tap("not-claimable", CLAIM, elapsed=10_000_000)
        require(not ignored["observation"]["decision"] and state(ignored)["badge"]["balance"] == int(won),
                "an ineligible or repeated claim changed the account")
        effect(ignored, 0)
        w.check_book("unchanged", prior)
        return prior
    require(steps[-3:-1] == [{"tap": "Claim"}, {"waitMs": 501}], "missing credit check in operator card")
    if blocked:
        deny(w)
    down = w.step("claim-down", mouse=("down", *CLAIM), sample=True)
    require(state(down)["badge"]["held"] and not down["observation"]["decision"], "premature credit")
    w.check_book("pressed")
    credit = w.step("claim", 10_000_000, mouse=("up", *CLAIM), sample=True)
    ticket = claim(credit, result["gems"])
    w.check_book("credited", ticket)
    require(not actionable(credit), "second claim still offered")
    fresh = image(w.folder, credit)
    badge_plate(fresh, owned=True)
    result["buttonPixels"] = changes(original, fresh, (652, 330, 862, 402))
    frozen = w.step("paid-still", sample=True)
    require(credit["screen"] == frozen["screen"], "zero-delta wait moved the reward")
    effect(frozen, 12)
    for age in (125, 250, 375, 501):
        f = w.step(f"burst-{age}", (126 if age == 501 else 125) * 1_000_000, sample=age in (125, 501))
        require(state(f)["ticks"] == result["ticks"] and state(f)["screen"] == "Won", "battle resumed under reward")
        effect(f, 12 if age < 500 else 0, dispersed=age == 125)
        if age == 125:
            visible = image(w.folder, f)
    result["burstPixels"] = changes(visible, image(w.folder, f), (580, 85, 840, 262))
    repeated = w.tap("claimed-again", CLAIM, elapsed=10_000_000)
    effect(repeated, 0)
    require(not repeated["observation"]["decision"] and not actionable(repeated), "duplicate action")
    w.check_book("repeated", ticket)
    return ticket


def run_flight(w, case, card, app, prior=None):
    steps, plan = card
    require(steps[0] == {"tap": "Launch"} and steps[-1] == {"tap": "PlayAgain"}, "unexpected operator card")
    initial = w.step("start", sample=True)
    hangar(initial, 0)
    w.check_book("opening", prior)
    ready = w.step("half-second", 500_000_000, sample=True)
    hangar(ready, 20)
    require(scene(ready) == scene(initial) and ready["screen"] != initial["screen"], "immobile hangar")
    if case == "recovery":
        ready = recover(w, app, ready)
    launch = w.tap("launch", LAUNCH)
    entered(ready, launch)
    combat(state(launch), 0, plan["retry"], 336)
    result = battle(w, steps, plan)
    end = w.last
    ticket = award(w, result, steps, prior, case == "locked")
    result["ticket"] = ticket
    if case == "recovery":
        # Additional return case uses the independent fourth-hit route. The
        # six primary cards always finish by actually pressing PLAY AGAIN.
        home = w.tap("return", LAUNCH)
        entered(end, home)
        hangar(home, 0)
        require(scene(home) != scene(ready), "returned to a retired hangar instance")
        retry = w.tap("re-enter", LAUNCH)
        entered(home, retry)
    else:
        retry = w.tap("play-again", RETRY, elapsed=25_000_000)
        require(scene(end) == scene(retry) and state(retry)["player"] != state(end)["player"],
                "retry did not replace the ship in the active scene")
    combat(state(retry), 0, plan["retry"], 336)
    effect(retry, 0)
    capped = w.step("long-delta", 500_000_000, sample=True)
    combat(state(capped), 15, plan["retry"], 336)
    effect(capped, 0)
    w.check_book("after-retry", ticket)
    result.update(first=scene(initial), launch=scene(launch), retry=scene(retry),
                  players=[state(end)["player"], state(retry)["player"]])
    return result
