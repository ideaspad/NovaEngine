"""Offline mock-ADB unit, negative, and restore tests for LBSHIP-04 run_device.py."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import run_device as rd


def _check_adb(condition: bool, cmd: list[str]) -> None:
    # The host runner also executes this suite with -O.
    if not condition:
        raise AssertionError(f"unexpected ADB command or device state: {cmd!r}")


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
        self._input_gen = 1
        self._mount = 1
        self._last_outfit = 0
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

    @property
    def _pid(self) -> int:
        return 18192 + self._launch_count

    def _emit_android(self, payload: dict) -> None:
        if payload.get("event") in ("state", "input"):
            payload["generation"] = self._input_gen
        raw = json.dumps(payload, separators=(",", ":"))
        if self.duplicate_json_key and payload.get("event") == "application":
            raw = raw[:-1] + ',"status":0}'
        self.logcat_lines.append(f"12-27 22:00:00.100  {self._pid}  {self._pid} I NovaAndroid: NOVA_ANDROID {raw}")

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
        self.logcat_lines.append(f"12-27 22:00:00.090  {self._pid}  {self._pid} {lvl} NovaGraphics: NOVA_VULKAN {raw}")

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
        if self._last_outfit != self._outfit:
            self._mount += 1
            self._last_outfit = self._outfit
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
            "mount": self._mount,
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
        self._input_gen = self._mount = 1
        self._last_outfit = 0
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
            _check_adb(cmd[idx : idx + 2] == ["-P", str(self.adb_port)], cmd)
            idx += 2
        _check_adb(cmd[idx : idx + 2] == ["-s", self.serial], cmd)
        args = cmd[idx + 2 :]

        if args == ["get-state"]:
            return subprocess.CompletedProcess(cmd, 0, stdout=f"{self.state}\n", stderr="")

        pkg = rd.PACKAGE_MANAGED if self.receipt["language"] == "managed" else rd.PACKAGE_NATIVE
        if args[:2] == ["logcat", "-d"]:
            _check_adb(args[2:] == ["-v", "threadtime", "-T", "1798434000.123456789", "--uid=10177",
                                    "-s", "NovaAndroid:I", "NovaAndroidNative:I", "NovaGraphics:I",
                                    "AndroidRuntime:E", "libc:F"], cmd)
            return subprocess.CompletedProcess(cmd, 0, stdout="\n".join(self.logcat_lines) + "\n", stderr="")

        if args[0] == "install":
            _check_adb(args[1:5] == ["-R", "-t", "--user", "0"] and pkg not in self.installed, cmd)
            self.installed.add(pkg)
            return subprocess.CompletedProcess(cmd, 0, stdout="Success\n", stderr="")

        if args[0] == "uninstall":
            _check_adb(args[1:] == [pkg] and pkg in self.installed, cmd)
            self.uninstalled_packages.append(pkg)
            self.installed.discard(pkg)
            if self.fail_uninstall:
                return subprocess.CompletedProcess(cmd, 1, stdout="Failure [DELETE_FAILED_INTERNAL_ERROR]\n", stderr="")
            return subprocess.CompletedProcess(cmd, 0, stdout="Success\n", stderr="")

        if args[0] == "shell":
            sh = args[1:]
            if sh == ["am", "get-current-user"]:
                return subprocess.CompletedProcess(cmd, 0, stdout="0\n", stderr="")
            if sh == ["pm", "list", "packages", "-u", pkg]:
                value = f"package:{pkg}\n" if pkg in self.installed else ""
                return subprocess.CompletedProcess(cmd, 0, stdout=value, stderr="")
            path = f"/data/app/~~r1==/{pkg}-r2==/base.apk"
            if sh == ["pm", "list", "packages", "-U", "--user", "0", pkg] and pkg in self.installed:
                return subprocess.CompletedProcess(cmd, 0, stdout=f"package:{pkg} uid:10177\n", stderr="")
            if sh == ["pm", "path", "--user", "0", pkg] and pkg in self.installed:
                return subprocess.CompletedProcess(cmd, 0, stdout=f"package:{path}\n", stderr="")
            if sh == ["sha256sum", path]:
                digest = self.receipt["files"]["NovaGame.apk"]
                return subprocess.CompletedProcess(cmd, 0, stdout=f"{digest}  {path}\n", stderr="")
            if sh == ["date", "+%s.%N"]:
                return subprocess.CompletedProcess(cmd, 0, stdout="1798434000.123456789\n", stderr="")
            if sh[:3] == ["settings", "--user", "0"]:
                sh = ["settings"] + sh[3:]
            if sh[:3] == ["settings", "delete", "system"]:
                self.settings.pop(sh[3], None)
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if "NOVA_FOCUS_1" in sh[0]:
                _check_adb(f"grep -F ' {pkg}/' >/dev/null" in sh[0], cmd)
                _check_adb("dumpsys input | grep -E" in sh[0] and "Splash Screen " in sh[0], cmd)
                title = rd.ACTIVITY_MANAGED if pkg == rd.PACKAGE_MANAGED else rd.ACTIVITY_NATIVE
                rect = f"[0,0][{self._width},{self._height}]"
                body = ("NOVA_FOCUS_1\n1798434001.123456789\n"
                        f"  6: name='af7fc78 {pkg}/{title}', id=6466, displayId=0, "
                        f"inputConfig=0x0, alpha=1.00, frame={rect}, globalScale=1.000000, "
                        f"touchableRegion={rect}, ownerPid={self._pid}, ownerUid=10177\n")
                return subprocess.CompletedProcess(cmd, 0, stdout=body, stderr="")
            if "NOVA_INPUT_BEGIN" in sh[0]:
                _check_adb(sh[0].count(f"grep -F ' {pkg}/' >/dev/null") == 2, cmd)
                args = sh[0].split(" && input ")[-1].split(";", 1)[0].split()
                inner = self(cmd[:idx + 2] + ["shell", "input"] + args, timeout=timeout)
                self.commands.pop()
                focus_after = 0 if args[:2] == ["keyevent", "KEYCODE_BACK"] else 1
                output = ("NOVA_INPUT_BEGIN 1798434001.123456789 1\n" + inner.stdout
                          + f"NOVA_INPUT_END 1798434001.234567891 {focus_after} {inner.returncode}\n")
                return subprocess.CompletedProcess(cmd, inner.returncode, stdout=output, stderr=inner.stderr)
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
                if key == "user_rotation" and self._running and not self.skip_rotate:
                    self._input_gen += 1
                    self._width, self._height = self._height, self._width
                    self._target_gen += 1
                    self._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
                    self._emit_present()
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:2] == ["am", "force-stop"]:
                _check_adb(sh[2:] == ["--user", "0", pkg] and self._running is False, cmd)
                self._running = False
                self._paused = False
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:2] == ["am", "start"] and sh[-1] != "android.intent.category.HOME":
                if self._running and self._paused:
                    self._paused = False
                    if not self.skip_pause_resume:
                        self._device_gen += 1
                        self._width, self._height = self.display
                        if self.receipt["backend"] == "vulkan" and not self.skip_vulkan_log:
                            self._emit_vulkan()
                        self._target_gen += 1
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
                self._frame += 1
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
                    self._input_gen += 1
                    cap = 1 if self.leak_captured_on_cancel else 0
                    self._emit_state(
                        rd.FLAG_ACTIVE | rd.FLAG_CANCEL,
                        active=True,
                        suspended=False,
                        focused=True,
                        captured=cap,
                        pressed=0,
                    )
                    self._emit_present()
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if sh[:2] == ["am", "start"] and sh[-1] == "android.intent.category.HOME" and self._running:
                _check_adb(sh[-4:] == ["-a", "android.intent.action.MAIN", "-c", "android.intent.category.HOME"], cmd)
                self._paused = True
                self._input_gen += 1
                if not self.skip_pause_resume:
                    self._emit_state(
                        rd.FLAG_LOST | rd.FLAG_CANCEL,
                        active=False,
                        suspended=True,
                        focused=False,
                    )
                return subprocess.CompletedProcess(cmd, 0, stdout="Status: ok\nComplete\n", stderr="")
            if sh[:3] == ["input", "keyevent", "KEYCODE_BACK"] and self._running:
                self._input_gen += 1
                self._emit_state(rd.FLAG_LOST | rd.FLAG_CANCEL, active=False, suspended=True, focused=False)
                self._emit_release()
                self._running = False
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr=f"unexpected mock adb command: {cmd}")


class DroppedTap:
    """Script an empty first tap and a narrowly scoped system log. No device access."""

    def __init__(self, *, system=None, change=None):
        self.system = system if system is not None else self.rows()
        self.change = change
        self.taps = 0
        self.lookups = 0
        self.windows = 0

    @staticmethod
    def rows():
        return (
            "--------- beginning of main\n"
            "1798434001.123457  1234  1235 W MIUIInput: Input event injection from package: null action ACTION_DOWN\n"
            "1798434001.125500  1234  1235 W MIUIInput: Input event injection from package: null action ACTION_UP\n"
            "1798434001.125500  1234  1236 I InputDispatcher: Dropping event because the "
            "pointer is not down or we previously dropped the pointer down event in display 0: MotionEvent(action=UP)\n"
            "1798434001.234567  1234  1235 W InputManager: Input event injection from pid 7777 failed.\n"
        )

    def __call__(self, device, args):
        if args[:4] == ["logcat", "-d", "-v", "epoch"]:
            self.lookups += 1
            _check_adb(args[4:] == ["-T", "1798434001.123456789", "--uid=1000", "-s",
                                    "MIUIInput:W", "InputDispatcher:I", "InputManager:W"], args)
            if self.change == "system failure":
                return 1, self.system, "sensitive diagnostic"
            if self.change == "late state":
                device._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
            if self.change == "late input":
                device._emit_android({"event": "input", "kind": rd.KIND_CAPTURE})
            if self.change == "late fatal":
                device.logcat_lines.append("12-28 09:01:01.000 18193 18193 E NovaAndroidNative: NovaAndroidTick failed")
            return 0, self.system, ""
        if args[0] != "shell":
            return
        if "NOVA_FOCUS_1" in args[1]:
            self.windows += 1
            if self.windows in (3, 4):
                row = device(["adb", "-P", "5111", "-s", "PHONE", *args]).stdout
                row = row.replace("1798434001.123456789", f"1798434001.{self.windows}00000000")
                if self.windows == 3 and self.change == "pid":
                    row = row.replace("ownerPid=18193", "ownerPid=18195")
                if self.windows == 4:
                    if self.change == "uid":
                        row = row.replace("ownerUid=10177", "ownerUid=10178")
                    if self.change == "focus":
                        row = row.replace("NOVA_FOCUS_1", "NOVA_FOCUS_0")
                    if self.change == "bounds":
                        row = row.replace("frame=[0,", "frame=[20,")
                    if self.change == "time":
                        row = row.replace("1798434001.4", "1798434001.1")
                return 0, row, ""
        if "&& input tap" in args[1]:
            self.taps += 1
            if self.taps == 1:
                if self.change == "input":
                    device._emit_android({"event": "input", "kind": rd.KIND_CAPTURE})
                if self.change == "receipt":
                    device._emit_android({"event": "receipt", "serial": 500})
                if self.change == "state":
                    device._emit_state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
                if self.change == "denied":
                    return 1, "", "java.lang.SecurityException: requires INJECT_EVENTS"
                focus = int(self.change != "focus after")
                return 0, ("NOVA_INPUT_BEGIN 1798434001.123456789 1\n"
                           f"NOVA_INPUT_END 1798434001.234567891 {focus} 0\n"), ""
            if self.taps == 2:
                if self.change == "retry dropped":
                    return 0, ("NOVA_INPUT_BEGIN 1798434001.523456789 1\n"
                               "NOVA_INPUT_END 1798434001.634567891 1 0\n"), ""
                result = device(["adb", "-P", "5111", "-s", "PHONE", *args])
                row = result.stdout.replace("1798434001.1", "1798434001.5").replace("1798434001.2", "1798434001.6")
                if self.change == "retry lost focus":
                    row = row.replace(" 1 0\n", " 0 0\n")
                return result.returncode, row, result.stderr


class AndroidDeviceRunnerTests(unittest.TestCase):
    def test_bad_adb_commands_rejected_even_under_optimization(self):
        device = MockAdbDevice({"language": "native"}, serial="PHONE", adb_port=5111)
        prefix = ["adb", "-P", "5111", "-s", "PHONE"]
        pkg = rd.PACKAGE_NATIVE
        self.assertEqual(device([*prefix, "get-state"]).stdout, "device\n")
        for command in (
            ["adb", "-P", "5110", "-s", "PHONE", "get-state"],
            ["adb", "-P", "5111", "-s", "OTHER", "get-state"],
            [*prefix, "logcat", "-d", "-v", "threadtime"],
            [*prefix, "install", "-r", "-t", "--user", "0", "test.apk"],
            [*prefix, "uninstall", pkg],
            [*prefix, "shell", "NOVA_FOCUS_1"],
            [*prefix, "shell", f"NOVA_FOCUS_1 grep -F ' {pkg}/' >/dev/null"],
            [*prefix, "shell", f"NOVA_INPUT_BEGIN grep -F ' {pkg}/' >/dev/null"],
            [*prefix, "shell", "am", "force-stop", "--user", "1", pkg],
        ):
            with self.subTest(command=command), self.assertRaisesRegex(AssertionError, "unexpected ADB"):
                device(command)
        self.assertFalse(device.installed)
        self.assertFalse(device.uninstalled_packages)
        device._running = True
        with self.assertRaisesRegex(AssertionError, "unexpected ADB"):
            device([*prefix, "shell", "am", "start", "android.intent.category.HOME"])
        with self.assertRaisesRegex(AssertionError, "unexpected ADB"):
            DroppedTap()(device, ["logcat", "-d", "-v", "epoch", "--uid=10177"])

    def _trial(self, temp: str, intercept, *, settings=None, initial=False, delay=0.0, manual=False,
               retry=False, **overrides):
        root = Path(temp)
        pkg, pin, receipt = _make_package(root, backend="gles3", profile="development", language="native")
        device = MockAdbDevice(receipt, serial="PHONE", adb_port=5111, **overrides)
        if initial:
            device.installed.add(rd.PACKAGE_NATIVE)
        if settings is not None:
            device.settings = dict(settings)
        evidence = {}

        def runner(cmd, *, timeout):
            args = cmd[5:]
            immediate = intercept(device, args)
            if immediate is not None:
                return subprocess.CompletedProcess(cmd, *immediate)
            return device(cmd, timeout=timeout)

        def run():
            return rd.run_device(
                package_dir=pkg, pin=pin, serial="PHONE", adb_path="adb", adb_port=5111,
                step_delay_sec=delay, timeout_sec=1.0, adb_runner=runner, sleep_fn=lambda _: None,
                evidence=evidence, manual_input=manual, retry_confirmed_drop=retry,
            )
        return device, evidence, run

    def test_protect_existing_and_unconfirmed_installations(self):
        for case in ("present", "unknown", "race", "no_confirmation", "digest", "uid", "path"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                def intercept(device, args):
                    if case == "unknown" and args[:5] == ["shell", "pm", "list", "packages", "-u"]:
                        return 0, "Error: package manager is unavailable", ""
                    if case in ("race", "no_confirmation") and args[0] == "install":
                        device.installed.add(rd.PACKAGE_NATIVE)
                        return 0, "Failure [INSTALL_FAILED_ALREADY_EXISTS]" if case == "race" else "", ""
                    if case == "digest" and args[:2] == ["shell", "sha256sum"]:
                        return 0, "0" * 64 + "  " + args[2], ""
                    if case == "uid" and args[:5] == ["shell", "pm", "list", "packages", "-U"]:
                        return 0, "package:org.novaengine.library.nativeapp uid:1000", ""
                    if case == "path" and args[:3] == ["shell", "pm", "path"]:
                        return 0, "package:/data/app/sample/base.apk\npackage:/tmp/not-the-apk", ""

                device, evidence, run = self._trial(tmp, intercept, initial=case == "present")
                with self.assertRaises(rd.AndroidDeviceRunError):
                    run()
                self.assertFalse(device.uninstalled_packages)
                self.assertFalse(any("force-stop" in cmd or "start" in cmd for cmd in device.commands))
                if case in ("present", "unknown"):
                    self.assertFalse(any("install" in cmd for cmd in device.commands))
                self.assertNotIn("installed", evidence)

    def test_ownership_changed_after_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if device._launch_count and args[:2] == ["shell", "sha256sum"]:
                    return 0, "0" * 64 + "  " + args[2], ""

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "digest mismatch"):
                run()
            self.assertFalse(device.uninstalled_packages)
            self.assertFalse(any("force-stop" in cmd for cmd in device.commands))
            self.assertTrue(evidence["cleanupErrors"])
            self.assertTrue(evidence["rotationRestored"])

    def test_focus_loss_preserves_logs_and_suppresses_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[0] == "shell" and "&& input tap" in args[1]:
                    return 1, "", ""

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "not focused"):
                run()
            self.assertIn("NOVA_ANDROID", evidence["raw"])
            self.assertNotIn('"event":"input"', evidence["raw"])
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
            self.assertFalse(any("-c" in cmd for cmd in device.commands))

    def test_readiness_retries_and_rotation_restore_absent_values(self):
        for settings in ({}, {"accelerometer_rotation": "0", "user_rotation": "2"}):
            with self.subTest(settings=settings), tempfile.TemporaryDirectory() as tmp:
                delays = [0]

                def intercept(device, args):
                    if args[0] == "logcat" and delays[0] < 3:
                        delays[0] += 1
                        return 0, "", ""

                device, evidence, run = self._trial(tmp, intercept, delay=0.1, settings=settings)
                report, raw = run()
                self.assertEqual(delays[0], 3)
                self.assertEqual(report["status"], "PASSED")
                self.assertEqual(device.settings, settings)
                self.assertEqual(evidence["raw"], raw)
                self.assertTrue(evidence["rotationRestored"])
                self.assertEqual(len(evidence["steps"]), 11)
                self.assertEqual(report["logcatSha256"], _sha(raw.encode()))

    def test_incomplete_pause_rejected_preserves_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[-1] == "android.intent.category.HOME":
                    device._emit_state(rd.FLAG_CANCEL, active=False, suspended=True, focused=False)
                    return 0, "Status: ok\n", ""

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "surface loss"):
                run()
            self.assertIn('"event":"present"', evidence["raw"])
            self.assertTrue(evidence["rotationRestored"])
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_restore_failure_cannot_pass_or_skip_uninstall(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[-3:] == ["system", "user_rotation", "0"]:
                    return 1, "", "rotation failed"

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "restore user_rotation"):
                run()
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
            self.assertEqual(device.settings["accelerometer_rotation"], "1")
            self.assertFalse(evidence["rotationRestored"])

    def test_bad_manifest_before_real_transport(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            sdk = root / "sdk"
            bt = sdk / "build-tools/36.0.0"
            bt.mkdir(parents=True)
            (bt / "aapt2.exe").touch()
            with mock.patch.object(rd, "_default_subprocess_runner", return_value=subprocess.CompletedProcess(
                    [], 0, "package: name='org.wrong.package' versionCode='1'", "")):
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, "manifest package mismatch"):
                    rd._check_manifest(root / "no.apk", rd.PACKAGE_NATIVE, sdk)

    def test_cli_persists_failure_reports(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            report, log = root / "fail.json", root / "fail.log"
            scripted = "I NovaAndroid: NOVA_ANDROID {\"event\":\"application\",\"status\":9}\n"

            def fail(**kwargs):
                kwargs["evidence"].update(raw=scripted, stage="startup")
                raise rd.AndroidDeviceRunError("startup error")

            args = ["--package", str(root), "--pin", "a"*64, "--serial", "PHONE",
                    "--out", str(report), "--logcat-out", str(log)]
            with mock.patch.object(rd, "run_device", side_effect=fail), mock.patch("builtins.print"):
                self.assertEqual(rd.main(args), 1)
            actual = json.loads(report.read_bytes())
            self.assertEqual(actual["status"], "FAILED")
            self.assertEqual(actual["evidence"]["stage"], "startup")
            self.assertEqual(actual["logcatSha256"], _sha(log.read_bytes()))
            self.assertEqual(log.read_bytes(), scripted.encode())

    def test_exact_system_drop_sequence_and_closed_interval(self):
        start, end = "1798434001.123457000", "1798434001.234567000"
        rows = DroppedTap.rows()
        lines = rows.splitlines()
        proof = rd._drop_markers(rows, start, end)
        self.assertTrue(rd._confirmed_drop(proof))
        self.assertEqual([e["kind"] for e in proof], list(rd._DROP_SEQUENCE))
        self.assertNotIn("7777", json.dumps(proof))
        for src, dst in (
            ("null action", "some.other.app action"),
            (" W MIUIInput", " I MIUIInput"),
            (" I InputDispatcher", " W InputDispatcher"),
            (" W InputManager", " I InputManager"),
            ("ACTION_UP", "ACTION_DOWN"),
            ("display 0", "display 1"),
            ("action=UP", "action=DOWN"),
            ("failed.", "timed out."),
            ("failed.", "failed. INJECT_EVENTS"),
            ("1234  1236", "1237  1236"),
            ("1235 W InputManager", "1237 W InputManager"),
            ("1798434001.123457", "1798434001.123456999"),
            ("1798434001.234567", "1798434001.234567001"),
            ("1798434001.234567", "1798434001.124"),
        ):
            changed = rows.replace(src, dst)
            self.assertNotEqual(changed, rows)
            with self.subTest(src=src, dst=dst):
                self.assertFalse(rd._confirmed_drop(rd._drop_markers(changed, start, end)))
        for changed in ([], lines[:-1], lines[2:], lines + lines[1:2], [lines[2], lines[1], *lines[3:]],
                        lines + ["INJECT_EVENTS"], lines + ["bad row"]):
            self.assertFalse(rd._confirmed_drop(rd._drop_markers("\n".join(changed), start, end)))

    def test_retry_is_opt_in_and_bounded_to_first_tap(self):
        for retry in (False, True):
            with self.subTest(retry=retry), tempfile.TemporaryDirectory() as tmp:
                stub = DroppedTap()
                device, evidence, run = self._trial(tmp, stub, retry=retry)
                if not retry:
                    with self.assertRaisesRegex(rd.AndroidDeviceRunError, "no touch input"):
                        run()
                    self.assertEqual((stub.taps, stub.lookups), (1, 0))
                    self.assertEqual(evidence["dropCheck"], {})
                else:
                    report, raw = run()
                    capture = report["capture"]
                    self.assertTrue(capture["retryConfirmedDrop"])
                    proof = capture["dropCheck"]
                    self.assertEqual(proof["decision"], "confirmed drop")
                    self.assertEqual((stub.taps, stub.lookups), (3, 1))
                    self.assertEqual(proof["windowIndices"], [0, 1, 2, 3])
                    self.assertEqual(len(proof["appSamples"]), 4)
                    self.assertEqual(proof["appSamples"][:3], [proof["appSamples"][0]] * 3)
                    self.assertNotEqual(proof["appSamples"][-1], proof["appSamples"][0])
                    self.assertTrue(rd._confirmed_drop(proof["markers"]))
                    dispatches = capture["dispatches"]
                    self.assertEqual([d["args"][0] for d in dispatches],
                                     ["tap", "tap", "motionevent", "motionevent", "tap", "keyevent", "keyevent"])
                    self.assertEqual(dispatches[0]["args"], dispatches[1]["args"])
                    self.assertLess(rd._device_ns(dispatches[0]["end"]), rd._device_ns(dispatches[1]["start"]))
                    self.assertNotIn("InputManager:", raw)
                    self.assertTrue(report["scenarios"]["cleanRelease"])
                self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
                self.assertTrue(evidence["rotationRestored"])
        with tempfile.TemporaryDirectory() as tmp:
            device, evidence, run = self._trial(tmp, lambda *_: None, manual=True, retry=True)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "requires automated input"):
                run()
            self.assertEqual(device.commands, [])

    def test_decline_ambiguous_or_late_drop(self):
        for change in ("pid", "uid", "focus", "bounds", "time", "input", "receipt", "state",
                       "focus after", "denied", "system failure", "late state", "late input", "late fatal",
                       "retry dropped", "retry lost focus"):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as tmp:
                stub = DroppedTap(change=change)
                device, evidence, run = self._trial(tmp, stub, retry=True)
                with self.assertRaises(rd.AndroidDeviceRunError):
                    run()
                expected = 2 if change.startswith("retry ") else 1
                self.assertEqual(stub.taps, expected)
                self.assertEqual(len(evidence["dispatches"]), expected)
                if change in {"input", "receipt", "state", "denied", "focus after"}:
                    self.assertEqual(stub.lookups, 0)
                if change == "late fatal":
                    self.assertIn("NovaAndroidTick failed", evidence["raw"])
                self.assertNotIn("sensitive diagnostic", json.dumps(evidence))
                self.assertTrue(evidence["cleanUninstall"])
                self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_missing_or_denied_system_evidence_never_retries(self):
        for rows in ("", DroppedTap.rows().replace("failed.", "denied: INJECT_EVENTS"),
                     DroppedTap.rows().replace("failed.", "failed. other.private.app"),
                     DroppedTap.rows().replace("display 0", "display 9")):
            with self.subTest(sample=rows[-36:]), tempfile.TemporaryDirectory() as tmp:
                stub = DroppedTap(system=rows)
                device, evidence, run = self._trial(tmp, stub, retry=True)
                with self.assertRaises(rd.AndroidDeviceRunError):
                    run()
                self.assertEqual((stub.taps, stub.lookups), (1, 1))
                self.assertNotIn("other.private.app", json.dumps(evidence))
                self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_no_retry_after_real_input_or_on_subsequent_actions(self):
        for missed in ("none", "cancel", "restore", "back"):
            with self.subTest(missed=missed), tempfile.TemporaryDirectory() as tmp:
                actions = []

                def intercept(device, args):
                    self.assertNotEqual(args[:4], ["logcat", "-d", "-v", "epoch"])
                    if args[0] != "shell" or "&& input " not in args[1]:
                        return
                    action = args[1].split("&& input ")[1].split(";")[0]
                    actions.append(action)
                    if "motionevent CANCEL" in action:
                        device._outfit = 0
                    if ((missed == "restore" and action.startswith("tap ") and len(actions) > 1)
                            or (missed == "cancel" and "CANCEL" in action)
                            or (missed == "back" and "BACK" in action)):
                        return 0, ("NOVA_INPUT_BEGIN 1798434012.010000000 1\n"
                                   "NOVA_INPUT_END 1798434012.020000000 1 0\n"), ""

                device, evidence, run = self._trial(tmp, intercept, retry=True)
                if missed == "none":
                    report, _ = run()
                    self.assertEqual(report["status"], "PASSED")
                else:
                    with self.assertRaises(rd.AndroidDeviceRunError):
                        run()
                self.assertEqual(len(actions), {"none": 7, "restore": 4, "cancel": 3, "back": 6}[missed])
                self.assertEqual(evidence["dropCheck"]["decision"], "app log advanced")
                self.assertTrue(evidence["cleanUninstall"])

    def test_recovery_tap_requires_a_new_p_mount_and_both_game_receipts(self):
        with tempfile.TemporaryDirectory() as tmp:
            dev, data, run = self._trial(tmp, lambda *_: None)
            report, raw = run()
            pin = {"receipt": dev.receipt,
                   "pRevision": dev.receipt["content"]["p"]["contentRevision"],
                   "qRevision": dev.receipt["content"]["q"]["contentRevision"],
                   "contentBuildId": dev.receipt["content"]["q"]["buildId"]}
            parsed = rd.parse_logcat(raw)
            steps = report["capture"]["steps"]
            start = next(s["eventIndex"] for s in steps if s["step"] == "recovered present")
            finish = next(s["eventIndex"] for s in steps if s["step"] == "post-recovery touch changed to red")
            self.assertEqual(finish, start + 5)
            self.assertTrue(rd.verify_device_logs(parsed, pin)["scenarios"]["postRecoveryTouch"])
            self.assertEqual(report["capture"]["strictFirstLaunch"]["lifecycle"]["deviceAfterRecovery"], 2)
            self.assertEqual([s["windows"][0]["uid"] for s in data["windowChecks"]],
                             ["10177"] * len(data["windowChecks"]))
            events = parsed["androidEvents"]
            recovered, p = events[start], events[finish]
            self.assertEqual(recovered["revision"], pin["qRevision"])
            self.assertEqual(p["revision"], pin["pRevision"])
            self.assertGreater(p["mount"], recovered["mount"])
            self.assertGreater(recovered["device"], 1)
            self.assertEqual(recovered["device"], p["device"])
            self.assertEqual(recovered["targetGeneration"], p["targetGeneration"])
            changes = [
                (0, {"device": 1}), (0, {"targetGeneration": 2}), (0, {"desired": 0}),
                (0, {"mount": recovered["mount"] + 1}),
                (-1, {"captured": 1}), (-1, {"device": 9}), (-1, {"focused": False}),
                (1, {"generation": 1}), (1, {"serial": 1}), (1, {"kind": rd.KIND_UNCAPTURE}),
                (1, {"x": recovered["width"]}), (1, {"frame": recovered["frame"] - 1}),
                (2, {"serial": 1}), (2, {"result": rd.INPUT_RESULT_UI}), (2, {"deliveredFrame": 1}),
                (3, {"kind": rd.KIND_CAPTURE}), (3, {"generation": 1}),
                (4, {"serial": events[start + 2]["serial"]}), (4, {"result": rd.INPUT_RESULT_CANCELLED}),
                (4, {"deliveredFrame": p["frame"] + 1}),
                (5, {"mount": recovered["mount"]}), (5, {"desired": 1}), (5, {"device": 3}),
                (5, {"width": p["width"] + 1}), (5, {"targetGeneration": 7}),
                (5, {"revision": pin["qRevision"]}), (5, {"r": 0, "g": 255}),
                (6, {"pressed": 1}), (6, {"captured": 1}),
            ]
            for offset, fields in changes:
                with self.subTest(offset=offset, fields=fields):
                    modified = [dict(e) for e in events]
                    modified[start + offset].update(fields)
                    with self.assertRaises(rd.AndroidDeviceRunError):
                        rd.verify_device_logs(dict(parsed, androidEvents=modified), pin)
            for offset in range(1, 7):
                with self.subTest(remove=offset):
                    modified = [dict(e) for e in events]
                    del modified[start + offset]
                    with self.assertRaises(rd.AndroidDeviceRunError):
                        rd.verify_device_logs(dict(parsed, androidEvents=modified), pin)
            # The original run-40 shape has a green recovery followed immediately
            # by shutdown. Never let launch 2's initial P fulfill the interaction.
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "missing verified post-recovery"):
                rd.verify_device_logs(dict(parsed, androidEvents=events[:start+1] + events[finish+1:]), pin)

    def test_recovery_dispatch_missing_or_unconfirmed_has_no_second_attempt(self):
        for fault in ("no-events", "lost-focus", "input-denied", "bad-pixel", "moved"):
            with self.subTest(fault=fault), tempfile.TemporaryDirectory() as tmp:
                calls = []

                def intercept(device, args):
                    if device._device_gen < 2:
                        return
                    if args[:4] == ["logcat", "-d", "-v", "epoch"]:
                        return 0, "", ""
                    if args[0] != "shell" or "&& input tap " not in args[1]:
                        return
                    calls.append(args)
                    if fault == "input-denied":
                        return 1, "", "SecurityException: INJECT_EVENTS permission denied"
                    if fault == "lost-focus":
                        return 0, ("NOVA_INPUT_BEGIN 1798434001.123456789 1\n"
                                   "NOVA_INPUT_END 1798434001.234567891 0 0\n"), ""
                    if fault == "no-events":
                        return 0, ("NOVA_INPUT_BEGIN 1798434001.123456789 1\n"
                                   "NOVA_INPUT_END 1798434001.234567891 1 0\n"), ""
                    if fault == "bad-pixel":
                        device.skip_touch_switch = True
                    if fault == "moved":
                        actual = args[1].replace("input tap 540 1200", "input tap 530 1200")
                        result = device(["adb", "-P", "5111", "-s", "PHONE", "shell", actual])
                        return result.returncode, result.stdout, result.stderr

                device, evidence, run = self._trial(tmp, intercept, retry=True)
                with self.assertRaises(rd.AndroidDeviceRunError):
                    run()
                self.assertEqual(len(calls), 1)
                self.assertEqual(device._launch_count, 1)
                self.assertNotIn("retryDispatch", evidence["recoveryDropCheck"])
                self.assertTrue(evidence["cleanUninstall"])

    def test_recovery_drop_requires_its_own_evidence_and_allows_only_one_replacement(self):
        with tempfile.TemporaryDirectory() as tmp:
            first, recovery = DroppedTap(), DroppedTap()

            def intercept(device, args):
                if device._device_gen != 2:
                    return first(device, args)
                # Use a disjoint clock interval for the second injection and its system rows.
                synthetic_args = [arg.replace("1798434021", "1798434001") for arg in args]
                result = recovery(device, synthetic_args)
                if result is None and args[0] == "shell" and "NOVA_FOCUS_1" in args[1]:
                    proc = device(["adb", "-P", "5111", "-s", "PHONE", *args])
                    result = (proc.returncode, proc.stdout, proc.stderr)
                if result is not None:
                    return result[0], result[1].replace("1798434001", "1798434021"), result[2]

            device, evidence, run = self._trial(tmp, intercept, retry=True)
            report, raw = run()
            self.assertTrue(report["scenarios"]["postRecoveryTouch"])
            self.assertEqual((first.lookups, recovery.lookups), (1, 1))
            init = evidence["dropCheck"]
            after = evidence["recoveryDropCheck"]
            self.assertEqual((init["firstDispatch"], init["retryDispatch"]), (0, 1))
            self.assertEqual((after["firstDispatch"], after["retryDispatch"]), (4, 5))
            self.assertEqual(after["decision"], "confirmed drop")
            self.assertTrue(rd._confirmed_drop(after["markers"]))
            self.assertLess(max(init["windowIndices"]), min(after["windowIndices"]))
            self.assertLess(rd._device_ns(init["interval"][1]), rd._device_ns(after["interval"][0]))
            self.assertEqual(len(after["appSamples"]), 4)
            self.assertEqual(after["appSamples"][:3], [after["appSamples"][0]] * 3)
            self.assertGreater(after["appSamples"][0]["events"], init["appSamples"][-1]["events"])
            self.assertEqual([a["args"][0] for a in evidence["dispatches"]],
                             ["tap", "tap", "motionevent", "motionevent", "tap", "tap", "keyevent", "keyevent"])

    def test_recovery_never_reuses_an_earlier_drop_interval(self):
        with tempfile.TemporaryDirectory() as tmp:
            first, recovery = DroppedTap(), DroppedTap()

            def intercept(device, args):
                return (recovery if device._device_gen == 2 else first)(device, args)

            device, evidence, run = self._trial(tmp, intercept, retry=True)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "overlaps an earlier dispatch"):
                run()
            self.assertEqual(recovery.taps, 1)
            self.assertNotIn("retryDispatch", evidence["recoveryDropCheck"])
            self.assertTrue(evidence["cleanUninstall"])

    def test_no_injection_on_unexpected_rotation_reset(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[-3:] == ["system", "user_rotation", "1"]:
                    device._outfit = 0

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "rotation must retain"):
                run()
            self.assertEqual([d["args"][0] for d in evidence["dispatches"]], ["tap", "motionevent", "motionevent"])
            self.assertTrue(evidence["rotationRestored"])
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_input_denied_is_not_replayed(self):
        with tempfile.TemporaryDirectory() as tmp:
            attempted = []

            def intercept(device, args):
                if args[0] == "shell" and "&& input " in args[1]:
                    attempted.append(args[1])
                    return 0, "", "java.lang.SecurityException: requires INJECT_EVENTS permission"

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "INJECT_EVENTS"):
                run()
            self.assertEqual(len(attempted), 1)
            self.assertEqual(evidence["stage"], "tap")
            self.assertTrue(evidence["cleanUninstall"])
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
            self.assertIn("NOVA_ANDROID", evidence["raw"])

    def test_manual_never_injects_or_reports_missing_actions_as_passed(self):
        with tempfile.TemporaryDirectory() as tmp:
            device, evidence, run = self._trial(tmp, lambda *_: None, manual=True)
            with mock.patch("builtins.print") as prompts, self.assertRaisesRegex(rd.AndroidDeviceRunError, "green"):
                run()
            self.assertEqual(prompts.call_count, 1)
            self.assertTrue(evidence["manualInput"])
            self.assertFalse(any("input " in " ".join(cmd) for cmd in device.commands))
            self.assertTrue(evidence["cleanUninstall"])

    def test_stale_mount_after_surface_loss_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[:3] == ["shell", "am", "start"] and device._paused:
                    device._outfit = 0

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "retain the active q mount"):
                run()
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
            self.assertTrue(evidence["rotationRestored"])

    def test_cancel_already_consumed_before_rotation_uses_current_surface(self):
        with tempfile.TemporaryDirectory() as tmp:
            taps = []

            def intercept(device, args):
                if args[0] != "shell":
                    return
                if "&& input motionevent CANCEL" in args[1]:
                    # DOWN arrived in an earlier game frame, changing Q back to P.
                    device._outfit = 0
                if "&& input tap " in args[1]:
                    x, y = map(int, args[1].split("&& input tap ")[1].split(";")[0].split())
                    taps.append((x, y))
                    if x >= device._width or y >= device._height:
                        return 1, "", "outside rotated surface"

            device, evidence, run = self._trial(tmp, intercept)
            report, raw = run()
            self.assertEqual(taps, [(540, 1200), (540, 1200), (540, 1200)])
            self.assertEqual([s["step"] for s in evidence["steps"]][2:6],
                             ["active touch cancellation", "present after cancellation",
                              "touch changed to green", "rotated present"])
            self.assertEqual(report["status"], "PASSED")
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])
            self.assertTrue(evidence["rotationRestored"])

    def test_native_and_managed_errors_survive_release_and_log_rotation(self):
        cases = (
            ("NovaAndroidNative", "NovaAndroidTick failed status=9"),
            ("NovaAndroid", "NovaAndroidTick failed status=9"),
            ("NovaAndroid", "NovaAndroidInput failed status=7"),
            ("NovaAndroidNative", "AChoreographer failed status=-1"),
            ("NovaAndroid", "NOVA_TICK_FAILURE backend=vulkan stage=readback status=9 token=8 readback=9"),
        )
        for tag, detail in cases:
            with self.subTest(detail=detail), tempfile.TemporaryDirectory() as tmp:
                original = (f"12-28 09:58:07.981 16074 16074 E {tag}: {detail}\n"
                            '12-28 09:58:08.840 16074 16074 I NovaAndroid: NOVA_ANDROID '
                            '{"event":"release","frame":0,"status":0,"runtime":0,"gameFrames":1}\n')
                reads = []

                def intercept(device, args):
                    if args[0] == "logcat":
                        reads.append(args)
                        return 0, original if len(reads) == 1 else "", ""

                device, evidence, run = self._trial(tmp, intercept)
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, "fatal app error") as exc:
                    run()
                self.assertIn(detail, str(exc.exception))
                self.assertEqual(evidence["raw"], original)
                self.assertIn(detail, evidence["hostFailures"][0])
                self.assertEqual(len(reads), 2)  # first read and final cleanup snapshot
                self.assertEqual(evidence["dispatches"], [])
                self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_early_release_never_degrades_to_a_timeout(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[0] == "logcat":
                    return 0, 'NOVA_ANDROID {"event":"release","frame":0,"status":0,"gameFrames":1}\n', ""

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "unexpected Android release.*frame=0"):
                run()
            self.assertFalse(evidence["dispatches"])
            self.assertTrue(evidence["cleanUninstall"])

    def test_window_barrier_skips_splash_stale_uid_and_moving_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            observations = ["splash", "uid", "moving"]
            checks = []

            def intercept(device, args):
                if args[0] != "shell" or "NOVA_FOCUS_1" not in args[1]:
                    return
                checks.append(args)
                if not observations:
                    return
                case = observations.pop(0)
                title = f"{rd.PACKAGE_NATIVE}/{rd.ACTIVITY_NATIVE}"
                if case == "splash":
                    title = f"Splash Screen {rd.PACKAGE_NATIVE}"
                uid = 12009 if case == "uid" else 10177
                top = 52 if case == "moving" else 0
                row = ("NOVA_FOCUS_1\n1798423148.309045071\n"
                       f"      7: name='9ffc677 {title}', id=6433, displayId=0, inputConfig=0x0, "
                       f"alpha=1.00, frame=[0,{top}][1080,{2460 + top}], globalScale=1.000000, "
                       f"touchableRegion=[0,{top}][1080,{2460 + top}], ownerPid=17505, ownerUid={uid}\n")
                return 0, row, ""

            device, evidence, run = self._trial(tmp, intercept, delay=0.1)
            report, raw = run()
            samples = report["capture"]["windowChecks"]
            self.assertTrue(samples[0]["splash"])
            self.assertEqual(samples[1]["windows"], [])
            self.assertEqual(samples[2]["windows"][0]["frame"], [0, 52, 1080, 2512])
            self.assertEqual(samples[3]["windows"], samples[4]["windows"])
            self.assertEqual(len(checks), len(samples))
            self.assertEqual(len([a for a in evidence["dispatches"] if a["args"][0] == "tap"]), 2)
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_never_dispatch_without_a_stable_target_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args[0] == "shell" and "NOVA_FOCUS_1" in args[1]:
                    return 0, "NOVA_FOCUS_0\n1798423490.723292168\n", ""

            device, evidence, run = self._trial(tmp, intercept)
            with self.assertRaisesRegex(rd.AndroidDeviceRunError, "window not stable"):
                run()
            self.assertFalse(evidence["dispatches"])
            self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_dispatch_is_not_an_input_receipt(self):
        for mode, expected in (("no-edge", "no touch input enqueued"), ("edge", "no receipt"),
                               ("missing-marker", "input failed"), ("denied", "input failed")):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as tmp:
                attempts = []

                def intercept(device, args):
                    if args[0] != "shell" or "&& input tap" not in args[1]:
                        return
                    attempts.append(args[1])
                    if mode == "edge":
                        device._emit_android({"event": "input", "kind": rd.KIND_CAPTURE})
                    if mode == "missing-marker":
                        return 0, "", "other-window-must-not-be-exported"
                    code = 17 if mode == "denied" else 0
                    return 0, ("NOVA_INPUT_BEGIN 1798423490.723292168 1\n"
                               f"NOVA_INPUT_END 1798423490.750000000 1 {code}\n"), ""

                device, evidence, run = self._trial(tmp, intercept)
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, expected):
                    run()
                self.assertEqual(len(attempts), 1)
                self.assertEqual(len(evidence["dispatches"]), 1)
                self.assertNotIn("other-window-must-not-be-exported", json.dumps(evidence))
                trace = evidence["dispatches"][0]
                if mode != "missing-marker":
                    self.assertEqual(trace["start"], "1798423490.723292168")
                    self.assertEqual(trace["end"], "1798423490.750000000")
                    self.assertTrue(trace["focusedBefore"] and trace["focusedAfter"])
                    self.assertEqual(trace["shellCode"], 17 if mode == "denied" else 0)
                if mode in ("no-edge", "edge"):
                    self.assertEqual(evidence["touchObservation"]["inputCount"], int(mode == "edge"))
                self.assertEqual(device.uninstalled_packages, [rd.PACKAGE_NATIVE])

    def test_valid_vulkan_13_11_and_gles3_native_and_managed_runs(self):
        cases = [
            ("vulkan", "shipping", "native", "enhanced", "1.3"),
            ("vulkan", "development", "managed", "modern", "auto"),
            ("vulkan", "development", "managed", "enhanced", "1.3"),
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
                    "postRecoveryTouch": True,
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
                    self.assertEqual(report["vulkan"]["tier"], "1.3" if policy == "modern" else expected_tier)
                    self.assertEqual(report["vulkan"]["policy"], policy)
                    self.assertFalse(report["vulkan"]["glesFallbackDetected"])
                    self.assertEqual(report["vulkan"]["negotiationCount"], 3)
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

    def test_missing_device_metadata_stops_before_install(self):
        for prop in ("ro.hardware", "ro.product.manufacturer", "ro.build.fingerprint", "ro.build.version.release"):
            with self.subTest(prop=prop), tempfile.TemporaryDirectory() as tmp:
                device, evidence, run = self._trial(tmp, lambda *_: None)
                device.props[prop] = "  "
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, prop):
                    run()
                self.assertNotIn("device", evidence)
                self.assertFalse(any("install" in cmd for cmd in device.commands))

    def test_unavailable_display_size_never_becomes_a_measured_value(self):
        for code, output in ((0, ""), (0, "wm: permission denied"), (0, "Physical size: 0x2400"),
                             (0, "Physical size: 1220x2712\nOverride size: invalid"),
                             (1, "Physical size: 1220x2712")):
            with self.subTest(code=code, output=output), tempfile.TemporaryDirectory() as tmp:
                def intercept(device, args):
                    if args == ["shell", "wm", "size"]:
                        return code, output, ""

                device, evidence, run = self._trial(tmp, intercept)
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, "wm size"):
                    run()
                self.assertNotIn("device", evidence)
                self.assertFalse(any("install" in cmd for cmd in device.commands))

    def test_report_uses_observed_display_size_with_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            def intercept(device, args):
                if args == ["shell", "wm", "size"]:
                    return 0, "Physical size: 1220x2712\nOverride size: 1200x2700\n", ""

            _, _, run = self._trial(tmp, intercept)
            report, _ = run()
            self.assertEqual(report["device"]["displaySize"], [1200, 2700])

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
            for bad_serial in ("", "   ", "bad serial", "bad\x00serial", " Emulator-5554"):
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
            bad_devices.extend((prop + "=" + value, {prop: value})
                               for prop in ("qemu", "boot_qemu") for value in ("True", "YES", "on", "y", "2"))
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

    def test_physical_device_tiers_are_distinct_from_the_enabled_api(self):
        # A newer loader and instance do not determine the device's physical level.
        cases = (
            ("classic", "0x401000", "1.1", True),
            ("classic", "0x4010b1", "1.1", True),
            ("classic", "0x401fff", "1.1", True),
            ("classic", "0x402000", "1.1", False),
            ("classic", "0x4020aa", "1.1", False),
            ("classic", "0x403000", "1.1", False),
            ("classic", "0x403000", "1.3", False),
            ("classic", "0x404001", "1.3", False),
            ("modern", "0x403000", "1.3", False),
            ("modern", "0x404001", "1.3", False),
            ("enhanced", "0x403000", "1.3", True),
            ("enhanced", "0x4030bc", "1.3", True),
            ("enhanced", "0x404001", "1.3", True),
        )
        with tempfile.TemporaryDirectory() as tmp:
            pkg, digest, receipt = _make_package(Path(tmp), backend="vulkan", profile="development",
                                                 language="managed")
            pin = rd.pin_package(pkg, digest)
            for policy, physical, expected, counts in cases:
                with self.subTest(policy=policy, deviceApi=physical, requested=expected):
                    device = MockAdbDevice(receipt, vulkan_policy=policy, vulkan_device_api=physical,
                                           vulkan_loader_api="0x403000", vulkan_instance_api="0x403000")
                    report, raw = rd.run_device(package_dir=pkg, pin=digest, serial=device.serial,
                                                adb_path="adb", step_delay_sec=0, adb_runner=device,
                                                expected_vulkan_tier="auto", sleep_fn=lambda _: None)
                    self.assertEqual(report["vulkan"]["deviceApi"], physical)
                    self.assertEqual(report["vulkan"]["tier"], "1.1" if policy == "classic" else "1.3")
                    self.assertEqual(report["vulkan"]["policy"], policy)
                    parsed = rd.parse_logcat(raw)
                    if counts:
                        self.assertEqual(rd.verify_device_logs(parsed, pin, expected_vulkan_tier=expected)["vulkan"],
                                         report["vulkan"])
                    else:
                        with self.assertRaisesRegex(rd.AndroidDeviceRunError, "coverage") as error:
                            rd.verify_device_logs(parsed, pin, expected_vulkan_tier=expected)
                        self.assertIn(physical, str(error.exception))
                        self.assertIn(policy, str(error.exception))
                        self.assertNotIn("incompatible", str(error.exception))

    def test_another_launch_or_recovery_cannot_supply_a_different_physical_tier(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, digest, receipt = _make_package(Path(tmp), backend="vulkan", profile="development",
                                                 language="native")
            device = MockAdbDevice(receipt, vulkan_policy="classic", vulkan_loader_api="0x403000",
                                   vulkan_instance_api="0x403000", vulkan_device_api="0x4010b1")
            report, raw = rd.run_device(package_dir=pkg, pin=digest, serial=device.serial, adb_path="adb",
                                        step_delay_sec=0, adb_runner=device, expected_vulkan_tier="1.1",
                                        sleep_fn=lambda _: None)
            self.assertEqual(report["vulkan"]["negotiationCount"], 3)
            pin = rd.pin_package(pkg, digest)
            for index in range(3):
                for key, value in (("deviceApi", "0x402000"), ("deviceApi", "0x4010b2"), ("driver", "0x8123000")):
                    with self.subTest(index=index, key=key, value=value):
                        parsed = rd.parse_logcat(raw)
                        parsed["vulkanEvents"][index][key] = value
                        for tier in ("auto", "1.1"):
                            with self.assertRaises(rd.AndroidDeviceRunError):
                                rd.verify_device_logs(parsed, pin, expected_vulkan_tier=tier)

    def test_gles_package_cannot_be_used_as_explicit_vulkan_tier_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, digest, receipt = _make_package(Path(tmp), backend="gles3", profile="shipping", language="native")
            for tier in ("1.1", "1.3"):
                device = MockAdbDevice(receipt)
                with self.assertRaisesRegex(rd.AndroidDeviceRunError, "requires a Vulkan APK"):
                    rd.run_device(package_dir=pkg, pin=digest, serial=device.serial, adb_path="adb",
                                  step_delay_sec=0, adb_runner=device, expected_vulkan_tier=tier)
                self.assertEqual(device.commands, [])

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
                ("experimental_modern", {"vulkan_policy": "modern"}, "1.3"),
                ("classic_12_not_11", {"vulkan_policy": "classic", "vulkan_device_api": "0x402000"}, "1.1"),
                ("classic_13_not_11", {"vulkan_policy": "classic", "vulkan_device_api": "0x403000"}, "1.1"),
                ("enhanced_12", {"vulkan_policy": "enhanced", "vulkan_device_api": "0x402fff"}, "1.3"),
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
