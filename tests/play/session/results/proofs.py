"""Independent state, pixel and receipt checks for the two PLTRACE-03 games."""
from __future__ import annotations

import importlib.util
import json
from math import isclose, sin
from pathlib import Path
import re
import struct

from recordings import LEDGER_PATHS, PLAY, ROOT, STEP, need, pin, state


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# These pre-existing validators use project PNGs and submitted sprite words.
# Neither consumes the command result under test.
screens = load_helper("port_labels", ROOT / "tests/library/starport/screens.py")
plume = load_helper("exhaust", PLAY / "view/plume/inspect_plume.py")


def local(path, filename):
    need(filename and Path(filename).name == filename, "Unexpected image path")
    return (path / filename).read_bytes()


def client(work, row, width, height):
    raw = local(work, row["file"])
    header = f"P6\n{width} {height}\n255\n".encode()
    need(raw.startswith(header) and len(raw) == len(header) + 3 * width * height and pin(raw) == row["screen"],
         f"Client pixels changed at {row['name']}")
    return raw[len(header):]


class Image:
    def __init__(self, work, frame, shape):
        self.width, self.height = shape
        self.rgba = local(work / "output", frame["filename"])
        need(pin(self.rgba) == frame["sha256"] and len(self.rgba) == self.width * self.height * 4,
             f"GPU pixels changed at {frame['name']}")

    def pixel(self, x, y):
        index = (self.width * y + x) * 4
        return tuple(self.rgba[index:index + 4])

    def match(self, work, frame, divisor):
        cw, ch = self.width // divisor, self.height // divisor
        rgb = client(work, frame, cw, ch)
        stride = self.width * 4
        rows = b"".join(self.rgba[i:i + stride] for i in range(0, len(self.rgba), stride * divisor))
        need(all(rows[channel::4 * divisor] == rgb[channel::3] for channel in range(3)),
             f"Readback and shown pixels differ at {frame['name']}")


def check_session(log, discovered, shape, divisor):
    start = log["start"]
    need(start["ok"] and (start["logicalWidth"], start["logicalHeight"]) == tuple(shape)
         and start["divisor"] == divisor and start["phaseX"] == start["phaseY"] == 0
         and start["identity"]["buildId"] == discovered["buildId"]
         and start["identity"]["contentRevision"] == discovered["contentRevision"]
         and start["identity"]["runtimeId"] == start["pid"], "Host binding changed")
    frames = log["frames"]
    by_name = {frame["name"]: frame for frame in frames}
    need(len(frames) == len(by_name) > 0, "Missing or repeated step")
    clock = last = seq = 0
    for number, frame in enumerate(frames, 1):
        clock += frame["elapsed"]
        rc = frame["receipt"]
        need(frame["session"] == start["session"] and frame["imagePins"] == start["host"]["imagePins"] and
             frame["contentRevision"] == state(frame)["revision"] == discovered["contentRevision"],
             f"Changed host or content at {number}")
        need(frame["ok"] and frame["number"] == number and frame["clock"] == clock and
             rc["submitted"] == rc["presented"] == 1 and rc["completion"] > last and
             rc["records"] * 10 == len(frame["rows"]), f"Unpresented or stale frame {number}")
        last = rc["completion"]
        seq += int(frame["observation"].get("decision") is not None)
        need(frame["latestSeq"] == seq, f"Decision history differs at {number}")
    return by_name


def account(raw, kind, data):
    def packed(obj):
        return json.dumps(obj, separators=(",", ":"), allow_nan=False).encode()
    record = dict(version=1, kind=kind, app="starfall", player="local", activity="flight",
                  data=data, checksum="")
    record["checksum"] = pin(packed(record))
    need(raw == packed(record), f"Incorrect {kind} bytes, account or checksum")
    return pin(raw)


