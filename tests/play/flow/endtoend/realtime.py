"""Test the opened preview ZIP without --session, a controlled clock or an Agent."""
from __future__ import annotations

import argparse
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
import sys
from zipfile import ZipFile

FLOW = Path(__file__).resolve().parents[1]
ROOT = FLOW.parents[2]
sys.path[:0] = [str(FLOW / part) for part in ("player", "reload", "player_port", "player_fall")]
sys.path.insert(0, str(ROOT / "tools/cli/verify/seal"))
from seal import saved
from player_window import Frame, PreviewWindow
from reload_case import HANGAR, PORT, digest, inventory, read, require, save, scene
from visual import View
from pixels import flight, hangar


def plan(game):
    # Wait past the half-second animation. The evidence is the settled position
    # and active hit area, not a wall-clock estimate of the simulation step.
    if game == "Starfall":
        return [("original", None), ("invalid", -1), ("edited", 0),
                ("restored", "undo"), ("battle", (480, 490))]
    require(game == "Starport", "unknown application")
    return [("english", None), ("chinese", (270, 1530)), ("outside", (1010, 1530)),
            ("invalid", 541), ("edited", 420), ("boundary", (1020, 1530)),
            ("air", (1010, 1530)), ("landed", (810, 1530)),
            ("restored", "undo"), ("again", (1010, 1530))]


def actions(app, game, out):
    path = app / (HANGAR if game == "Starfall" else PORT)
    original = path.read_bytes()
    canvas = (960, 540) if game == "Starfall" else (1080, 1800)
    with PreviewWindow(app, out, canvas) as window:
        for name, arg in plan(game):
            if isinstance(arg, tuple):
                window.tap("tap-" + name, arg)
            elif arg is not None:
                value = original if arg == "undo" else scene(original, game.lower(), arg)
                path.write_bytes(value)
                require(path.read_bytes() == value, "asset write did not persist")
                window.refresh("reload-" + name)
                window.trace["steps"][-1]["sourcePin"] = digest(path)
            window.wait(.32 if name == "battle" else .86)
            window.read(name)


def bay(pictures, delay):
    originals = pictures["original"]
    hangar(originals)
    for key in ("invalid", "restored"):
        require(pictures[key].rgb == originals.rgb, "hangar image changed: " + key)
    parked = pictures["edited"]
    require(parked.crop(0, 0, 960, 354) == originals.crop(0, 0, 960, 354)
            and parked.crop(0, 474, 960, 540) == originals.crop(0, 474, 960, 540),
            "edited ship affected another bay")
    color = (209, 186, 255)
    count = parked.check("ship 18", (220, 374, 460, 454), color, 990, 1110, (294, 395, 360, 433))
    before = originals.ink((220, 374, 460, 454), color)
    after = parked.ink((220, 374, 460, 454), color)
    require(count == before[0] and tuple(a-b for a, b in zip(before[1], after[1])) == (20, 0, 20, 0),
            "expected exactly 20 px less travel for ship 18")
    hud = flight(pictures["battle"], delay, dict(lives=3, shield=True, gems=0), 336)
    return dict(before=before, edited=after, hud=hud)


