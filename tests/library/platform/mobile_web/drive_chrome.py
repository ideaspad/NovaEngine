"""Drive the pinned LBSHIP-05 page on a reserved, physical Android Chrome target.

The caller owns the exact target, raw CDP archive, device reservation and
restoration of device settings. Start the CDP collector before navigating to
the game. The operations here use Chrome's touch input path and WebGL's real
loss extension. Nothing changes the application, viewport or telemetry.
"""

from __future__ import annotations

import base64
import hashlib
import json
import math
import re
from pathlib import Path
import struct
import time
from typing import Callable
from urllib.parse import urlsplit

if __package__:
    from . import cdp_capture as cdp
else:
    import cdp_capture as cdp


class DriveError(RuntimeError):
    """A real page transition did not match the expected b3 contract."""


def _require(condition, message: str) -> None:
    if not condition:
        raise DriveError(message)


def _extent(row: dict) -> tuple:
    return row["width"], row["height"]


def _surface(row: dict) -> tuple:
    return row["device"], row["targetGeneration"], *_extent(row)


def _color(row: dict) -> str:
    rgba = tuple(row[k] for k in ("r", "g", "b", "a"))
    if rgba == (255, 0, 0, 255):
        return "red"
    if rgba == (0, 255, 0, 255):
        return "green"
    raise DriveError(f"Unexpected center swatch {rgba}")


def _geometry_key(data: dict) -> tuple:
    return tuple(data[k] for k in (
        "innerWidth", "innerHeight", "screenWidth", "screenHeight", "angle", "type",
        "dpr", "x", "y", "cssWidth", "cssHeight", "width", "height",
    ))


def _check_url(url: str) -> None:
    parsed = urlsplit(url)
    _require(parsed.scheme == "http" and parsed.hostname in ("127.0.0.1", "localhost")
             and parsed.port and parsed.username is None and parsed.password is None
             and parsed.path == "/index.html" and re.fullmatch(r"[a-f0-9]{32}", parsed.fragment)
             and not parsed.query,
             "Expected a unique, fragment-qualified loopback game URL")


def _active(state: dict) -> bool:
    return state["active"] is True and state["suspended"] is False


def _paused(state: dict) -> bool:
    return state["active"] is False and state["suspended"] is True


def _check_startup(app: dict, startup: dict, binding: dict) -> None:
    # The frozen bootstrap.js uses the same short tags as web/verify.cjs.
    # Application identity is distinct from both SDK and content build IDs.
    _, profile, language = binding["packageKey"].split("/")
    wire_profile, abi = {"development": ("dev", 1), "shipping": ("ship", 3)}[profile]
    _require(app.get("appBuildId") == binding["buildId"], "Application buildId differs from receipt")
    _require(type(app.get("abi")) is int and app["abi"] == abi, "Application ABI differs from profile")
    _require(type(app.get("status")) is int and app["status"] == 0, "Application startup failed")
    _require(startup.get("language") == language, "Startup language differs from package")
    _require(startup.get("profile") == wire_profile, "Startup profile differs from frozen bootstrap")