def ledger(folder, request_id=None):
    claimed = request_id is not None
    if claimed:
        need(re.fullmatch("[a-f0-9]{32}", request_id), "Invalid badge request id")
    ticket = dict(requestId=request_id or "", won=claimed, crystals=6 if claimed else 0,
                  minimum=6 if claimed else 0, state="claimed" if claimed else "unclaimed")
    book = dict(balance=int(claimed), requests=[ticket] if claimed else [])
    return {Path(rel).stem: account((folder / rel).read_bytes(), Path(rel).stem,
                                    book if rel.startswith("ledger/") else ticket) for rel in LEDGER_PATHS}


def sparks(frame):
    words = frame["rows"]
    result = {}
    for pos in range(0, len(words), 10):
        row = words[pos:pos + 10]
        tag = row[7]
        if not 3500 <= tag < 3512:
            continue
        w, a, x, b, h, y = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
        need(tag not in result and row[8] == 5 and (row[6] & 255) and a == b == 0 and
             w > 0 and h > 0 and 0 <= x <= 960 - w and 0 <= y <= 540 - h, "Invalid star draw")
        result[tag] = (x, y, w, h)
    return result


def active_pixels(frames, work):
    # Compare actual displayed RGB under the submitted spark quads against
    # their expired background. Changes to CLAIM or the ship cannot pass.
    inactive = client(work, frames["burst-4"], 960, 540)
    counts = []
    for key in ("claim", "burst-1", "burst-2", "burst-3"):
        current = frames[key]
        stars = sparks(current)
        need(len(stars) == 12, f"Expected twelve active stars at {key}")
        active = client(work, current, 960, 540)
        pixels = set()
        for x, y, w, h in stars.values():
            for j in range(int(y), int(y + h)):
                for i in range(int(x), int(x + w)):
                    k = 3 * (j * 960 + i)
                    if max(abs(active[q] - inactive[q]) for q in range(k, k + 3)) >= 12:
                        pixels.add(k)
        need(pixels, f"Star feedback was invisible at {key}")
        counts.append(len(pixels))
    need(not sparks(frames["burst-4"]) and len(set(counts)) > 1, "Feedback never disappeared")
    return counts


