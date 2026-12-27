"""Offline mock-ADB unit, negative, and restore tests for LBSHIP-04 run_device.py."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import run_device as rd


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _fake_arm64_elf(payload_markers: list[bytes]) -> bytes:
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = 2  # ELFCLASS64
    header[5] = 1  # ELFDATA2LSB
    header[18:20] = b"\xb7\x00"  # EM_AARCH64
    return bytes(header) + b"\x00" + b"\x00".join(payload_markers) + b"\x00"


def _make_package(
    root: Path,
    *,
    backend: str,
    profile: str,
    language: str,
    tag: str = "",
    extra_apk_entries: dict[str, bytes] | None = None,
) -> tuple[Path, str, dict]:
    suffix = f"_{tag}" if tag else ""
    pkg = root / f"pkg_{backend}_{profile}_{language}{suffix}"
    app = pkg / "app"
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)

    p_files = {
        "delivery.json": f'{{"slot":"p","profile":"{profile}"}}'.encode("utf-8"),
        "catalog.json": f'{{"catalog":"p","profile":"{profile}"}}'.encode("utf-8"),
        "startup.pack": b"NPK1p-start",
        "onDemand.pack": b"NPK1p-ondemand",
    }
    q_files = {
        "delivery.json": f'{{"slot":"q","profile":"{profile}"}}'.encode("utf-8"),
        "catalog.json": f'{{"catalog":"q","profile":"{profile}"}}'.encode("utf-8"),
        "startup.pack": b"NPK1q-start",
        "onDemand.pack": b"NPK1q-ondemand",
    }
    files_map: dict[str, str] = {}
    for slot, items in (("p", p_files), ("q", q_files)):
        for name, raw in items.items():
            (app / slot / name).write_bytes(raw)
            files_map[f"{slot}/{name}"] = _sha(raw)

    build_id = _sha(f"{backend}-{profile}-{language}-{tag}".encode("utf-8"))
    content_build = _sha(f"content-{profile}".encode("utf-8"))
    compat = _sha(b"compat-v1")
    markers = [
        build_id.encode("ascii"),
        files_map["p/delivery.json"].encode("ascii"),
        files_map["q/delivery.json"].encode("ascii"),
    ]
    host_elf = _fake_arm64_elf(markers)

    apk_path = app / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed":
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _fake_arm64_elf([b"coreclr"]))
        for slot, items in (("p", p_files), ("q", q_files)):
            for name, raw in items.items():
                zf.writestr(f"assets/{slot}/{name}", raw)
        if extra_apk_entries:
            for k, v in extra_apk_entries.items():
                zf.writestr(k, v)

    files_map["NovaGame.apk"] = _sha(apk_path.read_bytes())
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "android",
        "backend": backend,
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": "NovaGame.apk",
        "buildId": build_id,
        "sdkBuildId": _sha(b"android-lang-sdk"),
        "languageBuildId": _sha(b"android-lang-sdk"),
        "content": {
            "p": {
                "buildId": content_build,
                "compatibility": compat,
                "contentRevision": files_map["p/catalog.json"],
                "delivery": files_map["p/delivery.json"],
            },
            "q": {
                "buildId": content_build,
                "compatibility": compat,
                "contentRevision": files_map["q/catalog.json"],
                "delivery": files_map["q/delivery.json"],
            },
        },
        "files": files_map,
    }
    raw_receipt = (json.dumps(receipt, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt), receipt


class MockAdbDevice:
    """Stateful offline mock of a physical ARM64 ADB device with fault injection."""

    def __init__(
        self,
        receipt: dict,
        *,
        serial: str = "R5CT123456A",
        adb_port: int | None = None,
        state: str = "device",
        qemu: str = "0",
        boot_qemu: str = "",
        hardware: str = "qcom",
        model: str = "Pixel 8 Pro",
        manufacturer: str = "Google",
        abi: str = "arm64-v8a",
        sdk: str = "34",
        release: str = "14",
        display: tuple[int, int] = (1080, 2400),
        vulkan_policy: str = "enhanced",
        vulkan_enabled_api: str | None = None,
        vulkan_loader_api: str | None = None,
        vulkan_instance_api: str | None = None,
        vulkan_device_api: str | None = None,
        vulkan_ready: bool = True,
        vulkan_stage: int = rd.VK_STAGE_READY,
        vulkan_vendor: str = "0x5143",
        vulkan_device: str = "0x43050a01",
        vulkan_driver: str = "0x80000100",
        emit_vulkan_on_gles: bool = False,
        gles_fallback: bool = False,
        skip_vulkan_log: bool = False,
        skip_touch_switch: bool = False,
        skip_cancel: bool = False,
        leak_captured_on_cancel: bool = False,
        skip_rotate: bool = False,
        skip_pause_resume: bool = False,
        skip_relaunch: bool = False,
        leak_release_field: str | None = None,
        fail_uninstall: bool = False,
        inject_fatal: bool = False,
        wrong_build_id: bool = False,
        bad_frame_bool: bool = False,
        duplicate_json_key: bool = False,
        tap_receipt_result: int = rd.INPUT_RESULT_GAME,
        tap_delivered_frame: int | None = None,
    ) -> None:
        self.receipt = receipt
        self.serial = serial
        self.adb_port = adb_port
        self.state = state
        self.props = {
            "ro.kernel.qemu": qemu,
            "ro.boot.qemu": boot_qemu,
            "ro.hardware": hardware,
            "ro.product.model": model,
            "ro.product.manufacturer": manufacturer,
            "ro.product.cpu.abi": abi,
            "ro.build.version.sdk": sdk,
            "ro.build.version.release": release,
            "ro.build.fingerprint": f"{manufacturer.lower()}/device/device:{release}/UP1A/1:user/release-keys",
        }
        self.display = display
        self.vulkan_policy = vulkan_policy
        default_api = "0x401000" if vulkan_policy == "classic" else "0x403000"
        self.vulkan_enabled_api = vulkan_enabled_api or default_api
        self.vulkan_loader_api = vulkan_loader_api or default_api
        self.vulkan_instance_api = vulkan_instance_api or default_api
        self.vulkan_device_api = vulkan_device_api or default_api
        self.vulkan_ready = vulkan_ready
        self.vulkan_stage = vulkan_stage
        self.vulkan_vendor = vulkan_vendor
        self.vulkan_device = vulkan_device
        self.vulkan_driver = vulkan_driver
        self.emit_vulkan_on_gles = emit_vulkan_on_gles
        self.gles_fallback = gles_fallback
        self.skip_vulkan_log = skip_vulkan_log
        self.skip_touch_switch = skip_touch_switch
        self.skip_cancel = skip_cancel
        self.leak_captured_on_cancel = leak_captured_on_cancel
        self.skip_rotate = skip_rotate
        self.skip_pause_resume = skip_pause_resume
        self.skip_relaunch = skip_relaunch
        self.leak_release_field = leak_release_field
        self.fail_uninstall = fail_uninstall
        self.inject_fatal = inject_fatal
        self.wrong_build_id = wrong_build_id
        self.bad_frame_bool = bad_frame_bool
        self.duplicate_json_key = duplicate_json_key
        self.tap_receipt_result = tap_receipt_result
        self.tap_delivered_frame = tap_delivered_frame

        self.commands: list[list[str]] = []
        self.installed: set[str] = set()
        self.uninstalled_packages: list[str] = []
        self.settings = {"accelerometer_rotation": "1", "user_rotation": "0"}
        self.logcat_lines: list[str] = []

        self._launch_count = 0
        self._running = False
        self._paused = False
        self._frame = 0
        self._serial_counter = 0
        self._target_gen = 1
        self._device_gen = 1
        self._width, self._height = display
        self._outfit = 0
        self._pointer_down = False
        self._cancel_serial = 0

    def _emit_android(self, payload: dict) -> None:
        raw = json.dumps(payload, separators=(",", ":"))
        if self.duplicate_json_key and payload.get("event") == "application":
            raw = raw[:-1] + ',"status":0}'
        self.logcat_lines.append(f"12-27 22:00:00.100  1000  1001 I NovaAndroid: NOVA_ANDROID {raw}")

    def _emit_vulkan(self) -> None:
        payload = {
            "ready": self.vulkan_ready,
            "stage": self.vulkan_stage,
            "loaderApi": self.vulkan_loader_api,
            "instanceApi": self.vulkan_instance_api,
            "deviceApi": self.vulkan_device_api,
            "enabledApi": self.vulkan_enabled_api,
            "policy": self.vulkan_policy,
            "vendor": self.vulkan_vendor,
            "device": self.vulkan_device,
            "driver": self.vulkan_driver,
        }
        raw = json.dumps(payload, separators=(",", ":"))
        lvl = "I" if self.vulkan_ready else "E"
        self.logcat_lines.append(f"12-27 22:00:00.090  1000  1001 {lvl} NovaGraphics: NOVA_VULKAN {raw}")

    def _backend(self) -> str:
        if self.receipt["backend"] == "vulkan" and self.gles_fallback:
            return "gles3"
        return self.receipt["backend"]

    def _emit_state(self, flags: int, *, active: bool, suspended: bool, focused: bool,
                    captured: int = 0, pressed: int = 0) -> None:
        self._emit_android({
            "event": "state",
            "backend": self._backend(),
            "frame": self._frame,
            "flags": flags,
            "active": active,
            "suspended": suspended,
            "focused": focused,
            "generation": 1,
            "pressed": pressed,
            "captured": captured,
            "width": self._width,
            "height": self._height,
            "device": self._device_gen,
            "targetGeneration": self._target_gen,
            "gpuState": 1,
            "vendor": self.vulkan_vendor if self._backend() == "vulkan" else "0x0",
            "adapter": self.vulkan_device if self._backend() == "vulkan" else "0x0",
        })

    def _emit_present(self) -> None:
        self._frame += 1
        slot = "p" if self._outfit == 0 else "q"
        rev = self.receipt["content"][slot]["contentRevision"]
        c_build = self.receipt["content"][slot]["buildId"]
        r, g, b = (255, 0, 0) if self._outfit == 0 else (0, 255, 0)
        frame_val: object = False if (self.bad_frame_bool and self._frame == 1) else self._frame
        self._emit_android({
            "event": "present",
            "backend": self._backend(),
            "frame": frame_val,
            "width": self._width,
            "height": self._height,
            "elapsedNs": 16666667,
            "mount": self._outfit + 1,
            "build": c_build,
            "revision": rev,
            "device": self._device_gen,
            "targetGeneration": self._target_gen,
            "submission": self._frame,
            "present": self._frame,
            "outfit": self._outfit,
            "desired": self._outfit,
            "r": r,
            "g": g,
            "b": b,
            "a": 255,
            "managed": self.receipt["language"] == "managed",
            "sdkCalls": 2,
            "batched": 3,
            "copiedBytes": 24,
            "managedBytes": 0,
            "gc0": 0,
            "gc1": 0,
            "gc2": 0,
            "callbacks": self._frame,
            "settled": self._frame,
        })

    def _emit_release(self) -> None:
        payload: dict[str, object] = {
            "event": "release",
            "backend": self._backend(),
            "frame": self._frame,
            "status": 0,
            "runtime": 0,
            "display": False,
            "state": False,
            "gameFrames": self._frame,
            "callbacks": self._frame,
            "settled": self._frame,
            "cancelled": 0,
            "sourceReferences": 0,
        }
        if self.leak_release_field == "sourceReferences":
            payload["sourceReferences"] = 1
        elif self.leak_release_field == "runtime":
            payload["runtime"] = 7
        elif self.leak_release_field == "display":
            payload["display"] = True
        elif self.leak_release_field == "status":
            payload["status"] = 2
        self._emit_android(payload)

    def _start_launch(self) -> None:
        self._launch_count += 1
        if self.skip_relaunch and self._launch_count >= 2:
            return
        self._running = True
        self._paused = False
        self._frame = 0
        self._target_gen = 1
        self._device_gen = 1
        self._width, self._height = self.display
        self._outfit = 0
        self._pointer_down = False

        if (self.receipt["backend"] == "vulkan" and not self.skip_vulkan_log) or self.emit_vulkan_on_gles:
            self._emit_vulkan()

        abi = 1 if self.receipt["profile"] == "development" else 3
        self._emit_android({
            "event": "application",
            "backend": self._backend(),
            "appBuildId": "0" * 64 if self.wrong_build_id else self.receipt["buildId"],
            "runtime": self._launch_count,
            "generation": 1,
            "abi": abi,
            "managed": self.receipt["language"] == "managed",
            "development": self.receipt["profile"] == "development",
            "status": 0,
        })
        self._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
        self._emit_present()
        if self.inject_fatal:
            self.logcat_lines.append("12-27 22:00:00.200  1000  1001 E AndroidRuntime: FATAL EXCEPTION: main")

    def __call__(self, cmd: list[str], *, timeout: float | None = None) -> subprocess.CompletedProcess[str]:
        self.commands.append(list(cmd))
        # Verify explicit -s <serial> (and -P <port> if configured) on EVERY invocation.
        idx = 1
        if self.adb_port is not None:
            assert cmd[idx : idx + 2] == ["-P", str(self.adb_port)], f"missing -P port in {cmd}"
            idx += 2
        assert cmd[idx : idx + 2] == ["-s", self.serial], f"missing explicit -s {self.serial} in {cmd}"
        args = cmd[idx + 2 :]

        if args == ["get-state"]:
            return subprocess.CompletedProcess(cmd, 0, stdout=f"{self.state}\n", stderr="")

        if args == ["logcat", "-c"]:
            self.logcat_lines.clear()
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        if args[:2] == ["logcat", "-d"]:
            return subprocess.CompletedProcess(cmd, 0, stdout="\n".join(self.logcat_lines) + "\n", stderr="")

        if args[0] == "install":
            pkg = rd.PACKAGE_MANAGED if self.receipt["language"] == "managed" else rd.PACKAGE_NATIVE
            self.installed.add(pkg)
            return subprocess.CompletedProcess(cmd, 0, stdout="Success\n", stderr="")

        if args[0] == "uninstall":
            pkg = args[1]
            self.uninstalled_packages.append(pkg)
            self.installed.discard(pkg)
            if self.fail_uninstall:
                return subprocess.CompletedProcess(cmd, 1, stdout="Failure [DELETE_FAILED_INTERNAL_ERROR]\n", stderr="")
            return subprocess.CompletedProcess(cmd, 0, stdout="Success\n", stderr="")

        if args[0] == "shell":
            sh = args[1:]
            if sh[0] == "getprop":
                return subprocess.CompletedProcess(cmd, 0, stdout=self.props.get(sh[1], "") + "\n", stderr="")
            if sh == ["wm", "size"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=f"Physical size: {self.display[0]}x{self.display[1]}\n", stderr=""
                )
            if sh[:3] == ["settings", "get", "system"]:
                return subprocess.CompletedProcess(cmd, 0, stdout=self.settings.get(sh[3], "null") + "\n", stderr="")
            if sh[:3] == ["settings", "put", "system"]:
                key, val = sh[3], sh[4]
                self.settings[key] = val
                if key == "user_rotation" and val == "1" and self._running and not self.skip_rotate:
                    self._width, self._height = self._height, self._width
                    self._target_gen += 1
                    self._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
                    self._emit_present()
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:2] == ["am", "force-stop"]:
                self._running = False
                self._paused = False
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:2] == ["am", "start"]:
                if self._running and self._paused:
                    self._paused = False
                    if not self.skip_pause_resume:
                        self._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
                        self._emit_present()
                else:
                    self._start_launch()
                return subprocess.CompletedProcess(cmd, 0, stdout="Status: ok\nComplete\n", stderr="")
            if sh[:2] == ["input", "tap"] and self._running:
                x, y = int(sh[2]), int(sh[3])
                self._serial_counter += 1
                s_down = self._serial_counter
                self._emit_android({
                    "event": "input", "frame": self._frame, "serial": s_down,
                    "kind": rd.KIND_CAPTURE, "code": 1, "x": x, "y": y, "generation": 1,
                })
                down_frame = (
                    self.tap_delivered_frame
                    if self.tap_delivered_frame is not None
                    else (0 if self.tap_receipt_result == rd.INPUT_RESULT_CANCELLED else self._frame + 1)
                )
                self._emit_android({
                    "event": "receipt", "frame": self._frame + 1, "serial": s_down,
                    "result": self.tap_receipt_result, "deliveredFrame": down_frame,
                })
                self._serial_counter += 1
                s_up = self._serial_counter
                self._emit_android({
                    "event": "input", "frame": self._frame + 1, "serial": s_up,
                    "kind": rd.KIND_UNCAPTURE, "code": 1, "x": x, "y": y, "generation": 1,
                })
                up_frame = (
                    self.tap_delivered_frame
                    if self.tap_delivered_frame is not None
                    else (0 if self.tap_receipt_result == rd.INPUT_RESULT_CANCELLED else self._frame + 2)
                )
                self._emit_android({
                    "event": "receipt", "frame": self._frame + 2, "serial": s_up,
                    "result": self.tap_receipt_result, "deliveredFrame": up_frame,
                })
                if not self.skip_touch_switch:
                    self._outfit = 1 - self._outfit
                self._emit_present()
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:3] == ["input", "motionevent", "DOWN"] and self._running:
                x, y = int(sh[3]), int(sh[4])
                if not self.skip_cancel:
                    self._pointer_down = True
                    self._serial_counter += 1
                    self._cancel_serial = self._serial_counter
                    self._emit_android({
                        "event": "input", "frame": self._frame, "serial": self._cancel_serial,
                        "kind": rd.KIND_CAPTURE, "code": 1, "x": x, "y": y, "generation": 1,
                    })
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:3] == ["input", "motionevent", "CANCEL"] and self._running:
                if not self.skip_cancel and self._pointer_down:
                    self._pointer_down = False
                    # Suspend() drains cancelled input receipt (InputResult::Cancelled = 0, deliveredFrame = 0)
                    self._emit_android({
                        "event": "receipt", "frame": self._frame, "serial": self._cancel_serial,
                        "result": rd.INPUT_RESULT_CANCELLED, "deliveredFrame": 0,
                    })
                    cap = 1 if self.leak_captured_on_cancel else 0
                    self._emit_state(
                        rd.FLAG_ACTIVE | rd.FLAG_CANCEL,
                        active=True,
                        suspended=False,
                        focused=True,
                        captured=cap,
                        pressed=0,
                    )
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:3] == ["input", "keyevent", "KEYCODE_HOME"] and self._running:
                self._paused = True
                if not self.skip_pause_resume:
                    self._emit_state(
                        rd.FLAG_FOCUS | rd.FLAG_SIZED | rd.FLAG_CANCEL,
                        active=False,
                        suspended=True,
                        focused=False,
                    )
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:3] == ["input", "keyevent", "KEYCODE_BACK"] and self._running:
                self._emit_release()
                self._running = False
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr=f"unexpected mock adb command: {cmd}")


class AndroidDeviceRunnerTests(unittest.TestCase):
    def test_valid_vulkan_13_11_and_gles3_native_and_managed_runs(self):
        cases = [
            ("vulkan", "shipping", "native", "enhanced", "1.3"),
            ("vulkan", "development", "managed", "modern", "1.3"),
            ("vulkan", "shipping", "managed", "classic", "1.1"),
            ("gles3", "development", "native", "classic", "auto"),
            ("gles3", "shipping", "managed", "classic", "auto"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for idx, (backend, profile, lang, policy, expected_tier) in enumerate(cases):
                pkg, pin, receipt = _make_package(root, backend=backend, profile=profile, language=lang, tag=str(idx))
                mock = MockAdbDevice(receipt, serial=f"PHYSARM64_{idx}", adb_port=5037, vulkan_policy=policy)
                report, raw_log = rd.run_device(
                    package_dir=pkg,
                    pin=pin,
                    serial=f"PHYSARM64_{idx}",
                    adb_path="adb",
                    adb_port=5037,
                    expected_vulkan_tier=expected_tier,
                    step_delay_sec=0.0,
                    adb_runner=mock,
                    sleep_fn=lambda _: None,
                )
                self.assertEqual(report["status"], "PASSED")
                self.assertEqual(report["deviceExecution"], "physical_arm64")
                self.assertEqual(report["backend"], backend)
                self.assertEqual(report["profile"], profile)
                self.assertEqual(report["language"], lang)
                self.assertEqual(report["device"]["abi"], "arm64-v8a")
                self.assertEqual(report["scenarios"], {
                    "touch": True,
                    "touchCancel": True,
                    "rotate": True,
                    "pauseResume": True,
                    "relaunch": True,
                    "cleanRelease": True,
                    "cleanUninstall": True,
                })
                expected_pkg = rd.PACKAGE_MANAGED if lang == "managed" else rd.PACKAGE_NATIVE
                self.assertEqual(report["packageName"], expected_pkg)
                self.assertEqual(mock.uninstalled_packages, [expected_pkg])
                self.assertEqual(mock.installed, set())
                # Rotation settings restored cleanly on exit
                self.assertEqual(mock.settings["accelerometer_rotation"], "1")
                self.assertEqual(mock.settings["user_rotation"], "0")
                self.assertIn("NOVA_ANDROID", raw_log)
                if backend == "vulkan":
                    self.assertIsNotNone(report["vulkan"])
                    self.assertTrue(report["vulkan"]["negotiated"])
                    self.assertEqual(report["vulkan"]["tier"], expected_tier)
                    self.assertEqual(report["vulkan"]["policy"], policy)
                    self.assertFalse(report["vulkan"]["glesFallbackDetected"])
                    self.assertEqual(report["vulkan"]["negotiationCount"], 2)
                else:
                    self.assertIsNone(report["vulkan"])

    def test_pins_receipt_and_apk_before_any_adb_call(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_package(root, backend="vulkan", profile="shipping", language="native")

            # Bad receipt pin -> zero ADB calls
            mock = MockAdbDevice(receipt)
            with self.assertRaises(rd.AndroidDeviceRunError):
                rd.run_device(
                    package_dir=pkg,
                    pin="0" * 64,
                    serial="R5CT123456A",
                    adb_path="adb",
                    step_delay_sec=0.0,
                    adb_runner=mock,
                    sleep_fn=lambda _: None,
                )
            self.assertEqual(mock.commands, [])

            # Tampered APK -> zero ADB calls
            apk_path = pkg / "app" / "NovaGame.apk"
            orig_apk = apk_path.read_bytes()
            apk_path.write_bytes(orig_apk + b"tamper")
            mock2 = MockAdbDevice(receipt)
            with self.assertRaises(rd.AndroidDeviceRunError):
                rd.run_device(
                    package_dir=pkg,
                    pin=pin,
                    serial="R5CT123456A",
                    adb_path="adb",
                    step_delay_sec=0.0,
                    adb_runner=mock2,
                    sleep_fn=lambda _: None,
                )
            self.assertEqual(mock2.commands, [])

            # Restore APK -> succeeds
            apk_path.write_bytes(orig_apk)
            mock3 = MockAdbDevice(receipt)
            report, _ = rd.run_device(
                package_dir=pkg,
                pin=pin,
                serial="R5CT123456A",
                adb_path="adb",
                step_delay_sec=0.0,
                adb_runner=mock3,
                sleep_fn=lambda _: None,
            )
            self.assertEqual(report["status"], "PASSED")

    def test_refuses_emulators_and_non_arm64_before_install(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_package(root, backend="vulkan", profile="shipping", language="native")

            # emulator-* serial rejected immediately without running ADB
            mock_emu_serial = MockAdbDevice(receipt, serial="emulator-5554")
            with self.assertRaises(rd.AndroidDeviceRunError):
                rd.run_device(
                    package_dir=pkg,
                    pin=pin,
                    serial="emulator-5554",
                    adb_path="adb",
                    step_delay_sec=0.0,
                    adb_runner=mock_emu_serial,
                    sleep_fn=lambda _: None,
                )
            self.assertEqual(mock_emu_serial.commands, [])

            # Empty / whitespace serial rejected immediately
            for bad_serial in ("", "   ", "bad serial"):
                with self.assertRaises(rd.AndroidDeviceRunError):
                    rd.AdbClient("adb", bad_serial)

            # Device property / state rejections must never invoke `adb install`
            bad_devices = [
                ("ro_kernel_qemu", {"qemu": "1"}),
                ("ro_boot_qemu", {"boot_qemu": "1"}),
                ("ranchu_hw", {"hardware": "ranchu"}),
                ("goldfish_hw", {"hardware": "goldfish"}),
                ("emu_model", {"model": "sdk_gphone64_arm64"}),
                ("x86_64_abi", {"abi": "x86_64"}),
                ("armeabi_v7a_abi", {"abi": "armeabi-v7a"}),
                ("api_28", {"sdk": "28"}),
                ("unauthorized", {"state": "unauthorized"}),
            ]
            for label, kwargs in bad_devices:
                mock = MockAdbDevice(receipt, **kwargs)
                with self.assertRaises(rd.AndroidDeviceRunError, msg=f"expected rejection for {label}"):
                    rd.run_device(
                        package_dir=pkg,
                        pin=pin,
                        serial="R5CT123456A",
                        adb_path="adb",
                        step_delay_sec=0.0,
                        adb_runner=mock,
                        sleep_fn=lambda _: None,
                    )
                self.assertEqual(mock.installed, set(), f"install should not run for {label}")
                self.assertFalse(
                    any("install" in cmd for cmd in mock.commands),
                    f"adb install was called despite rejection for {label}",
                )

    def test_vulkan_negotiation_and_no_gles_fallback_negative_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vk_pkg, vk_pin, vk_receipt = _make_package(root, backend="vulkan", profile="shipping", language="native")
            gles_pkg, gles_pin, gles_receipt = _make_package(root, backend="gles3", profile="shipping", language="native")

            vk_negatives = [
                ("gles_fallback", {"gles_fallback": True}, "auto"),
                ("vk_not_ready", {"vulkan_ready": False}, "auto"),
                ("missing_vk_log", {"skip_vulkan_log": True}, "auto"),
                ("bad_stage", {"vulkan_stage": 5}, "auto"),
                ("policy_none", {"vulkan_policy": "none"}, "auto"),
                ("classic_with_13_api", {"vulkan_policy": "classic", "vulkan_enabled_api": "0x403000"}, "auto"),
                ("enhanced_with_11_api", {"vulkan_policy": "enhanced", "vulkan_enabled_api": "0x401000"}, "auto"),
                ("tier_mismatch_expect_13", {"vulkan_policy": "classic"}, "1.3"),
                ("tier_mismatch_expect_11", {"vulkan_policy": "enhanced"}, "1.1"),
                ("swiftshader_icd", {"vulkan_vendor": "0x1ae0", "vulkan_device": "0xc0de"}, "auto"),
                ("lavapipe_icd", {"vulkan_vendor": "0x10005", "vulkan_device": "0x0"}, "auto"),
                ("zero_vendor", {"vulkan_vendor": "0x0"}, "auto"),
            ]
            for label, kwargs, tier in vk_negatives:
                mock = MockAdbDevice(vk_receipt, **kwargs)
                with self.assertRaises(rd.AndroidDeviceRunError, msg=f"expected rejection for {label}"):
                    rd.run_device(
                        package_dir=vk_pkg,
                        pin=vk_pin,
                        serial="R5CT123456A",
                        adb_path="adb",
                        expected_vulkan_tier=tier,
                        step_delay_sec=0.0,
                        adb_runner=mock,
                        sleep_fn=lambda _: None,
                    )
                # Even on failure, clean uninstall and rotation restore MUST execute!
                self.assertEqual(mock.uninstalled_packages, [rd.PACKAGE_NATIVE], f"missing cleanup uninstall for {label}")
                self.assertEqual(mock.settings["user_rotation"], "0")
                self.assertEqual(mock.settings["accelerometer_rotation"], "1")

            # GLES3 APK emitting NOVA_VULKAN must also be rejected
            gles_bad = MockAdbDevice(gles_receipt, emit_vulkan_on_gles=True)
            with self.assertRaises(rd.AndroidDeviceRunError):
                rd.run_device(
                    package_dir=gles_pkg,
                    pin=gles_pin,
                    serial="R5CT123456A",
                    adb_path="adb",
                    step_delay_sec=0.0,
                    adb_runner=gles_bad,
                    sleep_fn=lambda _: None,
                )
            self.assertEqual(gles_bad.uninstalled_packages, [rd.PACKAGE_NATIVE])

            # Clean restore passes
            clean_vk = MockAdbDevice(vk_receipt, vulkan_policy="enhanced")
            ok_report, _ = rd.run_device(
                package_dir=vk_pkg,
                pin=vk_pin,
                serial="R5CT123456A",
                adb_path="adb",
                expected_vulkan_tier="1.3",
                step_delay_sec=0.0,
                adb_runner=clean_vk,
                sleep_fn=lambda _: None,
            )
            self.assertEqual(ok_report["status"], "PASSED")

    def test_lifecycle_integrity_and_cleanup_negative_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_package(root, backend="vulkan", profile="development", language="managed")

            lifecycle_negatives = [
                ("skip_touch_switch", {"skip_touch_switch": True}),
                ("cancelled_tap_receipt", {"tap_receipt_result": rd.INPUT_RESULT_CANCELLED}),
                ("invalid_receipt_result", {"tap_receipt_result": 99}),
                ("game_receipt_zero_frame", {"tap_receipt_result": rd.INPUT_RESULT_GAME, "tap_delivered_frame": 0}),
                ("skip_cancel", {"skip_cancel": True}),
                ("leak_captured_on_cancel", {"leak_captured_on_cancel": True}),
                ("skip_rotate", {"skip_rotate": True}),
                ("skip_pause_resume", {"skip_pause_resume": True}),
                ("skip_relaunch", {"skip_relaunch": True}),
                ("leak_source_refs", {"leak_release_field": "sourceReferences"}),
                ("leak_runtime", {"leak_release_field": "runtime"}),
                ("leak_display", {"leak_release_field": "display"}),
                ("nonzero_release_status", {"leak_release_field": "status"}),
                ("fatal_exception", {"inject_fatal": True}),
                ("wrong_build_id", {"wrong_build_id": True}),
                ("bool_as_int_frame", {"bad_frame_bool": True}),
                ("duplicate_json_key", {"duplicate_json_key": True}),
                ("uninstall_failure", {"fail_uninstall": True}),
            ]
            for label, kwargs in lifecycle_negatives:
                mock = MockAdbDevice(receipt, **kwargs)
                with self.assertRaises(rd.AndroidDeviceRunError, msg=f"expected rejection for {label}"):
                    rd.run_device(
                        package_dir=pkg,
                        pin=pin,
                        serial="R5CT123456A",
                        adb_path="adb",
                        step_delay_sec=0.0,
                        adb_runner=mock,
                        sleep_fn=lambda _: None,
                    )
                self.assertEqual(mock.uninstalled_packages, [rd.PACKAGE_MANAGED], f"uninstall missing for {label}")
                self.assertEqual(mock.settings["accelerometer_rotation"], "1")
                self.assertEqual(mock.settings["user_rotation"], "0")

            # Clean restore passes
            restored = MockAdbDevice(receipt)
            report, _ = rd.run_device(
                package_dir=pkg,
                pin=pin,
                serial="R5CT123456A",
                adb_path="adb",
                step_delay_sec=0.0,
                adb_runner=restored,
                sleep_fn=lambda _: None,
            )
            self.assertEqual(report["status"], "PASSED")

    def test_cli_exit_codes_and_overwrite_protection(self):
        script = _HERE / "run_device.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, _ = _make_package(root, backend="vulkan", profile="shipping", language="native", tag="cli")

            # Bad pin fails cleanly at pin stage without requiring adb
            bad_pin = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", "0" * 64, "--serial", "PHYS01"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(bad_pin.returncode, 1)
            self.assertIn("digest mismatch", bad_pin.stderr)

            # Emulator serial fails cleanly
            emu = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--package", str(pkg), "--pin", pin,
                    "--serial", "emulator-5554", "--adb", str(root / "fake_adb"),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(emu.returncode, 1)
            self.assertIn("emulator", emu.stderr.lower())

            # Refuses to overwrite existing --out
            existing = root / "existing.json"
            existing.write_text("{}", encoding="utf-8")
            overwrite = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--package", str(pkg), "--pin", pin,
                    "--serial", "PHYS01", "--adb", str(root / "fake_adb"),
                    "--out", str(existing),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(overwrite.returncode, 1)
            self.assertIn("refusing to overwrite", overwrite.stderr)


if __name__ == "__main__":
    unittest.main()
