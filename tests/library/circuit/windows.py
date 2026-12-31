"""TEST-010-13. Play a single-revision Circuit shipping package on an unobscured Windows desktop."""
import argparse
from collections import Counter
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/platform/windows"))
sys.path.insert(0, str(ROOT / "tests/library/platform/mobile_web"))
from check_screenshots import decode_png
from desktop import Desktop, bind, ok
from evidence import INITIAL, check_modules, digest, num, one, parse, require, select, unpack


# Design coordinates in Controls.cs. The PMv2 window has a 640x360 client.
def client(x, y):
    return round(x * INITIAL[0] / 960), round(y * INITIAL[1] / 540)


def read_pixels(desktop, hwnd, pid, points):
    """Read only unobscured foreground client pixels."""
    if not desktop.focused(hwnd, pid) or desktop.size(hwnd) != INITIAL:
        return None
    origin = w.POINT()
    ok(desktop.screen(hwnd, c.byref(origin)))
    require(desktop.flush() == 0, "DwmFlush failed")
    # Capture a single presentation. Per-point desktop GetPixel calls can span
    # multiple animation frames and hundreds of compositor synchronizations.
    gdi = c.WinDLL("gdi32", use_last_error=True)
    create = bind(gdi, "CreateCompatibleDC", w.HDC, w.HDC)
    bitmap = bind(gdi, "CreateCompatibleBitmap", w.HBITMAP, w.HDC, c.c_int, c.c_int)
    select_object = bind(gdi, "SelectObject", w.HANDLE, w.HDC, w.HANDLE)
    blit = bind(gdi, "BitBlt", w.BOOL, w.HDC, *([c.c_int] * 4), w.HDC, c.c_int, c.c_int, w.DWORD)
    delete = bind(gdi, "DeleteObject", w.BOOL, w.HANDLE)
    close = bind(gdi, "DeleteDC", w.BOOL, w.HDC)

    def visible():
        return all(desktop.window(w.POINT(origin.x + x, origin.y + y)) == hwnd for x, y in points)

    if not visible():
        return None
    dc = ok(desktop.dc(None))
    memory = image = previous = None
    pixels = []
    try:
        memory = ok(create(dc))
        image = ok(bitmap(dc, *INITIAL))
        previous = ok(select_object(memory, image))
        ok(blit(memory, 0, 0, *INITIAL, dc, origin.x, origin.y, 0x00CC0020))  # SRCCOPY
        for x, y in points:
            color = desktop.pixel(memory, x, y)
            require(color != 0xffffffff, "GetPixel failed")
            pixels.append((color & 255, color >> 8 & 255, color >> 16 & 255))
    finally:
        if previous:
            select_object(memory, previous)
        if image:
            delete(image)
        if memory:
            close(memory)
        desktop.release(None, dc)
    end = w.POINT()
    if not desktop.focused(hwnd, pid) or desktop.size(hwnd) != INITIAL:
        return None
    ok(desktop.screen(hwnd, c.byref(end)))
    return pixels if (end.x, end.y) == (origin.x, origin.y) and visible() else None


# Independent snapshots of the original three layouts and their shortest routes.
LEVELS = (
    ((2, 3), ((4, 3),), ((6, 3),), "RRR"),
    ((2, 3), ((3, 2), (3, 4)), ((6, 2), (5, 3)), "DRRDRULLLUURRR"),
    ((4, 3), ((3, 2), (5, 2), (4, 4)), ((1, 1), (7, 1), (6, 5)), "ULLDLURDDRRRLUURRDDRUU"),
)
DIRECTIONS = {"U": (0, -1), "D": (0, 1), "L": (-1, 0), "R": (1, 0)}


