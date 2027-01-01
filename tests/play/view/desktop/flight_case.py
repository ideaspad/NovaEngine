"""Starfall. One process, Win32 pointer edges, controlled time and a fixed presentation fixture."""
from __future__ import annotations

import shutil

from build import require
from capture import Changes
from window import Window


def prepare(args):
    if args.profile == "pack":
        return args.source
    shutil.copytree(args.source, args.work)
    args.session = args.work
    change = Changes(args)
    scene = "c211000000000001"
    change.edit(dict(op="add", scene=scene, prefab="ship"))
    address = dict(rootGuid=scene, placements=["18"], node="9", component="11",
                   typeGuid="f211000000000001", stableId="1", field="speed")
    change.edit(dict(op="set", address=address, value=80, expected=dict(effective=40, overrideExists=False)))
    return args.work


def flight(args):
    source = prepare(args)
    with Window(args, args.out / "client", source, "Flight", "Starfall / Hangar", (960, 540)) as win:
        events = exercise(win, args.profile == "preview")
        return dict(events, pid=win.pid, frames=win.seq)


def exercise(win, modified):
    def button(name, point=(480, 490), **kw):
        return win.tap(name, point, **kw)[1]

    def check(f, expected, status=None):
        v = f["view"]
        require(v["screen"] == expected and v["frame"] == v["ended"], (f["name"], v))
        if status:
            req = v["request"]
            require(req["status"] == status and req["providers"] == req["followers"] == req["followersAtStart"] == 1,
                    (f["name"], req))
        return v

    opened = check(win.frame("hangar"), "Hangar")
    first = win.frame("half-second", 500_000_000)
    initial = check(first, "Hangar")
    shifts = {i["placement"]: i["dx"] for i in initial["items"]}
    expected = {"16": 20, "17": 20}
    if modified:
        expected["18"] = 40
    require(shifts == expected, shifts)
    for case in ("missing", "verify"):
        f = button(case, op=case)
        v = check(f, "Hangar", "rejected")
        require(v["instance"] == opened["instance"] and v["request"]["committed"] is None and
                f["screen"] == first["screen"], "rejection changed the original scene")

    waiting = check(button("deferred", op="hold"), "Hangar", "pending")
    check(win.frame("cancel", op="cancel"), "Hangar", "cancelled")
    cancelled = check(win.frame("late-completion", op="complete"), "Hangar", "cancelled")
    require(waiting["instance"] == cancelled["instance"] == opened["instance"], "cancelled scene published")

    failed = check(button("activation", op="awake"), "Recovery", "activation_failed")
    require(failed["request"]["committed"] == failed["instance"] != opened["instance"], failed)
    recovered = check(button("recover"), "Hangar", "committed")
    require(recovered["instance"] != opened["instance"], "recovery reused the old hangar")

    queue = check(button("launch", op="hold"), "Hangar", "pending")
    check(win.frame("loading", 50_000_000), "Hangar", "pending")
    publish = win.frame("complete", op="complete")
    for i in range(16):
        if publish["view"]["request"]["status"] != "pending":
            break
        publish = win.frame(f"settle-{i}")
    playing = check(publish, "Playing", "committed")
    require(queue["request"]["id"] == playing["request"]["id"] and
            playing["request"]["queued"] < playing["request"]["settled"] and
            playing["gems"] == playing["ticks"] == 0 and playing["x"] == 336 and playing["shield"] and
            playing["lives"] == 3, "incorrect transition")

    end = battle(win, button, check, "loss", "RLRLRLRL")
    lost = check(end, "Lost")
    require(not lost["lives"] and end["confirmation"]["fixture"] == 0, "wrong result")
    again = check(button("retry", (480, 366)), "Playing")
    require(again["x"] == 336 and not again["ticks"] and not again["gems"] and again["lives"] == 3 and
            again["shield"], "replay leaked inputs")
    end = battle(win, button, check, "win", "LRLRLRLR")
    won = check(end, "Won")
    require(won["gems"] == 8 and won["ticks"] == 2500 and end["confirmation"]["response"] == "Queued",
            "not the expected 8-gem result")
    birth = end["confirmation"]["last"]
    require(birth["requested"] == birth["accepted"] == birth["live"] == 12 and birth["dropped"] == 0,
            "missing fixed badge feedback")
    redraw = win.frame("badge-redraw", op="redraw")
    require(redraw["sha256"] == end["sha256"] and redraw["confirmation"]["last"] == birth and
            redraw["view"] == won, "redraw advanced state")
    badges = []
    for age in range(125, 501, 125):
        f = win.frame(f"badge-{age}", 125_000_000, op="duplicate" if age == 125 else "")
        v = check(f, "Won")
        state = f["confirmation"]
        require(v["ticks"] == 2500 and state["last"]["requested"] == 0 and
                state["last"]["clockUs"] - birth["clockUs"] == age * 1000, "effect clock")
        if age == 125:
            require(state["response"] == "Duplicate" and state["lastDraw"]["submitted"] == 12, state)
        badges.append(state["last"]["live"])
    require(badges[-1] == 0, "badge did not expire")
    leave = check(button("return"), "Hangar", "committed")
    require(leave["instance"] not in (opened["instance"], recovered["instance"]) and
            leave["generation"] > playing["generation"], "failed to renew hangar")
    late = check(win.frame("stale", op="stale"), "Hangar")
    require(late["deliveries"] == {"image": None, "pulse": 0, "rejected": 2}, late)
    immediate = check(button("launch-again"), "Playing", "committed")
    require(immediate["request"]["queued"] == immediate["request"]["settled"] and
            immediate["gems"] == immediate["ticks"] == 0, "immediate transition")
    return dict(shifts=shifts, first=opened["instance"], last=leave["instance"],
                failedActivation=failed["instance"], won=won["gems"], lostAt=lost["ticks"],
                badgeLive=[12, *badges], lateRejected=2, request=immediate["request"]["id"])


