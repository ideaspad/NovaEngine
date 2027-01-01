"""Optional idle-desktop test. Start each unpacked executable with no arguments, use its own clock."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import sys
from time import monotonic, sleep

sys.path.insert(0, str(Path(__file__).resolve().parent))
from trial_check import extract, LABELS, SIZES, ROOT, pinned, require, save, digest, disjoint, check_modules, inventory
from desktop import Window, _ok
from frames import Frame, battle, panel, crystals, port, GREEN


class Trial(Window):
    """Reuse the original desktop capture path, with the development apphost's JSON startup."""

    def __init__(self, base, game, work):
        self.exe = base / (game + ".exe")
        self.work = work
        self.size = SIZES[game]
        self.hwnd = self.pid = self.returncode = self._child = None
        self._trace = dict(game=game, size=self.size, steps=[], args=[], exePin=digest(self.exe),
                           input="directed Win32 messages", capture="DwmFlush + visible client SRCCOPY")

    def _boot(self, log, before):
        self.stamp = before[1]
        deadline = monotonic() + 8
        data = bytearray()
        while not data.endswith(b"\n"):
            self._alive()
            require(monotonic() < deadline and len(data) < 4096, "incomplete startup")
            data.extend(log.readline(4096))
            sleep(.01)
        first = self._trace["start"] = json.loads(data)
        require(first["ok"] and not first["passive"] and not first["scaled"]
                and (first["width"], first["height"]) == self.size and first["pid"] == self.pid
                and self._api.owned(first["hwnd"], self.pid), "wrong trial")
        self.hwnd = first["hwnd"]
        while self._api.foreground() != self.hwnd:
            self._alive()
            require(monotonic() < deadline and self.stamp == self._api.input_stamp(), "foreground unavailable")
            sleep(.01)
        self._focused()
        initial, actual = self._api.geometry(self.hwnd)
        require(actual == self.size, "different resolution")
        area = wintypes.RECT()
        _ok(self._api.area(0x30, 0, ctypes.byref(area), 0))
        self._origin = self._api.placement(self.hwnd, area, self.size)
        if self._origin != initial:
            self._focused()
            _ok(self._api.move(self.hwnd, None, *self._origin, 0, 0, 0x0015))
            require(self._api.flush() == 0, "window move failed")
        self._trace["origin"] = self._origin
        self.wait(.75)

    def _focused(self):
        require(self.stamp is not None and self.stamp == self._api.input_stamp(), "desktop input changed")
        super()._focused()

    def wait(self, duration):
        end = monotonic() + duration
        self._ready()
        while (left := end - monotonic()) > 0:
            sleep(min(.04, left))
            self._ready()

    def read(self, name):
        self.capture(name)
        return Frame(self.work, self._trace["steps"][-1], self.size)

    def _close(self):
        child = self._child
        if not child:
            return
        try:
            if child.poll() is None:
                hwnd = self.hwnd or self._api.lookup(child.pid)
                if self._api.owned(hwnd, child.pid):
                    self._api.post(hwnd, 0x10, 0, 0)
            child.wait(timeout=12)
        finally:
            if child.poll() is None:
                self._trace["forcedStop"] = True
                child.kill()
                child.wait(timeout=5)
            self.returncode = child.returncode
        require(child.returncode == 0 and not (self.work / "stderr.log").stat().st_size, "abnormal exit")
        start, result, closed = map(json.loads, (self.work / "stdout.log").read_bytes().splitlines())
        require(start == self._trace["start"] and result["ok"] and result["stopReason"] == "WM_CLOSE"
                and result["lastTicket"] >= result["frames"] > 0 and closed["closed"], "unclean close")
        self._trace["end"] = result


def launch(frame):
    frame.check("launch", (419, 468, 559, 503), (6, 36, 58), 670, 720, (439, 476, 544, 493))
    frame.check("hangar button", (365, 443, 595, 530), (95, 244, 212), 12100, 12700)