def scenario():
    for level, (player, boxes, targets, route) in enumerate(LEVELS, 1):
        history = [(player, boxes)]
        # Undo a push, then push again and reset. Both player and crate must revert.
        prefix = "RR-RT" if level == 1 else ""
        for action in [("Next" if level > 1 else None), *prefix, *route]:
            if action == "-":
                history.pop()
            elif action == "T":
                history = history[:1]
            elif action in DIRECTIONS:
                dx, dy = DIRECTIONS[action]
                position = player[0] + dx, player[1] + dy
                moved = tuple((x + dx, y + dy) if (x, y) == position else (x, y) for x, y in boxes)
                history.append((position, moved))
            player, boxes = history[-1]
            yield {"level": level, "action": action, "player": player, "boxes": boxes,
                   "solved": set(boxes) == set(targets), "steps": len(history) - 1}
        require(set(boxes) == set(targets), f"bad route for level {level}")
    yield {"level": 1, "action": "Restart", "player": LEVELS[0][0], "boxes": LEVELS[0][1],
           "solved": False, "steps": 0}


BUTTONS = {"U": (780, 186), "D": (780, 338), "L": (704, 262), "R": (856, 262),
           "-": (700, 433), "T": (860, 433), "Next": (780, 262), "Restart": (780, 262)}

# Virtual key, scan code (including extended bit for arrows), Nova input code.
KEYS = {"L": (0x25, 0x14b, 1), "R": (0x27, 0x14d, 2),
        "U": (0x26, 0x148, 3), "D": (0x28, 0x150, 4),
        "-": (ord("Z"), 0x2c, 5), "T": (ord("R"), 0x13, 6),
        "Next": (13, 0x1c, 7), "Restart": (13, 0x1c, 7)}
WASD = {"U": (ord("W"), 0x11, 8), "L": (ord("A"), 0x1e, 9),
        "D": (ord("S"), 0x1f, 10), "R": (ord("D"), 0x20, 11)}


def command(step, keyboard):
    action = step["action"]
    if keyboard:
        # Level 2 exercises WASD in every direction. Levels 1 and 3 use arrows.
        keys = WASD if step["level"] == 2 and action in DIRECTIONS else KEYS
        key, scan, code = keys[action]
        data = 1 | scan << 16
        return [(0x100, key, data), (0x101, key, data | 0xc0000000)], [
            {"action": edge, "code": str(code)} for edge in ("press", "release")]
    x, y = client(*BUTTONS[action])
    data = x | y << 16
    return [(0x201, 1, data), (0x202, 0, data)], [
        {"action": edge, "code": "1", "x": str(x), "y": str(y)} for edge in ("capture", "uncapture")]


