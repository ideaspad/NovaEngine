"""Comprehensive offline unit and negative tests for mobile browser touch/DPR
scaling, portrait<->landscape orientation resize invariants, pagehide/visibilitychange
pause/resume transitions, and stale-pointer cancellation verification.
"""
from __future__ import annotations

import copy
import hashlib
import json
import math
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_touch_rotation_lifecycle as trl
import verify_mobile as vm

_REAL_MATRIX = Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json")
_REAL_MATRIX_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(raw)
    return _sha(raw)


def _touch_evt(
    kind: str,
    now_ms: float,
    frame: int,
    pointer_id: int,
    client_x: float,
    client_y: float,
    *,
    left: float = 0.0,
    top: float = 44.0,
    css_w: float = 390.0,
    css_h: float = 740.0,
    dpr: float = 3.0,
    pointer_type: str = "touch",
) -> dict:
    w = int(math.floor(css_w * dpr + 0.5))
    h = int(math.floor(css_h * dpr + 0.5))
    x = math.floor((client_x - left) * w / css_w)
    y = math.floor((client_y - top) * h / css_h)
    return {
        "event": kind,
        "nowMs": now_ms,
        "frame": frame,
        "pointerId": pointer_id,
        "pointerType": pointer_type,
        "x": x,
        "y": y,
        "clientX": client_x,
        "clientY": client_y,
        "left": left,
        "top": top,
        "cssWidth": css_w,
        "cssHeight": css_h,
        "width": w,
        "height": h,
    }


def _make_synthetic_matrix(root: Path) -> tuple[Path, str, dict]:
    builds = {}
    kit = _sha(b"frozen-b3-kit")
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