def stationary(rgb, view):
    # The parked hull bobs by 6 logical pixels, and the pilot flame still
    # changes length. Compare the rest of the client exactly at real speed.
    width, height = view.size
    d = view.divisor
    require(len(rgb) == width * height * 3, "wrong client raster")
    result = bytearray(rgb)
    for y in range(768 // d, 1068 // d):
        left = (y * width + 420 // d) * 3
        right = (y * width + 660 // d) * 3
        result[left:right] = bytes(right - left)
    return result


def pad(pictures, view):
    # At the right edge, do not rely on the "launch" label for an actual change of altitude.
    findings = {}
    for key, data in pictures.items():
        if key in ("edited", "boundary", "landed"):
            rgb = view.rgb(data)
            view.label(rgb, 8)
            view.label(rgb, 10)
            cy, _ = view.cockpit(rgb)
            require(abs(cy - 918) <= 8 and view.exhaust(rgb, cy) == (0, [0, 0]),
                    "rocket left the ground at the boundary")
            findings[key] = dict(groundY=cy)
        else:
            high = key == "air"
            findings[key] = view.inspect(data, "en" if key == "english" else "zh",
                                         high, "air" if high else "ground")
    normal = stationary(view.rgb(pictures["chinese"]), view)
    wide = stationary(view.rgb(pictures["edited"]), view)
    for key in ("outside", "invalid", "restored", "again"):
        require(normal == stationary(view.rgb(pictures[key]), view), "unexpected original image: " + key)
    for key in ("boundary", "landed"):
        require(wide == stationary(view.rgb(pictures[key]), view), "unexpected widened image: " + key)
    # The crop covers the union of the original and wider right buttons.
    w, h = view.size
    a = Frame(None, (w, h), view.divisor, normal, 0)
    b = Frame(None, (w, h), view.divisor, wide, 0)
    require(a.pixel(1010, 1530) != (76, 228, 202) and b.pixel(1010, 1530) == (76, 228, 202)
            and a.pixel(1020, 1530) == b.pixel(1020, 1530), "incorrect extent of right button")
    for off in range(0, len(wide), 3):
        if wide[off:off+3] != normal[off:off+3]:
            y, x = divmod(off // 3, w)
            require(600 <= x * view.divisor < 1020 and 1454 <= y * view.divisor < 1606,
                    "an unrelated pixel changed")
    return findings


def pictures(out, game, trace, source):
    size = tuple(trace["size"])
    divisor = trace["divisor"]
    canvas = (960, 540) if game == "Starfall" else (1080, 1800)
    require(tuple(trace["canvas"]) == canvas and tuple(n * divisor for n in size) == canvas
            and divisor in ((1,) if game == "Starfall" else (1, 2)), "unexpected canvas")
    events = iter(trace["steps"])
    frames = {}
    delay = last = 0

    def take(name, op):
        nonlocal last
        step = next(events, {})
        require((step.get("name"), step.get("op")) == (name, op)
                and last <= step["start"] <= step["time"] and "error" not in step, name)
        last = step["time"]
        return step

    for name, arg in plan(game):
        if isinstance(arg, tuple):
            for op in ("down", "up"):
                step = take("tap-" + name + "-" + op, op)
                require(tuple(step["point"]) == tuple(step["logical"]) == arg
                        and tuple(d * divisor for d in step["client"]) == arg
                        and step["heldAfter"] == (op == "down"), "unexpected pointer input")
        elif arg is not None:
            step = take("reload-" + name, "refresh")
            value = source if arg == "undo" else scene(source, game.lower(), arg)
            require(step["key"] == "F5" and step["sourcePin"] == sha256(value).hexdigest(), name)
        when = last
        exposure = take(name, "capture")
        if name == "battle":
            delay = exposure["time"] - when
        file = out / (name + ".ppm")
        raw = file.read_bytes()
        header = f"P6\n{size[0]} {size[1]}\n255\n".encode()
        require(exposure["file"] == file.name and sha256(raw).hexdigest() == exposure["sha256"]
                and raw.startswith(header) and len(raw) == len(header) + 3 * size[0] * size[1], file.name)
        frames[name] = Frame(file, size, divisor, raw[len(header):], exposure["time"]) if game == "Starfall" else raw
    require(next(events, None) is None, "unexpected command")
    return bay(frames, delay) if game == "Starfall" else pad(frames, View(*canvas, divisor))


def check_observations(work, app, row, game):
    trace = read(work / "capture.json")
    exe = app / (game + ".exe")
    health = read(work / "health.json")
    require(trace["schema"] == "nova.play.realtime-preview.v1" and trace["profile"] == "preview"
            and trace["argv"] == [str(exe)] and trace["ok"] and trace["exitCode"] == 0
            and trace["exePin"] == digest(exe) and trace["closeRequested"]
            and trace["manifestPin"] == row["manifestPin"] and trace["modulePin"] == row["modulePin"]
            and health == trace["health"] and trace["healthPin"] == digest(work / "health.json")
            and health["pid"] == trace["pid"] and health["profile"] == "preview" and health["version"] == "A"
            and health["manifestSha256"] == row["manifestPin"] and health["moduleSha256"] == row["modulePin"],
            "unexpected zero-argument launch or business identity")
    observations = trace["observations"]
    require(len(observations) == 2 and all(s["pid"] == trace["pid"] and s["profile"] == "preview"
            and "novadirectpreview.dll" in s["modules"] and not any(s["ports"].values())
            for s in observations), "missing preview observations")
    asset = app / (HANGAR if game == "Starfall" else PORT)
    return dict(pid=trace["pid"], capture=digest(work / "capture.json"), health=trace["healthPin"],
                archive=row["archive"]["pin"], observations=len(observations),
                pictures=len(plan(game)), checks=pictures(work, game, trace, asset.read_bytes()))


def run(delivery, receipt_pin, out, previous=None):
    delivery = delivery.resolve(strict=True)
    out = out.resolve()
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(delivery)
            and not delivery.is_relative_to(out), "supply a separate external output")
    entries = json.loads(saved(delivery / "receipt", receipt_pin, delivery / "packages"))["entries"]
    checking = previous is not None
    if checking:
        require(digest(out / "report.json") == previous, "report changed")
    else:
        out.mkdir(parents=True, exist_ok=False)
    results = {}
    for e in entries:
        row = e["package"]
        if row["profile"] != "preview":
            continue
        game = row["name"]
        archive = row["archive"]
        blob = (delivery / "packages" / archive["file"]).read_bytes()
        require(sha256(blob).hexdigest() == archive["pin"], "archive changed")
        app, work = out / game, out / ("window-" + game)
        with ZipFile(BytesIO(blob)) as z:
            files = {p.split("/", 1)[1]: sha256(z.read(p)).hexdigest() for p in z.namelist()}
            if not checking:
                z.extractall(out)  # already checked by saved(), then pinned again in memory
        require(inventory(app) == files, "installation differs from preview ZIP")
        if not checking:
            actions(app, game, work)
            require(inventory(app) == files, "incomplete restoration or unrelated edit")
        results[game] = check_observations(work, app, row, game)
    require(set(results) == {"Starfall", "Starport"}, "need both previews")
    report = dict(schema="nova.play.realtime-review.v1", receipt=receipt_pin, games=results, ok=True)
    if checking:
        require(json.loads(json.dumps(report)) == read(out / "report.json"), "review mismatch")
        return previous
    return save(out / "report.json", report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--delivery", required=True, type=Path)
    parser.add_argument("--receipt-pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--verify", metavar="REPORT_SHA256")
    opts = parser.parse_args()
    print(run(opts.delivery, opts.receipt_pin, opts.out, opts.verify))