def references():
    """Match the nearest samples in quad.hlsl, skipping ambiguous texel boundaries."""
    folder = ROOT / "samples/library/CircuitArt"
    textures = json.loads((folder / "textures.json").read_text(encoding="utf-8-sig"))["textures"]
    refs = {}
    # Board positions differ by whole 40-client-pixel translations.
    layout = {4: (68, 90, 60, 60), 5: (68, 90, 60, 60), 6: (68, 90, 60, 60),
              7: (*BUTTONS["U"], 68, 68), 8: (*BUTTONS["-"], 140, 58), 9: (*BUTTONS["T"], 140, 58),
              10: (*BUTTONS["Next"], 220, 76), 11: (*BUTTONS["Restart"], 220, 76)}
    for slot, (cx, cy, width, height) in layout.items():
        entry = textures[slot]
        path = folder / (entry if isinstance(entry, str) else entry["file"])
        image = decode_png(path.read_bytes())
        left, top = cx - width / 2, cy - height / 2
        samples = []
        for y in range(round(top / 1.5), round((top + height) / 1.5)):
            for x in range(round(left / 1.5), round((left + width) / 1.5)):
                u = ((x + .5) * 1.5 - left) * image.width / width
                v = ((y + .5) * 1.5 - top) * image.height / height
                if min(abs(u - round(u)), abs(v - round(v))) < .01:
                    continue
                r, g, b, alpha = image.pixel(int(u), int(v))
                # The Next and Replay plates are identical. Sample their dark
                # lettering and the pale icons/text on the other controls.
                include = max(r, g, b) >= 100
                if slot >= 7:
                    include = max(r, g, b) < 80 if slot >= 10 else min(r, g, b) > 190
                if alpha == 255 and include:
                    samples.append(((x, y), (r, g, b)))
        require(len(samples) >= 12, "insufficient opaque pixels in " + path.name)
        refs[slot] = {"sha256": digest(path), "pixels": [samples[i * len(samples) // 12] for i in range(12)]}
    return refs


def expected(step, refs):
    level = step["level"]
    targets = LEVELS[level - 1][2]
    probes = []

    def sprite(slot, cell=(0, 0)):
        for (x, y), color in refs[slot]["pixels"]:
            if slot == 8 and step["steps"] == 0:
                color = tuple(round(c * t / 255) for c, t in zip(color, (120, 135, 170)))
            probes.append(((x + 40 * cell[0], y + 40 * cell[1]), color))

    sprite(4, step["player"])
    for box in step["boxes"]:
        sprite(6 if box in targets else 5, box)
    for index, x in enumerate((690, 780, 870), 1):
        color = (49, 72, 102)
        if index < level or (index == level and step["solved"]):
            color = (70, 224, 182)
        elif index == level:
            color = (255, 213, 107)
        probes.append((client(x, 112), color))
    # Require the rendered three-digit counter as well as the object positions.
    masks = (63, 6, 91, 79, 102, 109, 125, 7, 127, 111)
    bars = ((0, -14), (7, -7), (7, 7), (0, 14), (-7, 7), (-7, -7), (0, 0))
    y = 183 if step["solved"] else 262
    for x, digit in zip((758, 780, 802), f"{step['steps']:03}"):
        for i, (dx, dy) in enumerate(bars):
            lit = masks[int(digit)] & (1 << i)
            probes.append((client(x + dx, y + dy), (255, 255, 255) if lit else None))
    sprite(8)
    sprite(9)
    if step["solved"]:
        sprite(11 if level == 3 else 10)
    else:
        sprite(7)
    return probes


def matches(actual, target):
    if target is None:
        return min(actual) < 200  # inactive seven-segment bar
    return max(abs(a - b) for a, b in zip(actual, target)) <= 3


def interact(desktop, process, refs, keyboard):
    pid = process.pid
    observations, edges = [], []
    start = time.monotonic()
    for step in scenario():
        action = step["action"]
        if action:
            hwnd = desktop.lookup(pid)
            messages, expected_edges = command(step, keyboard)
            for message in messages:
                require(desktop.focused(hwnd, pid) and desktop.size(hwnd) == INITIAL, "lost game window")
                ok(desktop.post(hwnd, *message))
            edges.extend(expected_edges)
            # Poll for the expected board after DwmFlush instead of assuming a frame rate.
        probes = expected(step, refs)
        points = [point for point, target in probes]
        deadline = time.monotonic() + (5 if action else 20)
        mismatches = None
        while process.poll() is None and time.monotonic() < deadline:
            hwnd = desktop.lookup(pid)
            pixels = read_pixels(desktop, hwnd, pid, points) if hwnd else None
            if pixels:
                mismatches = [(point, target, actual)
                              for (point, target), actual in zip(probes, pixels, strict=True)
                              if not matches(actual, target)]
                if not mismatches:
                    observations.append({**step, "seconds": time.monotonic() - start,
                                         "points": points, "rgb": pixels})
                    print(len(observations) - 1, step, len(probes), "pixels", flush=True)
                    break
            time.sleep(0.008 if action else 0.04)
        else:
            raise RuntimeError(f"missing {step}, last mismatches {mismatches}, exit {process.returncode}")
    return observations, edges


def check_log(log, identity, pid, edges):
    rows = [parse(line) for line in log.read_text(encoding="utf8").splitlines() if line.startswith("WIN_")]
    start, stop = one(rows, "START"), one(rows, "STOP")
    require(start == rows[0] and stop == rows[-1] and not select(rows, "UNAVAILABLE"), "interrupted session")
    require(start["mode"] == "managed" and start["profile"] == "shipping" and start["backend"] == "d3d12"
            and num(start, "abi") == 3 and num(start, "pid") == pid and start["build"] == identity["hostBuild"]
            and start["languageBuild"] == identity["languageBuild"], "unexpected host")
    gpu = num(start, "vendor"), num(start, "device")
    require(all(gpu) and gpu != (0x1414, 0x8c), "unknown or software GPU")
    require(start["vm"] == stop["vm"] == stop["ok"] == stop["released"] == stop["closed"] == "1"
            and stop["open"] == stop["run"] == stop["stop"] == "0"
            and stop["sourceReferences"] == stop["dropped"] == "0", "shutdown or resource accounting")
    frames = num(stop, "frames")
    require(frames == num(stop, "samples") == len(select(rows, "SAMPLE")) > 0, "incomplete frames")
    inputs, receipts = select(rows, "INPUT"), select(rows, "RECEIPT")
    require(len(inputs) == len(receipts) == len(edges) == num(stop, "inputs") == num(stop, "receipts"),
            "unexpected input count")
    consumed = Counter()
    for serial, (edge, event, receipt) in enumerate(zip(edges, inputs, receipts), 1):
        require(num(event, "serial") == num(receipt, "serial") == serial and receipt["result"] == "game"
                and event["status"] == "0" and edge.items() <= event.items(),
                f"input route {serial}")
        consumed[receipt["frame"]] += 1
    presents = select(rows, "PRESENT")
    require(presents, "no presentations")
    for item in presents + receipts:
        require(all(item[key] == start[key] for key in ("id", "runtimeGeneration")), "cross-instance response")
    for item in presents:
        # Two backgrounds, 9x7 tiles, courier and at least one battery before the HUD.
        require(item["build"] == identity["contentBuild"] and item["revision"] == identity["revisions"][0]
                and item["version"] == item["desired"] == "0"
                and 67 <= num(item, "records") <= 128 and (num(item, "width"), num(item, "height")) == INITIAL,
                "unexpected presentation")
    for frame, count in consumed.items():
        require(num(one(presents, "PRESENT", frame=frame), "edges") == count, "missing input presentation")
    return {"frames": frames, "gpu": gpu, "inputEdges": len(edges),
            "peakDrawRecords": max(num(item, "records") for item in presents)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("pin", help="SHA-256 of receipt.json")
    parser.add_argument("log", type=Path, help="new external log file, observations go in LOG.json")
    parser.add_argument("--keyboard", action="store_true", help="drive arrows, WASD, Z, R and Enter instead of clicks")
    args = parser.parse_args()
    package, log = args.package.resolve(), args.log.resolve()
    app = package / "app"
    report = Path(str(log) + ".json")
    if log.is_relative_to(ROOT) or log.is_relative_to(package) or log.exists() or report.exists():
        parser.error("Use a fresh external log outside the checkout and package")
    identity = unpack(package, args.pin)
    require((identity["profile"], identity["mode"]) == ("shipping", "managed"), "expected managed shipping")
    require(identity["purpose"] == "single-revision" and len(identity["revisions"]) == 1
            and not (app / "q").exists() and not (app / "p/onDemand.pack").exists(),
            "expected a single startup-only revision")
    refs = references()
    desktop = Desktop()
    with log.open("xb") as output:
        process = subprocess.Popen([app / "NovaGame.exe"], cwd=app, stdout=output, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            observations, edges = interact(desktop, process, refs, args.keyboard)
            modules = desktop.measure(process.pid, modules=True)["modules"]
            check_modules(app, identity["mode"], modules, runtime=identity["runtime"])
        finally:
            hwnd = desktop.lookup(process.pid)
            if hwnd:
                desktop.post(hwnd, 0x0010, 0, 0)
            try:
                process.wait(timeout=12)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
    require(process.returncode == 0, f"game exit {process.returncode}")
    result = check_log(log, identity, process.pid, edges)
    with report.open("x", encoding="utf8") as output:
        json.dump({"identity": identity, "logSha256": digest(log), "pid": process.pid,
                   "references": refs, "observations": observations,
                   "keyboard": args.keyboard, "edges": edges, "modules": modules, **result}, output, indent=2)
    print("PASS Circuit D3D12", result, report)


if __name__ == "__main__":
    main()
