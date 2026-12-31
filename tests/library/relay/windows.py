"""TEST-010-13. Play both Relay and Gate in a visible Windows shipping package."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library"))
from starfall.windows import check_log, client, read_pixels
from check_screenshots import decode_png
from desktop import Desktop, ok
from evidence import INITIAL, check_modules, digest, require, unpack


RELAY = (95, 230, 213)
GATE = (255, 210, 106)
EMPTY = (48, 69, 102)
ARMED = (255, 115, 156)
WON = (135, 250, 152)
LOST = (255, 82, 109)


def score_digits(value):
    # Read all seven segment centres in each digit, including the dark segments.
    masks = (63, 6, 91, 79, 102, 109, 125, 7, 127, 111)
    cells = ((17, 23), (31, 35), (31, 60), (17, 73), (3, 60), (3, 35), (17, 48))
    return [(x + dx, y, (255, 255, 255) if masks[digit] & (1 << i) else None)
            for x, digit in zip((440, 486), divmod(value, 10))
            for i, (dx, y) in enumerate(cells)]


def matches(pixel, target):
    if target is None:
        return min(pixel) < 200
    return all(abs(a - b) <= 2 for a, b in zip(pixel, target))


def references():
    """Choose opaque source pixels with the same nearest sampling as quad.hlsl."""
    boxes = {name: (192, 78, 576, 224) for name in ("title", "won", "lost")}
    boxes.update(start=(224, 330, 240, 72), resume=(496, 330, 240, 72), retry=(360, 330, 240, 72))
    refs, hashes = {}, {}
    for name, (x, y, width, height) in boxes.items():
        path = ROOT / "samples/library/RelayArt" / (name + ".png")
        image = decode_png(path.read_bytes())
        hashes[name] = digest(path)
        samples = []
        for j in range(y, y + height - 1, 3):
            for i in range(x, x + width - 1, 3):
                px, py = client(i, j)
                u = ((px + 0.5) * 1.5 - x) * image.width / width
                v = ((py + 0.5) * 1.5 - y) * image.height / height
                if min(abs(u - round(u)), abs(v - round(v))) < 0.01:
                    continue  # avoid texel boundaries
                r, g, b, a = image.pixel(int(u), int(v))
                if a == 255 and max(r, g, b) > 90:
                    samples.append((i, j, (r, g, b)))
        require(len(samples) >= 12, "insufficient opaque texels in " + name)
        refs[name] = [samples[i * len(samples) // 12] for i in range(12)]
    return refs, hashes


def interact(desktop, process, refs):
    begin = time.monotonic()
    pid = process.pid
    observations, clicks = [], []

    def click(x=480, y=270):
        hwnd = desktop.lookup(pid)
        x, y = client(x, y)
        for message, key in ((0x0201, 1), (0x0202, 0)):
            require(desktop.focused(hwnd, pid) and desktop.size(hwnd) == INITIAL, "lost game window")
            ok(desktop.post(hwnd, message, key, x | y << 16))
        clicks.append((x, y))

    def expect(label, probes, timeout=5):
        points = [client(x, y) for x, y, _ in probes]
        expected = [rgb for _, _, rgb in probes]
        deadline = time.monotonic() + timeout
        actual = None
        while process.poll() is None and time.monotonic() < deadline:
            hwnd = desktop.lookup(pid)
            actual = read_pixels(desktop, hwnd, pid, points) if hwnd else None
            if actual and all(matches(pixel, target) for pixel, target in zip(actual, expected, strict=True)):
                elapsed = time.monotonic() - begin
                print(f"{elapsed:.3f}s", label, len(actual), "pixels", flush=True)
                observations.append({"state": label, "time": elapsed, "clicks": len(clicks),
                                     "points": points, "expected": expected, "rgb": actual})
                return
            time.sleep(0.04)
        raise RuntimeError(f"missing {label} at {points}: expected {expected}, got {actual}, exit {process.returncode}")

    def progress(mode, score, state="playing", timeout=4):
        # Relay scores on pairs of distinct beats, Gate on every action.
        accent = RELAY if mode == "Relay" else GATE
        count = 2 if mode == "Relay" else 4
        marker = {"won": WON, "lost": LOST}.get(state, accent)
        probes = [(68, 48, marker)]
        for i in range(count):
            lamp = accent if i < score else EMPTY
            if state == "armed" and i == score:
                lamp = ARMED
            probes.append((116 + i * 32, 48, lamp))
        points = score * (25 if mode == "Relay" else 10)
        probes += score_digits(points)
        if state in ("won", "lost"):
            probes += refs[state] + refs["retry"]
        expect(f"{mode} {state} {score}/{count} score={points:02}", probes, timeout)

    def win(mode):
        start = time.monotonic()
        for action in range(1, 5):
            # At five beats per second, target every second beat.
            time.sleep(max(0, start + action * 0.4 - time.monotonic()))
            click()
            score = action // 2 if mode == "Relay" else action
            state = "playing"
            if mode == "Relay" and action % 2:
                state = "armed"
            if action == 4:
                state = "won"
            progress(mode, score, state)

    def menu(timeout=5):
        expect("Menu", refs["title"] + refs["start"] + refs["resume"], timeout)

    menu(20)
    for mode, x, duration in (("Relay", 344, 9.6), ("Gate", 616, 24)):
        click(x, 366)
        started = time.monotonic()
        progress(mode, 0)
        if mode == "Relay":
            click()
            progress(mode, 0, "armed")
            # An expired first beat must not award a point.
            progress(mode, 0)
        # The HUD must remain playable until shortly before the 48th or 120th beat.
        time.sleep(max(0, started + duration - 1.5 - time.monotonic()))
        progress(mode, 0)
        progress(mode, 0, "lost", 8)
        click(480, 366)
        menu()
        click(x, 366)
        progress(mode, 0)
        win(mode)
        click(480, 366)
        menu()
    return observations, clicks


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
    refs, hashes = references()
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
        json.dump({"identity": identity, "art": hashes, "logSha256": digest(log), "pid": process.pid,
                   "observations": observations, "clicks": clicks, "modules": modules, **result}, output, indent=2)
    print("PASS Relay + Gate D3D12", result, report)


if __name__ == "__main__":
    main()