class _Driver:
    def __init__(self, client, url: str, folder: Path, journal, timeout: float):
        self.client = client
        self.events = client.collector.events
        self.cursor = 0
        self.folder = folder
        self.journal = journal
        self.shots = []
        self.deadline = time.monotonic() + timeout
        self.owner = "window.top === window && location.href === " + json.dumps(url)
        self.touch_id = 0
        self.stage = "start"

    def mark(self, name: str, **facts) -> None:
        self.stage = name
        line = dict(action=name, eventCount=len(self.events), monotonicNs=time.monotonic_ns(), **facts)
        self.journal.write(json.dumps(line, allow_nan=False) + "\n")
        self.journal.flush()

    def remaining(self) -> float:
        seconds = self.deadline - time.monotonic()
        _require(seconds > 0, f"Deadline exceeded at {self.stage}")
        _require(not self.client.collector.errors, f"CDP reported an error at {self.stage}")
        return seconds

    def command(self, method: str, params: dict) -> dict:
        return self.client.send_command(method, params, timeout=min(30, self.remaining()))

    def evaluate(self, expr: str) -> dict:
        # Do not read from an unrelated document if the user navigated away.
        wrapped = f"({self.owner}) ? ({expr.strip().rstrip(';')}) : ({{wrongPage:true}})"
        result = self.client.evaluate_json(wrapped, timeout=min(15, self.remaining()))
        _require(isinstance(result, dict) and not result.get("wrongPage"), "Test page identity changed")
        return result

    def visible(self) -> None:
        result = self.evaluate("({visible:document.hasFocus() && !document.hidden})")
        _require(result.get("visible") is True, "Test page is no longer visible or focused")

    def wait(self, name: str, predicate=lambda event: True) -> dict:
        while True:
            seconds = self.remaining()
            while self.cursor < len(self.events):
                event = self.events[self.cursor]
                self.cursor += 1
                if event["event"] == name and predicate(event):
                    return event
                _require(event["event"] not in {"stopped", "error", "inputCapacity", "stopInputError"},
                         f"Unexpected {event['event']} while waiting for {name}")
            self.client.pump(timeout=min(0.5, seconds))

    def present(self, color: str) -> dict:
        return self.wait("present", lambda e: _color(e) == color and e["outfit"] == e["desired"])

    def point(self, element: str) -> dict:
        # Chrome touch coordinates are CSS pixels. Check the actual hit target.
        point = self.evaluate("""(() => {
            const el = document.getElementById('%s');
            const r = el.getBoundingClientRect();
            const x = Math.floor(r.left + r.width / 2), y = Math.floor(r.top + r.height / 2);
            return {x, y, hit:document.hasFocus() && !document.hidden && !el.disabled &&
                document.elementFromPoint(x, y) === el};
        })()""" % element)
        _require(point.get("hit") is True, f"Touch would not hit #{element}")
        return {"x": point["x"], "y": point["y"]}

    def touch(self, kind: str, point: dict | None = None) -> None:
        points = []
        if point is not None:
            self.touch_id += 1
            points.append(dict(point, id=self.touch_id))
        else:
            self.visible()
        self.cursor = len(self.events)
        self.mark(kind, touchId=self.touch_id, point=point)
        self.command("Input.dispatchTouchEvent", {"type": kind, "touchPoints": points})

    def acknowledge(self, kind: int) -> None:
        edge = self.wait("input")
        _require(edge["kind"] == kind, "Unexpected input kind")
        receipt = self.wait("receipt")
        _require(receipt["serial"] == edge["serial"] and receipt["result"] == 2
                 and receipt["deliveredFrame"] == edge["frame"] + 1 == receipt["frame"],
                 "Missing timely game input receipt")

    def touch_game(self, color: str, *, cancel: bool = False) -> None:
        self.touch("touchStart", self.point("canvas"))
        down = self.wait("pointerdown")
        _require(down["pointerType"] == "touch", "Unexpected input device")
        self.acknowledge(2)
        held = self.present(color)
        _require(held["captured"] == 2, "Touch did not capture the canvas")
        self.touch("touchCancel" if cancel else "touchEnd")
        end = self.wait("pointercancel" if cancel else "pointerup")
        _require(end["pointerId"] == down["pointerId"], "Unexpected pointer identity")
        if cancel:
            state = self.wait("state")
            _require(state["flags"] & 16 and state["generation"] > held["generation"]
                     and state["pressed"] == state["captured"] == 0, "Stale input after touch cancel")
        else:
            _require(end["pointerType"] == "touch", "Unexpected release input device")
            self.acknowledge(3)
        released = self.present(color)
        _require(released["pressed"] == released["captured"] == 0, "Input remained active")

    def last_present(self) -> tuple[int, dict]:
        for index in range(len(self.events) - 1, -1, -1):
            if self.events[index]["event"] == "present":
                return index, self.events[index]
        raise DriveError("No presentation receipt")

    def shot(self, name: str, color: str) -> None:
        # A submission receipt precedes browser compositing. Let new, non-readback
        # animation frames run and keep the original full compositor PNG.
        self.mark(name)
        self.cursor = len(self.events)
        sample = self.wait("sample")
        self.wait("sample", lambda row: row["frame"] > sample["frame"] and not row["readback"])
        self.visible()
        layout_before = self.command("Page.getLayoutMetrics", {})
        geometry = self.evaluate(cdp.ROTATION_POLL_EXPRESSION)
        idx, draw = self.last_present()
        _require(_extent(draw) == _extent(geometry) and _color(draw) == color
                 and draw["nowMs"] <= geometry["nowMs"], f"Unexpected presentation before {name}")
        result = self.command("Page.captureScreenshot", {
            "format": "png", "fromSurface": True, "captureBeyondViewport": False,
        })
        data = base64.b64decode(result["data"], validate=True)
        path = self.folder / (name + ".png")
        with path.open("xb") as f:
            f.write(data)
        _require(len(data) >= 33 and data[:16] == b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR",
                 f"Invalid PNG from compositor at {name}")
        width, height = struct.unpack_from(">II", data, 16)
        after = self.evaluate(cdp.ROTATION_POLL_EXPRESSION)
        layout_after = self.command("Page.getLayoutMetrics", {})
        self.visible()
        _require(_geometry_key(geometry) == _geometry_key(after) and self.last_present()[0] == idx,
                 f"Presentation changed during {name}")
        landscape = geometry["innerWidth"] > geometry["innerHeight"]
        _require(width > 0 and height > 0 and width != height and (width > height) == landscape,
                 f"Screenshot orientation mismatch at {name}")
        row = dict(name=name, file=path.name, sha256=hashlib.sha256(data).hexdigest(),
                   orientation="landscape" if landscape else "portrait", expectedColor=color,
                   viewport={"width": width, "height": height}, geometry=geometry, afterMs=after["nowMs"],
                   afterGeometry=after, layoutBefore=layout_before, layoutAfter=layout_after,
                   presentIndex=idx, frame=draw["frame"], device=draw["device"],
                   targetGeneration=draw["targetGeneration"], revision=draw["revision"])
        self.shots.append(row)
        self.mark("composited", shot=row)

    def turn(self, rotate: Callable[[], None]) -> None:
        self.visible()
        before = self.evaluate(cdp.ROTATION_EXPRESSION)
        _, old = self.last_present()
        _require(_extent(old) == _extent(before), "Before-rotation canvas mismatch")
        self.cursor = len(self.events)
        self.mark("rotate", before=before)
        rotate()
        self.wait("resize")
        self.wait("state", lambda e: e["targetGeneration"] > old["targetGeneration"] and _active(e))
        self.present("red")

        # On Android the system bars and the page can resize independently.
        # Poll without tagging intermediate sizes as the two real observations.
        stable = None
        while True:
            self.visible()
            reading = self.evaluate(cdp.ROTATION_POLL_EXPRESSION)
            index, draw = self.last_present()
            matches = ((reading["angle"] - before["angle"]) % 180 == 90
                       and (reading["innerWidth"] > reading["innerHeight"]) !=
                       (before["innerWidth"] > before["innerHeight"])
                       and _extent(reading) == _extent(draw)
                       and draw["targetGeneration"] > old["targetGeneration"])
            key = (index, _geometry_key(reading))
            if matches and stable is not None and key == stable[0]:
                if reading["nowMs"] >= stable[1] + 150:
                    break
            else:
                stable = (key, reading["nowMs"]) if matches else None
            self.cursor = len(self.events)
            self.wait("sample")
        after = self.evaluate(cdp.ROTATION_EXPRESSION)
        _require(_geometry_key(after) == _geometry_key(reading) and self.last_present()[0] == index,
                 "Rotation changed before final sample")
        self.mark("rotatedSurface", after=after, presentIndex=index)

    def switch_page(self, background: Callable[[], None], foreground: Callable[[], None]) -> None:
        self.visible()
        self.cursor = len(self.events)
        self.mark("background")
        background()
        self.wait("visibilitychange", lambda e: e["hidden"] is True)
        self.wait("state", lambda e: _paused(e) and not e["flags"] & 2)
        self.cursor = len(self.events)
        self.mark("foreground")
        foreground()
        self.wait("visibilitychange", lambda e: e["hidden"] is False)
        self.wait("state", _active)
        self.present("red")
        self.visible()

    def wait_for_loss(self, before: dict) -> None:
        # A RAF sync can observe gl.isContextLost() before Chrome dispatches
        # the trusted DOM event. In that order sync() emits no second state.
        start = self.cursor
        lost = self.wait("webglcontextlost")
        first = next((row for row in self.events[start:self.cursor] if row["event"] == "state"), None)
        state = first if first is not None else self.wait("state")
        interval = self.events[start:self.cursor]
        _require(_paused(state) and state["flags"] & 4 and state["frame"] == lost["frame"]
                 and state["pressed"] == state["captured"] == 0 and _surface(state) == _surface(before)
                 and sum(e["event"] == "state" for e in interval) == 1
                 and sum(e["event"] == "webglcontextlost" for e in interval) == 1
                 and not any(e["event"] in {"present", "resize", "visibilitychange", "webglcontextrestored"}
                             for e in interval), "WebGL loss witnesses disagree on frame or surface")
        self.mark("lossConfirmed", frame=state["frame"], device=state["device"],
                  targetGeneration=state["targetGeneration"], stateFirst=first is not None)

    def recover(self) -> None:
        # Keep the real extension alive in a CDP object handle. getExtension()
        # cannot provide a new one while the original GL context is lost.
        self.visible()
        before = self.last_present()[1]
        response = self.command("Runtime.evaluate", {
            "expression": f"({self.owner}) && document.getElementById('canvas').getContext('webgl2')"
                          ".getExtension('WEBGL_lose_context')",
            "returnByValue": False,
        })
        handle = response.get("result", {}).get("objectId")
        _require(isinstance(handle, str) and handle and not response.get("exceptionDetails"),
                 "Missing WEBGL_lose_context on the pinned page")
        for operation in ("loseContext", "restoreContext"):
            self.visible()
            self.cursor = len(self.events)
            self.mark(operation)
            reply = self.command("Runtime.callFunctionOn", {
                "objectId": handle,
                "functionDeclaration": "function(){ if (!(" + self.owner + ")) return false; "
                                       "this." + operation + "(); return true; }",
                "returnByValue": True,
            })
            _require(reply.get("result", {}).get("value") is True and not reply.get("exceptionDetails"),
                     f"Failed WebGL {operation}")
            if operation == "loseContext":
                self.wait_for_loss(before)
            else:
                self.wait("webglcontextrestored")
                state = self.wait("state", _active)
                draw = self.present("red")
                _require(draw["device"] > before["device"] and _surface(state) == _surface(draw),
                         "Restored canvas did not present on the new device")
        self.command("Runtime.releaseObject", {"objectId": handle})

    def exercise(self, rotate, background, foreground, binding) -> None:
        # The URL is unique to this run. Also guard against a reload at the same
        # URL by pinning the navigation time origin before sending input.
        origin = self.evaluate("({epoch:performance.timeOrigin})").get("epoch")
        _require(type(origin) in (int, float) and math.isfinite(origin) and origin > 0, "Invalid time origin")
        self.owner += " && performance.timeOrigin === " + json.dumps(origin)
        self.mark("navigation", timeOrigin=origin)
        app = self.wait("application")
        startup = self.wait("startup")
        if binding:
            _check_startup(app, startup, binding)
        self.present("red")
        self.visible()
        self.client.observe_environment()
        self.shot("first", "red")
        self.touch_game("green")
        self.shot("touch", "green")
        self.touch_game("red", cancel=True)
        self.shot("cancel", "red")
        self.turn(rotate)
        self.shot("rotated", "red")
        self.switch_page(background, foreground)
        self.shot("resumed", "red")
        self.recover()
        self.shot("restored", "red")
        self.touch_game("green")
        self.shot("recoveredTouch", "green")

        self.touch("touchStart", self.point("quit"))
        self.touch("touchEnd")
        self.wait("quit", lambda e: e["reason"] == "button")
        release = self.wait("release")
        _require(release["runtime"] == release["sourceReferences"] == release["status"] == 0
                 and release["display"] is False and release["state"] is False, "Unclean runtime release")
        stopped = self.wait("stopped")
        _require(stopped["ok"] is True and stopped["status"] == 0, "Unclean application stop")
        self.visible()
        self.client.observe_stopped()
        self.remaining()
        self.mark("stopped", frame=stopped["frame"])


