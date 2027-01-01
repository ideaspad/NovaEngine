"""One visible S3 game window. Record only messages to this child and its client pixels."""
from __future__ import annotations

from hashlib import sha256
import ctypes as c
from ctypes import wintypes as w
import json
import os
import subprocess
from pathlib import Path
import sys
from time import perf_counter_ns

HERE = Path(__file__).resolve().parent
PLAY = HERE.parents[1]
sys.path.insert(0, str(HERE))
from build import digest, inventory, require, save
from capture import Live, _Desktop, _ok


def projected(rgba, canvas, divisor, phase):
    """Independently sample upper-left-origin RGBA. P6 excludes alpha."""
    w, h = canvas
    px, py = phase
    require(len(rgba) == 4 * w * h and w % divisor == 0 and h % divisor == 0, "invalid canvas")
    require(0 <= px < divisor and 0 <= py < divisor, "invalid sampling phase")
    cw, ch = w // divisor, h // divisor
    # There are exactly cw samples per row even with a nonzero phase.
    if divisor > 1:
        rgba = b"".join(rgba[y * w * 4:(y + 1) * w * 4] for y in range(py, h, divisor))
    rgb = bytearray(cw * ch * 3)
    for channel in range(3):
        rgb[channel::3] = rgba[4 * px + channel::4 * divisor]
    return f"P6\n{cw} {ch}\n255\n".encode("ascii") + rgb


def params(root, job, model, session, work, title, canvas, divisor, phase):
    live = json.loads((session / "session.json").read_bytes())
    require(job["sessionPin"] == digest(session / "session.json"), "wrong project installation")
    directory = session / ("project" if job["profile"] == "preview" else "delivery")
    binary = root / job["profile"] / job["case"]
    require(job["files"] == inventory(binary) and model["art"] == inventory(root / "art"), "wrong consumer")
    return dict(model["config"], art=str(root / "art"), out=str(work), title=title, directory=str(directory),
                width=canvas[0], height=canvas[1], divisor=divisor, phaseX=phase[0], phaseY=phase[1],
                types=str(binary / "types.json"), contentPin=live.get("contentRevision"), buildId=live.get("buildId"))


