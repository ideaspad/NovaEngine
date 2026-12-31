"""TEST-010-13. Run a pinned Windows game. Requires a visible, unoccluded desktop."""
import argparse
import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/platform/windows"))
from desktop import Desktop, ok
from evidence import parse, require, unpack


def visible(desktop, hwnd, pid):
    if not desktop.focused(hwnd, pid) or desktop.size(hwnd) != (640, 360):
        return None
    origin = w.POINT(0, 80)
    ok(desktop.screen(hwnd, c.byref(origin)))
    require(desktop.flush() == 0, "DwmFlush")
    dc = ok(desktop.dc(None))
    try:
        pixels = []
        for x in (25, 29, 55, 59, 235, 239, 265, 269):
            point = w.POINT(origin.x + x, origin.y)
            if desktop.window(point) != hwnd:
                return None
            pixels.append(desktop.pixel(dc, point.x, point.y))
        return pixels if desktop.focused(hwnd, pid) else None
    finally:
        desktop.release(None, dc)


def interact(desktop, process):
    red, bright = 86, 255
    green, dark = 207 << 8, 133 << 8
    hwnd = None
    for click, expected in (
        (None, [red, red, red, 0, bright, bright, bright, 0]),
        (40, [0, red, red, red, bright, bright, bright, 0]),
        (250, [0, red, red, red, 0, bright, bright, bright]),
        ("space", [0, green, green, green, 0, dark, dark, dark]),
        ("return", [0, red, red, red, 0, bright, bright, bright]),
    ):
        if click:
            messages = ((513, 1, (80 << 16) + click), (514, 0, (80 << 16) + click)) if isinstance(click, int) else (
                (256, 32, 1), (257, 32, 0xc0000001))
            for message, key, value in messages:
                require(desktop.focused(hwnd, process.pid), "lost focus")
                ok(desktop.post(hwnd, message, key, value))
        deadline = time.monotonic() + 10
        while process.poll() is None and time.monotonic() < deadline:
            hwnd = desktop.lookup(process.pid)
            if hwnd and visible(desktop, hwnd, process.pid) == expected:
                print("click", click, "pixels", expected)
                break
            time.sleep(0.05)
        else:
            raise RuntimeError(f"missing pixels after click {click}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("pin")
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    app = args.package.resolve() / "app"
    if args.log.resolve().is_relative_to(ROOT) or args.log.resolve().is_relative_to(app.parent):
        parser.error("Use a fresh external log outside the package")
    identity = unpack(app.parent, args.pin)
    desktop = Desktop()
    with args.log.open("xb") as output:
        process = subprocess.Popen([app / "NovaGame.exe"], cwd=app, stdout=output, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            interact(desktop, process)
        finally:
            hwnd = desktop.lookup(process.pid)
            if hwnd:
                desktop.post(hwnd, 16, 0, 0)
            try:
                process.wait(timeout=12)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
    require(process.returncode == 0, "failed game exit")
    rows = [parse(line) for line in args.log.read_text(encoding="utf8").splitlines() if line.startswith("WIN_")]
    require(rows[0]["build"] == identity["hostBuild"], "build id")
    require(any(r["_tag"] == "PRESENT" and r["records"] == "2" for r in rows), "presentation")
    require([r["result"] for r in rows if r["_tag"] == "RECEIPT"] == ["game"] * 8, "input routing")
    stop = rows[-1]
    require(stop["_tag"] == "STOP" and stop["ok"] == stop["released"] == stop["closed"] == "1"
            and stop["inputs"] == stop["receipts"] == "8", "shutdown")
    print("PASS D3D12", identity["hostBuild"], "frames", stop["frames"])


if __name__ == "__main__":
    main()
