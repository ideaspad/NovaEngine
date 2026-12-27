"""Offline regression and negative tests for LBSHIP-05 mobile browser verification."""
from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
import urllib.request

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import run_android_chrome
import verify_mobile as vm

_REAL_MATRIX = Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json")
_REAL_MATRIX_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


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
            "userAgent": "Mozilla/5.0 (Linux; Android 14; 22041216C) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/151.0.7922.71 Mobile Safari/537.36",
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
            "userAgent": "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1",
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
        if not rel.endswith((".br", ".gz"))
    ]

    events = [
        {"event": "application", "nowMs": 10.0, "frame": 0, "appBuildId": build["buildId"], "abi": abi, "status": 0},
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": profile, "width": 360, "height": 640, "dpr": 3.0},
        {"event": "state", "nowMs": 25.0, "frame": 0, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "present", "nowMs": 40.0, "frame": 1, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        # Touch input switches red -> green
        {"event": "pointerdown", "nowMs": 60.0, "frame": 2, "pointerType": "touch", "pointerId": 1},
        {"event": "pointerup", "nowMs": 80.0, "frame": 3, "pointerType": "touch", "pointerId": 1},
        {"event": "present", "nowMs": 95.0, "frame": 4, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        # Touch cancel revokes capture cleanly
        {"event": "pointerdown", "nowMs": 110.0, "frame": 5, "pointerType": "touch", "pointerId": 2},
        {"event": "pointercancel", "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        # Rotation portrait -> landscape
        {"event": "resize", "nowMs": 140.0, "frame": 6, "width": 640, "height": 360, "dpr": 3.0},
        {"event": "state", "nowMs": 145.0, "frame": 6, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 160.0, "frame": 7, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        # Page background hide & resume
        {"event": "visibilitychange", "nowMs": 180.0, "frame": 8, "hidden": True},
        {"event": "state", "nowMs": 182.0, "frame": 8, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": False},
        {"event": "state", "nowMs": 222.0, "frame": 8, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 240.0, "frame": 9, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        # WebGL2 context loss & recovery -> device 2 -> next touch switches green -> red
        {"event": "webglcontextlost", "nowMs": 260.0, "frame": 10},
        {"event": "state", "nowMs": 262.0, "frame": 10, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "webglcontextrestored", "nowMs": 300.0, "frame": 10},
        {"event": "state", "nowMs": 305.0, "frame": 10, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 320.0, "frame": 11, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "pointerdown", "nowMs": 340.0, "frame": 12, "pointerType": "touch", "pointerId": 3},
        {"event": "pointerup", "nowMs": 355.0, "frame": 13, "pointerType": "touch", "pointerId": 3},
        {"event": "present", "nowMs": 370.0, "frame": 14, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        # Clean quit & release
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


class MobileWebVerificationTests(unittest.TestCase):
    def test_full_gate_passes_only_with_both_targets_and_all_four_packages(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            specs = []
            for target in vm.REQUIRED_TARGETS:
                for pkg_key in vm.REQUIRED_PACKAGES:
                    sp = root / f"{target}_{pkg_key.replace('/', '_')}.json"
                    spin = _write_json(sp, _make_valid_session(mpin, pkg_key, builds[pkg_key], target))
                    specs.append((sp, spin))

            # Android-only must remain BLOCKED (exit 2)
            android_only = [s for s in specs if "android-chrome" in s[0].name]
            partial = vm.verify_gate(mpath, mpin, android_only)
            self.assertEqual(partial["verdict"], "BLOCKED")
            self.assertIn("ios-safari", partial["missing"])
            self.assertNotIn("android-chrome", partial["missing"])

            # Both targets & all 4 packages PASS
            full = vm.verify_gate(mpath, mpin, specs)
            self.assertEqual(full["verdict"], "PASSED")
            self.assertEqual(full["verifiedCount"], 8)
            self.assertEqual(full["missing"], {})

    def test_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            base = _make_valid_session(mpin, pkg, builds[pkg], "android-chrome")

            def check_rejects(label: str, mutator):
                bad = copy.deepcopy(base)
                mutator(bad)
                sp = root / f"bad_{label}.json"
                spin = _write_json(sp, bad)
                with self.assertRaises(vm.MobileWebError, msg=f"expected rejection for {label}"):
                    vm.verify_session(info, sp, spin)

            check_rejects("emulated_true", lambda s: s["environment"].update(emulated=True))
            check_rejects("desktop_ua", lambda s: s["environment"].update(userAgent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/159.0"))
            check_rejects("headless_ua", lambda s: s["environment"].update(userAgent="Mozilla/5.0 (Linux; Android 14) HeadlessChrome/159.0"))
            check_rejects("swiftshader", lambda s: s["environment"].update(webglRenderer="ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device))"))
            check_rejects("zero_touch", lambda s: s["environment"].update(maxTouchPoints=0))
            check_rejects("emulator_serial", lambda s: s["environment"].update(deviceId="emulator-5554"))
            check_rejects("swapped_file_digest", lambda s: s["httpResponses"][0].update(sha256="0" * 64))
            check_rejects("extra_unpinned_file", lambda s: s["httpResponses"].append({"path": "hack.js", "status": 200, "bytes": 1, "sha256": "1" * 64}))
            check_rejects("shipping_sources_served", lambda s: s["httpResponses"].append({"path": "p/sources.json", "status": 200, "bytes": 1, "sha256": "1" * 64}))
            check_rejects("shipping_exposes_inspect", lambda s: s["observation"].update(novaInspectPresent=True))
            check_rejects("mouse_pointer_instead_of_touch", lambda s: [e.update(pointerType="mouse") for e in s["events"] if e["event"] == "pointerdown"])
            check_rejects("missing_touch_cancel", lambda s: s.__setitem__("events", [e for e in s["events"] if e["event"] != "pointercancel"]))
            check_rejects("no_orientation_flip", lambda s: [e.update(width=360, height=700) for e in s["events"] if e["event"] == "resize"])
            check_rejects("missing_visibility_cycle", lambda s: s.__setitem__("events", [e for e in s["events"] if e["event"] != "visibilitychange"]))
            check_rejects("missing_context_loss", lambda s: s.__setitem__("events", [e for e in s["events"] if e["event"] not in ("webglcontextlost", "webglcontextrestored")]))
            check_rejects("same_device_after_loss", lambda s: [e.update(device=1) for e in s["events"] if "device" in e])
            check_rejects("bool_as_int_frame", lambda s: s["events"][0].update(frame=False))
            check_rejects("bool_as_int_status", lambda s: s["events"][0].update(status=False))
            check_rejects("leaked_source_refs", lambda s: [e.update(sourceReferences=1) for e in s["events"] if e["event"] == "release"])
            check_rejects("server_not_closed", lambda s: s.update(serverClosed=False))

            # Duplicate key JSON rejected even if pinned
            dup_path = root / "dup.json"
            dup_bytes = b'{"schema":"nova.platform.mobile_web.session.v1","schema":"dup"}\n'
            dup_path.write_bytes(dup_bytes)
            with self.assertRaises(vm.MobileWebError):
                vm.verify_session(info, dup_path, _sha(dup_bytes))

            # Restored original passes cleanly
            ok_path = root / "restored.json"
            ok_pin = _write_json(ok_path, base)
            verdict = vm.verify_session(info, ok_path, ok_pin)
            self.assertEqual(verdict["status"], "PASSED")

    def test_pinned_in_memory_server_serves_exact_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/native"
            pkg_dir = root / "pkg"
            app = pkg_dir / "app"
            (app / "p").mkdir(parents=True)
            (app / "q").mkdir(parents=True)
            contents = {
                "index.html": b"<html></html>",
                "main.js": b"export {};",
                "bootstrap.js": b"boot-shipping-native",
                "nova.js": b"nova-js",
                "nova.wasm": b"nova-wasm",
                "p/delivery.json": b"p-del-shipping",
                "p/catalog.json": b"p-cat-shipping",
                "p/startup.pack": b"p-start",
                "p/onDemand.pack": b"p-ondemand",
                "q/delivery.json": b"q-del-shipping",
                "q/catalog.json": b"q-cat-shipping",
                "q/startup.pack": b"q-start",
                "q/onDemand.pack": b"q-ondemand",
            }
            for rel, data in contents.items():
                (app / rel).write_bytes(data)
            # Re-pin receipt to actual receipt bytes
            receipt_bytes = b'{"schema":"nova.platform.app.v1"}\n'
            (pkg_dir / "receipt.json").write_bytes(receipt_bytes)
            builds[pkg]["receipt"] = _sha(receipt_bytes)
            mpin = _write_json(mpath, {"builds": builds})
            info = vm.load_frozen_web_matrix(mpath, mpin)

            _, store = run_android_chrome.load_pinned_app_tree(info, pkg, pkg_dir)
            server, thread, log, port = run_android_chrome.start_pinned_server(store)
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{port}/nova.wasm") as resp:
                    self.assertEqual(resp.status, 200)
                    self.assertEqual(resp.headers["Content-Type"], "application/wasm")
                    self.assertEqual(resp.read(), b"nova-wasm")
            finally:
                server.shutdown()
                server.server_close()
                thread.join(timeout=5.0)
            self.assertEqual(len(log), 1)
            self.assertEqual(log[0]["sha256"], _sha(b"nova-wasm"))

    def test_real_frozen_b3_matrix_binds_when_present(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        info = vm.load_frozen_web_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        self.assertEqual(set(info["builds"].keys()), set(vm.REQUIRED_PACKAGES))
        # Empty session set against real b3 matrix must report BLOCKED for both mobile targets
        gate = vm.verify_gate(_REAL_MATRIX, _REAL_MATRIX_PIN, [])
        self.assertEqual(gate["verdict"], "BLOCKED")
        self.assertEqual(set(gate["missing"].keys()), set(vm.REQUIRED_TARGETS))

    def test_verify_mobile_cli_exit_codes(self):
        import subprocess
        script = _HERE / "verify_mobile.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            r_mat = subprocess.run([sys.executable, "-B", str(script), "check-matrix",
                                    "--matrix", str(mpath), "--matrix-pin", mpin],
                                   capture_output=True, text=True, check=False)
            self.assertEqual(r_mat.returncode, 0, r_mat.stderr)
            r_blocked = subprocess.run([sys.executable, "-B", str(script), "verify-gate",
                                        "--matrix", str(mpath), "--matrix-pin", mpin],
                                       capture_output=True, text=True, check=False)
            self.assertEqual(r_blocked.returncode, 2)
            r_bad = subprocess.run([sys.executable, "-B", str(script), "check-matrix",
                                    "--matrix", str(mpath), "--matrix-pin", "0" * 64],
                                   capture_output=True, text=True, check=False)
            self.assertEqual(r_bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
