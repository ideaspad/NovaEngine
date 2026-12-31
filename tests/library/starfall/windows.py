"""TEST-010-13. Play a pinned Starfall shipping package on an unobscured Windows desktop."""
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
from desktop import Desktop, ok
from evidence import INITIAL, check_modules, digest, num, one, parse, require, select, unpack


# Design coordinates in Hud.cs. The PMv2 window has a 640x360 client.
def client(x, y):
    return round(x * INITIAL[0] / 960), round(y * INITIAL[1] / 540)


PANEL = {"Title": (83, 229, 219), "Paused": (255, 209, 107),
         "Won": (140, 252, 159), "Lost": (255, 102, 136)}
POINTS = [client(x, y) for y in (311, 26) for x in (449, 480, 511)]


def references():
    """Choose opaque texels using quad.hlsl nearest sampling at pixel centers."""
    art = ROOT / "samples/library/StarfallArt/p"
    panel = (192, 78, 576, 224)
    button = (360, 330, 240, 72)
    boxes = {name.lower(): panel for name in PANEL}
    boxes.update(start=button, resume=button, retry=button, pause=(876, 19, 52, 52),
                 left=(302, 410, 68, 72), right=(590, 410, 68, 72))
    refs = {}
    for key, (x, y, width, height) in boxes.items():
        path = art / (("ship" if key in ("left", "right") else key) + ".png")
        image = decode_png(path.read_bytes())
        samples = []
        for j in range(round(y / 1.5), round((y + height) / 1.5)):
            for i in range(round(x / 1.5), round((x + width) / 1.5)):
                u = ((i + 0.5) * 1.5 - x) * image.width / width
                v = ((j + 0.5) * 1.5 - y) * image.height / height
                if min(abs(u - round(u)), abs(v - round(v))) < 0.01:
                    continue  # interpolation on a texel boundary
                r, g, b, a = image.pixel(int(u), int(v))
                if a == 255 and max(r, g, b) > 90:
                    samples.append(((i, j), (r, g, b)))
        require(len(samples) >= 16, "insufficient visible texels in " + key)
        refs[key] = {"sha256": digest(path), "samples": [samples[i * len(samples) // 16] for i in range(16)]}
    return refs


def compare(desktop, hwnd, pid, refs, key):
    samples = refs[key]["samples"]
    actual = read_pixels(desktop, hwnd, pid, [point for point, _ in samples])
    if actual is None:
        return None
    hits = sum(max(abs(a - b) for a, b in zip(rgb, expected)) <= 3
               for rgb, (_, expected) in zip(actual, samples))
    return {"rgb": actual, "hits": hits}


def read_pixels(desktop, hwnd, pid, points=POINTS):
    """Read only unobscured foreground client pixels."""
    if not desktop.focused(hwnd, pid) or desktop.size(hwnd) != INITIAL:
        return None
    origin = w.POINT()
    ok(desktop.screen(hwnd, c.byref(origin)))
    require(desktop.flush() == 0, "DwmFlush failed")
    dc = ok(desktop.dc(None))
    pixels = []
    try:
        for x, y in points:
            point = w.POINT(origin.x + x, origin.y + y)
            if desktop.window(point) != hwnd:
                return None
            color = desktop.pixel(dc, point.x, point.y)
            require(color != 0xffffffff, "GetPixel failed")
            pixels.append((color & 255, color >> 8 & 255, color >> 16 & 255))
    finally:
        desktop.release(None, dc)
    return pixels if desktop.focused(hwnd, pid) else None


def screen(pixels):
    for state, color in PANEL.items():
        if pixels[:3] == [color] * 3:
            return state
    if pixels[3:] == [PANEL["Title"]] * 3:
        return "Playing"


def interact(desktop, process, refs):
    pid = process.pid
    observations, clicks = [], []
    begin = time.monotonic()

    def expect(state, timeout=5, lane="left"):
        deadline = time.monotonic() + timeout
        pixels = None
        scores = {}
        button = {"Title": "start", "Paused": "resume", "Playing": "pause"}.get(state, "retry")
        sprite = lane if state == "Playing" else state.lower()
        while process.poll() is None and time.monotonic() < deadline:
            hwnd = desktop.lookup(pid)
            pixels = read_pixels(desktop, hwnd, pid) if hwnd else None
            if pixels and screen(pixels) == state:
                images = {k: compare(desktop, hwnd, pid, refs, k) for k in (sprite, button)}
                scores = {k: sample["hits"] if sample else 0 for k, sample in images.items()}
                if min(scores.values()) >= 15:
                    print(state, scores, flush=True)
                    observations.append({"state": state, "time": time.monotonic() - begin,
                                         "rgb": pixels, "images": images})
                    return
            time.sleep(0.05)
        raise RuntimeError(f"missing {state}, last pixels {pixels}, scores {scores}, exit {process.returncode}")

    def click(x=480, y=366):
        x, y = client(x, y)
        hwnd = desktop.lookup(pid)
        for message, key in ((0x0201, 1), (0x0202, 0)):
            require(desktop.focused(hwnd, pid) and desktop.size(hwnd) == INITIAL, "lost game window")
            ok(desktop.post(hwnd, message, key, x | y << 16))
        clicks.append((x, y))

    def steer(times):
        start = time.monotonic()
        for index, seconds in enumerate(times):
            time.sleep(max(0, start + seconds - time.monotonic()))
            click(624 if index % 2 == 0 else 336, 446)
            expect("Playing", 1.5, "right" if index % 2 == 0 else "left")

    expect("Title", 20)
    click()
    expect("Playing")
    click(902, 45)
    expect("Paused")
    time.sleep(1)
    expect("Paused")
    click()
    expect("Playing")
    # Hit four rocks to exhaust the initial shield and three lives.
    steer((0.6, 3, 6, 9))
    expect("Lost", 8)
    click()
    expect("Playing")
    # After retry, collect the first crystal on the left, then alternate.
    steer(range(3, 22, 3))
    expect("Won", 10)
    click()
    expect("Playing")
    return observations, clicks


def check_log(log, identity, pid, clicks):
    rows = [parse(line) for line in log.read_text(encoding="utf8").splitlines() if line.startswith("WIN_")]
    start, stop = one(rows, "START"), one(rows, "STOP")
    require(start == rows[0] and stop == rows[-1] and not select(rows, "UNAVAILABLE"), "interrupted session")
    require(start["mode"] == "managed" and start["profile"] == "shipping" and start["backend"] == "d3d12"
            and num(start, "pid") == pid and start["build"] == identity["hostBuild"]
            and start["languageBuild"] == identity["languageBuild"], "unexpected host")
    gpu = num(start, "vendor"), num(start, "device")
    require(all(gpu) and gpu != (0x1414, 0x8c), "unknown or software GPU")
    require(start["vm"] == stop["vm"] == stop["ok"] == stop["released"] == stop["closed"] == "1"
            and stop["sourceReferences"] == stop["dropped"] == "0", "shutdown or resource accounting")
    frames = num(stop, "frames")
    require(frames == num(stop, "samples") == len(select(rows, "SAMPLE")) > 0, "incomplete frames")
    edges = [(action, x, y) for x, y in clicks for action in ("capture", "uncapture")]
    inputs, receipts = select(rows, "INPUT"), select(rows, "RECEIPT")
    require(len(inputs) == len(receipts) == len(edges) == num(stop, "inputs") == num(stop, "receipts"),
            "unexpected input count")
    consumed = Counter()
    for serial, ((action, x, y), event, receipt) in enumerate(zip(edges, inputs, receipts), 1):
        require(num(event, "serial") == num(receipt, "serial") == serial and receipt["result"] == "game"
                and event["status"] == "0" and (event["action"], num(event, "x"), num(event, "y")) == (action, x, y),
                f"input route {serial}")
        consumed[receipt["frame"]] += 1
    presents = select(rows, "PRESENT")
    require(presents, "no presentations")
    for item in presents + receipts:
        require(all(item[key] == start[key] for key in ("id", "runtimeGeneration")), "cross-instance response")
    for item in presents:
        require(item["build"] == identity["contentBuild"] and item["revision"] in identity["revisions"]
                and num(item, "records") > 0 and (num(item, "width"), num(item, "height")) == INITIAL,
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
    args = parser.parse_args()
    package, log = args.package.resolve(), args.log.resolve()
    app = package / "app"
    report = Path(str(log) + ".json")
    if log.is_relative_to(ROOT) or log.is_relative_to(package) or log.exists() or report.exists():
        parser.error("Use a fresh external log outside the checkout and package")
    identity = unpack(package, args.pin)
    require((identity["profile"], identity["mode"]) == ("shipping", "managed"), "expected managed shipping")
    refs = references()
    desktop = Desktop()
    with log.open("xb") as output:
        process = subprocess.Popen([app / "NovaGame.exe"], cwd=app, stdout=output, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            observations, clicks = interact(desktop, process, refs)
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
    result = check_log(log, identity, process.pid, clicks)
    with report.open("x", encoding="utf8") as output:
        json.dump({"identity": identity, "logSha256": digest(log), "pid": process.pid,
                   "points": POINTS, "references": refs, "observations": observations,
                   "clicks": clicks, "modules": modules, **result}, output, indent=2)
    print("PASS Starfall D3D12", result, report)


if __name__ == "__main__":
    main()
