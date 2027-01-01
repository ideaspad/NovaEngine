"""Capture a signed preview using messages to this process's own visible child only."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from time import monotonic, perf_counter_ns, sleep


PLAY = Path(__file__).resolve().parents[2]
ROOT = PLAY.parents[1]
DISCOVERY = ("sdkId", "buildId", "contentRevision", "sourceRevision")
CANCEL_MESSAGES = {"focus": 0x0008, "cancel": 0x001F, "capture": 0x0215}
MAX_REPLY = 4 * 1024 * 1024
# Observation limit for a stationary --session frame, not a game performance budget.
RESAMPLE_NS = 100_000_000
MAX_RESAMPLES = 2


def _load(path):
    # Other acceptance suites also expose modules named window or desktop.
    spec = importlib.util.spec_from_file_location("_flow_" + path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


desktop = _load(PLAY / "acceptance/desktop.py")
probe = _load(PLAY / "flow/player/player_probe.py")
require, _ok = desktop._require, desktop._ok


def _utc():
    return datetime.now(timezone.utc).isoformat()


def _pin(path):
    return sha256(path.read_bytes()).hexdigest()


def _save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        stream.write("\n")


def _size(canvas, divisor, phase):
    require(len(canvas) == 2 and all(type(n) is int and 0 < n <= 32767 for n in canvas), "invalid canvas")
    require(type(divisor) is int and divisor > 0 and all(n % divisor == 0 for n in canvas),
            "client must have exact integer dimensions")
    require(len(phase) == 2 and all(type(n) is int and 0 <= n < divisor for n in phase), "invalid phase")
    return tuple(n // divisor for n in canvas)


def projected(rgba, canvas, divisor, phase):
    """Reconstruct the expected top-down P6 for an integer sampled RGBA canvas."""
    width, height = canvas
    x, y = phase
    cw, ch = _size(canvas, divisor, phase)
    require(len(rgba) == 4 * width * height, "wrong RGBA size")
    if divisor > 1:
        row = 4 * width
        rgba = b"".join(rgba[i:i + row] for i in range(y * row, len(rgba), row * divisor))
    rgb = bytearray(cw * ch * 3)
    for i in range(3):
        rgb[i::3] = rgba[4 * x + i::4 * divisor]
    return f"P6\n{cw} {ch}\n255\n".encode("ascii") + rgb


def _validate_edges(edges, expected):
    require(type(edges) is list and len(edges) == len(expected), "unexpected number of input edges")
    for edge, (direction, x, y) in zip(edges, expected, strict=True):
        require(edge["hasPosition"] is True and edge["injected"] is False and
                (edge["kind"], edge["code"], edge["x"], edge["y"]) ==
                (2 if direction == "down" else 3, 1, x, y), "wrong window input")


def _receipt(f, last, dropped):
    device, visible = f["gpu"], f["receipt"]
    ticket = visible["completion"]
    require(type(ticket) is int and ticket > last, "stale presentation")
    for receipt in (device, visible):
        require(receipt["submitted"] == receipt["presented"] == 1 and receipt["device"] > 0 and
                receipt["epoch"] > 0 and receipt["frame"] > 0 and receipt["drawCalls"] > 0 and
                receipt["records"] * 10 == len(f["rows"]) > 0, "incomplete rendering")
    require(device["readback"] == 1 and visible["readback"] == int(not dropped), "wrong readback status")
    require(all(visible[k] == device[k] for k in device if k != "readback"), "unrelated GPU and client")
    return ticket


def _readback(f, out, canvas, divisor, phase):
    filename = f["filename"]
    require(type(filename) is str and filename == Path(filename).name and
            filename.endswith(".rgba") and ":" not in filename, "invalid readback path")
    path = out / filename
    require(path.resolve(strict=True).parent == out, "readback escaped output")
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == f["sha256"], "wrong readback digest")
    return projected(raw, canvas, divisor, phase)


def _measure(f, work, out, canvas, divisor, phase, delivered):
    if not delivered:
        require(f["filename"] is None and f["sha256"] is None, "unexpected readback")
        return
    require(_readback(f, out, canvas, divisor, phase) == (work / f["file"]).read_bytes(),
            f"visible pixels differ from readback at {f['name']}")


class Window(desktop.Window):
    """One S4 preview, a fresh directory, and a single evidence timeline.

    Coordinates passed to frame() are logical pixels. Use snap() explicitly
    if a logical point is not addressable at the chosen sampling phase.
    """

    def __init__(self, app, work, canvas=(960, 540), divisor=1, phase=(0, 0), discovery=None, *,
                 local=None, passive=True, control=False, floating=None, expected_business=None):
        app = Path(app).resolve(strict=True)
        if app.is_dir():
            entries = list(app.glob("*.exe"))
            require(len(entries) == 1, "expected one installed apphost")
            app = entries[0].resolve(strict=True)
        self.exe, self.app = app, app.parent
        self.expected_business = expected_business
        require(app.is_file() and app.suffix.lower() == ".exe", "expected an installed apphost")
        require(json.loads((self.app / "application.json").read_bytes())["profile"] == "preview",
                "only a preview can open a development session")
        if expected_business is not None:
            probe.business_identity(self.app, expected_business)
        self.work = Path(work).resolve()
        self.out = self.work / "output"
        self.local = Path(local).resolve() if local is not None else self.work / "local"
        for folder in (self.work, self.local):
            require(not folder.is_relative_to(ROOT) and not folder.is_relative_to(self.app),
                    "use separate external capture and user directories")
        require(not self.local.is_relative_to(self.out) and not self.out.is_relative_to(self.local),
                "capture output and user data must be disjoint")
        self.canvas, self.divisor, self.phase = tuple(canvas), divisor, tuple(phase)
        self.size = _size(self.canvas, divisor, self.phase)
        require(type(passive) is bool and type(control) is bool, "expected explicit booleans")
        self.passive, self.control = passive, control
        if floating is None:
            floating = passive and os.environ.get("NOVA_CAPTURE_FLOATING") == "1"
        require(type(floating) is bool and (not floating or passive), "floating requires a passive window")
        self.floating = floating
        self.discovery = None if discovery is None else {k: discovery[k] for k in DISCOVERY}
        self._child = self._stderr = self._reader = None
        self.hwnd = self.pid = self.returncode = None
        self._cancel = self._held = False
        self.seq = self.last = self.clock = 0
        self._names = set()
        self._supplements = {}
        self.start = {}
        self.trace = self._trace = dict(exe=str(self.exe), app=str(self.app), local=str(self.local),
                                        output="output", canvas=self.canvas, size=self.size, steps=[],
                                        frames=[], queries=[], clock="perf_counter_ns", closed=False)

    def _reply(self, *, allow_denial=False):
        future = self._reader.submit(self._child.stdout.readline, MAX_REPLY + 1)
        try:
            line = future.result(timeout=60)
        except TimeoutError:
            self._child.kill()
            raise TimeoutError("host reply timed out") from None
        with (self.work / "replies.jsonl").open("ab") as log:
            log.write(line)
        require(line.endswith(b"\n") and len(line) <= MAX_REPLY, "missing or excessive host reply")
        data = json.loads(line)
        require(type(data) is dict and (data.get("ok") is True or allow_denial and data.get("ok") is False),
                f"host error {str(data)[:500]}")
        return data

    def _write(self, message):
        line = message if isinstance(message, bytes) else json.dumps(message, allow_nan=False).encode() + b"\n"
        with (self.work / "commands.txt").open("ab") as log:
            log.write(line)
        self._child.stdin.write(line)
        self._child.stdin.flush()

    def _focused(self):
        if not self.passive:
            return super()._focused()
        self._alive()
        api = self._api
        require(self._idle is not None and self._idle == api.input_stamp(), "desktop input changed")
        require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd) and not api.iconic(self.hwnd)
                and api.foreground() != self.hwnd, "passive window changed")

    def _visible(self):
        self._ready()
        self._api.unobscured(self.hwnd, self._origin, self.size)

    def _place(self, before):
        api = self._api
        setup = self.start
        setup.update(foregroundSeen=False, activations=[])
        if not self.passive:
            started = monotonic()
            while api.foreground() != self.hwnd:
                self._alive()
                elapsed = monotonic() - started
                if elapsed > .35 and not setup["activations"] and "inhibit" not in setup:
                    self._request_foreground("startup", before, setup)
                require(elapsed < 4, "foreground unavailable")
                sleep(.03)
            setup["foregroundSeen"] = True
        self._focused()
        initial, actual = api.geometry(self.hwnd)
        require(actual == self.size, "unexpected client size")
        area = w.RECT()
        _ok(api.area(0x30, 0, c.byref(area), 0))
        require(self.size[0] <= area.right - area.left and self.size[1] <= area.bottom - area.top,
                "client exceeds work area")
        floating = self.floating
        if not floating:
            try:
                self._origin = api.placement(self.hwnd, area, self.size)
            except ValueError as error:
                if not self.passive or "no unobscured placement" not in str(error):
                    raise
                floating = True
        if floating:
            # As in S3, the normal window band may be entirely covered. Never
            # cover another floating tool, request focus or move a user's HWND.
            style = desktop._bind(c.WinDLL("user32", use_last_error=True), "GetWindowLongW",
                                  w.LONG, w.HWND, c.c_int)
            first, seen = self.hwnd, {self.hwnd}
            while above := api.relative(first, 3):
                if style(above, -20) & 8:
                    break
                require(above not in seen, "unstable window order")
                seen.add(above)
                first = above
            self._origin = api.placement(first, area, self.size)
        if self._origin != initial or floating:
            self._focused()
            _ok(api.move(self.hwnd, -1 if floating else None, *self._origin, 0, 0, 0x0211 if floating else 0x0015))
            require(api.flush() == 0, "DwmFlush failed")
        self._visible()
        setup.update(origin=self._origin, floating=floating, requestedFloating=self.floating,
                     dpi=_ok(api.dpi(self.hwnd)))

    def _launch(self, before):
        env = desktop._environment(self.work / "cwd")
        env["LOCALAPPDATA"] = str(self.local)
        self._stderr = (self.work / "window.log").open("xb")
        self._reader = ThreadPoolExecutor(max_workers=1)
        self.trace.update(startedUtc=_utc(), launchNs=perf_counter_ns(), exePin=_pin(self.exe))
        self._child = subprocess.Popen(
            [self.exe, "--session", self.work / "input.json"], cwd=self.work / "cwd",
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self._stderr, env=env,
            creationflags=subprocess.CREATE_NO_WINDOW)
        self.pid = self.trace["pid"] = self._child.pid
        self.start = self.trace["start"] = self._reply()
        self.hwnd = self.start["hwnd"]
        require(self.start["pid"] == self.pid and self._api.owned(self.hwnd, self.pid), "wrong child")
        require(self.start["passive"] is self.passive and
                (self.start["width"], self.start["height"]) == self.size and
                (self.start["logicalWidth"], self.start["logicalHeight"]) == self.canvas and
                (self.start["phaseX"], self.start["phaseY"]) == self.phase and
                self.start["divisor"] == self.divisor, "unexpected presentation transform")
        require(Path(self.start["saveRoot"]).resolve() == self.local / "Nova" / self.exe.stem.lower() / "preview",
                "wrong user data location")
        self._check_business()
        if self.discovery is not None:
            actual = self.start["discovery"]
            require(actual == self.discovery, "changed version")
        self._place(before)

    def _check_business(self):
        manifest, expected = probe.business_identity(self.app, self.expected_business)
        host, identity = self.start["host"], self.start["identity"]
        require(host["sha256"] == _pin(self.app / "Nova.Desktop.dll")
                and host["baselineSha256"] == manifest["baselineSha256"]
                and self.start["application"] == manifest["baseline"]["application"]
                and self.start["profile"] == manifest["baseline"]["profile"] == "preview"
                and (self.start["version"], host["moduleSha256"], host["manifestSha256"]) == expected,
                "loaded host or business differs from expectation")
        require(identity["session"] == self.start["session"] and self.start["session"]
                and identity["runtimeId"] == self.pid and identity["buildId"] == expected[2],
                "unexpected business session")

    def __enter__(self):
        require(self._child is None, "use a new Window for each launch")
        self.work.mkdir(parents=True, exist_ok=True)
        require(not any(self.work.iterdir()), "capture directory must be empty")
        self.out.mkdir()
        self.local.mkdir(parents=True, exist_ok=True)
        (self.work / "cwd").mkdir()
        config = dict(width=self.canvas[0], height=self.canvas[1], divisor=self.divisor,
                      phaseX=self.phase[0], phaseY=self.phase[1], passive=self.passive,
                      control=self.control, out=str(self.out))
        if self.discovery is not None:
            config["discovery"] = self.discovery
        _save(self.work / "input.json", config)
        self._api = desktop._Desktop()
        self._old_dpi = _ok(self._api.awareness(-4))
        try:
            self._idle = self._api.input_stamp()
            self._launch((self._api.foreground(), self._idle))
            return self
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise

    def snap(self, x, y):
        def nearest(value, phase, extent):
            pixel = int((value - phase + self.divisor // 2) // self.divisor)
            return min(extent - 1, max(0, pixel)) * self.divisor + phase
        return tuple(nearest(*p) for p in zip((x, y), self.phase, self.size, strict=True))

    def cancel(self, reason="cancel"):
        """Target a cancellation message. This makes no claim of a physical focus switch."""
        require(self.seq and reason in CANCEL_MESSAGES, "expected a displayed frame and a cancellation reason")
        self._visible()
        with self._step(reason, message=CANCEL_MESSAGES[reason]):
            self._send(CANCEL_MESSAGES[reason], 0, 0)
        self._cancel, self._held = True, False

    def _pointer(self, mouse):
        if mouse is None:
            return None, []
        kind, x, y = mouse
        require(self.seq and type(x) is int and type(y) is int and (x, y) == self.snap(x, y),
                "pointer requires a reachable pixel in a displayed frame")
        require(kind in (("up",) if self._held else ("down", "click", "late")), "invalid pointer sequence")
        cx, cy = x // self.divisor, y // self.divisor
        expected = []
        for event in ("down", "up") if kind == "click" else (kind,):
            down = event == "down"
            with self._step(event, x=x, y=y, clientX=cx, clientY=cy):
                self._send(0x201 if down else 0x202, int(down), cx | (cy << 16))
            if kind != "late":
                expected.append((event, x, y))
            self._held = down
        return (kind, cx, cy), expected

    def _capture_frame(self, f):
        """The preview host waits for the next command. Never tick it to refresh the desktop."""
        name = f["name"]
        require(re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*", name), "invalid capture name")
        path = self.work / (name + ".ppm")
        reserved = os.path.isreserved(path.name) if hasattr(os.path, "isreserved") else path.is_reserved()
        require(not reserved, "reserved capture name")
        with self._step("capture", file=path.name) as step:
            samples = []
            complete = False
            phases = step["sampleTiming"] = []
            read = step["readbackTiming"] = {}

            def target_pixels():
                read["startNs"] = perf_counter_ns()
                try:
                    return _readback(f, self.out, self.canvas, self.divisor, self.phase)
                finally:
                    read["endNs"] = perf_counter_ns()

            # _reply has joined the stdout reader. Only the file and projection
            # run there. All visibility guards and GDI calls stay on this thread.
            pending = self._reader.submit(target_pixels) if self._reader is not None else None
            try:
                for attempt in range(MAX_RESAMPLES + 1):
                    phase = dict(startNs=perf_counter_ns())
                    phases.append(phase)
                    self._visible()
                    phase["flushStartNs"] = perf_counter_ns()
                    require(self._api.flush() == 0, "DwmFlush failed")
                    phase["flushEndNs"] = perf_counter_ns()
                    self._visible()
                    phase["pixelsStartNs"] = perf_counter_ns()
                    stamp, bgra = self._api.pixels(self._origin, self.size)
                    phase["observedNs"] = stamp
                    phase["pixelsEndNs"] = perf_counter_ns()
                    self._visible()
                    phase["ppmStartNs"] = perf_counter_ns()
                    data = desktop._ppm(self.size, bgra)
                    phase["ppmEndNs"] = perf_counter_ns()
                    samples.append((stamp, data))
                    if attempt == 0:
                        deadline = stamp + RESAMPLE_NS
                        target = pending.result() if pending is not None else target_pixels()
                    else:
                        require(stamp > samples[-2][0], "non-monotonic desktop observation")
                    phase["compareStartNs"] = perf_counter_ns()
                    matches = data == target
                    phase["compareEndNs"] = perf_counter_ns()
                    if matches or perf_counter_ns() >= deadline:
                        break
                complete = True
                require(stamp <= deadline, f"late desktop sample at {name}")
                require(data == target, f"visible pixels differ from readback at {name}")
            finally:
                if pending is not None and not pending.done():
                    # Even a failed visibility guard must not leave work in flight.
                    pending.exception()
                # Keep rejected samples even on failure. Delay disk writes until sampling ends.
                for index, (at, image) in enumerate(samples):
                    final = complete and index == len(samples) - 1
                    dest = path if final else self.work / f".prior-{self.seq}-{index}.ppm"
                    phases[index]["writeStartNs"] = perf_counter_ns()
                    with dest.open("xb") as stream:
                        stream.write(image)
                    phases[index]["writeEndNs"] = perf_counter_ns()
                    record = dict(file=dest.name, observedNs=at, sha256=sha256(image).hexdigest())
                    if final:
                        step.update(record)
                        f.update(file=dest.name, screen=record["sha256"])
                    else:
                        step.setdefault("priorSamples", []).append(record)

    def frame(self, name, elapsed=0, *, mouse=None, sample=False, f5=False, drop_readback=False, disconnect=False):
        require(type(name) is str and name and name.casefold() not in self._names, "invalid or duplicate frame name")
        require(type(elapsed) is int and 0 <= elapsed <= 500_000_000, "invalid interval")
        require(all(type(x) is bool for x in (sample, f5, drop_readback, disconnect)), "expected bool options")
        self._names.add(name.casefold())
        self._visible()
        if f5:
            require(self.seq, "F5 requires a displayed frame")
            with self._step("F5"):
                self._send(0x0100, 0x74, 1)
                self._send(0x0101, 0x74, 0xc0000001)
        physical, expected = self._pointer(mouse)
        self.seq += 1
        self._write(dict(op="step", number=self.seq, elapsed=elapsed, sample=sample,
                         dropReadback=drop_readback, disconnect=disconnect))
        f = self._reply()
        f.update(name=name, mouse=mouse, clientMouse=physical, observed=perf_counter_ns(), utc=_utc())
        self.trace["frames"].append(f)
        self._visible()
        _validate_edges(f["edges"], expected)
        require(f["held"] is self._held, "capture state differs from directed input")
        dt = 0 if self.seq == 1 or self._cancel else elapsed
        require(f["number"] == f["frame"] == self.seq and f["requestedElapsed"] == elapsed and
                f["elapsed"] == dt and f["clock"] == self.clock + dt, "unexpected progression")
        require(f["sample"] is sample and f["disconnect"] is disconnect and
                f["dropReadback"] is drop_readback, "unexpected observation mode")
        if self._cancel:
            require(f["cancelCount"] > self.trace["frames"][-2]["cancelCount"], "missing input cancellation")
        self._cancel = False
        self.clock = f["clock"]
        self.last = _receipt(f, self.last, drop_readback)
        delivered = sample and not drop_readback and not disconnect
        if delivered:
            self._capture_frame(f)
        elif sample:
            # Keep the external view even when the protocol loses the readback.
            screen = self.capture(name)
            f.update(file=screen.name, screen=_pin(screen))
        _measure(f, self.work, self.out, self.canvas, self.divisor, self.phase, delivered)
        if self.seq == 1:
            self._probe()
        return deepcopy(f)

    def _probe(self):
        self.trace.update(probe=probe.observe(self._child, self.exe, profile="preview"))
        self.trace.update(probe.health(self._child, Path(self.start["saveRoot"]), self.work,
                                       expected_business=self.expected_business))
        health = self.trace["health"]
        require(health["submission"] == self.last, "health receipt is not from first presentation")
        require(all(health[k] == self.start[k] for k in ("version", "recovery", "application", "profile", "pid"))
                and all(health[k] == self.start["host"][k] for k in
                        ("moduleSha256", "manifestSha256", "baselineSha256")),
                "health receipt does not match the launched session")

    def tap(self, name, point, *, sample=True, **kwargs):
        down = self.frame(name + "-down", mouse=("down", *point))
        up = self.frame(name, mouse=("up", *point), sample=sample, **kwargs)
        return down, up

    def _history(self, op, seq, session):
        require(self.seq and type(seq) is int and seq > 0, "expected a frame and a positive command sequence")
        self._visible()
        current = self.trace["frames"][-1]
        target = current["session"] if session is None else session
        last = next((f for f in reversed(self.trace["frames"]) if f["session"] == target), None)
        require(last is not None, "unknown session for this window")
        self._write(dict(op=op, seq=seq, session=target))
        response = self._reply(allow_denial=True)
        self._visible()
        entry = dict(response, op=op, seq=seq, requestedSession=target,
                     after=self.seq, observed=perf_counter_ns(), utc=_utc())
        self.trace["queries"].append(entry)
        if not response["ok"]:
            require(target != current["session"] and response["reason"] == "session_mismatch" and
                    response["session"] == current["session"] and response["latestSeq"] == current["latestSeq"]
                    and response["reply"] is None, "unexpected session refusal")
            return deepcopy(entry)
        require("reply" in response and response["latestSeq"] == last["latestSeq"],
                "history query advanced the command sequence")
        reply = response["reply"]
        require(reply["op"] == op and reply["seq"] == seq and response["session"] == reply["session"] == target
                and (op == "query" or current["session"] == target), "wrong history entry")
        if reply.get("capture") is not None:
            self._supplement(entry)
        return deepcopy(entry)

    def _supplement(self, entry):
        # A repeated capture/query returns the original pair of receipts. Only
        # a fresh redraw is allowed to provide a new client image and ticket.
        original, image = entry["reply"]["receipt"], entry["reply"]["capture"]
        key = entry["session"], entry["seq"]
        pair = original, image
        if key in self._supplements:
            require(self._supplements[key] == pair, "supplement changed on retry")
            return
        require(self.control and entry["op"] == "capture" and original["readback"] == "failed" and
                image["readback"] == "available" and image["redrawn"] is True and
                original["frame"] == image["frame"] == self.seq and
                original["submission"] == image["submission"] == self.last < image["present"],
                "unauthorized, stale or unmatched supplemental capture")
        session = self.out / entry["session"]
        require(session.resolve(strict=True).parent == self.out, "unexpected frame directory")
        path = self.capture(f"recovered-{self.seq}")
        entry.update(file=path.name, screen=_pin(path))
        f = dict(name=path.stem, file=path.name, filename=image["file"], sha256=image["sha256"])
        _measure(f, self.work, session, self.canvas, self.divisor, self.phase, True)
        current = self.trace["frames"][-1]
        require(current.get("screen", entry["screen"]) == entry["screen"], "recovery changed client pixels")
        self._supplements[key] = pair
        self.last = image["present"]

    def query(self, seq, *, session=None):
        return self._history("query", seq, session)

    def supplement(self, seq, *, session=None):
        return self._history("capture", seq, session)

    def _shutdown(self):
        child = self._child
        if child is None:
            return
        try:
            if child.poll() is None:
                if "probe" in self.trace:
                    # Effects may be loaded lazily after the first decision.
                    self.trace["probeEnd"] = probe.observe(child, self.exe, profile="preview")
                self._write(b"stop\n")
                child.stdin.close()
                self.trace["exit"] = self._reply()
            self.returncode = child.wait(timeout=12)
            extra = child.stdout.read(MAX_REPLY + 1)
            if extra:
                (self.work / "unexpected.log").write_bytes(extra)
            last = self.trace.get("exit", {})
            require(not extra and self.returncode == 0 and last.get("closed") is True and
                    last["frames"] == len(self.trace["frames"]), "incomplete or unexpected shutdown")
            self.trace["closed"] = True
        finally:
            if child.poll() is None:
                self.trace["forcedStop"] = True
                child.kill()
                child.wait(timeout=8)
            self.returncode = child.returncode
            child.stdin.close()
            child.stdout.close()

    def __exit__(self, kind, error, traceback):
        if error is not None:
            self.trace["error"] = str(error)
        try:
            self._shutdown()
        except BaseException as exc:
            self.trace["closeError"] = str(exc)
            if error is None:
                raise
            error.add_note(f"session close: {exc}")
        finally:
            if self._reader:
                self._reader.shutdown(wait=True)
            if self._stderr:
                self._stderr.close()
            _ok(self._api.awareness(self._old_dpi))
            self.trace.update(returncode=self.returncode, endedUtc=_utc(), endNs=perf_counter_ns())
            self.trace["logs"] = {p.name: _pin(p) for p in self.work.iterdir() if p.is_file()}
            _save(self.work / "capture.json", self.trace)
