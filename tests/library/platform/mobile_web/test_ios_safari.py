"""Offline unit and negative tests for LBSHIP-05 physical iOS Safari harness."""
from __future__ import annotations

import contextlib
import copy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error
import urllib.request

_HERE = Path(__file__).resolve().parent
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import run_ios_safari as ios_safari
import verify_mobile as vm
from historical_inputs import web_inputs

_REAL_MATRIX, _REAL_MATRIX_PIN = web_inputs()

_IPHONE_SAFARI_UA = (
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
)
_IPAD_SAFARI_UA = (
    "Mozilla/5.0 (iPad; CPU OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
)
_IOS_CHROME_UA = (
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/131.0.6778.73 Mobile/15E148 Safari/604.1"
)
_IOS_FIREFOX_UA = (
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) FxiOS/133.0 Mobile/15E148 Safari/605.1.15"
)
_IOS_EDGE_UA = (
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) EdgiOS/131.0.2903.70 Mobile/15E148 Safari/605.1.15"
)
_IOS_OPERA_UA = (
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) OPiOS/5.3.0 Mobile/15E148 Safari/604.1"
)
_MAC_SAFARI_UA = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Safari/605.1.15"
)
_ANDROID_CHROME_UA = (
    "Mozilla/5.0 (Linux; Android 14; Pixel 8) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.6778.73 Mobile Safari/537.36"
)
_SIMULATOR_UA = (
    "Mozilla/5.0 (iPhone Simulator; CPU iPhone OS 18_2 like Mac OS X) "
    "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _package_file_bytes(profile: str, lang: str) -> dict[str, bytes]:
    contents = {
        "index.html": f"<!doctype html><title>{profile}-{lang}</title>".encode(),
        "main.js": f"export const mode = '{profile}/{lang}';\n".encode(),
        "bootstrap.js": f"boot-{profile}-{lang}".encode(),
        "p/delivery.json": f'{{"slot":"p","profile":"{profile}"}}'.encode(),
        "p/catalog.json": f'{{"rev":"p","profile":"{profile}"}}'.encode(),
        "p/startup.pack": b"p-start-bytes",
        "p/onDemand.pack": b"p-ondemand-bytes",
        "q/delivery.json": f'{{"slot":"q","profile":"{profile}"}}'.encode(),
        "q/catalog.json": f'{{"rev":"q","profile":"{profile}"}}'.encode(),
        "q/startup.pack": b"q-start-bytes",
        "q/onDemand.pack": b"q-ondemand-bytes",
    }
    if profile == "development":
        contents["p/sources.json"] = b'{"slot":"p","sources":[]}'
        contents["q/sources.json"] = b'{"slot":"q","sources":[]}'
    if lang == "native":
        contents["nova.js"] = b"export function bootNative() {}\n"
        contents["nova.wasm"] = b"\x00asm\x01\x00\x00\x00native"
    else:
        contents["_framework/dotnet.js"] = b"export function bootManaged() {}\n"
        contents["_framework/dotnet.native.wasm"] = b"\x00asm\x01\x00\x00\x00managed"
    return contents


def _make_matrix_and_unpacked(root: Path, pkg_key: str = "web/shipping/native") -> tuple[Path, str, dict, Path]:
    builds = {}
    kit = _sha(b"frozen-b3-kit")
    unpacked_dir = root / "unpacked"
    for key in vm.REQUIRED_PACKAGES:
        _, profile, lang = key.split("/")
        raw_files = _package_file_bytes(profile, lang)
        file_digests = {rel: _sha(data) for rel, data in raw_files.items()}
        receipt_bytes = f'{{"schema":"nova.platform.app.v1","pkg":"{key}"}}\n'.encode()
        c_build = _sha(f"content-build-{profile}".encode())
        compat = _sha(f"compat-{profile}".encode())
        builds[key] = {
            "target": "web",
            "profile": profile,
            "language": lang,
            "kit": kit,
            "buildId": _sha(f"app-{key}".encode()),
            "receipt": _sha(receipt_bytes),
            "files": file_digests,
            "content": {
                "p": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": file_digests["p/catalog.json"],
                    "delivery": file_digests["p/delivery.json"],
                },
                "q": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": file_digests["q/catalog.json"],
                    "delivery": file_digests["q/delivery.json"],
                },
            },
        }
        if key == pkg_key:
            (unpacked_dir / "app").mkdir(parents=True, exist_ok=True)
            (unpacked_dir / "receipt.json").write_bytes(receipt_bytes)
            for rel, data in raw_files.items():
                dest = unpacked_dir / "app" / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)

    matrix_path = root / "matrix.json"
    matrix_pin = _write_json(matrix_path, {"builds": builds})
    return matrix_path, matrix_pin, builds, unpacked_dir