def _make_valid_log(
    matrix_pin: str,
    pkg_key: str,
    build: dict,
    target: str,
    *,
    schema: str = trl.LOG_SCHEMA,
) -> dict:
    _, profile, lang = pkg_key.split("/")
    if target == "ios-safari":
        env = {
            "emulated": False,
            "webdriver": False,
            "userAgent": (
                "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
                "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
            ),
            "platform": "iPhone",
            "maxTouchPoints": 5,
            "deviceModel": "iPhone 15",
            "deviceId": "00008120-00AABBCCDD",
            "osVersion": "iOS 18.2",
            "browserVersion": "Safari 18.2",
            "webglVendor": "Apple Inc.",
            "webglRenderer": "Apple GPU",
        }
        dpr = 3.0
        p_css_w, p_css_h = 390.0, 740.0
        l_css_w, l_css_h = 740.0, 390.0
        cancel_kind = "lostpointercapture"
        pause_evts = [
            {"event": "pagehide", "nowMs": 220.0, "frame": 8, "persisted": True},
            {
                "event": "state", "nowMs": 222.0, "frame": 8,
                "flags": trl.FLAG_SIZED, "active": False, "suspended": True,
                "generation": 3, "captured": 0, "pressed": 0,
                "device": 1, "targetGeneration": 2,
                "width": int(math.floor(l_css_w * dpr + 0.5)),
                "height": int(math.floor(l_css_h * dpr + 0.5)),
            },
            {"event": "pageshow", "nowMs": 260.0, "frame": 8, "persisted": True},
            {
                "event": "state", "nowMs": 262.0, "frame": 8,
                "flags": trl.FLAG_ACTIVE_MASK, "active": True, "suspended": False,
                "generation": 3, "captured": 0, "pressed": 0,
                "device": 1, "targetGeneration": 2,
                "width": int(math.floor(l_css_w * dpr + 0.5)),
                "height": int(math.floor(l_css_h * dpr + 0.5)),
            },
        ]
    else:
        env = {
            "emulated": False,
            "webdriver": False,
            "userAgent": (
                "Mozilla/5.0 (Linux; Android 14; 22041216C) "
                "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/151.0.7922.71 Mobile Safari/537.36"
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
        dpr = 2.625
        p_css_w, p_css_h = 412.0, 820.0
        l_css_w, l_css_h = 820.0, 412.0
        cancel_kind = "pointercancel"
        pause_evts = [
            {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": True},
            {
                "event": "state", "nowMs": 222.0, "frame": 8,
                "flags": trl.FLAG_SIZED, "active": False, "suspended": True,
                "generation": 3, "captured": 0, "pressed": 0,
                "device": 1, "targetGeneration": 2,
                "width": int(math.floor(l_css_w * dpr + 0.5)),
                "height": int(math.floor(l_css_h * dpr + 0.5)),
            },
            {"event": "visibilitychange", "nowMs": 260.0, "frame": 8, "hidden": False},
            {
                "event": "state", "nowMs": 262.0, "frame": 8,
                "flags": trl.FLAG_ACTIVE_MASK, "active": True, "suspended": False,
                "generation": 3, "captured": 0, "pressed": 0,
                "device": 1, "targetGeneration": 2,
                "width": int(math.floor(l_css_w * dpr + 0.5)),
                "height": int(math.floor(l_css_h * dpr + 0.5)),
            },
        ]

    pw = int(math.floor(p_css_w * dpr + 0.5))
    ph = int(math.floor(p_css_h * dpr + 0.5))
    lw = int(math.floor(l_css_w * dpr + 0.5))
    lh = int(math.floor(l_css_h * dpr + 0.5))

    events = [
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": profile,
         "width": pw, "height": ph, "cssWidth": p_css_w, "cssHeight": p_css_h, "dpr": dpr},
        {"event": "state", "nowMs": 25.0, "frame": 0, "flags": trl.FLAG_ACTIVE_MASK,
         "active": True, "suspended": False, "generation": 1, "captured": 0, "pressed": 0,
         "device": 1, "targetGeneration": 1, "width": pw, "height": ph},
        {"event": "present", "nowMs": 40.0, "frame": 1, "device": 1, "targetGeneration": 1, "width": pw, "height": ph},
        # 1. Clean portrait touch pair with canvas top offset
        _touch_evt("pointerdown", 60.0, 2, 1, 195.0, 414.0, css_w=p_css_w, css_h=p_css_h, dpr=dpr),
        {"event": "input", "nowMs": 62.0, "frame": 2, "generation": 1},
        _touch_evt("pointerup", 80.0, 3, 1, 196.0, 415.0, css_w=p_css_w, css_h=p_css_h, dpr=dpr),
        {"event": "present", "nowMs": 95.0, "frame": 4, "device": 1, "targetGeneration": 1, "width": pw, "height": ph},
        # 2. Explicit stale-pointer cancellation -> state clears capture & bumps generation
        _touch_evt("pointerdown", 110.0, 5, 2, 120.0, 300.0, css_w=p_css_w, css_h=p_css_h, dpr=dpr),
        {"event": cancel_kind, "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "flags": trl.FLAG_ACTIVE_MASK | trl.FLAG_CANCEL,
         "active": True, "suspended": False, "generation": 2, "captured": 0, "pressed": 0,
         "device": 1, "targetGeneration": 1, "width": pw, "height": ph},
        # 3. Orientation flip portrait -> landscape (targetGeneration 1 -> 2)
        {"event": "resize", "nowMs": 140.0, "frame": 6, "width": lw, "height": lh,
         "cssWidth": l_css_w, "cssHeight": l_css_h, "dpr": dpr},
        {"event": "state", "nowMs": 145.0, "frame": 6, "flags": trl.FLAG_ACTIVE_MASK,
         "active": True, "suspended": False, "generation": 3, "captured": 0, "pressed": 0,
         "device": 1, "targetGeneration": 2, "width": lw, "height": lh},
        {"event": "present", "nowMs": 160.0, "frame": 7, "device": 1, "targetGeneration": 2, "width": lw, "height": lh},
        # 4. Pause & resume cycle (visibilitychange on Android, pagehide/pageshow on iOS)
        *pause_evts,
        {"event": "present", "nowMs": 280.0, "frame": 9, "device": 1, "targetGeneration": 2, "width": lw, "height": lh},
        # 5. Fresh landscape touch AFTER cancel, rotation, and resume
        _touch_evt("pointerdown", 310.0, 10, 3, 370.0, 239.0, css_w=l_css_w, css_h=l_css_h, dpr=dpr),
        _touch_evt("pointerup", 330.0, 11, 3, 372.0, 240.0, css_w=l_css_w, css_h=l_css_h, dpr=dpr),
        {"event": "present", "nowMs": 350.0, "frame": 12, "device": 1, "targetGeneration": 2, "width": lw, "height": lh},
        # 6. Clean quit/release/stopped
        {"event": "quit", "nowMs": 390.0, "frame": 12, "reason": "button"},
        {"event": "release", "nowMs": 400.0, "frame": 12, "status": 0, "runtime": 0,
         "display": False, "state": False, "sourceReferences": 0},
        {"event": "stopped", "nowMs": 405.0, "frame": 12, "ok": True, "status": 0},
    ]

    return {
        "schema": schema,
        "matrixPin": matrix_pin,
        "browserTarget": target,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "environment": env,
        "events": events,
    }


class TouchRotationLifecycleTests(unittest.TestCase):
    def test_valid_android_chrome_and_ios_safari_logs_pass_bound_and_unbound(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)

            for target, pkg, schema in (
                ("android-chrome", "web/development/native", trl.LOG_SCHEMA),
                ("ios-safari", "web/shipping/managed", trl.SESSION_SCHEMA),
            ):
                with self.subTest(target=target, pkg=pkg, schema=schema):
                    rec = _make_valid_log(mpin, pkg, builds[pkg], target, schema=schema)
                    lp = root / f"{target}.json"
                    lpin = _write_json(lp, rec)

                    verdict = trl.verify_capture_log_file(lp, lpin, matrix_info=matrix_info)
                    self.assertEqual(verdict["status"], "PASSED")
                    self.assertTrue(verdict["matrixBound"])
                    self.assertEqual(verdict["lifecycle"]["orientationsSeen"], ["landscape", "portrait"])
                    self.assertEqual(verdict["lifecycle"]["finalTargetGeneration"], 2)
                    self.assertEqual(verdict["lifecycle"]["coordinateChecks"], 5)
                    self.assertEqual(verdict["lifecycle"]["pauseCyclesCompleted"], 1)

                    unbound = trl.verify_capture_log_file(lp, lpin)
                    self.assertEqual(unbound["status"], "PASSED")
                    self.assertFalse(unbound["matrixBound"])

    def test_touch_coordinate_and_dpr_scaling_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            base = _make_valid_log(mpin, pkg, builds[pkg], "ios-safari")

            def _first_down(rec: dict) -> dict:
                return next(e for e in rec["events"] if e["event"] == "pointerdown")

            mutations = [
                ("unscaled_1x_canvas_on_dpr3", lambda r: _first_down(r).update(cssWidth=1170.0, cssHeight=2220.0)),
                ("wrong_x_forgot_offset", lambda r: _first_down(r).update(left=10.0)),
                ("wrong_y_forgot_dpr", lambda r: _first_down(r).update(y=370)),
                ("out_of_bounds_negative_x", lambda r: _first_down(r).update(clientX=-5.0, x=-15)),
                ("out_of_bounds_ge_width", lambda r: _first_down(r).update(clientX=390.0, x=1170)),
                ("touch_dims_disagree_with_surface", lambda r: _first_down(r).update(width=390, height=740)),
                ("mouse_pointer_type", lambda r: _first_down(r).update(pointerType="mouse")),
                ("pen_pointer_type", lambda r: _first_down(r).update(pointerType="pen")),
                ("missing_coord_fields", lambda r: _first_down(r).pop("x")),
                ("zero_dpr", lambda r: r["events"][0].update(dpr=0.0)),
                ("nan_dpr", lambda r: r["events"][0].update(dpr=float("nan"))),
                ("huge_dpr", lambda r: r["events"][0].update(dpr=12.0)),
                ("bool_dpr", lambda r: r["events"][0].update(dpr=True)),
                ("square_startup_surface", lambda r: r["events"][0].update(width=600, height=600, cssWidth=200.0, cssHeight=200.0)),
                ("wasm32_pixel_overflow", lambda r: r["events"][0].update(width=40000, height=40000, cssWidth=40000.0, cssHeight=40000.0, dpr=1.0)),
                ("startup_dpr_css_mismatch", lambda r: r["events"][0].update(cssWidth=500.0)),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.verify_capture_log_data(bad, matrix_info=matrix_info)

            self.assertEqual(trl.verify_capture_log_data(base, matrix_info=matrix_info)["status"], "PASSED")

    def test_orientation_resize_invariants_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/development/native"
            base = _make_valid_log(mpin, pkg, builds[pkg], "android-chrome")

            def _idx_of(rec: dict, ev_name: str) -> int:
                return next(i for i, e in enumerate(rec["events"]) if e["event"] == ev_name)

            def _no_orientation_flip(r: dict) -> None:
                i = _idx_of(r, "resize")
                dpr = r["events"][0]["dpr"]
                w, h = int(math.floor(412.0 * dpr + 0.5)), int(math.floor(700.0 * dpr + 0.5))
                r["events"][i].update(width=w, height=h, cssWidth=412.0, cssHeight=700.0)
                for e in r["events"][i + 1:]:
                    if "width" in e:
                        e["width"], e["height"] = w, h
                    if "cssWidth" in e:
                        e["cssWidth"], e["cssHeight"] = 412.0, 700.0
                        e["x"] = math.floor((e["clientX"] - e["left"]) * w / 412.0)
                        e["y"] = math.floor((e["clientY"] - e["top"]) * h / 700.0)

            def _redundant_resize(r: dict) -> None:
                i = _idx_of(r, "resize")
                r["events"][i].update(
                    width=r["events"][0]["width"],
                    height=r["events"][0]["height"],
                    cssWidth=r["events"][0]["cssWidth"],
                    cssHeight=r["events"][0]["cssHeight"],
                )

            def _no_target_gen_bump(r: dict) -> None:
                i = _idx_of(r, "resize")
                for e in r["events"][i + 1:]:
                    if "targetGeneration" in e:
                        e["targetGeneration"] = 1

            def _stale_present_dims_after_resize(r: dict) -> None:
                i = _idx_of(r, "resize")
                r["events"][i + 2]["width"] = r["events"][0]["width"]
                r["events"][i + 2]["height"] = r["events"][0]["height"]

            def _present_before_resize_state(r: dict) -> None:
                i = _idx_of(r, "resize")
                r["events"][i + 1], r["events"][i + 2] = r["events"][i + 2], r["events"][i + 1]
                r["events"][i + 1]["nowMs"], r["events"][i + 2]["nowMs"] = 145.0, 160.0
                r["events"][i + 1]["frame"], r["events"][i + 2]["frame"] = 6, 7

            def _resize_leaks_capture(r: dict) -> None:
                i = _idx_of(r, "resize")
                r["events"][i + 1]["captured"] = 1

            mutations = [
                ("no_orientation_flip", _no_orientation_flip),
                ("redundant_resize", _redundant_resize),
                ("no_target_gen_bump", _no_target_gen_bump),
                ("stale_present_dims_after_resize", _stale_present_dims_after_resize),
                ("present_before_resize_state", _present_before_resize_state),
                ("resize_leaks_capture", _resize_leaks_capture),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.verify_capture_log_data(bad, matrix_info=matrix_info)

            self.assertEqual(trl.verify_capture_log_data(base, matrix_info=matrix_info)["status"], "PASSED")

    def test_pause_resume_and_stale_pointer_cancellation_negative_mutations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            ios_base = _make_valid_log(mpin, pkg, builds[pkg], "ios-safari")
            and_base = _make_valid_log(mpin, pkg, builds[pkg], "android-chrome")

            def _insert_present_while_paused(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("pagehide", "visibilitychange"))
                lw, lh = r["events"][idx + 1]["width"], r["events"][idx + 1]["height"]
                r["events"].insert(idx + 2, {
                    "event": "present", "nowMs": 235.0, "frame": 8,
                    "device": 1, "targetGeneration": 2, "width": lw, "height": lh,
                })

            def _insert_touch_while_paused(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("pagehide", "visibilitychange"))
                r["events"].insert(idx + 2, _touch_evt("pointerdown", 235.0, 8, 99, 200.0, 200.0, css_w=740.0, css_h=390.0, dpr=3.0))

            def _drop_suspended_state_ack(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("pagehide", "visibilitychange"))
                r["events"].pop(idx + 1)

            def _paused_state_keeps_visible_flag(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("pagehide", "visibilitychange"))
                r["events"][idx + 1]["flags"] = trl.FLAG_SIZED | trl.FLAG_VISIBLE

            def _drop_post_resume_state(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("pageshow", "visibilitychange") and e.get("hidden") is not True)
                r["events"].pop(idx + 1)

            def _non_persisted_pagehide_then_pageshow(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] == "pagehide")
                r["events"][idx]["persisted"] = False

            def _stale_pointerup_after_cancel(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("lostpointercapture", "pointercancel"))
                r["events"].insert(idx + 2, _touch_evt("pointerup", 125.0, 5, 2, 120.0, 300.0, css_w=390.0, css_h=740.0, dpr=3.0))

            def _overlapping_pointerdown(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] == "pointerdown")
                r["events"].insert(idx + 1, _touch_evt("pointerdown", 61.0, 2, 77, 150.0, 250.0, css_w=390.0, css_h=740.0, dpr=3.0))

            def _stray_pointerup_wrong_id(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] == "pointerup")
                r["events"][idx]["pointerId"] = 999

            def _cancel_uncaptured_pointer(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("lostpointercapture", "pointercancel"))
                r["events"][idx]["pointerId"] = 888

            def _cancel_state_leaks_pressed(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("lostpointercapture", "pointercancel"))
                r["events"][idx + 1]["pressed"] = 1

            def _cancel_state_no_gen_bump(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] in ("lostpointercapture", "pointercancel"))
                r["events"][idx + 1]["generation"] = 1

            def _stale_input_generation(r: dict) -> None:
                idx = next(i for i, e in enumerate(r["events"]) if e["event"] == "input")
                r["events"][idx]["generation"] = 0

            def _non_monotonic_timestamp(r: dict) -> None:
                r["events"][3]["nowMs"] = 10.0

            def _non_monotonic_frame(r: dict) -> None:
                r["events"][5]["frame"] = 1

            def _bool_as_int_frame(r: dict) -> None:
                r["events"][0]["frame"] = False

            ios_mutations = [
                ("present_while_pagehide_paused", _insert_present_while_paused),
                ("touch_while_pagehide_paused", _insert_touch_while_paused),
                ("drop_suspended_state_ack", _drop_suspended_state_ack),
                ("paused_state_keeps_visible_flag", _paused_state_keeps_visible_flag),
                ("drop_post_resume_state", _drop_post_resume_state),
                ("non_persisted_pagehide_then_pageshow", _non_persisted_pagehide_then_pageshow),
                ("stale_pointerup_after_lostpointercapture", _stale_pointerup_after_cancel),
                ("overlapping_pointerdown", _overlapping_pointerdown),
                ("stray_pointerup_wrong_id", _stray_pointerup_wrong_id),
                ("cancel_uncaptured_pointer", _cancel_uncaptured_pointer),
                ("cancel_state_leaks_pressed", _cancel_state_leaks_pressed),
                ("cancel_state_no_gen_bump", _cancel_state_no_gen_bump),
                ("stale_input_generation", _stale_input_generation),
                ("non_monotonic_timestamp", _non_monotonic_timestamp),
                ("non_monotonic_frame", _non_monotonic_frame),
                ("bool_as_int_frame", _bool_as_int_frame),
            ]
            for label, mutate in ios_mutations:
                with self.subTest(target="ios-safari", label=label):
                    bad = copy.deepcopy(ios_base)
                    mutate(bad)
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.verify_capture_log_data(bad, matrix_info=matrix_info)

            # Android visibilitychange pause-violation mutations
            for label, mutate in (
                ("present_while_hidden", _insert_present_while_paused),
                ("drop_suspended_ack", _drop_suspended_state_ack),
                ("stale_pointerup_after_pointercancel", _stale_pointerup_after_cancel),
            ):
                with self.subTest(target="android-chrome", label=label):
                    bad = copy.deepcopy(and_base)
                    mutate(bad)
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.verify_capture_log_data(bad, matrix_info=matrix_info)

            # Restored bases pass cleanly
            self.assertEqual(trl.verify_capture_log_data(ios_base, matrix_info=matrix_info)["status"], "PASSED")
            self.assertEqual(trl.verify_capture_log_data(and_base, matrix_info=matrix_info)["status"], "PASSED")

    def test_strict_json_console_parsing_symlinks_and_windows_drive_relative_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/managed"
            rec = _make_valid_log(mpin, pkg, builds[pkg], "ios-safari")
            log_file = root / "logs" / "ios.json"
            log_pin = _write_json(log_file, rec)

            # 1. Strict JSON: duplicate key, NaN, Infinity, -Infinity rejected even if pinned
            for label, raw in (
                ("dup_key", b'{"schema":"a","schema":"b"}\n'),
                ("nan", b'{"nowMs": NaN}\n'),
                ("inf", b'{"nowMs": Infinity}\n'),
                ("neg_inf", b'{"nowMs": -Infinity}\n'),
            ):
                with self.subTest(json_case=label):
                    fp = root / f"{label}.json"
                    fp.write_bytes(raw)
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.load_pinned_json(fp, _sha(raw))

            # 2. Console log parsing accepts Safari Inspector prefixed lines and rejects NaN / duplicate keys
            console_text = "\n".join(
                ["[Log] Safari Web Inspector attached"]
                + [f"[Log] NOVA_WEB {json.dumps(e, sort_keys=True)}" for e in rec["events"]]
            ).encode("utf-8")
            con_path = root / "safari_console.log"
            con_path.write_bytes(console_text)
            verdict = trl.verify_console_log_file(con_path, _sha(console_text), target="ios-safari")
            self.assertEqual(verdict["status"], "PASSED")

            with self.assertRaises(trl.TouchRotationLifecycleError):
                trl.parse_nova_web_console_log('[Log] NOVA_WEB {"event":"startup","nowMs":NaN}\n')
            with self.assertRaises(trl.TouchRotationLifecycleError):
                trl.parse_nova_web_console_log('[Log] NOVA_WEB {"event":"a","event":"b"}\n')

            # 3. Windows drive-relative paths & traversal rejected
            for bad_cli in ("C:ios.json", "d:logs/ios.json", "ios.json\x00"):
                with self.subTest(bad_cli=bad_cli):
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.reject_drive_relative_path(bad_cli)

            for bad_member in (
                "C:ios.json",
                "C:/ios.json",
                "logs/C:ios.json",
                "logs\\ios.json",
                "../ios.json",
                "logs/%2e%2e/ios.json",
                "/abs/ios.json",
                "logs//ios.json",
            ):
                with self.subTest(bad_member=bad_member):
                    with self.assertRaises(trl.TouchRotationLifecycleError):
                        trl.resolve_safe_member_path(root, bad_member)

            # 4. Pre-.resolve() symlink rejection via mocked lstat
            fake_link = mock.MagicMock()
            fake_link.st_mode = stat.S_IFLNK | 0o777
            fake_link.st_file_attributes = 0
            with mock.patch.object(Path, "lstat", return_value=fake_link):
                with self.assertRaises(trl.TouchRotationLifecycleError):
                    trl.load_pinned_json(log_file, log_pin)
                with self.assertRaises(trl.TouchRotationLifecycleError):
                    trl.resolve_safe_member_path(root, "logs/ios.json")

            # 5. Real Windows NTFS directory junction test
            if os.name == "nt":
                junction_dir = root / "junction_logs"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_dir), str(root / "logs")],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    try:
                        with self.assertRaises(trl.TouchRotationLifecycleError):
                            trl.resolve_safe_member_path(junction_dir, "ios.json")
                        with self.assertRaises(trl.TouchRotationLifecycleError):
                            trl.resolve_safe_member_path(root, "junction_logs/ios.json")
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction_dir)],
                                       capture_output=True, text=True, check=False)

    def test_cli_subcommands_manifest_blocking_and_overwrite_protection(self):
        script = _HERE / "check_touch_rotation_lifecycle.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/managed"
            and_path = root / "logs" / "android.json"
            ios_path = root / "logs" / "ios.json"
            and_rec = _make_valid_log(mpin, pkg, builds[pkg], "android-chrome")
            ios_rec = _make_valid_log(mpin, pkg, builds[pkg], "ios-safari")
            and_pin = _write_json(and_path, and_rec)
            ios_pin = _write_json(ios_path, ios_rec)

            # 1. check-log passes (exit 0)
            r_log = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-log",
                    "--log", str(ios_path), "--log-pin", ios_pin,
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_log.returncode, 0, r_log.stderr)
            self.assertEqual(json.loads(r_log.stdout)["status"], "PASSED")

            # 2. check-console passes (exit 0)
            con_bytes = ("\n".join(f"NOVA_WEB {json.dumps(e)}" for e in and_rec["events"]) + "\n").encode("utf-8")
            con_file = root / "android_console.log"
            con_file.write_bytes(con_bytes)
            r_con = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-console",
                    "--log", str(con_file), "--log-pin", _sha(con_bytes),
                    "--target", "android-chrome",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_con.returncode, 0, r_con.stderr)
            self.assertEqual(json.loads(r_con.stdout)["status"], "PASSED")

            # 3. check-manifest with single target + --require-both-targets -> BLOCKED (exit 2)
            partial = root / "partial.json"
            partial_pin = _write_json(partial, {
                "schema": trl.MANIFEST_SCHEMA,
                "logs": [{"file": "logs/android.json", "sha256": and_pin}],
            })
            r_blocked = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-manifest",
                    "--manifest", str(partial), "--manifest-pin", partial_pin,
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--require-both-targets",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_blocked.returncode, 2, r_blocked.stderr)
            self.assertEqual(json.loads(r_blocked.stdout)["verdict"], "BLOCKED")

            # 4. check-manifest with both targets -> PASSED (exit 0) + writes --out
            full = root / "full.json"
            full_pin = _write_json(full, {
                "schema": trl.MANIFEST_SCHEMA,
                "logs": [
                    {"file": "logs/android.json", "sha256": and_pin, "browserTarget": "android-chrome", "packageKey": pkg},
                    {"file": "logs/ios.json", "sha256": ios_pin, "browserTarget": "ios-safari", "packageKey": pkg},
                ],
            })
            out_file = root / "out" / "verdict.json"
            r_pass = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-manifest",
                    "--manifest", str(full), "--manifest-pin", full_pin,
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--require-both-targets",
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_pass.returncode, 0, r_pass.stderr)
            self.assertTrue(out_file.is_file())
            self.assertEqual(json.loads(out_file.read_text(encoding="utf-8"))["verdict"], "PASSED")

            # 5. Overwriting --out and Windows drive-relative CLI path rejected (exit 1)
            r_ow = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-log",
                    "--log", str(ios_path), "--log-pin", ios_pin,
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_ow.returncode, 1)

            r_drive = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-log",
                    "--log", "C:ios.json", "--log-pin", ios_pin,
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_drive.returncode, 1)

    def test_real_frozen_b3_matrix_binds_when_present(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        matrix_info = vm.load_frozen_web_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        pkg = "web/shipping/managed"
        rec = _make_valid_log(_REAL_MATRIX_PIN, pkg, matrix_info["builds"][pkg], "ios-safari")
        verdict = trl.verify_capture_log_data(rec, matrix_info=matrix_info)
        self.assertEqual(verdict["status"], "PASSED")
        self.assertTrue(verdict["matrixBound"])


if __name__ == "__main__":
    unittest.main()