def drive(client: cdp.CdpSessionClient, *, expected_url: str, out: Path, rotate: Callable[[], None],
          background: Callable[[], None], foreground: Callable[[], None], timeout: float = 120.0,
          binding: dict | None = None) -> dict:
    """Run on the one preselected target. The caller archives raw CDP even on failure.

    Callbacks initiate a physical quarter turn, a real page hide, and restoration
    of the same target, respectively. The caller restores system settings in
    its finally block. Results still require independent image and session checks.
    """
    _check_url(expected_url)
    _require(type(timeout) in (int, float) and math.isfinite(timeout) and timeout > 0, "Invalid timeout")
    if binding is not None:
        keys = ("matrixPin", "receiptPin", "buildId")
        _require(isinstance(binding, dict) and set(binding) == {"packageKey", *keys}
                 and isinstance(binding["packageKey"], str)
                 and re.fullmatch(r"web/(development|shipping)/(native|managed)", binding["packageKey"])
                 and all(isinstance(binding[k], str) and re.fullmatch("[0-9a-f]{64}", binding[k]) for k in keys),
                 "Expected package key and three exact SHA-256 digests")
        binding = dict(binding)
    folder = Path(out).resolve() / "drive"
    _require(not folder.is_relative_to(Path(__file__).resolve().parents[4]),
             "Place all evidence outside the source tree")
    folder.mkdir(parents=True, exist_ok=False)
    with (folder / "actions.jsonl").open("x", encoding="utf8") as journal:
        driver = _Driver(client, expected_url, folder, journal, timeout)
        try:
            driver.exercise(rotate, background, foreground, binding)
        except BaseException as exc:
            driver.mark("failed", stage=driver.stage, error=type(exc).__name__)
            raise
    manifest = {"schema": "nova.platform.mobile_web.screenshots.v1", "browserTarget": "android-chrome",
                "requireBothColors": True, "requireBothOrientations": True, "shots": driver.shots,
                **(binding or {})}
    encoded = (json.dumps(manifest, indent=2, allow_nan=False) + "\n").encode("utf8")
    with (folder / "screenshots.json").open("xb") as f:
        f.write(encoded)
    return {"events": len(driver.events), "shots": len(driver.shots), "manifest": "drive/screenshots.json",
            "sha256": hashlib.sha256(encoded).hexdigest(), "actions": "drive/actions.jsonl"}
