"""Unit, negative/tamper, security, and live-b3 tests for check_mobile_matrix.py."""
from __future__ import annotations

import copy
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

_HERE = Path(__file__).resolve().parent
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import check_mobile_matrix as cmm
import check_screenshots as cs
import verify_mobile as vm
from test_screenshots import _make_canvas_rgba
from historical_inputs import web_inputs

_REAL_MATRIX, _REAL_MATRIX_PIN = web_inputs()


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _measured_rotation(target: str) -> list[dict]:
    # Small viewports keep PNG tests cheap. The 16:9 canvas stays horizontal
    # in portrait, and the two targets produce distinct image bytes.
    w, h = (160, 320) if target == "android-chrome" else (176, 352)
    cw, ch = w - 16, (w - 16) * 9 // 16
    return [
        dict(nowMs=44.0, innerWidth=w, innerHeight=h, screenWidth=w, screenHeight=h,
             type="portrait-primary", angle=0, dpr=1, x=0, y=24, cssWidth=w, cssHeight=w * 9 // 16,
             width=w, height=w * 9 // 16),
        dict(nowMs=164.0, innerWidth=h, innerHeight=ch + 64, screenWidth=h, screenHeight=w,
             type="landscape-primary", angle=90, dpr=1, x=(h - cw) // 2, y=4,
             cssWidth=cw, cssHeight=ch, width=cw, height=ch),
    ]


def _make_synthetic_matrix(root: Path) -> tuple[Path, str, dict]:
    builds = {}
    kit = _sha(b"frozen-b3-kit-matrix")
    for pkg_key in vm.REQUIRED_PACKAGES:
        _, profile, lang = pkg_key.split("/")
        files = {
            "index.html": _sha(b"<html></html>"),
            "main.js": _sha(b"export {};"),
            "bootstrap.js": _sha(f"boot-{profile}-{lang}".encode()),
            "p/delivery.json": _sha(f"p-del-{profile}".encode()),
            "p/catalog.json": _sha(f"p-cat-{profile}".encode()),
            "p/startup.pack": _sha(b"p-start"),
            "p/onDemand.pack": _sha(b"p-ondemand"),
            "q/delivery.json": _sha(f"q-del-{profile}".encode()),
            "q/catalog.json": _sha(f"q-cat-{profile}".encode()),
            "q/startup.pack": _sha(b"q-start"),
            "q/onDemand.pack": _sha(b"q-ondemand"),
        }
        if profile == "development":
            files["p/sources.json"] = _sha(b"p-src")
            files["q/sources.json"] = _sha(b"q-src")
        if lang == "native":
            files["nova.js"] = _sha(b"nova-js")
            files["nova.wasm"] = _sha(b"nova-wasm")
        else:
            files["_framework/dotnet.js"] = _sha(b"dotnet-js")
            files["_framework/dotnet.native.wasm"] = _sha(b"dotnet-wasm")
        c_build = _sha(f"content-build-{profile}".encode())
        compat = _sha(f"compat-{profile}".encode())
        builds[pkg_key] = {
            "target": "web",
            "profile": profile,
            "language": lang,
            "kit": kit,
            "buildId": _sha(f"app-{pkg_key}".encode()),
            "receipt": _sha(f"receipt-{pkg_key}".encode()),
            "files": files,
            "content": {
                "p": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["p/catalog.json"],
                    "delivery": files["p/delivery.json"],
                },
                "q": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["q/catalog.json"],
                    "delivery": files["q/delivery.json"],
                },
            },
        }
    matrix_path = root / "matrix.json"
    matrix_pin = _write_json(matrix_path, {"builds": builds})
    return matrix_path, matrix_pin, builds


