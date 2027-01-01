"""Replay a zero-argument player run from client pixels, input times and read-only local books."""
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import re
import runpy

from course import BURST_SAMPLES, SIZE, itinerary, require
import pixels


verify_capture = runpy.run_path(str(Path(__file__).resolve().parents[1] / "player/verify_player.py"))["verify"]


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate evidence field")
    return obj


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def compact(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


def account(raw, gems, paid):
    """Verify checksums, exact schema, local scope, cardinality and the original 6-gem rule."""
    doc = json.loads(raw, object_pairs_hook=unique)
    request = None
    tickets = []
    if paid:
        rows = doc["data"]["requests"]
        require(isinstance(rows, list) and len(rows) == 1, "expected exactly one claim")
        request = rows[0]["requestId"]
        require(isinstance(request, str) and re.fullmatch("[a-f0-9]{32}", request), "invalid request identity")
        tickets.append(dict(requestId=request, won=True, crystals=gems, minimum=6, state="claimed"))
    expected = dict(version=1, kind="ledger", app="starfall", player="local", activity="flight",
                    data=dict(balance=int(paid), requests=tickets), checksum="")
    expected["checksum"] = sha256(compact(expected)).hexdigest()
    require(compact(expected) == raw, "unexpected ledger, reward, request or checksum")
    return request


def timeline(trace, card, reopened):
    steps = trace["steps"]
    events = list(itinerary(card, reopened=reopened))
    require([(s["op"], s["name"]) for s in steps] == [x for event in events for x in event.steps()],
            "missed, reordered or extra input/frame")
    end = 0.
    by_name = {}
    for row in steps:
        require(end <= row["start"] <= row["time"], f"non-monotonic {row['name']}")
        end = row["time"]
        by_name[row["name"]] = row
    stamps, frames, taps = {}, {}, {}
    for event in events:
        name = event.name
        if event.point:
            first, last = (by_name[name + suffix] for suffix in ("-down", "-up"))
            for index, edge in enumerate((first, last)):
                require(tuple(edge["point"]) == tuple(edge["client"]) == tuple(edge["logical"]) == event.point,
                        f"different target for {name}")
                require(edge["heldBefore"] is (bool(index) and not event.interrupt)
                        and edge["heldAfter"] is (not index)
                        and edge["message"] == 0x201 + index and edge["flags"] == 1 - index,
                        f"invalid button edge {name}")
            if event.interrupt:
                away, back = by_name["minimize-1"], by_name["restore-1"]
                require(away["heldBefore"] and away["minimized"] and not away["foreground"]
                        and back["foreground"] and not back["minimized"] and not back["heldAfter"]
                        and away["start"] - first["time"] >= .1 and back["start"] - away["time"] >= .49,
                        "pressed pointer or foreground loss was not observed")
            else:
                require(0 < last["time"] - first["time"] <= .45, f"uncertain press {name}")
            taps[name] = dict(point=list(event.point), down=first["time"], up=last["time"])
        else:
            first = last = frames[name] = by_name[name]
            path = Path(first["file"])
            require(str(path) == name + ".ppm", f"untrusted sample path {name}")
        event.check_time(stamps, first["start"])
        event.check_time(stamps, last["time"])
        stamps[name] = last["time"]
    require(len({r["file"] for r in frames.values()}) == len(frames), "reused PPM file")
    return frames, taps


def books(work, frames, taps, won, gems, reopened):
    reads = read(work / "ledger-reads.json")
    require(list(reads) == ["initial", "before", "after", "restored"], "missing account snapshot")
    result = "won" if won else "lost"
    windows = [
        (frames["hangar"]["time"], taps["launch"]["down"]),
        (frames[result]["time"], taps["claim" if won else "play-again"]["down"]),
        (frames["owned" if won else result]["time"], taps["return" if reopened else "play-again"]["down"]),
        (frames["fresh" if reopened else "retry"]["time"], float("inf")),
    ]
    snapshots = {}
    previous = 0
    for (name, row), (start, end) in zip(reads.items(), windows, strict=True):
        require(max(start, previous) <= row["time"] <= end, f"ledger time changed at {name}")
        previous = row["time"]
        raw = (work / f"ledger-{name}.json").read_bytes()
        require(row["sha256"] == sha256(raw).hexdigest(), f"different ledger at {name}")
        paid = reopened or (name in ("after", "restored") and won)
        snapshots[name] = dict(sha256=row["sha256"], balance=int(paid), request=account(raw, gems, paid))
    require(snapshots["before"] == snapshots["initial"], "automatic grant")
    require(snapshots["after"] == snapshots["restored"], "retry changed the ledger")
    if reopened or not won:
        require(snapshots["after"] == snapshots["initial"], "second grant or payment to losing route")
    return snapshots


def replay(work, card, plan, installation, reopened=False, app=None):
    envelope = verify_capture(work, app)
    trace = read(work / "capture.json")
    require(trace["divisor"] == 1 and tuple(trace["size"]) == SIZE, "unexpected geometry")
    require(PureWindowsPath(trace["argv"][0]).name == "Starfall.exe", "not a Starfall player launch")
    require(trace["exePin"] == installation["Starfall.exe"]
            and trace["manifestPin"] == installation["business/manifest.json"]
            and trace["modulePin"] == installation["business/Game.Business.dll"],
            "capture/install mismatch")
    health = trace["health"]
    frames, taps = timeline(trace, card, reopened)
    require(len(frames) == envelope["frames"] and len(taps)*2 == envelope["edges"],
            "player scope differs from the selected route")

    def image(name):
        return pixels.Frame(work, frames[name], SIZE)

    def battle(name, seconds, state, x=None):
        try:
            return pixels.flight(image(name), seconds, state, x)
        except ValueError as ex:
            raise ValueError(f"{name}: {ex}") from ex

    hangar = pixels.hangar(image("hangar"))
    reset = plan["retry"]
    entry = battle("entry", .12, reset, reset["x"])
    previous = reset
    waves = []
    for i, cross in enumerate(plan["crossings"], 1):
        selected = battle(f"steered-{i}", cross["step"]/100 - 1.2, previous, cross["x"])
        crossed = battle(f"crossed-{i}", cross["step"]/100 + .32, cross) if cross["lives"] else None
        waves.append(dict(wave=i, selected=selected, crossed=crossed))
        if crossed:
            previous = cross
    pause = None
    if plan["pause"]:
        before, frozen = image("paused"), image("frozen")
        pixels.PLFIRST["panel"](before, "pause", False)
        elapsed = frames["frozen"]["time"] - frames["paused"]["time"]
        require(before.pixels == frozen.pixels and elapsed >= .50, "pause did not freeze the frame")
        resume = battle("resumed", 2.65, plan["crossings"][0], 336)
        pause = dict(frozenSeconds=elapsed, resumed=resume)

    outcome = plan["result"]
    target = outcome["step"] / 100
    # On the fatal route the ship changed lanes but has not yet lost its last heart.
    final_hud = battle("final-hud", target - .28, previous, plan["crossings"][-1]["x"])
    won, gems = outcome["won"], outcome["gems"]
    name = "won" if won else "lost"
    panel = image(name)
    summary = pixels.result(panel, won, gems)
    summary["button"] = pixels.badge(panel, ("OWNED" if reopened else "CLAIM") if won else None)
    summary["beforePanelSeconds"] = final_hud["markerSeconds"]
    summary["panelObservedSeconds"] = round(frames[name]["time"] - taps["launch"]["up"]
        - ((taps["resume"]["up"] - taps["pause"]["up"]) if pause else 0), 3)
    require(target - .72 <= summary["beforePanelSeconds"] <= target
            and target <= summary["panelObservedSeconds"] <= target + 1,
            "unconfirmed duration")
    if won:
        def sequence():
            for key in [name for name, _ in BURST_SAMPLES] + ["owned"]:
                frame = image(key)
                at = round(frames[key]["time"] - taps["claim"]["up"], 4)
                yield key, at, pixels.badge_state(frame), frame.crop(*pixels.BURST)

        summary.update(pixels.feedback(panel.crop(*pixels.BURST), sequence(), reopened))
    snapshots = books(work, frames, taps, won, gems, reopened)
    if reopened:
        require(pixels.hangar(image("returned")) == hangar, "no return to hangar")
        require(pixels.hangar(image("late-release")) == hangar, "a stale release launched a new game")
    retry = battle("fresh" if reopened else "retry", .75, reset, reset["x"])
    return dict(capture=f"{work.name}/capture.json", captureSha256=envelope["pin"],
                healthSha256=pin(work / "health.json"), readsSha256=pin(work / "ledger-reads.json"),
                pid=trace["pid"], healthStart=health["startUtc"], frames=len(frames), taps=taps,
                local=trace["local"], hangar=hangar, entry=entry, route=plan["route"], waves=waves,
                finalHud=final_hud, result=summary, paused=pause, ledger=snapshots,
                returned=reopened, discardedRelease=reopened, retry=retry)