def flight(win):
    launch(win.read("hangar"))
    win.click(480, 490)
    start = monotonic()

    def at(offset):
        win.wait(start + offset - monotonic())
        require(abs(monotonic() - start - offset) < .3, "missed live timing")

    at(1)
    left = battle(win.read("left"), "left")
    at(2.55)
    win.click(902, 45)
    paused = monotonic()
    win.wait(.20)
    first = panel(win.read("pause"), "pause", False)
    win.wait(.48)
    require(panel(win.read("still"), "pause", False) == first, "pause changed")
    win.click(480, 366)
    start += monotonic() - paused
    lanes = [left]
    for wave in range(1, 8):
        at(3 * wave)
        win.click(624 if wave % 2 else 336, 446)
        at(3 * wave + .55)
        lanes.append(battle(win.read(f"wave{wave + 1}"), f"wave{wave + 1}"))
    at(24)
    end = battle(win.read("collected"), "collected")
    at(26)
    won = win.read("won")
    crystals(won, 8)
    won.check("win", (424, 308, 536, 314), GREEN, 672, 672)
    won.check("play again", (405, 342, 575, 389), (6, 36, 58), 973, 1013, (413, 352, 570, 369))
    win.click(480, 490)
    win.wait(.65)
    launch(win.read("returned"))
    win.click(480, 490)
    win.wait(1)
    reopened = battle(win.read("fresh"), "left")
    return dict(pause=first, waves=lanes, collected=end, victory=True, reopened=reopened)


def wide_ground(image):
    image.check("Chinese title", (70, 48, 362, 124), (255, 237, 172), 2430, 2550, (164, 61, 267, 109))
    image.check("English switch", (30, 580, 186, 645), (255, 255, 255), 355, 385, (90, 598, 125, 620))
    image.check("wide label", (230, 580, 420, 645), (16, 43, 74), 775, 840, (289, 595, 358, 623))
    image.check("wide plate", (230, 580, 420, 645), (76, 228, 202), 6100, 6400, (242, 589, 405, 631))
    # The unmodified idle animation bobs by six design pixels even at rest.
    rows, box = image.ink((216, 165, 217, 430), (66, 222, 221))
    require(23 <= rows <= 25 and box[3] + 1 - box[1] == rows, "split or missing cockpit")
    center = (box[1] + box[3] + 1) / 2
    require(abs(center - 720 * .51) <= 3, "left the pad")
    jet = (202, round(center) + 63, 230, round(center) + 87)
    for color in ((255, 136, 73), (255, 250, 177)):
        image.check("extended jet on pad", jet, color, 0, 0)


def rocket(win):
    frames = [port(win.read("english"), "ground_en", False)]
    win.click(404, 612)
    win.wait(.6)
    frames.append(port(win.read("miss"), "ground_en", False))
    win.click(108, 612)
    win.wait(.2)
    wide_ground(win.read("wide"))
    win.click(408, 612)
    win.wait(.6)
    wide_ground(win.read("outside"))
    win.click(404, 612)
    win.wait(.8)
    frames.append(port(win.read("launch"), "air_zh", False))
    win.click(108, 612)
    win.wait(.25)
    frames.append(port(win.read("switch"), "air_en", False))
    win.click(324, 612)
    win.wait(.18)
    frames.append(port(win.read("down"), "descending", False))
    win.wait(.66)
    frames.append(port(win.read("land"), "landed", False))
    return dict(poses=frames, widened=True)


def run(args):
    disjoint(ROOT, args.trials, args.out)
    record = pinned(args.trials / "trials.json", args.pin)
    args.out.mkdir(parents=True, exist_ok=False)
    summaries = {}
    for game in args.game or ["Starport", "Starfall"]:
        folder, _, files = extract(args.trials, record[game], game, args.out / (LABELS[game] + " 实时"))
        with Trial(folder, game, args.out / game) as win:
            check_modules(win, game, folder, files, win.work)
            states = (flight if game == "Starfall" else rocket)(win)
        require(inventory(folder) == files, "game wrote to trial")
        summaries[game] = dict(trace=digest(win.work / "trace.json"), modules=digest(win.work / "modules.json"),
                               states=states, end=win._trace["end"])
    save(args.out / "realtime.json", dict(games=summaries, trials=args.pin))
    return dict(ok=True, games=list(summaries), pin=digest(args.out / "realtime.json"))


if __name__ == "__main__":
    from proof_args import Pin
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("trials", "out"):
        parser.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--game", action="append", choices=SIZES)
    parser.add_argument("--pin", required=True, action=Pin)
    print(json.dumps(run(parser.parse_args())))