def _make_valid_events(build: dict) -> list[dict]:
    profile = build["profile"]
    lang = build["language"]
    abi = 1 if profile == "development" else 3
    managed = lang == "managed"
    p_rev = build["content"]["p"]["contentRevision"]
    q_rev = build["content"]["q"]["contentRevision"]
    c_build = build["content"]["p"]["buildId"]
    return [
        {"event": "application", "nowMs": 10.0, "frame": 0, "appBuildId": build["buildId"], "abi": abi, "status": 0},
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": profile, "width": 390, "height": 844, "dpr": 3.0},
        {"event": "state", "nowMs": 25.0, "frame": 0, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 390, "height": 844},
        {"event": "present", "nowMs": 40.0, "frame": 1, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 390, "height": 844},
        {"event": "pointerdown", "nowMs": 60.0, "frame": 2, "pointerType": "touch", "pointerId": 1},
        {"event": "pointerup", "nowMs": 80.0, "frame": 3, "pointerType": "touch", "pointerId": 1},
        {"event": "present", "nowMs": 95.0, "frame": 4, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 390, "height": 844},
        {"event": "pointerdown", "nowMs": 110.0, "frame": 5, "pointerType": "touch", "pointerId": 2},
        {"event": "pointercancel", "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 390, "height": 844},
        {"event": "resize", "nowMs": 140.0, "frame": 6, "width": 844, "height": 390, "dpr": 3.0},
        {"event": "state", "nowMs": 145.0, "frame": 6, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "present", "nowMs": 160.0, "frame": 7, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "visibilitychange", "nowMs": 180.0, "frame": 8, "hidden": True},
        {"event": "state", "nowMs": 182.0, "frame": 8, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": False},
        {"event": "state", "nowMs": 222.0, "frame": 8, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "present", "nowMs": 240.0, "frame": 9, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "webglcontextlost", "nowMs": 260.0, "frame": 10},
        {"event": "state", "nowMs": 262.0, "frame": 10, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "webglcontextrestored", "nowMs": 300.0, "frame": 10},
        {"event": "state", "nowMs": 305.0, "frame": 10, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 2, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "present", "nowMs": 320.0, "frame": 11, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "pointerdown", "nowMs": 340.0, "frame": 12, "pointerType": "touch", "pointerId": 3},
        {"event": "pointerup", "nowMs": 355.0, "frame": 13, "pointerType": "touch", "pointerId": 3},
        {"event": "present", "nowMs": 370.0, "frame": 14, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 844, "height": 390},
        {"event": "quit", "nowMs": 400.0, "frame": 14, "reason": "button"},
        {"event": "release", "nowMs": 410.0, "frame": 14, "status": 0, "runtime": 0, "display": False, "state": False, "sourceReferences": 0},
        {"event": "stopped", "nowMs": 415.0, "frame": 14, "ok": True, "status": 0},
    ]


def _http_get(url: str, ua: str | None = _IPHONE_SAFARI_UA, method: str = "GET") -> tuple[int, dict[str, str], bytes]:
    headers = {}
    if ua is not None:
        headers["User-Agent"] = ua
    req = urllib.request.Request(url, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=5.0) as resp:
            return resp.status, dict(resp.headers.items()), resp.read()
    except urllib.error.HTTPError as err:
        with err:
            return err.code, dict(err.headers.items()), err.read()


class OfflineSafariAssemblyTests(unittest.TestCase):
    def _inputs(self, root, pkg="web/shipping/native", *, browser_version=None):
        from test_mobile_web import _fixed_canvas_events

        matrix, matrix_pin, builds, _ = _make_matrix_and_unpacked(root, pkg)
        info = vm.load_frozen_web_matrix(matrix, matrix_pin)
        build = builds[pkg]
        device = {"deviceId": "00008120-00AABBCCDDEEFF01", "deviceModel": "iPhone 15", "osVersion": "iOS 18.2"}
        if browser_version is not None:
            device["browserVersion"] = browser_version
        _, profile, language = pkg.split("/")
        contents = _package_file_bytes(profile, language)
        responses = [dict(path=p, status=200, bytes=len(contents[p]), sha256=h)
                     for p, h in build["files"].items()]
        meta = dict(server_closed=True, observed_user_agents=[_IPHONE_SAFARI_UA])
        cap = ios_safari.build_http_capture(info, pkg, device, responses, **meta)
        template = ios_safari.build_session_template(info, pkg, device, responses, **meta)
        self.assertEqual(template["observation"]["rotation"], [])
        events, rotation = _fixed_canvas_events(_make_valid_events(build))
        template["environment"].update(maxTouchPoints=5, webglVendor="Apple Inc.", webglRenderer="Apple GPU")
        template["observation"].update(novaInspectPresent=profile == "development", rotation=rotation)
        args = ["assemble", "--matrix", str(matrix), "--matrix-pin", matrix_pin, "--package-key", pkg]
        for name, obj in (("capture", cap), ("observations", template)):
            path = root / (name + ".json")
            args.extend(["--" + name, str(path), "--" + name + "-pin", _write_json(path, obj)])
        console = root / "console export.log"
        console.write_bytes(("[Log] Safari Web Inspector connected\n" + "".join(
            f"[Log] NOVA_WEB {json.dumps(e)}\n" for e in events)).encode())
        return info, args + ["--console", str(console), "--console-pin", _sha(console.read_bytes()),
                             "--out", str(root / "assembled.json")]

    def test_offline_assembly_fixed_canvas_preserves_pins_and_never_serves(self):
        for key in vm.REQUIRED_PACKAGES:
            with self.subTest(key=key), tempfile.TemporaryDirectory() as tmp:
                info, args = self._inputs(Path(tmp), key)
                out, stdout = Path(args[-1]), io.StringIO()
                with mock.patch.object(ios_safari, "start_pinned_server", side_effect=AssertionError), \
                        contextlib.redirect_stdout(stdout):
                    self.assertEqual(ios_safari.main(args), 0)
                receipt = json.loads(stdout.getvalue())
                pin = _sha(out.read_bytes())
                self.assertEqual(receipt["sessionPin"], pin)
                for name in ("matrix", "capture", "observations", "console"):
                    self.assertEqual(receipt[name + "Pin"], args[args.index("--" + name + "-pin") + 1])
                self.assertEqual(vm.verify_session(info, out, pin)["packageKey"], key)
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(ios_safari.main(args), 1)
                self.assertEqual(_sha(out.read_bytes()), pin)

    def test_offline_assembly_respects_explicit_browser_version_from_capture(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            version = "Safari 18.2.1"
            _, args = self._inputs(Path(tmp), browser_version=version)
            self.assertEqual(ios_safari.main(args), 0)
            self.assertEqual(json.loads(Path(args[-1]).read_bytes())["environment"]["browserVersion"], version)

    def test_offline_assembly_binds_declared_desktop_zip_and_actual_lengths(self):
        import zipfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            key = "web/shipping/native"
            _, args = self._inputs(root, key)
            matrix_path = Path(args[args.index("--matrix") + 1])
            matrix = json.loads(matrix_path.read_bytes())
            archive = root / "packages" / "web-shipping-native.zip"
            archive.parent.mkdir(exist_ok=True)
            members = _package_file_bytes("shipping", "native")
            build = matrix["builds"][key]
            receipt = next(p for p in root.rglob("receipt.json") if _sha(p.read_bytes()) == build["receipt"])
            with zipfile.ZipFile(archive, "x") as z:
                z.writestr("receipt.json", receipt.read_bytes())
                for rel, data in members.items():
                    z.writestr("app/" + rel, data)
            matrix["archives"] = {key: {"file": archive.name, "size": archive.stat().st_size,
                                         "sha256": _sha(archive.read_bytes())}}
            pin = _write_json(matrix_path, matrix)
            args[args.index("--matrix-pin") + 1] = pin
            info = vm.load_frozen_web_matrix(matrix_path, pin)
            good = {}
            for kind in ("capture", "observations"):
                path = Path(args[args.index("--" + kind) + 1])
                good[kind] = json.loads(path.read_bytes())
                good[kind]["matrixPin"] = pin

            def assemble(bad_size=False):
                for kind, doc in good.items():
                    value = copy.deepcopy(doc)
                    if bad_size:
                        value["httpResponses"][0]["bytes"] += 1
                    path = Path(args[args.index("--" + kind) + 1])
                    args[args.index("--" + kind + "-pin") + 1] = _write_json(path, value)
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    return ios_safari.main(args)

            self.assertEqual(assemble(bad_size=True), 1)
            self.assertFalse(Path(args[-1]).exists())
            self.assertEqual(assemble(), 0)
            output = Path(args[-1])
            digest = _sha(output.read_bytes())
            self.assertEqual(vm.verify_session(info, output, digest)["packageKey"], key)
            changed = json.loads(output.read_bytes())
            changed["httpResponses"][0]["bytes"] += 1
            altered = root / "altered.json"
            with self.assertRaisesRegex(vm.MobileWebError, "HTTP byte count mismatch"):
                vm.verify_session(info, altered, _write_json(altered, changed))
            archive.write_bytes(archive.read_bytes() + b"changed")
            with self.assertRaisesRegex(vm.MobileWebError, "archive mismatch"):
                vm.verify_session(info, output, digest)

    def test_offline_assembly_rejects_unbound_or_incomplete_observations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, args = self._inputs(root)

            def rejected(case):
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(ios_safari.main(case), 1)
                self.assertFalse(Path(case[-1]).exists())

            for name in ("matrix", "capture", "observations", "console"):
                with self.subTest(mismatched_pin=name):
                    case = args.copy()
                    case[case.index("--" + name + "-pin") + 1] = "0" * 64
                    rejected(case)
            observed = root / "observations.json"
            original = json.loads(observed.read_bytes())
            for label, mutate in (
                ("wrong build", lambda r: r.update(buildId="0" * 64)),
                ("device", lambda r: r["environment"].update(deviceId="00008120-00AABBCCDDEEFF99")),
                ("agent", lambda r: r["environment"].update(userAgent=_IPAD_SAFARI_UA)),
                ("substituted events", lambda r: r.update(events=[{"event": "startup"}])),
                ("wrong HTTP", lambda r: r.update(httpResponses=[])),
                ("HTTP float", lambda r: r["httpResponses"][0].update(status=200.0)),
                ("browser version", lambda r: r["environment"].update(browserVersion="Safari 99")),
                ("platform", lambda r: r["environment"].update(platform="iPad")),
                ("missing post-stop", lambda r: r["observation"].pop("novaInspectAfterStop")),
                ("shipping inspect", lambda r: r["observation"].update(novaInspectAfterStop=1)),
                ("missing samples", lambda r: r["observation"].pop("rotation")),
                ("same orientation", lambda r: r["observation"].update(
                    rotation=[r["observation"]["rotation"][0]] * 2)),
                ("synthetic control", lambda r: r.update(syntheticControlOnly=True)),
            ):
                with self.subTest(changed=label):
                    obj, case = copy.deepcopy(original), args.copy()
                    mutate(obj)
                    path = root / "changed.json"
                    case[case.index("--observations") + 1] = str(path)
                    case[case.index("--observations-pin") + 1] = _write_json(path, obj)
                    rejected(case)
            console = Path(args[args.index("--console") + 1])
            text = console.read_bytes()
            for suffix in (b"NOVA_WEB {truncated", b"NOVA_WEB \xff"):
                with self.subTest(malformed=suffix):
                    case = args.copy()
                    console.write_bytes(text + suffix)
                    case[case.index("--console-pin") + 1] = _sha(console.read_bytes())
                    rejected(case)


class IosSafariHarnessTests(unittest.TestCase):
    def test_validate_user_agent_accepts_physical_iphone_and_ipad_safari(self):
        self.assertEqual(ios_safari.validate_ios_safari_user_agent(_IPHONE_SAFARI_UA), _IPHONE_SAFARI_UA)
        self.assertEqual(ios_safari.validate_ios_safari_user_agent(_IPAD_SAFARI_UA), _IPAD_SAFARI_UA)
        self.assertEqual(ios_safari.extract_safari_version_from_ua(_IPHONE_SAFARI_UA), "Safari 18.2")

    def test_validate_user_agent_rejects_simulator_non_safari_and_desktop(self):
        bad_uas = [
            ("empty", ""),
            ("chrome_ios", _IOS_CHROME_UA),
            ("firefox_ios", _IOS_FIREFOX_UA),
            ("edge_ios", _IOS_EDGE_UA),
            ("opera_ios", _IOS_OPERA_UA),
            ("mac_safari_or_ipad_desktop_mode", _MAC_SAFARI_UA),
            ("android_chrome", _ANDROID_CHROME_UA),
            ("ios_simulator", _SIMULATOR_UA),
            ("windows_chrome", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/131.0 Safari/537.36"),
            ("headless_chrome", "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) HeadlessChrome/131.0 Safari/604.1"),
            ("wkwebview_missing_version", "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Mobile/15E148 Safari/604.1"),
            ("curl", "curl/8.7.1"),
            ("non_string", 12345),
        ]
        for label, ua in bad_uas:
            with self.subTest(label=label):
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.validate_ios_safari_user_agent(ua)

    def test_validate_device_info_rejects_simulator_and_non_ios(self):
        valid_iphone = {
            "deviceId": "00008120-001A2B3C4D5E6F7A",
            "deviceModel": "iPhone 15",
            "osVersion": "iOS 18.2",
            "abi": "arm64e",
            "productType": "iPhone15,4",
            "browserVersion": "Safari 18.2",
            "isSimulator": False,
            "reality": "physical",
        }
        norm = ios_safari.validate_ios_device_info(valid_iphone)
        self.assertEqual(norm["deviceModel"], "iPhone 15")
        self.assertEqual(norm["osVersion"], "iOS 18.2")

        mutations = [
            ("simulator_flag", lambda d: d.update(isSimulator=True)),
            ("emulated_flag", lambda d: d.update(emulated=True)),
            ("virtual_reality", lambda d: d.update(reality="virtual")),
            ("simulator_udid", lambda d: d.update(deviceId="sim-12345678")),
            ("truncated_udid", lambda d: d.update(deviceId="00008120-00AABBCCDD")),
            ("zero_udid", lambda d: d.update(deviceId="0" * 40)),
            ("identifier_only", lambda d: d.update(deviceId="11111111-2222-3333-4444-555555555555")),
            ("padded_udid", lambda d: d.update(deviceId=d["deviceId"] + " ")),
            ("emulator_udid", lambda d: d.update(deviceId="emulator-5554")),
            ("simulator_model", lambda d: d.update(deviceModel="iPhone 15 Simulator")),
            ("mac_model", lambda d: d.update(deviceModel="MacBook Pro")),
            ("simulator_os", lambda d: d.update(osVersion="iOS Simulator 18.2")),
            ("android_os", lambda d: d.update(osVersion="Android 14")),
            ("macos_os", lambda d: d.update(osVersion="macOS 15.2")),
            ("x86_abi", lambda d: d.update(abi="x86_64")),
            ("arm64_sim_abi", lambda d: d.update(abi="arm64-simulator")),
            ("abi_prefix_only", lambda d: d.update(abi="arm64-other")),
            ("chrome_browser_ver", lambda d: d.update(browserVersion="Chrome 131.0")),
            ("firefox_browser_ver", lambda d: d.update(browserVersion="Firefox 133.0")),
            ("simulator_hw_plat", lambda d: d.update(hardwarePlatform="iphonesimulator")),
        ]
        for label, mutate in mutations:
            with self.subTest(label=label):
                bad = copy.deepcopy(valid_iphone)
                mutate(bad)
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.validate_ios_device_info(bad)

    def test_probe_ideviceinfo_accepts_physical_and_rejects_bad_devices(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_bin = Path(tmp) / "ideviceinfo"
            fake_bin.write_text("#!/bin/sh\n", encoding="utf-8")
            udid = "00008120-0011223344556677"

            good_stdout = "\n".join([
                f"UniqueDeviceID: {udid}",
                "DeviceClass: iPhone",
                "ProductType: iPhone15,4",
                "ProductName: iPhone OS",
                "ProductVersion: 18.2",
                "CPUArchitecture: arm64e",
                "HardwarePlatform: t8120",
            ])
            with mock.patch("subprocess.run", return_value=subprocess.CompletedProcess(
                args=[], returncode=0, stdout=good_stdout, stderr=""
            )):
                info = ios_safari.probe_physical_ios_ideviceinfo(fake_bin, udid)
                self.assertEqual(info["deviceId"], udid)
                self.assertEqual(info["osVersion"], "iOS 18.2")
                self.assertEqual(info["abi"], "arm64e")

            for conflict in ("UniqueDeviceID: " + "a" * 40, "DeviceClass: Watch", "CPUArchitecture: x86_64"):
                mixed = subprocess.CompletedProcess(
                    args=[], returncode=0, stdout=conflict + "\n" + good_stdout, stderr="")
                with self.subTest(conflict=conflict), mock.patch("subprocess.run", return_value=mixed):
                    with self.assertRaisesRegex(vm.MobileWebError, "duplicate"):
                        ios_safari.probe_physical_ios_ideviceinfo(fake_bin, udid)

            # Non-zero exit code rejected
            with mock.patch("subprocess.run", return_value=subprocess.CompletedProcess(
                args=[], returncode=1, stdout="", stderr="No device found"
            )):
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_ideviceinfo(fake_bin, udid)

            # x86_64 architecture rejected
            x86_stdout = good_stdout.replace("CPUArchitecture: arm64e", "CPUArchitecture: x86_64")
            with mock.patch("subprocess.run", return_value=subprocess.CompletedProcess(
                args=[], returncode=0, stdout=x86_stdout, stderr=""
            )):
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_ideviceinfo(fake_bin, udid)

            # UDID mismatch rejected
            wrong_udid = good_stdout.replace(udid, "00008120-9999999999999999")
            with mock.patch("subprocess.run", return_value=subprocess.CompletedProcess(
                args=[], returncode=0, stdout=wrong_udid, stderr=""
            )):
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_ideviceinfo(fake_bin, udid)

    def test_probe_devicectl_json_accepts_physical_and_rejects_simulator(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            phys_udid = "00008130-0011223344556677"
            sim_udid = "11111111-2222-3333-4444-555555555555"
            unpaired_udid = "00008130-AAAAAAAABBBBBBBB"
            devicectl = {
                "result": {
                    "devices": [
                        {
                            "identifier": phys_udid,
                            "hardwareProperties": {
                                "udid": phys_udid,
                                "reality": "physical",
                                "platform": "iOS",
                                "deviceType": "iPhone",
                                "marketingName": "iPhone 15 Pro",
                                "productType": "iPhone16,1",
                                "cpuType": {"name": "arm64e"},
                            },
                            "deviceProperties": {"osVersionNumber": "18.2"},
                            "connectionProperties": {"pairingState": "paired"},
                        },
                        {
                            "identifier": sim_udid,
                            "hardwareProperties": {
                                "udid": sim_udid,
                                "reality": "virtual",
                                "platform": "iOSSimulator",
                                "deviceType": "iPhone",
                                "marketingName": "iPhone 15 Simulator",
                                "productType": "iPhone15,4",
                                "cpuType": {"name": "arm64"},
                            },
                            "deviceProperties": {"osVersionNumber": "18.2"},
                            "connectionProperties": {"pairingState": "paired"},
                        },
                        {
                            "identifier": unpaired_udid,
                            "hardwareProperties": {
                                "udid": unpaired_udid,
                                "reality": "physical",
                                "platform": "iOS",
                                "deviceType": "iPhone",
                                "marketingName": "iPhone 15",
                                "productType": "iPhone15,4",
                                "cpuType": {"name": "arm64e"},
                            },
                            "deviceProperties": {"osVersionNumber": "18.2"},
                            "connectionProperties": {"pairingState": "unpaired"},
                        },
                    ]
                }
            }
            jpath = root / "devicectl.json"
            _write_json(jpath, devicectl)

            dev = ios_safari.probe_physical_ios_devicectl(phys_udid, devicectl_json=jpath)
            self.assertEqual(dev["deviceModel"], "iPhone 15 Pro")
            self.assertEqual(dev["osVersion"], "iOS 18.2")
            self.assertEqual(dev["abi"], "arm64e")

            with self.assertRaises(vm.MobileWebError):
                ios_safari.probe_physical_ios_devicectl(sim_udid, devicectl_json=jpath)
            with self.assertRaises(vm.MobileWebError):
                ios_safari.probe_physical_ios_devicectl(unpaired_udid, devicectl_json=jpath)
            with self.assertRaises(vm.MobileWebError):
                ios_safari.probe_physical_ios_devicectl("00008130-NOTFOUND", devicectl_json=jpath)
            with self.assertRaises(vm.MobileWebError):
                ios_safari.probe_physical_ios_devicectl("00008130-0011223344556699", devicectl_json=jpath)

            # An alias is not proof of a device with a different hardware UDID.
            for tag in ("different_hardware", "ambiguous", "missing_pairing", "missing_cpu"):
                changed = json.loads(json.dumps(devicectl))
                devices = changed["result"]["devices"]
                if tag == "different_hardware":
                    devices[0]["hardwareProperties"]["udid"] = "00008130-0011223344556688"
                elif tag == "ambiguous":
                    devices.append(devices[0])
                elif tag == "missing_cpu":
                    del devices[0]["hardwareProperties"]["cpuType"]
                else:
                    devices[0]["connectionProperties"].clear()
                path = root / (tag + ".json")
                _write_json(path, changed)
                with self.subTest(tag=tag), self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_devicectl(phys_udid, devicectl_json=path)
            restored = ios_safari.probe_physical_ios_devicectl(phys_udid, devicectl_json=jpath)
            self.assertEqual(restored, dev)

            # Duplicate JSON key rejected
            dup = root / "dup_devicectl.json"
            dup.write_bytes(b'{"result":{"devices":[]},"result":{"devices":[]}}\n')
            with self.assertRaises(vm.MobileWebError):
                ios_safari.probe_physical_ios_devicectl(phys_udid, devicectl_json=dup)

    def test_load_pinned_app_tree_rejects_swapped_bytes_and_extra_files_and_restores(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/shipping/managed"
            mpath, mpin, _, pkg_dir = _make_matrix_and_unpacked(root, pkg)
            info = vm.load_frozen_web_matrix(mpath, mpin)

            build, store = ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            self.assertEqual(build["profile"], "shipping")
            self.assertIn("_framework/dotnet.js", store)

            # 1. Swapped single byte in app/index.html rejected
            idx = pkg_dir / "app" / "index.html"
            orig_idx = idx.read_bytes()
            idx.write_bytes(orig_idx + b" ")
            with self.assertRaises(vm.MobileWebError):
                ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            idx.write_bytes(orig_idx)

            # 2. Tampered receipt.json rejected
            rcp = pkg_dir / "receipt.json"
            orig_rcp = rcp.read_bytes()
            rcp.write_bytes(orig_rcp + b" ")
            with self.assertRaises(vm.MobileWebError):
                ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            rcp.write_bytes(orig_rcp)

            # 3. Extra unpinned file rejected
            extra = pkg_dir / "app" / "swapped.js"
            extra.write_bytes(b"console.log('injected');")
            with self.assertRaises(vm.MobileWebError):
                ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            extra.unlink()

            # 4. Shipping sources.json rejected
            src_leak = pkg_dir / "app" / "p" / "sources.json"
            src_leak.write_bytes(b"{}")
            with self.assertRaises(vm.MobileWebError):
                ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            src_leak.unlink()

            # 5. Restored package passes cleanly
            _, restored_store = ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            self.assertEqual(restored_store["index.html"], orig_idx)

    def test_pinned_server_enforces_safari_ua_immutability_and_clean_close(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/shipping/native"
            mpath, mpin, _, pkg_dir = _make_matrix_and_unpacked(root, pkg)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            build, store = ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            expected_wasm = store["nova.wasm"]
            expected_html = store["index.html"]

            # Mismatched expected_digests rejected before server starts
            bad_store = dict(store)
            bad_store["nova.wasm"] = b"swapped-wasm-bytes"
            with self.assertRaises(vm.MobileWebError):
                ios_safari.start_pinned_server(bad_store, expected_digests=build["files"], profile=build["profile"])

            srv = ios_safari.start_pinned_server(
                store, expected_digests=build["files"], profile=build["profile"], require_ios_safari_ua=True,
            )
            try:
                base_url = f"http://127.0.0.1:{srv.port}"

                # Mutate and delete files on disk AFTER server startup to prove in-memory immutability
                (pkg_dir / "app" / "index.html").write_bytes(b"<html>SWAPPED-ON-DISK</html>")
                (pkg_dir / "app" / "nova.wasm").unlink()

                # Reject Chrome on iOS, Firefox on iOS, Edge on iOS, macOS Safari, Simulator, empty UA
                for bad_ua in (_IOS_CHROME_UA, _IOS_FIREFOX_UA, _IOS_EDGE_UA, _MAC_SAFARI_UA, _SIMULATOR_UA, ""):
                    status, _, _ = _http_get(f"{base_url}/index.html", ua=bad_ua)
                    self.assertEqual(status, 403, f"expected 403 for UA={bad_ua!r}")

                # No rejected requests may appear in httpResponses
                self.assertEqual(len(srv.responses), 0)
                self.assertEqual(len(srv.rejected_requests), 6)

                # Reject path traversal, unpinned file, shipping sources.json, and POST
                status, _, _ = _http_get(f"{base_url}/%2e%2e/receipt.json", ua=_IPHONE_SAFARI_UA)
                self.assertEqual(status, 400)
                status, _, _ = _http_get(f"{base_url}/p/sources.json", ua=_IPHONE_SAFARI_UA)
                self.assertEqual(status, 403)
                status, _, _ = _http_get(f"{base_url}/unpinned.js", ua=_IPHONE_SAFARI_UA)
                self.assertEqual(status, 404)
                status, _, _ = _http_get(f"{base_url}/index.html", ua=_IPHONE_SAFARI_UA, method="POST")
                self.assertEqual(status, 405)
                self.assertEqual(len(srv.responses), 0)

                # Valid physical iPhone Safari UA receives exact pinned in-memory bytes
                status, headers, body = _http_get(f"{base_url}/", ua=_IPHONE_SAFARI_UA)
                self.assertEqual(status, 200)
                self.assertEqual(body, expected_html)
                self.assertEqual(headers.get("Content-Type"), "text/html; charset=utf-8")
                self.assertEqual(headers.get("Cache-Control"), "no-store")
                self.assertEqual(headers.get("Accept-Ranges"), "none")

                status, headers, body = _http_get(f"{base_url}/nova.wasm?bust=1", ua=_IPHONE_SAFARI_UA)
                self.assertEqual(status, 200)
                self.assertEqual(body, expected_wasm)
                self.assertEqual(headers.get("Content-Type"), "application/wasm")

                # Server not yet closed -> capture/template builders must reject serverClosed=False
                device = {"deviceId": "00008120-00112233445566AA", "deviceModel": "iPhone 15", "osVersion": "iOS 18.2"}
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.build_http_capture(info, pkg, device, srv.responses, server_closed=srv.closed)
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.build_session_template(info, pkg, device, srv.responses, server_closed=srv.closed)
            finally:
                srv.close()

            self.assertTrue(srv.closed)
            # Confirm socket is genuinely closed
            with self.assertRaises(urllib.error.URLError):
                urllib.request.urlopen(f"http://127.0.0.1:{srv.port}/index.html", timeout=1.0)
            self.assertEqual(srv.observed_user_agents, [_IPHONE_SAFARI_UA])
            self.assertEqual([r["path"] for r in srv.responses], ["index.html", "nova.wasm"])
            self.assertEqual(srv.responses[1]["sha256"], _sha(expected_wasm))

    def test_capture_template_and_end_to_end_verify_mobile_integration(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/shipping/native"
            mpath, mpin, _, pkg_dir = _make_matrix_and_unpacked(root, pkg)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            build, store = ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
            device = {"deviceId": "00008120-00AABBCCDDEEFF01", "deviceModel": "iPhone 15", "osVersion": "iOS 18.2"}

            # Serve every frozen file to physical iPhone Safari UA
            with ios_safari.start_pinned_server(
                store, expected_digests=build["files"], profile=build["profile"], require_ios_safari_ua=True,
            ) as srv:
                for rel in sorted(build["files"].keys()):
                    status, _, data = _http_get(f"http://127.0.0.1:{srv.port}/{rel}", ua=_IPHONE_SAFARI_UA)
                    self.assertEqual(status, 200)
                    self.assertEqual(_sha(data), build["files"][rel])

            self.assertTrue(srv.closed)
            capture = ios_safari.build_http_capture(
                info, pkg, device, srv.responses,
                server_closed=srv.closed,
                observed_user_agents=srv.observed_user_agents,
                rejected_requests=srv.rejected_requests,
            )
            self.assertEqual(capture["schema"], "nova.platform.mobile_web.http_capture.v1")
            self.assertEqual(capture["browserTarget"], "ios-safari")
            self.assertIs(capture["serverClosed"], True)

            # Template has serverClosed=True and inferred Safari version, and CANNOT falsely pass verify_mobile
            template = ios_safari.build_session_template(
                info, pkg, device, srv.responses,
                server_closed=srv.closed,
                observed_user_agents=srv.observed_user_agents,
            )
            self.assertEqual(template["schema"], "nova.platform.mobile_web.session.v1")
            self.assertIs(template["serverClosed"], True)
            self.assertEqual(template["environment"]["browserVersion"], "Safari 18.2")
            self.assertEqual(template["environment"]["platform"], "iPhone")
            self.assertIsNone(template["environment"]["maxTouchPoints"])
            self.assertEqual(template["events"], [])
            tpl_path = root / "template.json"
            tpl_pin = _write_json(tpl_path, template)
            with self.assertRaises(vm.MobileWebError):
                vm.verify_session(info, tpl_path, tpl_pin)

            # Parse NOVA_WEB lines from Safari Web Inspector console export and assemble final session
            raw_events = _make_valid_events(build)
            console_text = "\n".join(
                ["[Log] Safari Web Inspector connected"]
                + [f"[Log] NOVA_WEB {json.dumps(evt, sort_keys=True)}" for evt in raw_events]
            )
            parsed_events = ios_safari.parse_nova_web_console_lines(console_text)
            self.assertEqual(len(parsed_events), len(raw_events))

            env = {
                "emulated": False,
                "userAgent": _IPHONE_SAFARI_UA,
                "platform": "iPhone",
                "maxTouchPoints": 5,
                "deviceModel": "iPhone 15",
                "deviceId": "00008120-00AABBCCDDEEFF01",
                "osVersion": "iOS 18.2",
                "browserVersion": "Safari 18.2",
                "webglVendor": "Apple Inc.",
                "webglRenderer": "Apple GPU",
            }
            observation = {"novaInspectPresent": False, "novaInspectAfterStop": None}

            # Round-trip capture through pinned JSON loader
            cap_path = root / "http_capture.json"
            cap_pin = _write_json(cap_path, capture)
            reloaded_cap = ios_safari.load_pinned_http_capture(cap_path, cap_pin)

            session = ios_safari.assemble_ios_safari_session(info, reloaded_cap, env, parsed_events, observation)
            ses_path = root / "session.json"
            ses_pin = _write_json(ses_path, session)
            verdict = vm.verify_session(info, ses_path, ses_pin)
            self.assertEqual(verdict["status"], "PASSED")
            self.assertEqual(verdict["browserTarget"], "ios-safari")

            # Negative assembly checks (Simulator renderer, Chrome iOS UA, bool-as-int, swapped response digest)
            bad_cases = [
                ("apple_software_renderer", lambda c, e: e.update(webglRenderer="Apple Software Renderer")),
                ("paravirtual_renderer", lambda c, e: e.update(webglRenderer="Apple Paravirtual device")),
                ("chrome_on_ios", lambda c, e: e.update(userAgent=_IOS_CHROME_UA)),
                ("firefox_on_ios", lambda c, e: e.update(userAgent=_IOS_FIREFOX_UA)),
                ("macintel_platform", lambda c, e: e.update(platform="MacIntel")),
                ("bool_max_touch_points", lambda c, e: e.update(maxTouchPoints=True)),
                ("server_not_closed", lambda c, e: c.update(serverClosed=False)),
                ("swapped_http_digest", lambda c, e: c["httpResponses"][0].update(sha256="0" * 64)),
                ("device_mismatch", lambda c, e: e.update(deviceId="00008120-00AABBCCDDEEFF99")),
            ]
            for label, mutator in bad_cases:
                with self.subTest(label=label):
                    c_bad = copy.deepcopy(reloaded_cap)
                    e_bad = copy.deepcopy(env)
                    mutator(c_bad, e_bad)
                    with self.assertRaises(vm.MobileWebError):
                        ios_safari.assemble_ios_safari_session(info, c_bad, e_bad, parsed_events, observation)

            # Duplicate JSON key in console line rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.parse_nova_web_console_lines('[Log] NOVA_WEB {"event":"startup","event":"dup"}\n')

    def test_cli_end_to_end_serves_rejects_bad_ua_and_emits_capture_and_template(self):
        script = _HERE / "run_ios_safari.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/development/native"
            mpath, mpin, _, pkg_dir = _make_matrix_and_unpacked(root, pkg)
            out_capture = root / "out" / "ios_http.json"
            out_template = root / "out" / "ios_session_template.json"

            # 1. Preflight rejects Simulator deviceModel cleanly (exit 1)
            sim_res = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--package-key", pkg, "--package-dir", str(pkg_dir),
                    "--udid", "00008120-00112233445566AA",
                    "--device-model", "iPhone 15 Simulator",
                    "--os-version", "iOS 18.2",
                    "--out", str(out_capture),
                    "--session-template", str(out_template),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(sim_res.returncode, 1)
            self.assertFalse(out_capture.exists())
            self.assertFalse(out_template.exists())

            # 2. Live physical run: parse SERVING banner, fetch index.html as iPad Safari, reject Chrome iOS, close via Enter
            proc = subprocess.Popen(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--package-key", pkg, "--package-dir", str(pkg_dir),
                    "--udid", "00008130-0011223344556611",
                    "--device-model", "iPad Pro",
                    "--os-version", "iPadOS 18.2",
                    "--out", str(out_capture),
                    "--session-template", str(out_template),
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                assert proc.stdout is not None and proc.stdin is not None
                banner_lines = []
                while True:
                    line = proc.stdout.readline()
                    if not line:
                        break
                    banner_lines.append(line)
                    if line.strip() == "}":
                        break
                banner = json.loads("".join(banner_lines))
                self.assertEqual(banner["status"], "SERVING")
                self.assertEqual(banner["browserTarget"], "ios-safari")
                url = banner["url"]

                # Chrome on iOS rejected with 403
                bad_status, _, _ = _http_get(url, ua=_IOS_CHROME_UA)
                self.assertEqual(bad_status, 403)
                # Physical iPad Safari accepted with 200
                ok_status, _, body = _http_get(url, ua=_IPAD_SAFARI_UA)
                self.assertEqual(ok_status, 200)
                self.assertIn(b"development-native", body)

                proc.stdin.write("\n")
                proc.stdin.flush()
                rest_out, stderr = proc.communicate(timeout=10.0)
                self.assertEqual(proc.returncode, 0, stderr)
                summary = json.loads(rest_out)
                self.assertIs(summary["serverClosed"], True)
                self.assertEqual(summary["responses"], 1)
                self.assertEqual(summary["rejectedRequests"], 1)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5.0)

            self.assertTrue(out_capture.is_file())
            self.assertTrue(out_template.is_file())
            cap_data = json.loads(out_capture.read_text(encoding="utf-8"))
            tpl_data = json.loads(out_template.read_text(encoding="utf-8"))
            self.assertEqual(cap_data["schema"], "nova.platform.mobile_web.http_capture.v1")
            self.assertIs(cap_data["serverClosed"], True)
            self.assertEqual(len(cap_data["httpResponses"]), 1)
            self.assertEqual(tpl_data["schema"], "nova.platform.mobile_web.session.v1")
            self.assertIs(tpl_data["serverClosed"], True)
            self.assertEqual(tpl_data["environment"]["platform"], "iPad")
            self.assertEqual(tpl_data["environment"]["browserVersion"], "Safari 18.2")

            # 3. Refusing to overwrite existing output returns exit 1
            overwrite_res = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--package-key", pkg, "--package-dir", str(pkg_dir),
                    "--udid", "00008130-0011223344556611",
                    "--device-model", "iPad Pro",
                    "--os-version", "iPadOS 18.2",
                    "--out", str(out_capture),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(overwrite_res.returncode, 1)

            # 4. Same path for --out and --session-template rejected (exit 1)
            same_path = root / "out" / "same.json"
            same_res = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--package-key", pkg, "--package-dir", str(pkg_dir),
                    "--udid", "00008130-0011223344556611",
                    "--device-model", "iPad Pro",
                    "--os-version", "iPadOS 18.2",
                    "--out", str(same_path),
                    "--session-template", str(same_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(same_res.returncode, 1)

    def test_build_http_capture_rejects_swapped_bytes_unpinned_and_bad_ua(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/shipping/native"
            mpath, mpin, builds, _ = _make_matrix_and_unpacked(root, pkg)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            device = {"deviceId": "00008120-00112233445566AA", "deviceModel": "iPhone 15", "osVersion": "iOS 18.2"}
            valid_resp = [{
                "path": "index.html",
                "status": 200,
                "bytes": 10,
                "sha256": builds[pkg]["files"]["index.html"],
            }]

            # Valid capture passes
            cap = ios_safari.build_http_capture(
                info, pkg, device, valid_resp, server_closed=True, observed_user_agents=[_IPHONE_SAFARI_UA]
            )
            self.assertIs(cap["serverClosed"], True)

            # Non-bool serverClosed rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.build_http_capture(info, pkg, device, valid_resp, server_closed=1)  # type: ignore[arg-type]

            # Swapped byte digest rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.build_http_capture(
                    info, pkg, device,
                    [{"path": "index.html", "status": 200, "bytes": 10, "sha256": "f" * 64}],
                    server_closed=True,
                )

            # Unpinned file rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.build_http_capture(
                    info, pkg, device,
                    [{"path": "injected.js", "status": 200, "bytes": 10, "sha256": "a" * 64}],
                    server_closed=True,
                )

            # Shipping sources.json rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.build_http_capture(
                    info, pkg, device,
                    [{"path": "p/sources.json", "status": 200, "bytes": 10, "sha256": "a" * 64}],
                    server_closed=True,
                )

            # Chrome on iOS in observedUserAgents rejected
            with self.assertRaises(vm.MobileWebError):
                ios_safari.build_http_capture(
                    info, pkg, device, valid_resp, server_closed=True, observed_user_agents=[_IOS_CHROME_UA]
                )

    def test_symlink_or_reparse_entry_rejected_before_resolve(self):
        import stat
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg = "web/shipping/native"
            mpath, mpin, _, pkg_dir = _make_matrix_and_unpacked(root, pkg)
            info = vm.load_frozen_web_matrix(mpath, mpin)
            dummy_file = root / "capture.json"
            dummy_pin = _write_json(dummy_file, {"schema": "nova.platform.mobile_web.http_capture.v1", "serverClosed": True})

            fake_symlink_stat = mock.MagicMock()
            fake_symlink_stat.st_mode = stat.S_IFLNK | 0o777
            fake_symlink_stat.st_file_attributes = 0

            with mock.patch.object(Path, "lstat", return_value=fake_symlink_stat):
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.load_pinned_app_tree(info, pkg, pkg_dir)
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.load_pinned_http_capture(dummy_file, dummy_pin)
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_devicectl("00008120-00112233445566AA", devicectl_json=dummy_file)
                with self.assertRaises(vm.MobileWebError):
                    ios_safari.probe_physical_ios_ideviceinfo(dummy_file, "00008120-00112233445566AA")

    def test_real_frozen_b3_matrix_binds_when_present(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        info = vm.load_frozen_web_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        self.assertEqual(set(info["builds"].keys()), set(vm.REQUIRED_PACKAGES))


if __name__ == "__main__":
    unittest.main()