def credit(work, log, frames, plan):
    need(frames["launch-down"]["mouse"] == ["down", 480, 490] and frames["launch"]["mouse"] == ["up", 480, 490]
         and state(frames["launch"])["screen"] == "Playing" and state(frames["launch"])["ticks"] == 0,
         "Missing flight from the hangar")
    for point in plan["crossings"]:
        measured = state(frames[f"tick-{point['step']}"])
        need(all(measured[k] == point[k] for k in ("gems", "lives", "shield", "x")),
             f"Unexpected crossing {point['step']}")
    for action in plan["actions"][1:-1]:
        row = frames[f"lane-{action['step']}"]
        need(state(row)["ticks"] == action["step"] and row["mouse"][1:] == [action["x"], action["y"]],
             "Lane action differs from independent input table")
    win, down, up = (frames[k] for k in ("tick-2500", "hold", "claim"))
    need(state(win)["screen"] == "Won" and state(win)["ticks"] == 2500 and win["clock"] == 25_000_000_000
         and (state(win)["gems"], state(win)["lives"], state(win)["shield"]) == (6, 2, False)
         and not sparks(win) and not sparks(down), "Win did not precede credit")
    need(down["latestSeq"] == 0 and up["latestSeq"] == 1 and
         down["mouse"] == ["down", 757, 366] and up["mouse"] == ["up", 757, 366]
         and state(down)["badge"]["held"], "Missing a real claim gesture")
    decision = up["observation"]["decision"]
    request_id = decision["request"]
    need(decision["accepted"] and decision["feedback"] and decision["action"] == "claim"
         and decision["measure"] == "balance" and decision["target"] == "badge"
         and state(up)["badge"]["requestId"] == request_id and state(up)["badge"]["credit"],
         "Credit receipt does not match the game")
    before = ledger(work / "entries/before")
    need(ledger(work / "entries/won") == before, "Ledger changed on press")
    after = ledger(work / "entries/after", request_id)
    for name in ("queried", "supplemented", "settled", "closed"):
        need(ledger(work / "entries" / name, request_id) == after, f"Repeated credit at {name}")
    relative = Path(log["start"]["saveRoot"]).relative_to(log["local"])
    need(relative == Path("Nova/starfall/preview") and ledger(work / "local" / relative / "badge", request_id) == after,
         "Final disk records differ from the closing snapshot")
    queries = [entry["reply"] for entry in log["queries"]]
    need([q["op"] for q in queries] == ["query", "capture", "query", "capture", "query"]
         and all(q["seq"] == up["latestSeq"] and q["receipt"] == queries[0]["receipt"] and
                 q["state"] == queries[0]["state"] for q in queries), "Original receipt changed after reconnect")
    original, recovered = queries[0]["receipt"], queries[1]["capture"]
    need(up["history"][-1] == {"event": "disconnect"} and original["readback"] == "failed"
         and queries[0]["capture"] is None and recovered["readback"] == "available"
         and recovered["submission"] == original["submission"] and recovered["present"] > original["present"]
         and recovered["frame"] == original["frame"] and recovered["redrawn"]
         and all(q["capture"] == recovered for q in queries[1:]), "Supplement was lost or replayed")
    # A redraw must reproduce the client the user already saw. Do not accept
    # the new image as the original readback, or move ahead to a similar shot.
    need(recovered["file"] == f"{up['number']}.rgba", "Unrelated supplemental image")
    need(re.fullmatch("[0-9a-f]{32}", up["session"]), "Invalid session directory")
    rgba = local(work / "output" / up["session"], recovered["file"])
    need(pin(rgba) == recovered["sha256"], "Supplement has changed")
    shown = client(work, up, 960, 540)
    repeated = client(work, dict(log["queries"][1], name="recovered"), 960, 540)
    need(repeated == shown, "Redraw changed the shown client pixels")
    need(len(rgba) == 4 * 960 * 540 and all(rgba[c::4] == shown[c::3] for c in range(3)),
         "Redraw did not reproduce the displayed frame")
    effect = state(up)["badge"]["effect"]
    need(effect["requested"] == effect["accepted"] == effect["drawn"] == 12 and not effect["dropped"],
         "Wrong star event")
    for i, milliseconds in enumerate((125, 250, 375, 501), 1):
        row = frames[f"burst-{i}"]
        badge = state(row)["badge"]
        need(row["clock"] - up["clock"] == milliseconds * 1_000_000, "Incorrect star sampling time")
        need(not badge["credit"] and not badge["effect"]["requested"] and badge["balance"] == 1 and
             row["latestSeq"] == up["latestSeq"], "Replay advanced the request")
    need(not state(frames["burst-4"])["badge"]["effect"]["live"], "Feedback duration")
    return dict(request=request_id, before=before, after=after, initial=original, supplement=recovered,
                pixels=active_pixels(frames, work), stars=12, balance=1)


