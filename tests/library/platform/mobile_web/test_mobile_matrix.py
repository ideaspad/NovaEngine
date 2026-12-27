"""Unit, negative/tamper, security, and live-b3 tests for check_mobile_matrix.py."""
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

import check_mobile_matrix as cmm
import check_screenshots as cs
import verify_mobile as vm

_REAL_MATRIX = cmm.DEFAULT_FROZEN_B3_MATRIX
_REAL_MATRIX_PIN = cmm.DEFAULT_FROZEN_B3_PIN


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _make_canvas_png(width: int, height: int, *, color: str, alpha: int = 255) -> bytes:
    buf = bytearray(width * height * 4)
    buf[3::4] = b"\xff" * (width * height)
    sr, sg, sb, sa = cs.expected_swatch_rgba(color, alpha)
    side = min(width, height) / 2.0
    x0 = math.floor(width / 2.0 - side / 2.0)
    x1 = math.ceil(width / 2.0 + side / 2.0)
    y0 = math.floor(height / 2.0 - side / 2.0)
    y1 = math.ceil(height / 2.0 + side / 2.0)
    for y in range(max(0, y0), min(height, y1)):
        for x in range(max(0, x0), min(width, x1)):
            off = 4 * (y * width + x)
            buf[off] = sr
            buf[off + 1] = sg
            buf[off + 2] = sb
            buf[off + 3] = sa
    return cs.encode_png_rgba(width, height, bytes(buf))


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
            "deviceId": "ios-udid-01",
            "osVersion": "iOS 18.2",
            "browserVersion": "Safari 18.2",
            "webglVendor": "Apple Inc.",
            "webglRenderer": "Apple GPU",
        }

    http = [
        {"path": rel, "status": 200, "bytes": 128, "sha256": digest}
        for rel, digest in sorted(build["files"].items())
    ]

    events = [
        {"event": "application", "nowMs": 10.0, "frame": 0, "appBuildId": build["buildId"], "abi": abi, "status": 0},
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": profile, "width": 360, "height": 640, "dpr": 3.0},
        {"event": "state", "nowMs": 25.0, "frame": 0, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "present", "nowMs": 40.0, "frame": 1, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "pointerdown", "nowMs": 60.0, "frame": 2, "pointerType": "touch", "pointerId": 1},
        {"event": "pointerup", "nowMs": 80.0, "frame": 3, "pointerType": "touch", "pointerId": 1},
        {"event": "present", "nowMs": 95.0, "frame": 4, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "pointerdown", "nowMs": 110.0, "frame": 5, "pointerType": "touch", "pointerId": 2},
        {"event": "pointercancel", "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "resize", "nowMs": 140.0, "frame": 6, "width": 640, "height": 360, "dpr": 3.0},
        {"event": "state", "nowMs": 145.0, "frame": 6, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 160.0, "frame": 7, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "visibilitychange", "nowMs": 180.0, "frame": 8, "hidden": True},
        {"event": "state", "nowMs": 182.0, "frame": 8, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": False},
        {"event": "state", "nowMs": 222.0, "frame": 8, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 240.0, "frame": 9, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "webglcontextlost", "nowMs": 260.0, "frame": 10},
        {"event": "state", "nowMs": 262.0, "frame": 10, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "webglcontextrestored", "nowMs": 300.0, "frame": 10},
        {"event": "state", "nowMs": 305.0, "frame": 10, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 320.0, "frame": 11, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "pointerdown", "nowMs": 340.0, "frame": 12, "pointerType": "touch", "pointerId": 3},
        {"event": "pointerup", "nowMs": 355.0, "frame": 13, "pointerType": "touch", "pointerId": 3},
        {"event": "present", "nowMs": 370.0, "frame": 14, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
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
    # Use distinct realistic device dimensions per OS target so PNG digests never collide across OSes.
    if target == "android-chrome":
        p_w, p_h = 36, 64
        l_w, l_h = 64, 36
    else:
        p_w, p_h = 40, 72
        l_w, l_h = 72, 40

    portrait_red_bytes = _make_canvas_png(p_w, p_h, color="red")
    landscape_green_bytes = _make_canvas_png(l_w, l_h, color="green")

    p_file = cell_dir / "portrait_red.png"
    l_file = cell_dir / "landscape_green.png"
    p_file.write_bytes(portrait_red_bytes)
    l_file.write_bytes(landscape_green_bytes)

    manifest = {
        "schema": "nova.platform.mobile_web.screenshots.v1",
        "browserTarget": target,
        "packageKey": pkg_key,
        "matrixPin": matrix_pin,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "requireBothOrientations": True,
        "requireBothColors": True,
        "shots": [
            {
                "name": "portrait_red",
                "file": "portrait_red.png",
                "sha256": _sha(portrait_red_bytes),
                "expectedColor": "red",
                "orientation": "portrait",
                "viewport": {"width": p_w, "height": p_h},
                "rect": {"left": 0, "top": 0, "width": p_w, "height": p_h},
            },
            {
                "name": "landscape_green",
                "file": "landscape_green.png",
                "sha256": _sha(landscape_green_bytes),
                "expectedColor": "green",
                "orientation": "landscape",
                "viewport": {"width": l_w, "height": l_h},
                "rect": {"left": 0, "top": 0, "width": l_w, "height": l_h},
            },
        ],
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


class MobileMatrixAggregatorTests(unittest.TestCase):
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