def _make_valid_session(matrix_pin: str, pkg_key: str, build: dict, target: str) -> dict:
    _, profile, lang = pkg_key.split("/")
    p_rev = build["content"]["p"]["contentRevision"]
    q_rev = build["content"]["q"]["contentRevision"]
    c_build = build["content"]["p"]["buildId"]
    abi = 1 if profile == "development" else 3
    managed = lang == "managed"

    if target == "android-chrome":
        env = {
            "emulated": False,
            "userAgent": (
                "Mozilla/5.0 (Linux; Android 14; 22041216C) AppleWebKit/537.36 "
                "(KHTML, like Gecko) Chrome/151.0.7922.71 Mobile Safari/537.36"
            ),
            "platform": "Linux armv8l",
            "maxTouchPoints": 5,
            "deviceModel": "22041216C",
            "deviceId": "be9device01",
            "osVersion": "Android 14",
            "browserVersion": "Chrome 151.0.7922.71",
            "webglVendor": "ARM",
            "webglRenderer": "Mali-G610 MC6",
        }
    else:
        env = {
            "emulated": False,
            "userAgent": (
                "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
                "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
            ),
            "platform": "iPhone",
            "maxTouchPoints": 5,
            "deviceModel": "iPhone 15",
            "deviceId": "00008130-0011223344556601",
            "osVersion": "iOS 18.2",
            "browserVersion": "Safari 18.2",
            "webglVendor": "Apple Inc.",
            "webglRenderer": "Apple GPU",
        }

    http = [
        {"path": rel, "status": 200, "bytes": 128, "sha256": digest}
        for rel, digest in sorted(build["files"].items())
    ]

    rotation = _measured_rotation(target)
    initial, rotated = [{"width": sample["width"], "height": sample["height"]} for sample in rotation]
    events = [
        {"event": "application", "nowMs": 10.0, "frame": 0, "appBuildId": build["buildId"], "abi": abi, "status": 0, "runtime": 1, "generation": 1},
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": "dev" if profile == "development" else "ship", **initial, "dpr": 1},
        {"event": "state", "nowMs": 25.0, "frame": 0, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, **initial},
        {"event": "present", "nowMs": 40.0, "frame": 1, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, **initial},
        {"event": "pointerdown", "nowMs": 60.0, "frame": 2, "pointerType": "touch", "pointerId": 1},
        {"event": "pointerup", "nowMs": 80.0, "frame": 3, "pointerType": "touch", "pointerId": 1},
        {"event": "present", "nowMs": 95.0, "frame": 4, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, **initial},
        {"event": "pointerdown", "nowMs": 110.0, "frame": 5, "pointerType": "touch", "pointerId": 2},
        {"event": "pointercancel", "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, **initial},
        {"event": "resize", "nowMs": 140.0, "frame": 6, **rotated, "dpr": 1},
        {"event": "state", "nowMs": 145.0, "frame": 6, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, **rotated},
        {"event": "present", "nowMs": 160.0, "frame": 7, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, **rotated},
        {"event": "visibilitychange", "nowMs": 180.0, "frame": 8, "hidden": True},
        {"event": "state", "nowMs": 182.0, "frame": 8, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, **rotated},
        {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": False},
        {"event": "state", "nowMs": 222.0, "frame": 8, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, **rotated},
        {"event": "present", "nowMs": 240.0, "frame": 9, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "generation": 4, **rotated},
        {"event": "webglcontextlost", "nowMs": 260.0, "frame": 10},
        {"event": "state", "nowMs": 262.0, "frame": 10, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "flags": 15, "focused": False, "gpuState": 2, "generation": 5, **rotated},
        {"event": "webglcontextrestored", "nowMs": 300.0, "frame": 10},
        {"event": "state", "nowMs": 305.0, "frame": 10, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 2, "targetGeneration": 2, "flags": 11, "focused": True, "gpuState": 1, "generation": 5, **rotated},
        {"event": "present", "nowMs": 320.0, "frame": 11, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "generation": 5, **rotated},
        {"event": "pointerdown", "nowMs": 340.0, "frame": 12, "pointerType": "touch", "pointerId": 3},
        {"event": "pointerup", "nowMs": 355.0, "frame": 13, "pointerType": "touch", "pointerId": 3},
        {"event": "present", "nowMs": 370.0, "frame": 14, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "generation": 5, **rotated},
        {"event": "quit", "nowMs": 400.0, "frame": 14, "reason": "button"},
        {"event": "release", "nowMs": 410.0, "frame": 14, "status": 0, "runtime": 0, "display": False, "state": False, "sourceReferences": 0},
        {"event": "stopped", "nowMs": 415.0, "frame": 14, "ok": True, "status": 0},
    ]

    return {
        "schema": "nova.platform.mobile_web.session.v1",
        "matrixPin": matrix_pin,
        "browserTarget": target,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "serverClosed": True,
        "environment": env,
        "httpResponses": http,
        "events": events,
        "observation": {
            "rotation": rotation,
            "novaInspectPresent": profile == "development",
            "novaInspectAfterStop": None,
        },
    }


def _make_screenshot_bundle(
    cell_dir: Path,
    matrix_pin: str,
    pkg_key: str,
    build: dict,
    target: str,
) -> tuple[Path, str, dict]:
    cell_dir.mkdir(parents=True, exist_ok=True)
    shots = []
    portrait, landscape = _measured_rotation(target)
    for geometry, color, key, index, frame, generation in (
        (portrait, "red", "p", 3, 1, 1),
        (landscape, "green", "q", 12, 7, 2),
    ):
        orientation = geometry["type"].split("-")[0]
        name = f"{orientation}_{color}"
        w, h = geometry["innerWidth"], geometry["innerHeight"]
        rect = tuple(geometry[k] for k in ("x", "y", "width", "height"))
        pixels = _make_canvas_rgba(w, h, color=color, rect=rect)
        png = cs.encode_png_rgba(w, h, pixels)
        (cell_dir / f"{name}.png").write_bytes(png)
        shots.append({
            "name": name, "file": f"{name}.png", "sha256": _sha(png),
            "expectedColor": color, "orientation": orientation,
            "viewport": {"width": w, "height": h}, "geometry": geometry,
            "presentIndex": index, "frame": frame, "device": 1, "targetGeneration": generation,
            "revision": build["content"][key]["contentRevision"], "afterMs": geometry["nowMs"] + 2,
        })
    manifest = {
        "schema": "nova.platform.mobile_web.screenshots.v1",
        "browserTarget": target,
        "packageKey": pkg_key,
        "matrixPin": matrix_pin,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "requireBothOrientations": True,
        "requireBothColors": True,
        "shots": shots,
    }
    manifest_path = cell_dir / "screenshots.json"
    manifest_pin = _write_json(manifest_path, manifest)
    return manifest_path, manifest_pin, manifest


def _build_full_8cell_fixture(root: Path) -> dict:
    mpath, mpin, builds = _make_synthetic_matrix(root)
    sessions: list[tuple[Path, str]] = []
    screenshots: list[tuple[Path, str]] = []
    by_cell: dict[tuple[str, str], dict] = {}
    for target, pkg_key in cmm.REQUIRED_CELLS:
        slug = f"{target}_{pkg_key.replace('/', '_')}"
        cell_dir = root / "cells" / slug
        ses_obj = _make_valid_session(mpin, pkg_key, builds[pkg_key], target)
        ses_path = cell_dir / "session.json"
        ses_pin = _write_json(ses_path, ses_obj)
        shot_path, shot_pin, shot_obj = _make_screenshot_bundle(
            cell_dir / "shots", mpin, pkg_key, builds[pkg_key], target
        )
        sessions.append((ses_path, ses_pin))
        screenshots.append((shot_path, shot_pin))
        by_cell[(target, pkg_key)] = {
            "session_path": ses_path,
            "session_pin": ses_pin,
            "session_obj": ses_obj,
            "shot_path": shot_path,
            "shot_pin": shot_pin,
            "shot_obj": shot_obj,
        }
    return {
        "matrix_path": mpath,
        "matrix_pin": mpin,
        "builds": builds,
        "sessions": sessions,
        "screenshots": screenshots,
        "by_cell": by_cell,
    }


def _driver_fixture() -> tuple[list[dict], ...]:
    """Model the driver's synchronous commands without a browser or device."""
    url = "http://127.0.0.1:8765/index.html#" + "0" * 32
    owner = "window.top === window && location.href === " + json.dumps(url)
    commands, replies, actions, events, shots = [], [], [], [], []

    def issue(method, params, result=None):
        seq = len(commands) + 1
        commands.append(dict(id=seq, method=method, params=params))
        replies.append(dict(id=seq, result=result or {}))

    def mark(action, **fields):
        actions.append(dict(action=action, eventCount=len(events), monotonicNs=len(actions), **fields))

    def evaluate(expression, value):
        issue("Runtime.evaluate", dict(expression=f"({owner}) ? ({expression}) : ({{wrongPage:true}})"),
              {"result": {"type": "object", "value": value}})

    def shot(stage):
        item = {"name": stage, "frame": len(shots)}
        shots.append(item)
        mark(stage)
        evaluate("geometry", {})
        issue("Page.captureScreenshot", {})
        evaluate("geometry", {})
        mark("composited", shot=item)

    def tap(index, cancel=False):
        element = "quit" if index == 4 else "canvas"
        point = {"x": 15, "y": 20}
        mark("touchStart", point=point, touchId=index)
        evaluate(f"document.getElementById('{element}')", dict(point, hit=True))
        issue("Input.dispatchTouchEvent", dict(type="touchStart", touchPoints=[dict(point, id=index)]))
        if index < 4:
            events.append(dict(event="pointerdown", pointerId=index + 1, clientX=15, clientY=20))
        end = "touchCancel" if cancel else "touchEnd"
        mark(end, point=None, touchId=index)
        evaluate("isVisible", {"visible": True})
        issue("Input.dispatchTouchEvent", dict(type=end, touchPoints=[]))
        if index < 4:
            events.append(dict(event="pointercancel" if cancel else "pointerup", pointerId=index + 1))
        else:
            events.append(dict(event="quit", reason="button"))

    issue("Page.navigate", dict(url=url))
    evaluate("({epoch:performance.timeOrigin})", {"epoch": 150})
    owner += " && performance.timeOrigin === 150"
    mark("navigation", timeOrigin=150)
    shot("first")
    tap(1)
    shot("touch")
    tap(2, cancel=True)
    shot("cancel")
    mark("rotate")
    mark("rotatedSurface")
    shot("rotated")
    mark("background")
    mark("foreground")
    shot("resumed")
    mark("loseContext")
    mark("lossConfirmed")
    mark("restoreContext")
    shot("restored")
    tap(3)
    shot("recoveredTouch")
    tap(4)
    events.append(dict(event="stopped", frame=20))
    mark("stopped", frame=20)
    return actions, commands, replies, events, shots


class ChromeMatrixTests(unittest.TestCase):
    def test_new_capture_keeps_the_reserved_device_and_driver_color_sequence(self):
        import run_chrome_session as run

        binding = {"deviceId": "PHONE"}
        device = dict(binding, abi="arm64-v8a")
        run.validate_capture_device(binding, binding, dict(device=device))
        for source, rotation, phone in (
                ({}, binding, device), (binding, {}, device), (binding, binding, binding),
                (binding, dict(deviceId="other"), device), (binding, binding, dict(device, deviceId="other")),
                (binding, binding, dict(device, abi="x86_64"))):
            with self.assertRaisesRegex(vm.MobileWebError, "same physical"):
                run.validate_capture_device(source, rotation, dict(device=phone))
        names = "first touch cancel rotated resumed restored recoveredTouch".split()
        colors = "red green red red red red green".split()
        shots = [dict(name=name, file=name + ".png", sha256=_sha(name.encode()), expectedColor=color)
                 for name, color in zip(names, colors, strict=True)]
        files = {"drive/" + shot["file"]: shot["sha256"] for shot in shots}
        run.validate_capture_shots(dict(shots=shots), files)
        for index in range(len(shots)):
            for update in ({"syntheticControlOnly": True},
                           {"expectedColor": "red" if colors[index] == "green" else "green"}):
                bad = copy.deepcopy(shots)
                bad[index].update(update)
                with self.assertRaises(vm.MobileWebError):
                    run.validate_capture_shots(dict(shots=bad), files)

    def test_original_chrome_observations_must_bracket_the_live_game(self):
        import run_chrome_session as run

        commands, stream = [], []

        def console(name, frame):
            text = "NOVA_WEB " + json.dumps(dict(event=name, frame=frame, nowMs=frame))
            stream.append(dict(method="Runtime.consoleAPICalled", params=dict(type="info", args=[dict(value=text)])))

        def reply(expression=None, **data):
            seq = len(commands) + 1
            method = "Runtime.evaluate" if expression else "Page.captureScreenshot"
            commands.append(dict(id=seq, method=method, params=dict(expression=expression, returnByValue=True)))
            stream.append(dict(id=seq, result=dict(result=dict(type="object", value=data))))

        console("present", 1)
        reply(run.cdp.TELEMETRY_EXPRESSION, __novaTelemetry=True, webdriver=False, emulated=False)
        for _ in range(3):
            reply()
        for _ in range(2):
            reply("(window.top === window && location.href === 'test') ? ("
                  + run.cdp.ROTATION_EXPRESSION + ") : ({wrongPage:true})", __novaRotation=True)
        for _ in range(4):
            reply()
        console("stopped", 10)
        reply(run.cdp.POST_STOP_INSPECT_EXPRESSION, __novaPostStop=True, novaInspectPresentAfterStop=False,
              novaInspectAfterStop=None)
        self.assertTrue(run.replay_observations(commands, stream).has_stopped())
        for bad in ([stream[1], stream[0], *stream[2:]], [*stream[:-2], stream[-1], stream[-2]],
                    stream[:-1], stream[:5] + stream[6:]):
            with self.assertRaises(vm.MobileWebError):
                run.replay_observations(commands, bad)
        for i in (0, 4, -1):
            wrong = copy.deepcopy(commands)
            wrong[i]["params"]["expression"] = "other"
            with self.assertRaises(vm.MobileWebError):
                run.replay_observations(wrong, stream)
        stream[-1]["result"]["result"]["value"]["novaInspectPresentAfterStop"] = True
        with self.assertRaisesRegex(vm.MobileWebError, "removing novaInspect"):
            run.replay_observations(commands, stream)

    def test_driver_input_page_and_screenshot_binding(self):
        original = _driver_fixture()
        cmm._verify_actions(*original)
        for label in ("epoch", "reloaded", "touchId", "target", "coordinate", "dispatch", "reply", "order",
                      "clock", "gap", "button", "edge", "release", "frame", "omit", "extra"):
            with self.subTest(label=label), self.assertRaises(cmm.MobileMatrixError):
                actions, commands, replies, events, shots = copy.deepcopy(original)
                start = next(i for i, c in enumerate(commands) if c["method"] == "Input.dispatchTouchEvent")
                if label == "epoch":
                    actions[0]["timeOrigin"] += 1
                if label == "reloaded":
                    check = commands[start - 1]["params"]
                    check["expression"] = check["expression"].replace("=== 150", "=== 151")
                if label == "touchId":
                    actions[3]["touchId"] = True
                if label == "target":
                    check = commands[start - 1]["params"]
                    check["expression"] = check["expression"].replace("canvas", "quit")
                if label == "coordinate":
                    events[0]["clientX"] += 1
                if label == "dispatch":
                    commands[start]["params"]["touchPoints"][0]["y"] += 1
                if label == "reply":
                    replies[start]["result"] = {"failed": True}
                if label == "order":
                    actions[3], actions[4] = actions[4], actions[3]
                if label == "clock":
                    actions[4]["monotonicNs"] = 0
                if label == "gap":
                    actions[3]["eventCount"] = 1
                if label == "button":
                    events[-2]["reason"] = "background"
                if label == "edge":
                    events[3]["event"] = "pointerup"
                if label == "release":
                    events[1]["pointerId"] += 1
                if label == "frame":
                    shots[-1] = dict(shots[-1], frame=1)
                if label == "omit":
                    commands.pop()
                if label == "extra":
                    commands.append(commands[start])
                cmm._verify_actions(actions, commands, replies, events, shots)
        cmm._verify_actions(*original)

    def test_capture_requires_original_manifest_and_independent_session(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix, pin, builds = _make_synthetic_matrix(root)
            package = "web/development/native"
            build = builds[package]
            session = _make_valid_session(pin, package, build, "android-chrome")
            spath = root / "session.json"
            ses = (spath, _write_json(spath, session))
            path, digest, _ = _make_screenshot_bundle(root / "drive", pin, package, build, "android-chrome")
            other = root / "copy.json"
            other.write_bytes(path.read_bytes())
            cap = {k: session[k] for k in ("packageKey", "matrixPin", "receiptPin", "buildId")}
            cap.update(schema="nova.platform.mobile_web.chrome_capture.v1", files={"drive/screenshots.json": digest})
            capture = root / "capture.json"
            for marker in (True, 1, 0, "false", None):
                marked = _write_json(capture, dict(cap, syntheticControlOnly=marker))
                with self.subTest(marker=marker), self.assertRaisesRegex(cmm.MobileMatrixError, "Synthetic Chrome"):
                    cmm.evaluate_mobile_matrix(matrix, pin, [ses], [(path, digest)],
                                               capture_specs=[(capture, marked)])
            item = (capture, _write_json(capture, cap))
            for label, sessions, screenshots, error in (
                ("missing session", [], [(path, digest)], "--session"),
                ("missing manifest", [ses], [], "--screenshots"),
                ("duplicate bytes elsewhere", [ses], [(other, digest)], "own screenshot manifest"),
                ("missing raw logs", [ses], [(path, digest)], "Incomplete capture"),
            ):
                with self.subTest(label=label), self.assertRaisesRegex(cmm.MobileMatrixError, error):
                    cmm.evaluate_mobile_matrix(matrix, pin, sessions, screenshots, capture_specs=[item])

            with mock.patch("run_chrome_session.review", return_value={"sessionPin": "a" * 64}):
                with self.assertRaisesRegex(cmm.MobileMatrixError, "reproduce the supplied session"):
                    cmm.evaluate_mobile_matrix(matrix, pin, [ses], [(path, digest)], capture_specs=[item])

            args = ["--matrix", str(matrix), "--matrix-pin", pin, "--session", f"{spath}={ses[1]}",
                    "--screenshots", f"{path}={digest}", "--capture", f"{capture}={item[1]}"]
            with mock.patch("sys.stderr") as stderr:
                self.assertEqual(cmm.main(args), 1)
                self.assertIn("Incomplete capture", str(stderr.write.call_args_list))
            self.assertEqual(cmm.evaluate_mobile_matrix(matrix, pin, [ses], [(path, digest)])["passedCells"], 1)



class MobileMatrixAggregatorTests(unittest.TestCase):
    def test_session_and_screenshots_cannot_hide_stale_touches_or_resume(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path, pin, builds = _make_synthetic_matrix(root)
            key = "web/shipping/native"
            for target in ("android-chrome", "ios-safari"):
                session = _make_valid_session(pin, key, builds[key], target)
                shots, _, desc = _make_screenshot_bundle(root / target, pin, key, builds[key], target)
                sample = session["observation"]["rotation"][0]
                for row in session["events"]:
                    if row["event"] == "resize":
                        sample = session["observation"]["rotation"][1]
                    if row["event"] in ("pointerdown", "pointerup"):
                        row.update(x=10, y=10, clientX=sample["x"] + 10, clientY=sample["y"] + 10,
                                   left=sample["x"], top=sample["y"],
                                   **{k: sample[k] for k in ("width", "height", "cssWidth", "cssHeight")})

                def replay(record):
                    file = root / target / "session.json"
                    session_pin = _write_json(file, record)
                    shot_pin = _write_json(shots, dict(desc, sessionPin=session_pin))
                    return cmm.evaluate_mobile_matrix(path, pin, [(file, session_pin)], [(shots, shot_pin)])

                for label, alter in (
                    ("wrong release", lambda e: e[5].update(pointerId=77)),
                    ("wrong cancel", lambda e: e[8].update(pointerId=77)),
                    ("stale capture", lambda e: e[9].update(captured=1)),
                    ("hidden press", lambda e: e[14].update(pressed=1)),
                    ("failed resume", lambda e: e[16].update(active=False, suspended=True)),
                    ("bad coordinates", lambda e: e[4].update(x=99)),
                    ("missing coordinates", lambda e: e[23].pop("clientX")),
                    ("missing quit", lambda e: e.pop(-3)),
                    ("non-button quit", lambda e: e[-3].update(reason="error")),
                    ("duplicate quit", lambda e: e.insert(-3, dict(e[-3]))),
                    ("late input", lambda e: e.insert(-2, dict(event="input", nowMs=407, frame=14))),
                    ("after stop", lambda e: e.append(dict(e[25], nowMs=420, frame=15))),
                    ("during stop", lambda e: e.insert(-1, dict(event="input", nowMs=412, frame=14))),
                ):
                    with self.subTest(target=target, change=label):
                        changed = copy.deepcopy(session)
                        alter(changed["events"])
                        with self.assertRaises(cmm.MobileMatrixError):
                            replay(changed)
                self.assertEqual(replay(session)["passedCells"], 1)

    def test_recovered_host_capture_and_release_require_game_receipts(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, pin, builds = _make_synthetic_matrix(Path(tmp))
            key = "web/development/managed"
            record = _make_valid_session(pin, key, builds[key], "ios-safari")
            events = record["events"]
            events[-2].update(gameFrames=14, settled=14, callbacks=13, cancelled=1)
            for index, kind in ((24, 3), (23, 2)):
                source = events[index]
                source.update(x=50, y=12)
                events[index+1:index+1] = [
                    dict(event="input", nowMs=source["nowMs"] + 1, frame=source["frame"], generation=5,
                         x=50, y=12, kind=kind, code=1, serial=kind),
                    dict(event="receipt", nowMs=source["nowMs"] + 2, frame=source["frame"] + 1,
                         deliveredFrame=source["frame"] + 1, result=2, serial=kind),
                ]
            for index, fields in ((24, {"x": 12}), (24, {"kind": 3}), (24, {"serial": True}),
                                  (25, {"result": 0}), (25, {"deliveredFrame": 0}),
                                  (27, {"serial": 2}), (28, {"serial": 99}), (-2, {"callbacks": 100}),
                                  (-2, {"callbacks": 14, "cancelled": 0})):
                with self.subTest(index=index, fields=fields):
                    bad = copy.deepcopy(events)
                    bad[index].update(fields)
                    with self.assertRaises(vm.MobileWebError):
                        vm._verify_events(bad, builds[key], record["observation"])
            vm._verify_events(events, builds[key], record["observation"])

    def test_full_8cell_matrix_passes_and_is_deterministic(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)

            report_a = cmm.evaluate_mobile_matrix(
                fx["matrix_path"],
                fx["matrix_pin"],
                session_specs=fx["sessions"],
                screenshot_specs=fx["screenshots"],
            )
            report_b = cmm.evaluate_mobile_matrix(
                fx["matrix_path"],
                fx["matrix_pin"],
                session_specs=list(reversed(fx["sessions"])),
                screenshot_specs=list(reversed(fx["screenshots"])),
            )
            self.assertEqual(report_a["schema"], cmm.MATRIX_REPORT_SCHEMA)
            self.assertEqual(report_a["verdict"], "PASSED")
            self.assertEqual(report_a["physicalExecution"], "complete")
            self.assertEqual(report_a["totalCells"], 8)
            self.assertEqual(report_a["passedCells"], 8)
            self.assertEqual(report_a["blockedCells"], 0)
            self.assertEqual(report_a["notRunCells"], 0)
            self.assertEqual(report_a["verifiedSessionCount"], 8)
            self.assertEqual(report_a["verifiedScreenshotCount"], 8)
            self.assertEqual(report_a["sessionGateVerdict"], "PASSED")
            self.assertEqual(report_a["missing"], {})
            self.assertEqual(len(report_a["cells"]), 8)

            out_a = root / "report_a.json"
            out_b = root / "report_b.json"
            pin_a = cmm.write_report_exclusive(out_a, report_a)
            pin_b = cmm.write_report_exclusive(out_b, report_b)
            self.assertEqual(pin_a, pin_b, "canonical matrix report must be order-independent and deterministic")

    def test_honest_blocked_states_when_physical_evidence_absent_or_partial(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)

            # 1. Zero sessions, zero screenshots -> BLOCKED + not_run
            empty = cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"])
            self.assertEqual(empty["verdict"], "BLOCKED")
            self.assertEqual(empty["physicalExecution"], "not_run")
            self.assertEqual(empty["passedCells"], 0)
            self.assertEqual(empty["notRunCells"], 8)
            self.assertEqual(empty["blockedCells"], 0)
            self.assertEqual(set(empty["missing"].keys()), set(cmm.REQUIRED_TARGETS))
            for t in cmm.REQUIRED_TARGETS:
                self.assertEqual(set(empty["missing"][t].keys()), set(cmm.REQUIRED_PACKAGES))

            # 2. Android-only (4 complete cells, 0 iOS cells) -> BLOCKED + partial
            android_sessions = [
                (fx["by_cell"][("android-chrome", p)]["session_path"], fx["by_cell"][("android-chrome", p)]["session_pin"])
                for p in cmm.REQUIRED_PACKAGES
            ]
            android_shots = [
                (fx["by_cell"][("android-chrome", p)]["shot_path"], fx["by_cell"][("android-chrome", p)]["shot_pin"])
                for p in cmm.REQUIRED_PACKAGES
            ]
            android_only = cmm.evaluate_mobile_matrix(
                fx["matrix_path"], fx["matrix_pin"], android_sessions, android_shots
            )
            self.assertEqual(android_only["verdict"], "BLOCKED")
            self.assertEqual(android_only["physicalExecution"], "partial")
            self.assertEqual(android_only["passedCells"], 4)
            self.assertEqual(android_only["notRunCells"], 4)
            self.assertNotIn("android-chrome", android_only["missing"])
            self.assertIn("ios-safari", android_only["missing"])

            # 3. All 8 sessions valid, 0 screenshot manifests -> BLOCKED + partial
            sessions_only = cmm.evaluate_mobile_matrix(
                fx["matrix_path"], fx["matrix_pin"], fx["sessions"], []
            )
            self.assertEqual(sessions_only["verdict"], "BLOCKED")
            self.assertEqual(sessions_only["physicalExecution"], "partial")
            self.assertEqual(sessions_only["sessionGateVerdict"], "PASSED")
            self.assertEqual(sessions_only["verifiedSessionCount"], 8)
            self.assertEqual(sessions_only["verifiedScreenshotCount"], 0)
            self.assertEqual(sessions_only["passedCells"], 0)
            self.assertEqual(sessions_only["blockedCells"], 8)
            for cell in sessions_only["cells"].values():
                self.assertEqual(cell["status"], "BLOCKED")
                self.assertEqual(cell["missingEvidence"], ["screenshots"])

            # 4. Orphan screenshot manifest with no session -> BLOCKED + not_run
            orphan = cmm.evaluate_mobile_matrix(
                fx["matrix_path"], fx["matrix_pin"], [], [fx["screenshots"][0]]
            )
            self.assertEqual(orphan["verdict"], "BLOCKED")
            self.assertEqual(orphan["physicalExecution"], "not_run")
            self.assertEqual(orphan["blockedCells"], 1)
            self.assertEqual(orphan["notRunCells"], 7)

    def test_pair_screenshots_with_their_own_presentations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)
            matrix = (fx["matrix_path"], fx["matrix_pin"])
            # The order of sessions and screenshots is independent.
            rows = cmm.evaluate_mobile_matrix(*matrix, fx["sessions"][::-1], fx["screenshots"])
            self.assertEqual(rows["passedCells"], 8)

            for target in cmm.REQUIRED_TARGETS:
                item = fx["by_cell"][(target, "web/shipping/managed")]
                source = item["shot_obj"]
                path = item["shot_path"].with_name("probe.json")
                session = (item["session_path"], item["session_pin"])
                for field, value in (
                    ("frame", 9999), ("revision", "a" * 64), ("device", 2),
                    ("targetGeneration", 2), ("presentIndex", 2), ("afterMs", 61),
                ):
                    with self.subTest(target=target, field=field):
                        altered = copy.deepcopy(source)
                        altered["shots"][0][field] = value
                        spec = (path, _write_json(path, altered))
                        # PNG pixels and the independent pin still match.
                        self.assertEqual(cs.verify_screenshot_manifest(*spec)["status"], "PASSED")
                        with self.assertRaises(cmm.MobileMatrixError):
                            cmm.evaluate_mobile_matrix(*matrix, [session], [spec])

                shots = [(item["shot_path"], item["shot_pin"])]
                # Another valid session of the same game displays the first
                # frame after this screenshot's measurement.
                other = copy.deepcopy(item["session_obj"])
                other["events"][3]["nowMs"] = 45.0
                other["observation"]["rotation"][0]["nowMs"] = 47.0
                alternative = path.with_name("other-session.json")
                spec = (alternative, _write_json(alternative, other))
                self.assertEqual(cmm.evaluate_mobile_matrix(*matrix, [spec])["verifiedSessionCount"], 1)
                with self.assertRaisesRegex(cmm.MobileMatrixError, "outside presentation interval"):
                    cmm.evaluate_mobile_matrix(*matrix, [spec], shots)
                self.assertEqual(cmm.evaluate_mobile_matrix(*matrix, [session], shots)["passedCells"], 1)

                # An explicit session pin must agree even when another session
                # has the same presentations. It cannot replace a session file.
                pinned = (path, _write_json(path, dict(source, sessionPin=session[1])))
                self.assertEqual(cmm.evaluate_mobile_matrix(*matrix, [session], [pinned])["passedCells"], 1)
                other = copy.deepcopy(item["session_obj"])
                if target == "ios-safari":
                    other["environment"]["deviceId"] = "00008130-0011223344556699"
                else:
                    other["environment"]["deviceId"] += "-another"
                spec = (alternative, _write_json(alternative, other))
                self.assertEqual(cmm.evaluate_mobile_matrix(*matrix, [spec])["verifiedSessionCount"], 1)
                with self.assertRaisesRegex(cmm.MobileMatrixError, "sessionPin mismatch"):
                    cmm.evaluate_mobile_matrix(*matrix, [spec], [pinned])
                for invalid in (None, False, "", ["a" * 64]):
                    with self.subTest(target=target, invalid=invalid):
                        bad = path.with_name("bad-pin.json")
                        wrong = (bad, _write_json(bad, dict(source, sessionPin=invalid)))
                        with self.assertRaisesRegex(cmm.MobileMatrixError, "sessionPin mismatch"):
                            cmm.evaluate_mobile_matrix(*matrix, [session], [wrong])

                different = fx["by_cell"][(target, "web/development/native")]
                orphan = cmm.evaluate_mobile_matrix(
                    *matrix, [(different["session_path"], different["session_pin"])], [pinned],
                )
                self.assertEqual(orphan["passedCells"], 0)
                self.assertEqual(orphan["blockedCells"], 2)
                self.assertEqual(orphan["missing"][target]["web/shipping/managed"], ["session"])
                self.assertEqual(orphan["missing"][target]["web/development/native"], ["screenshots"])

    def test_synthetic_screenshot_markers_are_rejected_by_the_matrix(self):
        with tempfile.TemporaryDirectory() as tmp:
            fx = _build_full_8cell_fixture(Path(tmp))
            matrix = (fx["matrix_path"], fx["matrix_pin"])
            item = fx["by_cell"][("ios-safari", "web/development/managed")]
            session = (item["session_path"], item["session_pin"])
            path = item["shot_path"].with_name("control.json")

            def pinned(data):
                return path, _write_json(path, data)

            original = item["shot_obj"]
            ordinary = cmm.evaluate_mobile_matrix(*matrix, [session], [pinned(original)])
            self.assertEqual(ordinary["passedCells"], 1)
            for level in ("manifest", "shot"):
                candidate = copy.deepcopy(original)
                record = candidate if level == "manifest" else candidate["shots"][1]
                record["syntheticControlOnly"] = False
                self.assertEqual(cmm.evaluate_mobile_matrix(*matrix, [session], [pinned(candidate)])["passedCells"], 1)
                for marker in (True, None, 0, 1, "false", [], {}):
                    with self.subTest(level=level, marker=marker):
                        record["syntheticControlOnly"] = marker
                        spec = pinned(candidate)
                        # The same bytes and presentation remain usable in offline pixel tests.
                        result = cs.verify_screenshot_manifest(
                            *spec, session_path=session[0], session_pin=session[1],
                        )
                        self.assertEqual(result["status"], "PASSED")
                        reason = "syntheticControlOnly=true" if marker is True else "syntheticControlOnly must be a boolean"
                        with self.assertRaisesRegex(cmm.MobileMatrixError, reason):
                            cmm.evaluate_mobile_matrix(*matrix, [session], [spec])
                        with self.assertRaisesRegex(cmm.MobileMatrixError, reason):
                            cmm.evaluate_mobile_matrix(*matrix, [], [spec])

    def test_pinned_inputs_bundle_and_cli_exit_codes(self):
        script = _HERE / "check_mobile_matrix.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)

            bundle = {
                "schema": cmm.MATRIX_INPUTS_SCHEMA,
                "matrixPin": fx["matrix_pin"],
                "sessions": [
                    {"file": sp.relative_to(root).as_posix(), "sha256": spin}
                    for sp, spin in fx["sessions"]
                ],
                "screenshots": [
                    {"file": mp.relative_to(root).as_posix(), "sha256": mpin}
                    for mp, mpin in fx["screenshots"]
                ],
            }
            bundle_path = root / "inputs.json"
            bundle_pin = _write_json(bundle_path, bundle)
            out_path = root / "out_report.json"

            # Full 8-cell bundle -> exit 0
            r_pass = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                    "--inputs", str(bundle_path),
                    "--inputs-pin", bundle_pin,
                    "--out", str(out_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_pass.returncode, 0, r_pass.stderr)
            parsed = json.loads(r_pass.stdout)
            self.assertEqual(parsed["verdict"], "PASSED")
            self.assertEqual(parsed["passedCells"], 8)
            self.assertTrue(out_path.is_file())

            # Refuses to overwrite existing --out -> exit 1
            r_overwrite = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                    "--inputs", str(bundle_path),
                    "--inputs-pin", bundle_pin,
                    "--out", str(out_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_overwrite.returncode, 1)

            # Empty run -> exit 2 (BLOCKED)
            r_blocked = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_blocked.returncode, 2, r_blocked.stderr)
            self.assertEqual(json.loads(r_blocked.stdout)["verdict"], "BLOCKED")

            # Bad matrix pin -> exit 1
            r_bad = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", "0" * 64,
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_bad.returncode, 1)

    def test_negative_tamper_binding_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)
            cell = ("ios-safari", "web/shipping/managed")
            cell_info = fx["by_cell"][cell]

            # 1. Emulated session rejected
            bad_ses = copy.deepcopy(cell_info["session_obj"])
            bad_ses["environment"]["emulated"] = True
            bad_ses_path = root / "bad_emulated.json"
            bad_ses_pin = _write_json(bad_ses_path, bad_ses)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"], [(bad_ses_path, bad_ses_pin)], [])

            # 2. Weakened screenshot manifest (portrait-only with requireBothOrientations=False) rejected
            weak_dir = root / "weak_shots"
            weak_manifest = copy.deepcopy(cell_info["shot_obj"])
            weak_manifest["requireBothOrientations"] = False
            weak_manifest["shots"] = [weak_manifest["shots"][0]]
            # Copy referenced PNG next to weak manifest
            weak_dir.mkdir(parents=True)
            (weak_dir / "portrait_red.png").write_bytes((cell_info["shot_path"].parent / "portrait_red.png").read_bytes())
            weak_path = weak_dir / "screenshots.json"
            weak_pin = _write_json(weak_path, weak_manifest)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"], [], [(weak_path, weak_pin)])

            # 3. Screenshot manifest missing binding fields rejected
            for field in ("browserTarget", "packageKey", "matrixPin", "receiptPin", "buildId"):
                with self.subTest(missing_field=field):
                    unbound = copy.deepcopy(cell_info["shot_obj"])
                    del unbound[field]
                    upath = cell_info["shot_path"].parent / f"unbound_{field}.json"
                    upin = _write_json(upath, unbound)
                    with self.assertRaises(cmm.MobileMatrixError):
                        cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"], [], [(upath, upin)])

            # 4. Screenshot manifest with mismatched matrixPin / receiptPin / buildId rejected
            for field in ("matrixPin", "receiptPin", "buildId"):
                with self.subTest(mismatched_field=field):
                    mism = copy.deepcopy(cell_info["shot_obj"])
                    mism[field] = "f" * 64
                    mpath = cell_info["shot_path"].parent / f"mismatch_{field}.json"
                    mpin = _write_json(mpath, mism)
                    with self.assertRaises(cmm.MobileMatrixError):
                        cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"], [], [(mpath, mpin)])

            # 5. Cross-target screenshot PNG replay (Android PNG bytes reused under iOS manifest) rejected
            android_cell = fx["by_cell"][("android-chrome", "web/shipping/managed")]
            replay_dir = root / "replay_ios_from_android"
            replay_dir.mkdir(parents=True)
            for fname in ("portrait_red.png", "landscape_green.png"):
                (replay_dir / fname).write_bytes((android_cell["shot_path"].parent / fname).read_bytes())
            replay_manifest = copy.deepcopy(android_cell["shot_obj"])
            replay_manifest["browserTarget"] = "ios-safari"
            replay_path = replay_dir / "screenshots.json"
            replay_pin = _write_json(replay_path, replay_manifest)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.evaluate_mobile_matrix(
                    fx["matrix_path"],
                    fx["matrix_pin"],
                    [],
                    [(android_cell["shot_path"], android_cell["shot_pin"]), (replay_path, replay_pin)],
                )

            # 6. Duplicate cell screenshot manifest rejected
            dup_manifest = copy.deepcopy(cell_info["shot_obj"])
            dup_manifest["shots"][0]["name"] = "portrait_red_copy"
            dup_path = cell_info["shot_path"].parent / "dup_cell.json"
            dup_pin = _write_json(dup_path, dup_manifest)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.evaluate_mobile_matrix(
                    fx["matrix_path"],
                    fx["matrix_pin"],
                    [],
                    [(cell_info["shot_path"], cell_info["shot_pin"]), (dup_path, dup_pin)],
                )

            # 7. Duplicate JSON keys & NaN & unsafe paths & mismatched matrixPin in inputs bundle
            dup_inputs = root / "dup_inputs.json"
            dup_bytes = b'{"schema":"nova.platform.mobile_web.matrix_inputs.v1","schema":"dup"}\n'
            dup_inputs.write_bytes(dup_bytes)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.load_pinned_matrix_inputs(dup_inputs, _sha(dup_bytes))

            nan_inputs = root / "nan_inputs.json"
            nan_bytes = b'{"schema":"nova.platform.mobile_web.matrix_inputs.v1","extra":NaN}\n'
            nan_inputs.write_bytes(nan_bytes)
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.load_pinned_matrix_inputs(nan_inputs, _sha(nan_bytes))

            mism_inputs = root / "mism_inputs.json"
            mism_pin = _write_json(mism_inputs, {"schema": cmm.MATRIX_INPUTS_SCHEMA, "matrixPin": "0" * 64})
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.load_pinned_matrix_inputs(mism_inputs, mism_pin, expected_matrix_pin=fx["matrix_pin"])

            for bad_rel in ("../escape.json", "/abs/path.json", "C:drive_rel.json", "sub\\win.json"):
                with self.subTest(bad_rel=bad_rel):
                    bad_bundle = root / f"bad_rel_{abs(hash(bad_rel))}.json"
                    bad_bpin = _write_json(
                        bad_bundle,
                        {
                            "schema": cmm.MATRIX_INPUTS_SCHEMA,
                            "sessions": [{"file": bad_rel, "sha256": "a" * 64}],
                        },
                    )
                    with self.assertRaises(cmm.MobileMatrixError):
                        cmm.load_pinned_matrix_inputs(bad_bundle, bad_bpin)

            # 8. Windows drive-relative CLI spec rejected
            with self.assertRaises(cmm.MobileMatrixError):
                cmm.parse_pinned_spec(f"C:relative.json={'a' * 64}", "--session")

            # 9. Restore check: untouched 8-cell fixture still passes cleanly
            ok = cmm.evaluate_mobile_matrix(
                fx["matrix_path"], fx["matrix_pin"], fx["sessions"], fx["screenshots"]
            )
            self.assertEqual(ok["verdict"], "PASSED")
            self.assertEqual(ok["passedCells"], 8)

    def test_symlink_input_and_dangling_symlink_output_rejected_before_resolve(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = _build_full_8cell_fixture(root)
            report = cmm.evaluate_mobile_matrix(fx["matrix_path"], fx["matrix_pin"])

            # Deterministic mock check: lexists() runs BEFORE Path.resolve() in write_report_exclusive
            dangling = root / "dangling_report.json"
            order: list[str] = []
            orig_lexists = os.path.lexists
            orig_resolve = Path.resolve

            def fake_lexists(p):
                if Path(p) == dangling:
                    order.append("lexists")
                    return True
                return orig_lexists(p)

            def fake_resolve(self, *a, **kw):
                if self == dangling:
                    order.append("resolve")
                return orig_resolve(self, *a, **kw)

            with mock.patch("os.path.lexists", side_effect=fake_lexists), \
                 mock.patch.object(Path, "resolve", fake_resolve):
                with self.assertRaises(cmm.MobileMatrixError):
                    cmm.write_report_exclusive(dangling, report)
                self.assertEqual(order, ["lexists"])

            # Deterministic mock check: lstat runs on un-resolved matrix.json input
            fake_link = root / "link_matrix.json"
            seen_lstat: list[Path] = []
            orig_lstat = Path.lstat

            def fake_lstat(self):
                seen_lstat.append(self)
                if self == fake_link:
                    return os.stat_result((stat.S_IFLNK | 0o777, 0, 0, 1, 0, 0, 0, 0, 0, 0))
                return orig_lstat(self)

            with mock.patch.object(Path, "lstat", fake_lstat):
                rc = cmm.main(["--matrix", str(fake_link), "--matrix-pin", fx["matrix_pin"]])
                self.assertEqual(rc, 1)
                self.assertIn(fake_link, seen_lstat)

            # Real OS symlink check when host permits unprivileged symlinks
            real_link = root / "real_matrix_link.json"
            real_dangling = root / "real_dangling_out.json"
            try:
                os.symlink(fx["matrix_path"], real_link)
                os.symlink(root / "nonexistent_target.json", real_dangling)
            except OSError:
                pass
            else:
                self.assertEqual(
                    cmm.main(["--matrix", str(real_link), "--matrix-pin", fx["matrix_pin"]]),
                    1,
                )
                with self.assertRaises(cmm.MobileMatrixError):
                    cmm.write_report_exclusive(real_dangling, report)

    def test_live_readonly_frozen_b3_matrix_reports_honest_blocked(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        report = cmm.evaluate_mobile_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        self.assertEqual(report["schema"], cmm.MATRIX_REPORT_SCHEMA)
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertEqual(report["physicalExecution"], "not_run")
        self.assertEqual(report["matrixPin"], _REAL_MATRIX_PIN)
        self.assertEqual(report["totalCells"], 8)
        self.assertEqual(report["passedCells"], 0)
        self.assertEqual(report["notRunCells"], 8)
        self.assertEqual(set(report["frozenPackages"].keys()), set(cmm.REQUIRED_PACKAGES))
        self.assertEqual(set(report["missing"].keys()), set(cmm.REQUIRED_TARGETS))

        # Also verify CLI exit code 2 on real frozen desktop-w2-b3 matrix.json
        proc = subprocess.run(
            [
                sys.executable, "-B", str(_HERE / "check_mobile_matrix.py"),
                "--matrix", str(_REAL_MATRIX),
                "--matrix-pin", _REAL_MATRIX_PIN,
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 2, proc.stderr)
        cli_report = json.loads(proc.stdout)
        self.assertEqual(cli_report, report)


if __name__ == "__main__":
    unittest.main()
