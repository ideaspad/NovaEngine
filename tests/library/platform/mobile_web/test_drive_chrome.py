"""Offline transition tests only. These fixtures cannot produce device evidence."""

from __future__ import annotations

import base64
import hashlib
import json
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
import zlib

if __package__:
    from . import check_screenshots
    from . import drive_chrome as driver
else:
    import check_screenshots
    import drive_chrome as driver


URL = "http://127.0.0.1:21983/index.html#" + "a9" * 16
BINDING = dict(packageKey="web/development/native", matrixPin="b" * 64,
               receiptPin="c" * 64, buildId="a" * 64)


def _png(geometry, color):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    width, height = geometry["innerWidth"], geometry["innerHeight"]
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    # Same centered half-height swatch as templates/library/shared/frame.cpp.
    side = round(min(geometry["width"], geometry["height"]) / 2)
    x = round(geometry["x"] + (geometry["width"] - side) / 2)
    y = round(geometry["y"] + (geometry["height"] - side) / 2)
    black = b"\x00\x00\x00\xff"
    clear = b"\x00" + black * width
    filled = b"\x00" + black * x + bytes(color) * side + black * (width - x - side)
    rows = clear * y + filled * side + clear * (height - y - side)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


class _Offline:
    """Minimal in-memory model for interleaved responses, late events and failure paths."""

    def __init__(self, fault=None):
        self.collector = SimpleNamespace(events=[], errors=[])
        self.fault = fault
        self.frame = self.time = self.edges = self.pumps = 0
        self.input_generation = self.device = self.target = 1
        self.turns = self.slot = self.captured = 0
        self.active = self.visible = True
        self.touch = None
        self.calls = []
        self.rotation_tags = []
        self.emit("application", appBuildId="a" * 64, abi=1, status=0)
        self.emit("startup", profile="dev", language="native")
        self.draw()

    def emit(self, event, **fields):
        self.time += 1
        self.collector.events.append(dict(event=event, nowMs=self.time, frame=self.frame, **fields))

    def geometry(self):
        # Frozen b3: the canvas fits min(100vw, (100dvh - 64px) * 16/9, 640px).
        w, h = (320, 172) if self.turns else (176, 320)
        cw, ch = (192, 108) if self.turns else (176, 99)
        return dict(nowMs=self.time, x=(w - cw) / 2, y=(h - ch - 52) / 2, width=cw, height=ch,
                    innerWidth=w, innerHeight=h, screenWidth=w, screenHeight=176 if self.turns else h,
                    cssWidth=cw, cssHeight=ch, dpr=1, angle=90 if self.turns else 0,
                    type=("landscape" if self.turns else "portrait") + "-primary")

    def surface(self):
        g = self.geometry()
        return dict(width=g["width"], height=g["height"], targetGeneration=self.target,
                    device=self.device, pressed=0, captured=self.captured, generation=self.input_generation)

    def draw(self):
        self.frame += 1
        self.pixel = (0, 255, 0, 255) if self.slot else (255, 0, 0, 255)
        self.emit("present", **dict(zip("rgba", self.pixel)), outfit=self.slot, desired=self.slot,
                  revision=str(self.slot) * 64, **self.surface())

    def state(self, flags):
        self.active = (flags & 15) == 11
        self.emit("state", flags=flags, active=self.active, suspended=not self.active,
                  focused=bool(flags & 1), **self.surface())

    def rotate(self):
        self.calls.append("rotate")
        self.turns += 1
        self.target += self.fault != "no_generation"
        self.emit("resize", width=192, height=108)
        self.state(11)
        self.draw()

    def background(self):
        self.calls.append("hide")
        self.visible = False
        self.emit("visibilitychange", hidden=True)
        self.state(8)

    def foreground(self):
        self.calls.append("show")
        self.visible = True
        self.emit("visibilitychange", hidden=False)
        self.state(10)  # The page can regain visibility before receiving focus.
        self.emit("focus")
        self.state(11)
        self.draw()

    def observe_environment(self):
        self.calls.append("observe")

    def observe_stopped(self):
        self.calls.append("final")

    def pump(self, *, timeout):
        self.pumps += 1
        if self.pumps > 100:
            raise driver.DriveError("Offline events exhausted")
        if self.active:
            self.frame += 1
            self.emit("sample", readback=False)

    def evaluate_json(self, expression, *, timeout):
        if URL not in expression or "window.top" not in expression:
            raise AssertionError("Unscoped expression")
        if "epoch:performance.timeOrigin" in expression:
            return {"epoch": 123}
        if "performance.timeOrigin === 123" not in expression:
            raise AssertionError("Missing navigation guard")
        if self.fault == "replaced" and self.touch:
            return {"wrongPage": True}
        if "visible:document.hasFocus" in expression:
            return {"visible": self.visible}
        if "document.elementFromPoint" in expression:
            self.element = "quit" if "getElementById('quit')" in expression else "canvas"
            return {"hit": self.fault != "obscured", "x": 90, "y": 80}
        if "screen.orientation" in expression:
            self.time += 100
            result = self.geometry()
            if "__novaRotation" in expression:
                result["__novaRotation"] = True
                self.rotation_tags.append(result)
            return result
        raise AssertionError(expression)

    def edge(self, kind):
        self.edges += 1
        self.emit("input", kind=kind, serial=self.edges)
        self.frame += 1
        self.emit("receipt", result=0 if self.fault == "bad_receipt" else 2,
                  serial=self.edges, deliveredFrame=self.frame)
        self.draw()

    def dispatch(self, params):
        name = params["type"]
        self.calls.append(name)
        if name == "touchStart":
            self.touch, = params["touchPoints"]
            if self.element == "canvas":
                self.emit("pointerdown", pointerId=self.touch["id"], pointerType="touch")
                self.slot ^= 1
                self.captured = 2
                self.edge(2)
            return
        if params["touchPoints"] or not self.touch:
            raise AssertionError("Invalid touch end")
        pointer, self.touch = self.touch, None
        self.captured = 0
        if self.element == "quit":
            self.emit("quit", reason="button")
            self.emit("release", runtime=0, state=False, display=False, status=0,
                      sourceReferences=1 if self.fault == "leak" else 0)
            self.emit("stopped", ok=True, status=0)
        elif name == "touchCancel":
            self.emit("pointercancel", pointerId=pointer["id"])
            self.input_generation += self.fault != "stale"
            self.state(27)
            self.draw()
        else:
            self.emit("pointerup", pointerType="touch", pointerId=pointer["id"])
            self.edge(3)

    def send_command(self, method, params, *, timeout):
        if method == "Input.dispatchTouchEvent":
            self.dispatch(params)
            return {}
        if method == "Page.getLayoutMetrics":
            g = self.geometry()
            viewport = dict(pageX=0, pageY=0, clientWidth=g["innerWidth"], clientHeight=g["innerHeight"])
            return {"cssLayoutViewport": viewport,
                    "cssVisualViewport": dict(viewport, scale=1, offsetX=0, offsetY=0)}
        if method == "Page.captureScreenshot":
            if params != {"format": "png", "fromSurface": True, "captureBeyondViewport": False}:
                raise AssertionError(params)
            g = self.geometry()
            data = _png(g, self.pixel)
            if self.fault == "damaged":
                data = data[:12]
            return {"data": base64.b64encode(data).decode("ascii")}
        if method == "Runtime.evaluate":
            if "WEBGL_lose_context" not in params["expression"] or URL not in params["expression"]:
                raise AssertionError(params)
            return {"result": {} if self.fault == "missing_loss" else {"objectId": "loss"}}
        if method == "Runtime.releaseObject":
            return {}
        if method == "Runtime.callFunctionOn":
            fn = params["functionDeclaration"]
            if URL not in fn or params["objectId"] != "loss":
                raise AssertionError(params)
            if "this.loseContext" in fn:
                self.calls.append("lose")
                if self.fault == "raf_first":
                    self.state(15)
                    self.emit("webglcontextlost")
                else:
                    self.emit("webglcontextlost")
                    self.state(15)
            elif "this.restoreContext" in fn:
                self.calls.append("restore")
                self.device += self.fault != "same_device"
                self.emit("webglcontextrestored")
                self.state(11)
                self.draw()
            else:
                raise AssertionError(fn)
            return {"result": {"value": True}}
        raise AssertionError(method)


class DriveChromeTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)

    def execute(self, client, url=URL, binding=BINDING):
        return driver.drive(client, expected_url=url, out=self.folder, rotate=client.rotate,
                            background=client.background, foreground=client.foreground, binding=binding)

    def test_full_sequence(self):
        client = _Offline()
        result = self.execute(client)
        self.assertEqual([0, 90], [t["angle"] for t in client.rotation_tags])
        self.assertEqual(client.calls, ["observe", "touchStart", "touchEnd", "touchStart", "touchCancel",
                                        "rotate", "hide", "show", "lose", "restore", "touchStart", "touchEnd",
                                        "touchStart", "touchEnd", "final"])
        manifest = self.folder / result["manifest"]
        self.assertEqual(hashlib.sha256(manifest.read_bytes()).hexdigest(), result["sha256"])
        parsed = json.loads(manifest.read_bytes())
        self.assertEqual({k: parsed[k] for k in BINDING}, BINDING)
        shots = parsed["shots"]
        self.assertEqual(7, result["shots"])
        self.assertEqual([s["name"] for s in shots],
                         ["first", "touch", "cancel", "rotated", "resumed", "restored", "recoveredTouch"])
        self.assertEqual([s["expectedColor"] for s in shots], ["red", "green", "red", "red", "red", "red", "green"])
        self.assertEqual([s["orientation"] for s in shots], ["portrait"] * 3 + ["landscape"] * 4)
        for shot in shots:
            png = (manifest.parent / shot["file"]).read_bytes()
            self.assertEqual(hashlib.sha256(png).hexdigest(), shot["sha256"])
            event = client.collector.events[shot["presentIndex"]]
            self.assertEqual("present", event["event"])
            for key in ("frame", "device", "targetGeneration", "revision"):
                self.assertEqual(event[key], shot[key])
            self.assertLessEqual(event["nowMs"], shot["geometry"]["nowMs"])
            self.assertLessEqual(shot["geometry"]["nowMs"], shot["afterMs"])
            self.assertEqual(shot["afterGeometry"]["nowMs"], shot["afterMs"])
            self.assertEqual(shot["layoutBefore"], shot["layoutAfter"])
        actions = (self.folder / result["actions"]).read_text("utf8")
        self.assertNotIn(URL, actions)
        self.assertEqual("stopped", json.loads(actions.splitlines()[-1])["action"])
        # Exercise the actual PNG and presentation binding reader in a temporary
        # directory. The offline fixture has no device or HTTP evidence.
        fixture = self.folder / "offline-fixture.json"
        data = json.dumps({"offlineOnly": True, "schema": "nova.platform.mobile_web.session.v1",
                           "browserTarget": "android-chrome", "events": client.collector.events,
                           **BINDING}).encode()
        fixture.write_bytes(data)
        check_screenshots.verify_screenshot_manifest(
            manifest, result["sha256"], session_path=fixture, session_pin=hashlib.sha256(data).hexdigest())

    def test_preexisting_run_preserved(self):
        (self.folder / "drive").mkdir()
        client = _Offline()
        with self.assertRaises(FileExistsError):
            self.execute(client)
        self.assertEqual([], client.calls)

    def test_raf_notices_loss_before_dom_event(self):
        client = _Offline("raf_first")
        result = self.execute(client)
        log = (self.folder / result["actions"]).read_text("utf8")
        evidence, = [item for item in map(json.loads, log.splitlines()) if item["action"] == "lossConfirmed"]
        self.assertIs(evidence["stateFirst"], True)
        self.assertEqual(7, result["shots"])
        self.assertEqual(["touchStart", "touchEnd", "touchStart", "touchEnd", "final"], client.calls[-5:])

    def test_loss_messages_must_belong_to_this_call_and_this_surface(self):
        import io
        client = _Offline()
        before = client.collector.events[-1]
        state = dict(event="state", frame=22, flags=15, active=False, suspended=True, **client.surface())
        lost = dict(event="webglcontextlost", frame=22)
        for first, second in ((state, lost), (lost, state)):
            for change in (dict(frame=23), dict(device=2), dict(targetGeneration=2), dict(flags=8),
                           dict(width=200), dict(captured=2), dict(pressed=1), dict(active=True)):
                client.collector.events = [dict(first, **change), second] if first is state else [
                    first, dict(second, **change)]
                probe = driver._Driver(client, URL, self.folder, io.StringIO(), timeout=1)
                with self.subTest(order=first["event"], change=change), self.assertRaisesRegex(
                        driver.DriveError, "loss witnesses"):
                    probe.wait_for_loss(before)
            for event in ("present", "resize", "webglcontextrestored", "visibilitychange"):
                client.collector.events = [first, dict(event=event), second]
                probe = driver._Driver(client, URL, self.folder, io.StringIO(), timeout=1)
                with self.subTest(order=first["event"], event=event), self.assertRaisesRegex(
                        driver.DriveError, "loss witnesses"):
                    probe.wait_for_loss(before)
        client.collector.events = [state, lost]
        client.pumps = 100
        probe = driver._Driver(client, URL, self.folder, io.StringIO(), timeout=1)
        probe.cursor = 1
        with self.assertRaisesRegex(driver.DriveError, "exhausted"):
            probe.wait_for_loss(before)

    def test_wrong_url_no_command(self):
        for value in ("http://localhost:42/index.html", URL.replace("127.0.0.1", "example.org"),
                      URL.replace("127.0.0.1", "user@localhost"), URL.replace("index.html", "other.html")):
            with self.subTest(value=value), self.assertRaises(driver.DriveError):
                self.execute(_Offline(), value)
        self.assertFalse((self.folder / "drive").exists())

    def test_failures_recorded(self):
        base = self.folder
        for fault, expected in (
            ("bad_receipt", "timely game input"), ("same_device", "new device"),
            ("stale", "Stale input"), ("missing_loss", "WEBGL_lose_context"),
            ("no_generation", "exhausted"), ("replaced", "identity changed"),
            ("obscured", "hit #canvas"), ("damaged", "Invalid PNG"), ("leak", "Unclean runtime")
        ):
            client = _Offline(fault)
            self.folder = base / fault
            with self.subTest(fault=fault), self.assertRaisesRegex(driver.DriveError, expected):
                self.execute(client)
            log = (self.folder / "drive/actions.jsonl").read_text("utf8")
            self.assertEqual("failed", json.loads(log.splitlines()[-1])["action"])
            self.assertFalse((self.folder / "drive/screenshots.json").exists())
            if fault == "replaced":
                self.assertEqual(["observe", "touchStart"], client.calls)

    def test_package_mismatch_before_interaction(self):
        base = self.folder
        for key, replacement in (("buildId", "f" * 64), ("packageKey", "web/shipping/native"),
                                 ("matrixPin", "c"), ("receiptPin", "g" * 64)):
            client = _Offline()
            self.folder = base / key
            with self.subTest(key=key), self.assertRaises(driver.DriveError):
                self.execute(client, binding={**BINDING, key: replacement})
            self.assertEqual([], client.calls)

    def test_frozen_bootstrap_identity_all_profiles_and_languages(self):
        for profile, tag, abi in (("development", "dev", 1), ("shipping", "ship", 3)):
            for language in ("native", "managed"):
                binding = dict(BINDING, packageKey=f"web/{profile}/{language}")
                app = dict(appBuildId=binding["buildId"], abi=abi, status=0)
                startup = dict(language=language, profile=tag)
                driver._check_startup(app, startup, binding)
                for invalid in (dict(appBuildId="e" * 64), dict(abi=True), dict(abi=4 - abi),
                                dict(status=False), dict(status=1)):
                    with self.subTest(binding=binding, invalid=invalid), self.assertRaises(driver.DriveError):
                        driver._check_startup({**app, **invalid}, startup, binding)
                for invalid in (dict(profile=profile), dict(profile="DEV"), dict(profile=tag + " "),
                                dict(profile="ship" if tag == "dev" else "dev"),
                                dict(language="native" if language == "managed" else "managed")):
                    with self.subTest(binding=binding, invalid=invalid), self.assertRaises(driver.DriveError):
                        driver._check_startup(app, {**startup, **invalid}, binding)

    def test_protocol_error_aborts_before_input(self):
        client = _Offline()
        client.collector.errors.append("fake protocol failure")
        with self.assertRaises(driver.DriveError):
            self.execute(client)
        self.assertEqual([], client.calls)


if __name__ == "__main__":
    unittest.main()