class Window(Live):
    def __init__(self, args, folder, session, case, title, canvas, divisor=1, phase=(0, 0)):
        model = args.model
        job = model["jobs"][args.profile + "/" + case]
        root = args.build / args.game
        options = params(root, job, model, session, folder, title, canvas, divisor, phase)
        binary = root / args.profile / case / "Play.dll"
        self.configure(args.game, job, args.build_pin, folder, [args.dotnet.resolve(strict=True), binary],
                       dict(options, passive=args.passive, separate=args.case in ("port", "cold")))

    def configure(self, game, job, build_pin, folder, command, options):
        self.work = folder
        folder.mkdir(parents=True)
        self.job = job
        self.canvas = options["width"], options["height"]
        self.divisor = options["divisor"]
        self.phase = options["phaseX"], options["phaseY"]
        self.size = tuple(n // self.divisor for n in self.canvas)
        self.profile = job["profile"]
        self._trace = dict(steps=[], frames=[], game=game, case=job["case"], title=options["title"],
                           profile=self.profile, buildPin=build_pin, sessionPin=job["sessionPin"],
                           size=self.size, canvas=self.canvas)
        self.cmd = [*command, folder / "input.json"]
        self.seq, self.last, self.clock = 0, 0, 0
        self.visible = None
        self.names = set()
        self.passive = options["passive"]
        save(folder / "input.json", options)

    def _focused(self):
        if not self.passive:
            return super()._focused()
        self._alive()
        api = self._api
        require(self._idle is not None and self._idle == api.input_stamp(), "desktop input changed")
        require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd) and not api.iconic(self.hwnd)
                and api.foreground() != self.hwnd, "lost unactivated test window")

    def __enter__(self):
        if not self.passive:
            return super().__enter__()
        # Busy desktop. Do not request foreground. As in the interactive run,
        # abort on occlusion, movement, unexpected edges and loss of ownership.
        self._api = _Desktop()
        self._idle = self._api.input_stamp()
        self.awareness = _ok(self._api.awareness(-4))
        self._child = None
        self._stderr = (self.work / "window.log").open("xb")
        try:
            self._child = subprocess.Popen(self.cmd, cwd=self.work, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                           stderr=self._stderr, env=dict(os.environ, DOTNET_ROOT=str(self.cmd[0].parent),
                                           DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_NOLOGO="1"))
            launch = self._reply()
            self.hwnd, self.pid = launch["hwnd"], launch["pid"]
            require(self.pid == self._child.pid and launch["passive"] and
                    (launch["width"], launch["height"]) == self.size, "wrong process, viewport or mode")
            self._trace["start"] = dict(launch, foregroundSeen=False, activations=[])
            self._focused()
            initial, actual = self._api.geometry(self.hwnd)
            require(actual == self.size, "viewport mismatch")
            area = w.RECT()
            _ok(self._api.area(0x30, 0, c.byref(area), 0))
            # If a maximised application occupies the whole work area, reserve
            # a visible rectangle which also avoids all existing floating windows.
            floating = False
            try:
                self._origin = self._api.placement(self.hwnd, area, self.size)
            except ValueError as error:
                if "no unobscured placement" not in str(error):
                    raise
                style = c.WinDLL("user32").GetWindowLongW
                style.argtypes, style.restype = (w.HWND, c.c_int), w.LONG
                first = self.hwnd
                visited = set()
                while above := self._api.relative(first, 3):
                    if style(above, -20) & 8:  # WS_EX_TOPMOST
                        break
                    require(above not in visited, "unstable window order")
                    visited.add(above)
                    first = above
                self._origin = self._api.placement(first, area, self.size)
                floating = True
            self._trace["start"]["floating"] = floating
            if self._origin != initial or floating:
                self._focused()
                _ok(self._api.move(self.hwnd, -1 if floating else None, *self._origin, 0, 0,
                                   0x0211 if floating else 0x0015))
                require(self._api.flush() == 0, "DwmFlush failed")
            self._ready()
            self._api.unobscured(self.hwnd, self._origin, self.size)
            self._trace["start"]["origin"] = self._origin
            return self
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise

    def snap(self, x, y):
        def sample(value, phase, extent):
            coord = int((value - phase + self.divisor // 2) // self.divisor)
            return min(extent - 1, max(0, coord)) * self.divisor + phase
        return tuple(sample(*triple) for triple in zip((x, y), self.phase, self.size))

    def frame(self, name, elapsed=0, *, op="", value=0, reject=False, sample=True, mouse=None, discovery=None):
        require(name not in self.names, "duplicate event")
        self.names.add(name)
        start = self._trace["start"]
        require((start["logicalWidth"], start["logicalHeight"]) == self.canvas and
                (start["divisor"], start["phaseX"], start["phaseY"]) == (self.divisor, *self.phase), "wrong display")
        self._ready()
        self._api.unobscured(self.hwnd, self._origin, self.size)
        physical = None
        if mouse:
            direction, x, y = mouse
            require(direction in ("down", "up") and (x, y) == self.snap(x, y), f"unreachable {mouse}")
            cx, cy = x // self.divisor, y // self.divisor
            physical = (direction, cx, cy)
            with self._step(direction, x=x, y=y, clientX=cx, clientY=cy):
                self._send(0x201 if direction == "down" else 0x202, int(direction == "down"), cx | (cy << 16))
        self.seq += 1
        self.clock += elapsed
        message = dict(number=self.seq, elapsed=elapsed, op=op, value=value, reject=reject, sample=sample)
        self._child.stdin.write(json.dumps(dict(message, discovery=discovery)).encode() + b"\n")
        self._child.stdin.flush()
        f = self._reply()
        require(all(f[k] == v for k, v in message.items()) and self.clock == f["clock"], "step or clock changed")
        edges = f["edges"]
        if mouse:
            edge, = edges
            require((edge["kind"], edge["code"], edge["x"], edge["y"], edge["hasPosition"], edge["injected"])
                    == (2 if direction == "down" else 3, 1, x, y, True, False), "wrong window input")
        else:
            require(not edges, "external input")
        receipt, ticket = f["receipt"], f["lastTicket"]
        if reject:
            require(not any(receipt.values()) and ticket == self.last > 0 and not f["filename"],
                    "false presentation")
        else:
            require(receipt["completion"] == ticket > self.last and receipt["submitted"] == receipt["readback"]
                    == receipt["presented"] == 1 and receipt["records"] * 10 == len(f["rows"]), "invalid receipt")
            self.last = ticket
        withhold = op == "withhold"
        require(f["clientUpdated"] == (not reject and not withhold), "wrong display state")
        f.update(name=name, mouse=mouse, clientMouse=physical, observed=perf_counter_ns())
        self._trace["frames"].append(f)
        if sample:
            path = self.capture(name)
            f.update(file=path.name, screen=digest(path))
            if reject:
                require(self.visible and self.visible["screen"] == f["screen"], "rejection changed displayed pixels")
                f.update(status="rejected", visible=self.visible["name"])
            else:
                require(f["filename"] == f"{self.seq:04}.rgba", "wrong filename")
                raw = (self.work / f["filename"]).read_bytes()
                require(sha256(raw).hexdigest() == f["sha256"], "wrong readback")
                image = projected(raw, self.canvas, self.divisor, self.phase)
                if withhold:
                    require(start["separate"] and self.visible and f["screen"] == self.visible["screen"],
                            "failed publication changed prior pixels")
                    require(image != path.read_bytes(), "negative control did not change the candidate")
                    f.update(status="failed", visible=self.visible["name"])
                else:
                    require(image == path.read_bytes(), f"desktop and GPU differ at {name}")
                    self.visible = f
        elif not reject:
            self.visible = None
        return f

    def tap(self, name, point, *, sample=True, **kwargs):
        down = self.frame(name + "-down", mouse=("down", *point), sample=False)
        up = self.frame(name, mouse=("up", *point), sample=sample, **kwargs)
        return down, up