def flight(work, frame, card, phase, zh, launched, *, divisor=2):
    width, height = card["viewport"]
    image = Image(work, frame, (width, height))
    image.match(work, frame, divisor)
    scale = min(width / 1080, height / 1800)
    labels = [screens.label(image, slot, x, y, scale) for slot, x, y in (
        (8 if zh else 7, width / 2, height * .123),
        (10 if zh else 9, width / 4, height * .85),
        ((13 if zh else 11) + int(launched), width * .75, height * .85))]
    meter = plume.meter(frame["rows"], width, height, steady=False)
    # Derive the expected centre from measured elapsed time and the independently
    # frozen 6/25-per-step path, including the idle bob on the final descent.
    above_floor = (card["groundY"] - card["airY"]) * (75 - 2 * phase) * phase * phase / 25**3
    center = card["groundY"] - above_floor + card["bobPx"] * sin(3 * frame["clock"] / 1e9)
    data = state(frame)
    need(abs(meter["shipY"] - center) < .02 and abs(data["rocketY"] - center) < .02 and
         isclose(data["height"], phase / 25, abs_tol=1e-5) and data["launched"] is launched
         and data["chinese"] is zh and data["grounded"] is (phase == 0 and not launched),
         f"Trajectory or display differs at {frame['name']}")
    # Verify the window of the actual rocket on the GPU independently of its draw.
    # Sample the centre of texel 20 in the 40x48 art. The exact boundary
    # between 19 and 20 can round left at odd viewport widths.
    color = screens.art(4).pixel(20, 24)
    column = int(width / 2 + 3 * scale)
    hits = [y for y in range(height // 4, 3 * height // 5) if screens.close(image.pixel(column, y), color)]
    need(hits and hits[-1] - hits[0] + 1 == len(hits) and abs(len(hits) - 60 * scale) <= 1
         and abs((hits[-1] + hits[0] + 1) / 2 - center) <= 1,
         f"No visible cockpit at expected height on {frame['name']}")
    need(meter["live"] == data["plume"]["live"], "Exhaust draw and game state differ")
    action = frame["observation"].get("decision") or {}
    return dict(name=frame["name"], number=frame["number"], clock=frame["clock"], digest=frame["sha256"],
                screen=frame["screen"], session=frame["session"], seq=frame["latestSeq"],
                requestId=action.get("request"), measure=action.get("measure"), chinese=zh, launched=launched,
                labels=labels, shipY=meter["shipY"], altitude=above_floor, exhaust=meter["live"],
                emitted=data["plume"]["emitted"], cockpitY=(hits[-1] + hits[0] + 1) / 2)


def journey(work, frames, card):
    observed = []

    def point(key, phase, zh, launched):
        f = frames[key]
        observed.append(flight(work, f, card, phase, zh, launched))
        need(f["elapsed"] == (STEP if key.startswith(("up-", "down-", "again-")) or key == "settled" else 0),
             f"Unexpected elapsed time on {key}")
    point("ground", 0, False, False)
    point("language-zh", 0, True, False)
    point("launch", 0, True, True)
    for i, phase in enumerate((6, 12, 18, 24, 25), 1):
        point(f"up-{i}", phase, True, True)
    point("language-en", 25, False, True)
    point("land", 25, False, False)
    for i, phase in enumerate((19, 13, 7, 1), 1):
        point(f"down-{i}", phase, False, False)
    point("late-zh", 1, True, False)
    point("settled", 0, True, False)
    point("relaunch", 0, True, True)
    for i, phase in enumerate((6, 12, 18, 24, 25), 1):
        point(f"again-{i}", phase, True, True)
    emitted = [point["emitted"] for point in observed]
    need(all(emitted[i] > emitted[i - 1] for i in (*range(3, 8), *range(17, 22))) and
         len(set(emitted[7:17])) == 1 and not observed[15]["exhaust"] and observed[16]["emitted"] == emitted[7],
         "Emission on descent or no renewed exhaust")
    need(isclose(observed[14]["altitude"], 1.68192) and state(frames["settled"])["landings"] == 1 and
         state(frames["late-zh"])["landings"] == 0, "Grounded too early")
    return observed


def rejection(work, frames, card):
    before, refused, recovered = (frames[k] for k in ("ground", "reject", "rising"))
    why = refused["observation"]["decision"]
    def generation(frame):
        target, = (t for t in frame["observation"]["targets"] if t["action"] == "flight")
        return target["generation"]
    need(generation(before) == generation(frames["hold"]) < generation(refused) and
         refused["refresh"] > before["refresh"] and refused["session"] == before["session"],
         "Refusal did not span a control change")
    need(why["action"] == "flight" and why["reason"] == "binding_changed" and not why["accepted"]
         and not why["request"] and why["before"] == why["after"] == 0
         and state(before)["grounded"] and state(refused)["grounded"]
         and not state(refused)["launched"] and not state(refused)["plume"]["live"],
         "Expected a game rejection, not a missed button")
    remained = flight(work, refused, card, 0, False, False, divisor=1)
    retried = flight(work, frames["recovered"], card, 0, False, True, divisor=1)
    resumed = flight(work, recovered, card, 6, False, True, divisor=1)
    need(resumed["shipY"] < remained["shipY"] and resumed["emitted"], "Fresh click failed after denial")
    return [remained, retried, resumed]