def battle(win, button, check, prefix, route):
    tick = 0
    while tick < 2500:
        if tick % 300 == 0 and tick < 2400:
            target = 336 if route[tick // 300] == "L" else 624
            button(f"{prefix}-command-{tick}", (target, 446), sample=False)
        if prefix == "win" and tick == 250:
            paused = button("pause", (902, 45), elapsed=25_000_000)
            v = check(paused, "Paused")
            require(v["ticks"] == tick and v["x"] == 336 and v["gems"] == 1 and not v["advanced"], "pause")
            still = win.frame("pause-redraw", op="redraw")
            require(still["screen"] == paused["screen"] and still["view"] == v, "unstable paused replay")
            for i in range(2):
                v = check(win.frame(f"paused-{i}", 500_000_000, sample=False), "Paused")
                require(v["ticks"] == tick and not v["advanced"] and v["x"] == 336, "simulated while paused")
            resumed = check(button("resume", (480, 366), elapsed=25_000_000), "Playing")
            require(resumed["ticks"] == tick and not resumed["advanced"], "resume advanced")
        phase = tick % 300
        milestone = 20 if phase < 20 else 200 if phase < 200 else 300
        until = min(tick + 15, tick - phase + milestone, 2500)
        if prefix == "win" and tick < 250:
            until = min(until, 250)
        sample = until in (20, 200, 250, 320, 500, 1100, 1700, 2300, 2500) or prefix == "loss" and until % 300 == 200
        f = win.frame(f"{prefix}-{until}", (until - tick) * 10_000_000, sample=sample)
        v = f["view"]
        if v["screen"] in ("Lost", "Won"):
            if not sample:
                f = win.frame(prefix + "-final", op="redraw")
            return f
        tick = until
        require(v["ticks"] == tick and v["screen"] == "Playing", v)
        if tick % 300 == 20 and tick <= 2120:
            require(v["x"] == target, "lane change missed its 20-tick deadline")
    raise ValueError("no outcome at 25 s")
