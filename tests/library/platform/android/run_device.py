"""Physical ARM64 ADB device runner and logcat verifier for LBSHIP-04.

Pins receipt.json and NovaGame.apk first (via verify_apk.py), refuses
emulators (including both QEMU properties) and non-arm64 ABIs,
installs on an explicit --serial, drives touch, touch-cancel, rotation,
pause/resume, and clean relaunch, verifies structured NOVA_ANDROID and
NOVA_VULKAN logcat (including Vulkan 1.1/1.3 negotiation with zero GLES
fallback), and uninstalls cleanly on exit.
"""
from __future__ import annotations

import argparse
from collections.abc import Callable
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import time

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_apk as va
from verify_gles3_log import verify_gles3_contexts, verify_gles3_log
from verify_vulkan_log import verify_vulkan_log

PACKAGE_NATIVE, ACTIVITY_NATIVE = va.COMPONENTS["native"]
PACKAGE_MANAGED, ACTIVITY_MANAGED = va.COMPONENTS["managed"]

FLAG_FOCUS = 1
FLAG_VISIBLE = 2
FLAG_LOST = 4
FLAG_SIZED = 8
FLAG_CANCEL = 16
FLAG_ACTIVE = FLAG_FOCUS | FLAG_VISIBLE | FLAG_SIZED

KIND_CAPTURE = 2
KIND_UNCAPTURE = 3

# Mirrors nova::InputResult in engine/library/public/nova/frame.hpp
INPUT_RESULT_CANCELLED = 0
INPUT_RESULT_UI = 1
INPUT_RESULT_GAME = 2
INPUT_RESULT_IGNORED = 3
_VALID_INPUT_RESULTS = (
    INPUT_RESULT_CANCELLED,
    INPUT_RESULT_UI,
    INPUT_RESULT_GAME,
    INPUT_RESULT_IGNORED,
)

VK_API_VERSION_1_1 = 0x00401000
VK_API_VERSION_1_3 = 0x00403000
VK_STAGE_READY = 8

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_HEX_U32 = re.compile(r"^0x[0-9a-fA-F]{1,8}$")
_WM_SIZE_RE = re.compile(r"(Override|Physical)\s+size:\s*([0-9]+)x([0-9]+)")
_NOVA_ANDROID_RE = re.compile(r"NOVA_ANDROID\s+(\{.*\})\s*$")
_NOVA_VULKAN_RE = re.compile(r"NOVA_VULKAN\s+(\{.*\})\s*$")
_FATAL_PATTERNS = (
    "FATAL EXCEPTION",
    "NOVA_TICK_FAILURE",
    "NovaAndroidStart failed",
    "NovaAndroidState failed",
    "NovaAndroidInput failed",
    "NovaAndroidTick failed",
    "Choreographer failed",
    "failed extracting asset",
    "SIGSEGV",
    "SIGABRT",
)
_EMULATOR_HARDWARE = frozenset({"ranchu", "goldfish", "cutf_cvm", "qemu"})
_EMULATOR_MODEL_TOKENS = ("emulator", "sdk_gphone", "android sdk built for", "cuttlefish")
_SOFTWARE_VK_VENDOR_IDS = frozenset({0x10005})  # Mesa Lavapipe / llvmpipe
_SOFTWARE_VK_PAIRS = frozenset({(0x1AE0, 0xC0DE)})  # Google SwiftShader


class AndroidDeviceRunError(ValueError):
    """Raised when pinning, device probing, ADB execution, or logcat checks fail."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise AndroidDeviceRunError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _require_physical_serial(serial: str) -> None:
    _require(_is_str(serial) and bool(serial) and serial.isprintable()
             and not any(ch.isspace() for ch in serial),
             f"explicit non-empty --serial required, got {serial!r}")
    _require(not serial.casefold().startswith("emulator-"),
             f"emulator serial rejected: {serial!r}")


def validate_physical_device(info: dict) -> None:
    """Validate exactly the device facts written by the v1 collector on both replay paths."""
    fields = {"serial", "manufacturer", "hardware", "model", "fingerprint", "osVersion",
              "abi", "sdkInt", "displaySize"}
    _require(isinstance(info, dict) and info.keys() == fields, "invalid physical Android device fields")
    _require_physical_serial(info["serial"])
    for key in ("manufacturer", "hardware", "model", "fingerprint", "osVersion"):
        value = info[key]
        _require(_is_str(value) and value and value.strip() == value and value.isprintable(),
                 f"invalid Android device {key}")
    _require(info["hardware"].casefold() not in _EMULATOR_HARDWARE
             and not any(t in info["model"].casefold() for t in _EMULATOR_MODEL_TOKENS),
             "emulator hardware or model rejected")
    _require(info["osVersion"].startswith("Android ") and info["abi"] == "arm64-v8a"
             and _is_int(info["sdkInt"]) and info["sdkInt"] >= 29, "invalid Android OS or ABI")
    size = info["displaySize"]
    _require(isinstance(size, list) and len(size) == 2 and all(_is_int(v) and v > 0 for v in size),
             "invalid Android display size")


def _check_plain(path: Path) -> None:
    if not os.path.lexists(path):
        raise AndroidDeviceRunError(f"missing path: {path}")
    st = path.lstat()
    reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & reparse):
        raise AndroidDeviceRunError(f"symlink or reparse point rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise AndroidDeviceRunError(f"unsupported file type: {path}")


def _parse_json_unique(raw: str, label: str) -> dict:
    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise AndroidDeviceRunError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    try:
        parsed = json.loads(raw, object_pairs_hook=unique_pairs)
    except json.JSONDecodeError as exc:
        raise AndroidDeviceRunError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(parsed, dict), f"{label} must decode to a JSON object")
    return parsed


def _parse_hex_u32(value: object, label: str) -> int:
    _require(_is_str(value) and _HEX_U32.fullmatch(value) is not None,
             f"{label} must be a 0x-prefixed 32-bit hex string, got {value!r}")
    parsed = int(value, 16)
    _require(0 <= parsed <= 0xFFFFFFFF, f"{label} out of uint32 range: {value!r}")
    return parsed


def _vk_version_parts(version: int) -> tuple[int, int, int, int]:
    variant = (version >> 29) & 0x7
    major = (version >> 22) & 0x7F
    minor = (version >> 12) & 0x3FF
    patch = version & 0xFFF
    return variant, major, minor, patch


def _color_label(event: dict) -> str:
    r, g, b, a = event.get("r"), event.get("g"), event.get("b"), event.get("a")
    _require(all(_is_int(v) for v in (r, g, b, a)), "present event missing integer RGBA channels")
    if (r, g, b, a) == (255, 0, 0, 255):
        return "red"
    if (r, g, b, a) == (0, 255, 0, 255):
        return "green"
    raise AndroidDeviceRunError(f"unexpected center pixel RGBA=({r},{g},{b},{a})")


def pin_package(
    package_dir: Path,
    pin: str,
    *,
    ndk: Path | None = None,
    android_sdk: Path | None = None,
    java_home: Path | None = None,
) -> dict:
    """Pin and verify receipt.json + NovaGame.apk offline before any ADB call."""
    _require(_is_digest(pin), f"invalid receipt pin: {pin!r}")
    _check_plain(package_dir)
    package_dir = package_dir.resolve()
    receipt_path = package_dir / "receipt.json"
    apk_path = package_dir / "app" / "NovaGame.apk"
    _check_plain(receipt_path)
    _check_plain(package_dir / "app")
    _check_plain(apk_path)

    try:
        receipt = va._load_receipt(package_dir, pin)
        verified = va.verify_package(
            package_dir,
            pin,
            ndk=ndk,
            # The device runner also uses an SDK alone to find its platform tools.
            android_sdk=android_sdk if ndk is not None else None,
            java_home=java_home,
        )
    except va.AndroidVerifyError as exc:
        raise AndroidDeviceRunError(str(exc)) from exc

    files_map = receipt.get("files")
    _require(isinstance(files_map, dict), "receipt.json missing files map")
    content = receipt.get("content")
    _require(isinstance(content, dict) and set(content.keys()) == {"p", "q"},
             "receipt.json must contain content slots p and q")

    revisions: dict[str, str] = {}
    content_builds: set[str] = set()
    for slot in ("p", "q"):
        slot_info = content[slot]
        _require(isinstance(slot_info, dict), f"receipt.json invalid content.{slot}")
        catalog_sha = files_map.get(f"{slot}/catalog.json")
        _require(_is_digest(catalog_sha), f"receipt.json missing {slot}/catalog.json digest")
        rev = slot_info.get("contentRevision", catalog_sha)
        _require(_is_digest(rev), f"receipt.json invalid content.{slot}.contentRevision")
        _require(rev == catalog_sha, f"receipt.json content.{slot}.contentRevision mismatch with catalog.json")
        revisions[slot] = rev
        c_build = slot_info.get("buildId")
        if c_build is not None:
            _require(_is_digest(c_build), f"receipt.json invalid content.{slot}.buildId")
            content_builds.add(c_build)

    _require(revisions["p"] != revisions["q"], "receipt p/q content revisions must differ")
    _require(len(content_builds) <= 1, "receipt p/q content buildId mismatch")
    content_build_id = next(iter(content_builds)) if content_builds else None

    package_name = verified["applicationId"]
    activity = va.COMPONENTS[receipt["language"]][1]

    return {
        "packageDir": package_dir,
        "receiptPath": receipt_path,
        "apkPath": apk_path,
        "receiptPin": pin,
        "receipt": receipt,
        "offlineVerify": verified,
        "apkSha256": verified["apk"]["apkSha256"],
        "packageName": package_name,
        "activity": activity,
        "component": f"{package_name}/{activity}",
        "pRevision": revisions["p"],
        "qRevision": revisions["q"],
        "contentBuildId": content_build_id,
    }


def _default_subprocess_runner(
    cmd: list[str], *, timeout: float | None = None
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        check=False,
    )


class AdbClient:
    """Explicit-serial ADB wrapper with command recording and mockable runner."""

    def __init__(
        self,
        adb_path: Path | str,
        serial: str,
        *,
        adb_port: int | None = None,
        runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
        timeout_sec: float = 30.0,
    ) -> None:
        _require_physical_serial(serial)
        if adb_port is not None:
            _require(_is_int(adb_port) and 1 <= adb_port <= 65535, f"invalid adb port: {adb_port!r}")
        self.adb_path = str(adb_path)
        self.serial = serial
        self.adb_port = adb_port
        self._runner = runner or _default_subprocess_runner
        self.timeout_sec = timeout_sec
        self.history: list[dict] = []
        self.dispatches: list[dict] = []

    def _base_cmd(self) -> list[str]:
        cmd = [self.adb_path]
        if self.adb_port is not None:
            cmd += ["-P", str(self.adb_port)]
        cmd += ["-s", self.serial]
        return cmd

    def run(self, *args: str, check: bool = True, timeout: float | None = None) -> subprocess.CompletedProcess[str]:
        cmd = self._base_cmd() + list(args)
        proc = self._runner(cmd, timeout=self.timeout_sec if timeout is None else timeout)
        self.history.append({
            "args": list(args),
            "returncode": proc.returncode,
        })
        if check and proc.returncode != 0:
            detail = (proc.stderr or proc.stdout or "").strip()
            raise AndroidDeviceRunError(f"adb {' '.join(args)} failed ({proc.returncode}): {detail}")
        return proc

    def shell(self, *args: str, check: bool = True, timeout: float | None = None) -> str:
        proc = self.run("shell", *args, check=check, timeout=timeout)
        return (proc.stdout or "").strip()

    def getprop(self, name: str) -> str:
        return self.shell("getprop", name)


def probe_physical_arm64_device(adb: AdbClient) -> dict:
    """Verify the explicit ADB serial is an authorized physical ARM64 Android >= 10 device."""
    state = (adb.run("get-state").stdout or "").strip()
    _require(state == "device", f"device {adb.serial} not ready/authorized (state={state!r})")

    # As in the mobile Web collector, only an unset property or explicit zero
    # qualifies. getprop failures already raise in AdbClient.run.
    for prop in ("ro.kernel.qemu", "ro.boot.qemu"):
        flag = adb.getprop(prop)
        _require(flag in ("", "0"), f"device {adb.serial} reported {prop}={flag!r} (emulator rejected)")

    hardware = adb.getprop("ro.hardware")
    _require(bool(hardware), f"device {adb.serial} returned empty ro.hardware")
    _require(hardware.casefold() not in _EMULATOR_HARDWARE,
             f"device {adb.serial} reported emulator hardware={hardware!r}")

    model = adb.getprop("ro.product.model")
    _require(bool(model), f"device {adb.serial} returned empty ro.product.model")
    model_low = model.casefold()
    for token in _EMULATOR_MODEL_TOKENS:
        _require(token not in model_low, f"device {adb.serial} model rejected as emulator: {model!r}")

    abi = adb.getprop("ro.product.cpu.abi")
    _require(abi == "arm64-v8a", f"device {adb.serial} must be arm64-v8a, got {abi!r}")

    sdk_raw = adb.getprop("ro.build.version.sdk")
    _require(sdk_raw.isdigit() and int(sdk_raw) >= 29,
             f"device {adb.serial} API level must be >= 29, got {sdk_raw!r}")
    sdk_int = int(sdk_raw)

    manufacturer = adb.getprop("ro.product.manufacturer")
    release = adb.getprop("ro.build.version.release")
    fingerprint = adb.getprop("ro.build.fingerprint")
    for prop, value in (("ro.product.manufacturer", manufacturer), ("ro.build.version.release", release),
                        ("ro.build.fingerprint", fingerprint)):
        _require(bool(value), f"device {adb.serial} returned empty {prop}")

    wm_out = adb.shell("wm", "size")
    sizes = {}
    for line in wm_out.splitlines():
        if not line.strip():
            continue
        match = _WM_SIZE_RE.fullmatch(line.strip())
        _require(match is not None and match[1] not in sizes, f"invalid wm size output: {wm_out!r}")
        width, height = int(match[2]), int(match[3])
        _require(width > 0 and height > 0, f"invalid display size from wm size: {wm_out!r}")
        sizes[match[1]] = [width, height]
    _require(bool(sizes), f"device {adb.serial} returned empty wm size")

    info = {
        "serial": adb.serial,
        "model": model,
        "manufacturer": manufacturer,
        "osVersion": f"Android {release}",
        "sdkInt": sdk_int,
        "abi": abi,
        "hardware": hardware,
        "fingerprint": fingerprint,
        "displaySize": sizes["Override"] if "Override" in sizes else sizes["Physical"],
    }
    validate_physical_device(info)
    return info


def parse_logcat(raw_logcat: str) -> dict:
    """Extract structured NOVA_ANDROID and NOVA_VULKAN JSON records from logcat."""
    android_events: list[dict] = []
    vulkan_events: list[dict] = []
    timeline: list[dict] = []
    errors: list[str] = []

    for line_no, raw_line in enumerate(raw_logcat.splitlines(), start=1):
        line = raw_line.strip()
        if not line:
            continue
        m_and = _NOVA_ANDROID_RE.search(line)
        if m_and:
            payload = _parse_json_unique(m_and.group(1), f"NOVA_ANDROID line {line_no}")
            rec = {"seq": len(timeline), "line": line_no, "stream": "NOVA_ANDROID", "data": payload}
            android_events.append(payload)
            timeline.append(rec)
            continue
        m_vk = _NOVA_VULKAN_RE.search(line)
        if m_vk:
            payload = _parse_json_unique(m_vk.group(1), f"NOVA_VULKAN line {line_no}")
            rec = {"seq": len(timeline), "line": line_no, "stream": "NOVA_VULKAN", "data": payload}
            vulkan_events.append(payload)
            timeline.append(rec)
            continue
        if (re.search(r"\b[EF]\s+NovaAndroid(?:Native)?\s*:", line)
                or any(pat in line for pat in _FATAL_PATTERNS)):
            errors.append(f"line {line_no}: {line}")

    return {
        "androidEvents": android_events,
        "vulkanEvents": vulkan_events,
        "timeline": timeline,
        "errors": errors,
    }


def _verify_vulkan_negotiations(
    vulkan_events: list[dict],
    expected_tier: str,
    expected_launches: int,
) -> dict:
    _require(expected_tier in ("auto", "1.1", "1.3"),
             f"unsupported expected_vulkan_tier: {expected_tier!r}")
    _require(len(vulkan_events) >= expected_launches,
             f"expected at least {expected_launches} NOVA_VULKAN negotiation records, got {len(vulkan_events)}")

    tiers: set[str] = set()
    policies: set[str] = set()
    vendors: set[int] = set()
    devices: set[int] = set()
    physical_versions: set[tuple[int, int]] = set()
    first_summary: dict | None = None

    for idx, evt in enumerate(vulkan_events):
        ready = evt.get("ready")
        _require(_is_bool(ready), f"NOVA_VULKAN[{idx}].ready must be boolean")
        _require(ready is True,
                 f"NOVA_VULKAN[{idx}] reported ready=false (stage={evt.get('stage')!r}, policy={evt.get('policy')!r}); "
                 "Vulkan capability negotiation failed")
        stage = evt.get("stage")
        _require(_is_int(stage) and stage == VK_STAGE_READY,
                 f"NOVA_VULKAN[{idx}] expected stage={VK_STAGE_READY} (Ready), got {stage!r}")

        policy = evt.get("policy")
        _require(_is_str(policy) and policy in ("classic", "modern", "enhanced"),
                 f"NOVA_VULKAN[{idx}] invalid or unready policy={policy!r}")

        loader_api = _parse_hex_u32(evt.get("loaderApi"), f"NOVA_VULKAN[{idx}].loaderApi")
        instance_api = _parse_hex_u32(evt.get("instanceApi"), f"NOVA_VULKAN[{idx}].instanceApi")
        device_api = _parse_hex_u32(evt.get("deviceApi"), f"NOVA_VULKAN[{idx}].deviceApi")
        enabled_api = _parse_hex_u32(evt.get("enabledApi"), f"NOVA_VULKAN[{idx}].enabledApi")

        for field_name, ver in (
            ("loaderApi", loader_api),
            ("instanceApi", instance_api),
            ("deviceApi", device_api),
            ("enabledApi", enabled_api),
        ):
            variant, major, minor, _ = _vk_version_parts(ver)
            _require(variant == 0 and major >= 1,
                     f"NOVA_VULKAN[{idx}].{field_name} invalid Vulkan API version {ver:#x}")

        _, en_major, en_minor, _ = _vk_version_parts(enabled_api)
        if policy == "classic":
            _require((en_major, en_minor) == (1, 1) and enabled_api == VK_API_VERSION_1_1,
                     f"NOVA_VULKAN[{idx}] classic policy requires enabledApi 1.1 (0x401000), got {enabled_api:#x}")
            _require(loader_api >= VK_API_VERSION_1_1 and instance_api >= VK_API_VERSION_1_1
                     and device_api >= VK_API_VERSION_1_1,
                     f"NOVA_VULKAN[{idx}] classic policy requires loader/instance/device >= Vulkan 1.1")
            tier = "1.1"
        else:
            _require((en_major, en_minor) == (1, 3) and enabled_api == VK_API_VERSION_1_3,
                     f"NOVA_VULKAN[{idx}] {policy} policy requires enabledApi 1.3 (0x403000), got {enabled_api:#x}")
            _require(loader_api >= VK_API_VERSION_1_3 and instance_api >= VK_API_VERSION_1_3
                     and device_api >= VK_API_VERSION_1_3,
                     f"NOVA_VULKAN[{idx}] {policy} policy requires loader/instance/device >= Vulkan 1.3")
            tier = "1.3"

        # The summary's tier is the API actually enabled, not the physical
        # coverage slot. RFC-0017 modern remains readable in diagnostic runs.
        if expected_tier != "auto":
            _, device_major, device_minor, _ = _vk_version_parts(device_api)
            if expected_tier == "1.1":
                qualifies = policy == "classic" and (device_major, device_minor) == (1, 1)
                required = "classic on a physical 1.1.x device"
            else:
                qualifies = policy == "enhanced" and device_api >= VK_API_VERSION_1_3
                required = "enhanced on a physical 1.3+ device"
            _require(tier == expected_tier and qualifies,
                     f"NOVA_VULKAN[{idx}] requested {expected_tier} coverage requires {required}, "
                     f"observed policy={policy}, deviceApi={evt['deviceApi']}, enabledApi={evt['enabledApi']}")

        vendor_id = _parse_hex_u32(evt.get("vendor"), f"NOVA_VULKAN[{idx}].vendor")
        device_id = _parse_hex_u32(evt.get("device"), f"NOVA_VULKAN[{idx}].device")
        driver = _parse_hex_u32(evt.get("driver"), f"NOVA_VULKAN[{idx}].driver")
        _require(vendor_id != 0, f"NOVA_VULKAN[{idx}] missing hardware vendor ID (0x0)")
        _require(vendor_id not in _SOFTWARE_VK_VENDOR_IDS and (vendor_id, device_id) not in _SOFTWARE_VK_PAIRS,
                 f"NOVA_VULKAN[{idx}] software Vulkan ICD rejected (vendor={vendor_id:#x}, device={device_id:#x})")

        tiers.add(tier)
        policies.add(policy)
        vendors.add(vendor_id)
        devices.add(device_id)
        physical_versions.add((device_api, driver))
        if first_summary is None:
            first_summary = {
                "negotiated": True,
                "tier": tier,
                "policy": policy,
                "loaderApi": evt["loaderApi"],
                "instanceApi": evt["instanceApi"],
                "deviceApi": evt["deviceApi"],
                "enabledApi": evt["enabledApi"],
                "vendor": evt["vendor"],
                "device": evt["device"],
                "driver": evt["driver"],
                "vendorInt": vendor_id,
                "deviceInt": device_id,
                "glesFallbackDetected": False,
                "negotiationCount": len(vulkan_events),
            }

    _require(len(tiers) == 1 and len(policies) == 1 and len(vendors) == 1 and len(devices) == 1
             and len(physical_versions) == 1, "inconsistent Vulkan negotiation parameters across launches")
    assert first_summary is not None
    return first_summary


def _split_launch_sessions(android_events: list[dict]) -> list[list[dict]]:
    sessions: list[list[dict]] = []
    current: list[dict] | None = None
    for evt in android_events:
        name = evt.get("event")
        _require(_is_str(name) and bool(name), f"NOVA_ANDROID event missing event name: {evt!r}")
        if name == "application":
            if current is not None:
                sessions.append(current)
            current = [evt]
        else:
            _require(current is not None, f"NOVA_ANDROID {name!r} observed before application event")
            current.append(evt)
    if current is not None:
        sessions.append(current)
    return sessions


def _verify_recovered_surface(lost: dict, recovered: dict, state: dict, pin: dict) -> None:
    _require(recovered.get("revision") == lost.get("revision") == pin["qRevision"]
             and _color_label(recovered) == "green" and recovered.get("outfit") == recovered.get("desired") == 1
             and _is_int(recovered.get("mount")) and recovered["mount"] == lost.get("mount"),
             "surface recovery must retain the active q mount")
    _require(recovered["device"] > lost["device"] and recovered["targetGeneration"] > lost["targetGeneration"],
             "stale device or target after recovery")
    _require(state.get("active") is True and state.get("suspended") is False and state.get("focused") is True
             and state.get("pressed") == state.get("captured") == 0 and state.get("flags") == FLAG_ACTIVE
             and all(state.get(k) == recovered[k] for k in ("device", "targetGeneration", "width", "height")),
             "recovered surface not active, clean and current")


def _verify_recovery_touch(events: list[dict], index: int, pin: dict, *, closed: bool,
                           expected_xy: tuple[int, int] | None = None) -> None:
    """Only the first recovered present must keep Q. A fresh tap must then switch it to P."""
    origin = events[index]
    generation = next((e.get("generation") for e in reversed(events[:index]) if e["event"] == "state"), None)
    _require(_is_int(generation) and generation > 0, "missing recovered input generation")
    prior = max((e["serial"] for e in events[:index] if e["event"] == "input"), default=0)
    inputs: dict[int, dict] = {}
    receipts: dict[int, int] = {}
    presented = False
    cleared = False
    p_mount = None
    for e in events[index + 1:]:
        name = e["event"]
        if name == "input":
            kind = KIND_CAPTURE if not inputs else KIND_UNCAPTURE
            serial = e.get("serial")
            _require(not cleared and len(inputs) < 2 and e.get("kind") == kind and e.get("code") == 1
                     and _is_int(serial) and serial > prior and e.get("generation") == generation
                     and e["frame"] >= origin["frame"], "invalid post-recovery capture/uncapture or stale serial")
            _require(0 <= e["x"] < origin["width"] and 0 <= e["y"] < origin["height"]
                     and (expected_xy is None or (e["x"], e["y"]) == expected_xy),
                     "post-recovery input outside the target or not at the injected point")
            inputs[serial] = e
            prior = serial
        elif name == "receipt":
            serial = e.get("serial")
            delivered = e.get("deliveredFrame")
            _require(serial in inputs and serial not in receipts and e.get("result") == INPUT_RESULT_GAME
                     and _is_int(delivered) and inputs[serial]["frame"] < delivered <= e["frame"],
                     "invalid post-recovery game receipt")
            receipts[serial] = e["frame"]
        elif name == "present":
            _require(not cleared and all(e.get(k) == origin[k] for k in
                                         ("device", "targetGeneration", "width", "height", "build")),
                     "post-recovery surface or build changed")
            if e.get("revision") == pin["qRevision"]:
                _require(not presented and e.get("mount") == origin["mount"] and _color_label(e) == "green",
                         "unexpected q change after recovery")
                continue
            _require(inputs and e.get("revision") == pin["pRevision"] and _color_label(e) == "red"
                     and e.get("outfit") == e.get("desired") == 0
                     and _is_int(e.get("mount")) and e["mount"] > origin["mount"],
                     "unexpected post-recovery content change")
            if p_mount is None:
                p_mount = e["mount"]
            _require(e["mount"] == p_mount, "post-recovery p mount not stable")
            if len(receipts) == 2 and e["frame"] >= max(receipts.values()):
                presented = True
        elif name == "state":
            _require(e["captured"] == e["pressed"] == 0, "post-recovery capture or press leaked")
            if e.get("suspended") or not e.get("active") or e["flags"] & (FLAG_LOST | FLAG_CANCEL):
                _require(presented, "missing verified post-recovery touch input and color-change present")
                cleared = True
    _require(presented, "missing verified post-recovery touch input and color-change present")
    _require(not closed or cleared, "missing cleared input state before first release")


def _strict_first_launch(raw: str, pin: dict) -> dict:
    """Run the original backend verifier over the entire first launch including negotiation."""
    receipt = pin["receipt"]
    check = verify_gles3_log if receipt["backend"] == "gles3" else verify_vulkan_log
    try:
        return check(raw, expected_profile=receipt["profile"], expected_language=receipt["language"],
                     expected_build_id=receipt["buildId"], expected_revisions=(pin["pRevision"], pin["qRevision"]))
    except ValueError as exc:
        raise AndroidDeviceRunError(f"first launch backend verification failed: {exc}") from exc


def verify_device_logs(
    parsed: dict,
    pin_info: dict,
    *,
    expected_vulkan_tier: str = "auto",
) -> dict:
    """Verify structured NOVA_ANDROID and NOVA_VULKAN logcat against pinned receipt."""
    _require(not parsed["errors"], f"fatal Android/host errors in logcat: {parsed['errors'][:3]}")

    receipt = pin_info["receipt"]
    expected_backend = receipt["backend"]
    _require(expected_vulkan_tier == "auto" or expected_backend == "vulkan",
             "an explicit Vulkan coverage tier requires a Vulkan APK")
    expected_managed = receipt["language"] == "managed"
    expected_dev = receipt["profile"] == "development"
    expected_abi = 1 if expected_dev else 3
    p_rev = pin_info["pRevision"]
    q_rev = pin_info["qRevision"]
    content_build_id = pin_info["contentBuildId"]

    android_events = parsed["androidEvents"]
    vulkan_events = parsed["vulkanEvents"]
    _require(len(android_events) >= 6, f"insufficient NOVA_ANDROID events ({len(android_events)})")

    # Strict backend isolation across ALL NOVA_ANDROID events before anything else.
    for idx, evt in enumerate(android_events):
        if "backend" in evt:
            got_backend = evt["backend"]
            if expected_backend == "vulkan" and got_backend == "gles3":
                raise AndroidDeviceRunError(
                    f"NOVA_ANDROID[{idx}] reported backend='gles3' for a Vulkan APK (forbidden GLES fallback)"
                )
            _require(got_backend == expected_backend,
                     f"NOVA_ANDROID[{idx}] backend mismatch: expected {expected_backend!r}, got {got_backend!r}")

    sessions = _split_launch_sessions(android_events)
    _require(len(sessions) == 2,
             f"relaunch verification requires exactly 2 application launches, got {len(sessions)}")

    vulkan_summary: dict | None = None
    vk_vendor_int: int | None = None
    vk_device_int: int | None = None
    if expected_backend == "vulkan":
        vulkan_summary = _verify_vulkan_negotiations(vulkan_events, expected_vulkan_tier, len(sessions))
        vk_vendor_int = vulkan_summary.pop("vendorInt")
        vk_device_int = vulkan_summary.pop("deviceInt")
    else:
        _require(len(vulkan_events) == 0,
                 f"GLES3 APK must not emit NOVA_VULKAN records, got {len(vulkan_events)}")

    observed_content_build = content_build_id
    launch_summaries: list[dict] = []

    # Launch 1 must cover full lifecycle: touch, cancel, rotate, pause/resume, clean release.
    touch_ok = False
    cancel_ok = False
    rotate_ok = False
    pause_resume_ok = False

    for launch_idx, events in enumerate(sessions):
        app_evt = events[0]
        _require(_is_int(app_evt.get("status")) and app_evt["status"] == 0,
                 f"launch {launch_idx + 1}: application status != 0: {app_evt.get('status')!r}")
        _require(app_evt.get("appBuildId") == receipt["buildId"],
                 f"launch {launch_idx + 1}: appBuildId mismatch")
        _require(_is_int(app_evt.get("abi")) and app_evt["abi"] == expected_abi,
                 f"launch {launch_idx + 1}: abi mismatch (expected {expected_abi}, got {app_evt.get('abi')!r})")
        _require(_is_bool(app_evt.get("managed")) and app_evt["managed"] is expected_managed,
                 f"launch {launch_idx + 1}: application managed flag mismatch")
        _require(_is_bool(app_evt.get("development")) and app_evt["development"] is expected_dev,
                 f"launch {launch_idx + 1}: application development flag mismatch")
        _require(_is_int(app_evt.get("runtime")) and app_evt["runtime"] > 0,
                 f"launch {launch_idx + 1}: invalid runtime token")

        release_evt = None
        last_frame = 0
        present_count = 0
        colors_seen: set[str] = set()
        revisions_seen: set[str] = set()
        capture_serials: set[int] = set()
        uncapture_serials: set[int] = set()
        game_receipt_serials: set[int] = set()
        cancelled_receipt_serials: set[int] = set()

        initial_aspect: bool | None = None
        initial_target_gen: int | None = None
        rotated_dims: tuple[int, int] | None = None
        rotated_state_seen = False
        rotated_present_seen = False

        paused_seen = False
        resumed_state_seen = False
        resumed_present_seen = False
        resumed_state: dict | None = None
        recovered_index: int | None = None
        lost_after_rotation: dict | None = None
        last_present: dict | None = None
        pending_capture = False
        cancel_state_seen = False
        touch_switched_color = False
        first_color: str | None = None

        for event_index, evt in enumerate(events[1:], start=1):
            name = evt["event"]
            _require(release_evt is None, f"launch {launch_idx + 1}: event {name!r} emitted after release")
            frame = evt.get("frame")
            _require(_is_int(frame) and frame >= 0, f"launch {launch_idx + 1}: invalid frame in {name}")

            if name == "input":
                kind = evt.get("kind")
                code = evt.get("code")
                serial = evt.get("serial")
                x, y = evt.get("x"), evt.get("y")
                _require(_is_int(kind) and kind in (KIND_CAPTURE, KIND_UNCAPTURE),
                         f"launch {launch_idx + 1}: unexpected input kind={kind!r}")
                _require(_is_int(code) and code == 1,
                         f"launch {launch_idx + 1}: unexpected input code={code!r}")
                _require(_is_int(serial) and serial > 0,
                         f"launch {launch_idx + 1}: invalid input serial={serial!r}")
                _require(_is_int(x) and _is_int(y) and x >= 0 and y >= 0,
                         f"launch {launch_idx + 1}: invalid input coords ({x!r}, {y!r})")
                if kind == KIND_CAPTURE:
                    capture_serials.add(serial)
                    pending_capture = True
                else:
                    uncapture_serials.add(serial)
                    pending_capture = False

            elif name == "receipt":
                serial = evt.get("serial")
                result = evt.get("result")
                delivered = evt.get("deliveredFrame")
                _require(_is_int(serial) and serial > 0, f"launch {launch_idx + 1}: invalid receipt serial")
                _require(_is_int(result) and result in _VALID_INPUT_RESULTS,
                         f"launch {launch_idx + 1}: invalid InputResult={result!r} (expected 0..3)")
                _require(_is_int(delivered) and delivered >= 0,
                         f"launch {launch_idx + 1}: invalid deliveredFrame={delivered!r}")
                if result == INPUT_RESULT_GAME:
                    _require(delivered >= 1,
                             f"launch {launch_idx + 1}: Game input receipt requires deliveredFrame >= 1, got {delivered}")
                    game_receipt_serials.add(serial)
                elif result == INPUT_RESULT_UI:
                    _require(delivered >= 1,
                             f"launch {launch_idx + 1}: Ui input receipt requires deliveredFrame >= 1, got {delivered}")
                elif result == INPUT_RESULT_CANCELLED:
                    cancelled_receipt_serials.add(serial)

            elif name == "state":
                flags = evt.get("flags")
                active = evt.get("active")
                suspended = evt.get("suspended")
                focused = evt.get("focused")
                pressed = evt.get("pressed")
                captured = evt.get("captured")
                w, h = evt.get("width"), evt.get("height")
                device = evt.get("device")
                tgen = evt.get("targetGeneration")
                _require(_is_int(flags) and (flags & ~(FLAG_ACTIVE | FLAG_LOST | FLAG_CANCEL)) == 0,
                         f"launch {launch_idx + 1}: invalid state flags={flags!r}")
                _require(_is_bool(active) and _is_bool(suspended) and _is_bool(focused),
                         f"launch {launch_idx + 1}: state missing booleans")
                _require(_is_int(pressed) and _is_int(captured) and _is_int(device) and _is_int(tgen),
                         f"launch {launch_idx + 1}: state missing integer counters")
                _require(_is_int(w) and _is_int(h) and w > 0 and h > 0,
                         f"launch {launch_idx + 1}: invalid state dimensions ({w!r}x{h!r})")

                if expected_backend == "vulkan" and "vendor" in evt and "adapter" in evt:
                    sv = _parse_hex_u32(evt["vendor"], "state.vendor")
                    sa = _parse_hex_u32(evt["adapter"], "state.adapter")
                    if sv != 0:
                        _require(sv == vk_vendor_int and sa == vk_device_int,
                                 f"state adapter ({sv:#x}:{sa:#x}) != NOVA_VULKAN ({vk_vendor_int:#x}:{vk_device_int:#x})")

                if initial_aspect is None:
                    initial_aspect = w > h
                    initial_target_gen = tgen

                if (flags & FLAG_CANCEL) != 0:
                    _require(
                        captured == 0 and pressed == 0,
                        f"launch {launch_idx + 1}: leaked captured={captured}/pressed={pressed} on FLAG_CANCEL state",
                    )
                    if pending_capture and active and not suspended:
                        cancel_state_seen = True
                    pending_capture = False
                elif suspended:
                    pending_capture = False

                if (w > h) != initial_aspect and initial_target_gen is not None and tgen > initial_target_gen:
                    rotated_state_seen = True
                    rotated_dims = (w, h)

                if not active and suspended and flags & FLAG_LOST and rotated_present_seen and not resumed_present_seen:
                    lost_after_rotation = last_present
                    paused_seen = True
                    resumed_state_seen = False
                elif paused_seen and active and not suspended:
                    resumed_state_seen = True
                    resumed_state = evt

            elif name == "present":
                present_count += 1
                _require(frame > last_frame,
                         f"launch {launch_idx + 1}: non-monotonic present frame {frame} <= {last_frame}")
                last_frame = frame
                w, h = evt.get("width"), evt.get("height")
                device = evt.get("device")
                tgen = evt.get("targetGeneration")
                _require(_is_int(w) and _is_int(h) and w > 0 and h > 0,
                         f"launch {launch_idx + 1}: invalid present dimensions")
                _require(_is_int(device) and device >= 1 and _is_int(tgen) and tgen >= 1,
                         f"launch {launch_idx + 1}: invalid present device/targetGeneration")
                _require(_is_bool(evt.get("managed")) and evt["managed"] is expected_managed,
                         f"launch {launch_idx + 1}: present managed flag mismatch")

                build_val = evt.get("build")
                _require(_is_digest(build_val), f"launch {launch_idx + 1}: invalid present build digest")
                if observed_content_build is None:
                    observed_content_build = build_val
                else:
                    _require(build_val == observed_content_build,
                             f"launch {launch_idx + 1}: present content buildId mismatch")

                rev = evt.get("revision")
                _require(rev in (p_rev, q_rev),
                         f"launch {launch_idx + 1}: present revision {rev!r} not in pinned p/q")
                color = _color_label(evt)
                outfit = evt.get("outfit")
                _require(_is_int(outfit) and outfit in (0, 1), f"launch {launch_idx + 1}: invalid outfit {outfit!r}")
                if rev == p_rev:
                    _require(color == "red" and outfit == 0,
                             f"launch {launch_idx + 1}: p revision must render red/outfit=0, got {color}/{outfit}")
                else:
                    _require(color == "green" and outfit == 1,
                             f"launch {launch_idx + 1}: q revision must render green/outfit=1, got {color}/{outfit}")

                if first_color is None:
                    _require(color == "red", "launch must start with the p revision")
                    first_color = color
                elif color != first_color and capture_serials and uncapture_serials:
                    touch_switched_color = True

                colors_seen.add(color)
                revisions_seen.add(rev)

                if initial_aspect is None:
                    initial_aspect = w > h
                    initial_target_gen = tgen
                if rotated_state_seen and rotated_dims is not None and (w, h) == rotated_dims:
                    if initial_target_gen is not None and tgen > initial_target_gen:
                        rotated_present_seen = True
                if paused_seen and not resumed_present_seen:
                    _require(resumed_state_seen and resumed_state is not None and lost_after_rotation is not None,
                             "present on lost surface")
                    _verify_recovered_surface(lost_after_rotation, evt, resumed_state, pin_info)
                    recovered_index = event_index
                    resumed_present_seen = True
                last_present = evt

            elif name == "release":
                _require(_is_int(evt.get("status")) and evt["status"] == 0,
                         f"launch {launch_idx + 1}: release status != 0 ({evt.get('status')!r})")
                _require(_is_int(evt.get("runtime")) and evt["runtime"] == 0,
                         f"launch {launch_idx + 1}: runtime token leaked at release")
                _require(_is_bool(evt.get("display")) and evt["display"] is False,
                         f"launch {launch_idx + 1}: display leaked at release")
                _require(_is_bool(evt.get("state")) and evt["state"] is False,
                         f"launch {launch_idx + 1}: state leaked at release")
                _require(_is_int(evt.get("sourceReferences")) and evt["sourceReferences"] == 0,
                         f"launch {launch_idx + 1}: sourceReferences leaked at release")
                release_evt = evt

            else:
                raise AndroidDeviceRunError(f"launch {launch_idx + 1}: unknown NOVA_ANDROID event {name!r}")

        _require(present_count >= 1, f"launch {launch_idx + 1}: no present events observed")
        _require(release_evt is not None, f"launch {launch_idx + 1}: missing clean release event")

        if launch_idx == 0:
            delivered_capture = bool(capture_serials & game_receipt_serials)
            delivered_uncapture = bool(uncapture_serials & game_receipt_serials)
            touch_ok = (
                delivered_capture
                and delivered_uncapture
                and touch_switched_color
                and colors_seen == {"red", "green"}
                and revisions_seen == {p_rev, q_rev}
            )
            cancel_ok = cancel_state_seen
            rotate_ok = rotated_state_seen and rotated_present_seen
            pause_resume_ok = paused_seen and resumed_state_seen and resumed_present_seen
            _require(recovered_index is not None, "missing recovered q present")
            _verify_recovery_touch(events, recovered_index, pin_info, closed=True)

        launch_summaries.append({
            "launch": launch_idx + 1,
            "presents": present_count,
            "lastFrame": last_frame,
            "colors": sorted(colors_seen),
            "revisions": sorted(revisions_seen),
            "cleanRelease": True,
        })

    _require(touch_ok, "touch input (capture/uncapture + receipt + p/q red/green switch) not verified")
    _require(cancel_ok, "touch cancel (FLAG_CANCEL state with captured=0, pressed=0) not verified")
    _require(rotate_ok, "orientation rotation (flipped dimensions + incremented targetGeneration present) not verified")
    _require(pause_resume_ok, "pause/resume cycle (suspended state -> resumed active state -> present) not verified")

    return {
        "vulkan": vulkan_summary,
        "launches": launch_summaries,
        "scenarios": {
            "touch": touch_ok,
            "touchCancel": cancel_ok,
            "rotate": rotate_ok,
            "pauseResume": pause_resume_ok,
            "postRecoveryTouch": True,
            "relaunch": len(sessions) >= 2,
            "cleanRelease": all(item["cleanRelease"] for item in launch_summaries),
        },
    }


def _check_manifest(apk: Path, package: str, sdk: Path) -> None:
    """Never install an APK whose manifest points at a different package."""
    builds = sdk / "build-tools"
    _require(builds.is_dir(), "supply --android-sdk with build-tools to verify the APK package name")
    versions = sorted((d for d in builds.iterdir() if d.is_dir()), reverse=True)
    _require(bool(versions), f"no Android build tools in {builds}")
    aapt = va._find_tool(versions[0], "aapt2.exe", "aapt2")
    result = _default_subprocess_runner([str(aapt), "dump", "badging", str(apk)], timeout=30)
    names = re.findall(r"^package: name='([^']+)'", result.stdout, re.MULTILINE)
    _require(result.returncode == 0 and names == [package], "APK manifest package mismatch")


def _check_absent(adb: AdbClient, pkg: str) -> None:
    # No --user filter: another user's install or a retained data directory
    # must not be replaced or removed. The server-side filter limits disclosure.
    query = adb.run("shell", "pm", "list", "packages", "-u", pkg)
    lines = query.stdout.splitlines()
    _require(not query.stderr.strip() and all(re.fullmatch(r"package:[\w.]+", s) for s in lines),
             "could not establish package availability")
    _require(f"package:{pkg}" not in lines, f"{pkg} is already present, refusing to replace or remove it")


def _identity(adb: AdbClient, pkg: str, user: str, digest: str) -> dict:
    """Bind cleanup to the install's path, user, UID and actual on-device bytes."""
    listing = adb.shell("pm", "list", "packages", "-U", "--user", user, pkg)
    uids = re.findall(r"^package:" + re.escape(pkg) + r"\s+uid:(\d+)$", listing, re.MULTILINE)
    _require(len(uids) == 1 and int(uids[0]) // 100000 == int(user) and int(uids[0]) % 100000 >= 10000,
             f"missing or ambiguous app UID for {pkg}")
    paths = adb.shell("pm", "path", "--user", user, pkg)
    match = re.fullmatch(r"package:(/data/app/[\w.~+/=-]+/base\.apk)", paths)
    _require(match is not None, f"missing or ambiguous APK path for {pkg}")
    path = match.group(1)
    measured = adb.shell("sha256sum", path).split()
    _require(measured == [digest, path], f"installed APK digest mismatch for {pkg}")
    return {"user": user, "uid": uids[0], "path": path, "apkSha256": digest}


def _positive_result(proc: subprocess.CompletedProcess[str]) -> bool:
    output = proc.stdout + "\n" + proc.stderr
    return (proc.returncode == 0 and "Success" in output.splitlines()
            and "Failure" not in output and "_FAILED" not in output)


def _setting(adb: AdbClient, user: str, key: str) -> str:
    value = adb.shell("settings", "--user", user, "get", "system", key)
    allowed = ("0", "1", "null") if key == "accelerometer_rotation" else ("0", "1", "2", "3", "null")
    _require(value in allowed, f"could not read Android setting {key}")
    return value


def _set_rotation(adb: AdbClient, user: str, key: str, value: str) -> None:
    action = ("delete", "system", key) if value == "null" else ("put", "system", key, value)
    adb.shell("settings", "--user", user, *action)
    _require(_setting(adb, user, key) == value, f"rotation setting not applied: {key}={value}")


def _start(adb: AdbClient, component: str, user: str) -> None:
    result = adb.shell("am", "start", "--user", user, "-W", "--activity-single-top", "-n", component)
    _require("Status: ok" in result and "Error" not in result and "Exception" not in result,
             f"am start failed: {result}")


def _focused(package: str) -> str:
    _require(va.valid_application_id(package), "unexpected package for input")
    return ("dumpsys window | grep 'mCurrentFocus=' | head -n 1 | "
            f"grep -F ' {package}/' >/dev/null")


_DEVICE_TIME = r"\d{10,}\.\d{3,9}"
_RECT = r"\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]"


def _read_window(adb: AdbClient, package: str, uid: str) -> dict:
    """The phone filters to exact app windows and removes pointer fields."""
    focus = _focused(package)
    target = package.replace(".", "[.]")
    pattern = ("^[[:space:]]*[0-9]+: name='[[:xdigit:]]+ (Splash Screen "
               + target + "'|" + target + "/[[:alnum:]_.]+')")
    query = (f"if {focus}; then echo NOVA_FOCUS_1; else echo NOVA_FOCUS_0; fi; "
             "date +%s.%N; "
             f'dumpsys input | grep -E "{pattern}" | '
             "sed -E 's/, applicationInfo.*touchableRegion=/, touchableRegion=/;s/, dispatchingTimeout=.*//'")
    result = adb.run("shell", query, check=False)
    rows = result.stdout.splitlines()
    _require(result.returncode == 0 and not result.stderr.strip() and len(rows) >= 2
             and rows[0] in ("NOVA_FOCUS_1", "NOVA_FOCUS_0") and re.fullmatch(_DEVICE_TIME, rows[1]),
             "failed to query app window")
    snapshot = {"time": rows[1], "focused": rows[0] == "NOVA_FOCUS_1", "splash": False, "windows": []}
    for line in rows[2:]:
        if re.search(r"name='[\da-fA-F]+ Splash Screen " + re.escape(package) + "'", line):
            snapshot["splash"] = True
            continue
        match = re.search(r"name='[\da-fA-F]+ " + re.escape(package)
                          + r"/[\w.]+', id=(\d+), displayId=(\d+), inputConfig=([^,]+), alpha=([\d.]+), "
                          + "frame=" + _RECT + r".*touchableRegion=" + _RECT
                          + r", ownerPid=(\d+), ownerUid=(\d+)", line)
        if match and match[14] == uid and match[2] == "0":
            snapshot["windows"].append({
                "id": int(match[1]), "pid": int(match[13]), "uid": match[14],
                "frame": [int(match[i]) for i in range(5, 9)],
                "touchable": [int(match[i]) for i in range(9, 13)],
                "enabled": float(match[4]) > 0 and not any(flag in match[3] for flag in
                                                        ("NOT_TOUCHABLE", "NOT_FOCUSABLE", "NO_INPUT_CHANNEL")),
            })
    return snapshot


def _input(adb: AdbClient, package: str, *args: str) -> None:
    # The shell returns explicit markers even when the transport only reports
    # the local command's exit status. Never retry a potentially delivered input.
    _require(all(re.fullmatch(r"[A-Za-z0-9_]+", arg) for arg in args), "unsafe input argument")
    focus = _focused(package)
    command = (f"if {focus}; then pre=1; else pre=0; fi; "
               'echo NOVA_INPUT_BEGIN "$(date +%s.%N)" "$pre"; '
               'test "$pre" = 1 && input ' + " ".join(args) + '; rc=$?; stamp=$(date +%s.%N); '
               f"if {focus}; then post=1; else post=0; fi; "
               'echo NOVA_INPUT_END "$stamp" "$post" "$rc"; exit "$rc"')
    trace = {"args": list(args)}
    adb.dispatches.append(trace)
    result = adb.run("shell", command, check=False)
    rows = result.stdout.splitlines()
    begin = re.fullmatch(r"NOVA_INPUT_BEGIN (" + _DEVICE_TIME + r") ([01])", rows[0]) if rows else None
    end = re.fullmatch(r"NOVA_INPUT_END (" + _DEVICE_TIME + r") ([01]) (\d+)", rows[-1]) if rows else None
    # Record only known fields. Arbitrary diagnostics can mention unrelated windows.
    trace.update(returnCode=result.returncode, stdoutLines=len(rows), stderrBytes=len(result.stderr.encode()))
    if begin:
        trace.update(start=begin[1], focusedBefore=begin[2] == "1")
    if end:
        trace.update(end=end[1], focusedAfter=end[2] == "1", shellCode=int(end[3]))
    _require("INJECT_EVENTS" not in result.stdout + result.stderr,
             "Android denied INJECT_EVENTS, no replay attempted")
    _require(begin and end and begin[2] == "1" and int(end[3]) == 0
             and result.returncode == 0 and len(rows) == 2 and not result.stderr.strip(),
             f"app not focused or input failed: {args[0]} {args[1]}")


class _Observation:
    """Read only this install's scoped logs. Each action needs fresh evidence."""

    def __init__(self, adb: AdbClient, identity: dict, pin: dict, delay: float, timeout: float,
                 sleep: Callable[[float], None], evidence: dict) -> None:
        self.adb = adb
        self.pin = pin
        self.delay = delay
        self.timeout = timeout
        self.sleep = sleep
        self.evidence = evidence
        self.start_ns = time.monotonic_ns()
        self.events: list[dict] = []
        self.marks: list[dict] = []
        self.evidence["steps"] = self.marks
        stamp = adb.shell("date", "+%s.%N")
        _require(re.fullmatch(r"\d{10,}\.\d{3,9}", stamp) is not None, "missing device clock")
        self.evidence["since"] = stamp
        self.query = ("logcat", "-d", "-v", "threadtime", "-T", stamp,
                      "--uid=" + identity["uid"], "-s", "NovaAndroid:I", "NovaAndroidNative:I",
                      "NovaGraphics:I", "AndroidRuntime:E", "libc:F")

    def read(self) -> list[dict]:
        result = self.adb.run(*self.query)
        raw = result.stdout
        self.evidence["raw"] = raw
        _require(not result.stderr.strip(), "incomplete scoped application log")
        parsed = parse_logcat(raw)
        if parsed["errors"]:
            self.evidence["hostFailures"] = parsed["errors"]
            raise AndroidDeviceRunError("fatal app error: " + " | ".join(parsed["errors"][:3]))
        items = parsed["androidEvents"]
        _require(items[:len(self.events)] == self.events, "scoped log changed or rolled over during capture")
        for event in items[len(self.events):]:
            if event.get("event") == "application":
                _require(event.get("status") == 0 and event.get("appBuildId") == self.pin["receipt"]["buildId"],
                         "launch failed or appBuildId mismatch")
            if event.get("event") == "release":
                if self.evidence["stage"] != "clean release" or event.get("status") != 0:
                    raise AndroidDeviceRunError(
                        f"unexpected Android release while waiting for {self.evidence['stage']}, "
                        f"status={event.get('status')} frame={event.get('frame')} gameFrames={event.get('gameFrames')}")
        _require(all(v.get("ready") is True for v in parsed["vulkanEvents"]),
                 "Vulkan capability negotiation failed")
        self.events = items
        return items

    def wait_window(self, package: str, action: tuple[str, ...]) -> None:
        """Require two identical, usable window observations before dispatch."""
        limit = time.monotonic() + self.timeout
        previous = None
        count = 0
        samples = self.evidence.setdefault("windowChecks", [])
        while True:
            sample = _read_window(self.adb, package, self.evidence["installed"]["uid"])
            samples.append(dict(sample, action=action[0]))
            count += 1
            windows = sample["windows"]
            if sample["focused"] and not sample["splash"] and len(windows) == 1 and windows[0]["enabled"]:
                window = windows[0]
                if window == previous:
                    if action[0] in ("tap", "motionevent"):
                        x, y = map(int, action[-2:])
                        left, top, right, bottom = window["touchable"]
                        _require(left <= x < right and top <= y < bottom, "touch outside current app window")
                    return
                previous = window
            else:
                previous = None
            remaining = limit - time.monotonic()
            if remaining <= 0 or (self.delay == 0 and count >= 2):
                raise AndroidDeviceRunError(f"app input window not stable before {action[0]}")
            if previous is None:
                self.read()
            self.sleep(min(remaining, self.delay))

    def until(self, step: str, predicate: Callable[[dict], bool], *, first: int | None = None) -> dict:
        # One log read can include both a state edge and the immediately following present.
        if first is None:
            first = len(self.events)
        self.evidence["stage"] = step
        limit = time.monotonic() + self.timeout
        while True:
            items = self.read()
            for index, event in enumerate(items[first:], start=first):
                if predicate(event):
                    self.marks.append({"step": step, "eventIndex": index, "eventCount": len(items),
                                       "elapsedNs": time.monotonic_ns() - self.start_ns})
                    return event
            remaining = limit - time.monotonic()
            if remaining <= 0 or self.delay == 0:
                if step in ("touch changed to green", "active touch cancellation", "post-recovery touch changed to red"):
                    fresh = items[first:]
                    edges = [e for e in fresh if e.get("event") == "input"]
                    receipts = [e for e in fresh if e.get("event") == "receipt"]
                    self.evidence["touchObservation"] = {
                        "firstEventIndex": first, "inputCount": len(edges), "receiptCount": len(receipts),
                        "presentCount": sum(e.get("event") == "present" for e in fresh),
                    }
                    if not edges:
                        raise AndroidDeviceRunError(
                            f"no touch input enqueued while waiting for {step} after {len(items)} Android events")
                    if step == "touch changed to green" and not receipts:
                        raise AndroidDeviceRunError("touch input enqueued but no receipt before green timeout")
                raise AndroidDeviceRunError(f"timeout waiting for {step} after {len(items)} Android events")
            self.sleep(min(remaining, self.delay))


_DROP_SEQUENCE = ("down", "up", "discardedUpAfterDroppedDown", "injectionFailed")
_DROP_ROW = re.compile(r"^\s*(" + _DEVICE_TIME + r")\s+([1-9]\d*)\s+([1-9]\d*)\s+([IWEF])\s+"
                       r"(MIUIInput|InputDispatcher|InputManager)\s*:\s*(.+)$")
_MIUI_ACTION = "Input event injection from package: null action ACTION_"
_DISCARDED_UP = ("Dropping event because the pointer is not down or we previously dropped the pointer "
                 "down event in display 0: MotionEvent(action=UP)")
_DENIAL = re.compile(r"INJECT_EVENTS|SecurityException|permission|denied|not allowed", re.IGNORECASE)


def _device_ns(stamp: str) -> int:
    _require(re.fullmatch(_DEVICE_TIME, stamp) is not None, "invalid device time")
    epoch, fraction = stamp.split(".")
    return int(epoch) * 1_000_000_000 + int(fraction.ljust(9, "0"))


def _drop_markers(raw: str, start: str, end: str) -> list[dict]:
    """Reduce system-only diagnostics to times and types. Never export free-form messages."""
    lower, upper = _device_ns(start), _device_ns(end)
    markers = []
    for line in raw.splitlines():
        if not line or line.startswith("--------- beginning of "):
            continue
        row = _DROP_ROW.fullmatch(line)
        if not row:
            markers.append({"kind": "malformed"})
            continue
        stamp, pid, tid, level, tag, message = row.groups()
        if not lower <= _device_ns(stamp) <= upper:
            continue
        kind = "other"
        if _DENIAL.search(message):
            kind = "permissionDenied"
        elif (level, tag) == ("W", "MIUIInput") and message in (_MIUI_ACTION + "DOWN", _MIUI_ACTION + "UP"):
            kind = "down" if message.endswith("_DOWN") else "up"
        elif (level, tag, message) == ("I", "InputDispatcher", _DISCARDED_UP):
            kind = "discardedUpAfterDroppedDown"
        elif (level, tag) == ("W", "InputManager") and re.fullmatch(
            r"Input event injection from pid [1-9]\d* failed\.", message
        ):
            kind = "injectionFailed"
        markers.append({"time": stamp, "kind": kind, "servicePid": int(pid), "serviceTid": int(tid),
                        "priority": level, "tag": tag})
    return markers


def _confirmed_drop(markers: list[dict]) -> bool:
    if tuple(m["kind"] for m in markers) != _DROP_SEQUENCE:
        return False
    times = [_device_ns(m["time"]) for m in markers]
    return (times == sorted(times) and len({m["servicePid"] for m in markers}) == 1
            and markers[0]["serviceTid"] == markers[1]["serviceTid"] == markers[3]["serviceTid"])


def _first_tap(watch: _Observation, package: str, action: tuple[str, ...],
               *, recovery_index: int | None = None) -> None:
    """Check for a confirmed system drop on the first tap after launch or recovery."""
    adb = watch.adb
    evidence = watch.evidence
    checks = evidence["windowChecks"]
    first = len(adb.dispatches)
    _require((first == 0) == (recovery_index is None) and action[0] == "tap" and len(checks) >= 2,
             "unexpected initial tap")
    proof = evidence["dropCheck" if recovery_index is None else "recoveryDropCheck"]
    _require(not proof, "drop check already attempted")
    proof.update(firstDispatch=first, windowIndices=[len(checks) - 2, len(checks) - 1], appSamples=[],
                 decision="not confirmed")

    def sample() -> str:
        # Allow queued input to become observable on either side of each tap.
        # Elapsed time never serves as positive evidence of a drop.
        watch.sleep(0.25)
        events = watch.read()
        raw = evidence["raw"]
        proof["appSamples"].append({"sha256": hashlib.sha256(raw.encode()).hexdigest(), "events": len(events)})
        return raw

    before = sample()
    states = [e for e in watch.events if e.get("event") == "state"]
    _require(before and watch.events and watch.events[0].get("event") == "application" and states
             and states[-1].get("active") is True and states[-1].get("focused") is True
             and states[-1].get("suspended") is False, "app inactive before tap")
    if recovery_index is None:
        _require(all(e.get("event") in ("application", "state", "present") for e in watch.events)
                 and all(e.get("revision") == watch.pin["pRevision"] and _color_label(e) == "red"
                         for e in watch.events if e.get("event") == "present"),
                 "app changed before initial tap")
    else:
        _require(watch.events[recovery_index].get("revision") == watch.pin["qRevision"]
                 and len(watch.events) == recovery_index + 1, "app changed before recovered tap")
    _input(adb, package, *action)
    trace = adb.dispatches[first]
    _require(trace["focusedAfter"], "app lost focus after initial tap")
    start, end = trace["start"], trace["end"]
    proof["interval"] = [start, end]
    _require(_device_ns(evidence["since"]) <= _device_ns(checks[-2]["time"])
             <= _device_ns(checks[-1]["time"]) <= _device_ns(start) < _device_ns(end),
             "invalid initial tap interval")
    if sample() != before:
        proof["decision"] = "app log advanced"
        return

    # Never broaden the read to all logcat or persist unrelated system text.
    uid = evidence["installed"]["uid"]
    response = adb.run("logcat", "-d", "-v", "epoch", "-T", start,
                       "--uid=1000", "-s", "MIUIInput:W", "InputDispatcher:I", "InputManager:W",
                       check=False)
    proof.update(systemReturnCode=response.returncode, systemStderrBytes=len(response.stderr.encode()))
    _require(response.returncode == 0 and not response.stderr, "system drop check failed, no retry")
    markers = _drop_markers(response.stdout, start, end)
    proof["markers"] = markers
    _require(not any(m["kind"] == "permissionDenied" for m in markers),
             "Android denied input injection, no replay attempted")
    if not _confirmed_drop(markers):
        return
    if recovery_index is not None:
        last_end = max(_device_ns(d["end"]) for d in adb.dispatches[:first])
        _require(last_end < _device_ns(checks[-2]["time"]), "recovery drop overlaps an earlier dispatch")

    # Check twice after the drop. Do not wait through an intervening focus,
    # identity or bounds change and then retry in a different window.
    expected = checks[-1]["windows"]
    previous = _device_ns(end)
    for _ in range(2):
        target = _read_window(adb, package, uid)
        proof["windowIndices"].append(len(checks))
        checks.append(dict(target, action="retryTap"))
        _require(target["focused"] and not target["splash"] and target["windows"] == expected
                 and _device_ns(target["time"]) > previous, "target changed after dropped tap, no retry")
        previous = _device_ns(target["time"])
    if sample() != before:
        proof["decision"] = "late app log change"
        return
    proof.update(decision="confirmed drop", retryDispatch=first + 1)
    _input(adb, package, *action)
    second = adb.dispatches[first + 1]
    _require(second["focusedAfter"] and previous <= _device_ns(second["start"]) < _device_ns(second["end"]),
             "invalid retry focus or interval")
    sample()


def _exercise(adb: AdbClient, watch: _Observation, user: str, rotate: Callable[[str], None],
              confirm: Callable[[], None]) -> dict:
    pin = watch.pin
    package = pin["packageName"]
    component = pin["component"]
    manual = watch.evidence["manualInput"]

    def request(step: str, prompt: str, *actions: tuple[str, ...], recovery_index: int | None = None) -> None:
        watch.evidence["stage"] = step
        if manual:
            print(prompt, file=sys.stderr, flush=True)
        else:
            watch.wait_window(package, actions[0])
            for action in actions:
                if (watch.evidence["retryConfirmedDrop"] and action[0] == "tap"
                        and (not adb.dispatches or recovery_index is not None)):
                    _first_tap(watch, package, action, recovery_index=recovery_index)
                else:
                    _input(adb, package, *action)

    def launch() -> dict:
        _start(adb, component, user)
        return watch.until("first red present", lambda e: e.get("event") == "present"
                           and e.get("revision") == pin["pRevision"] and _color_label(e) == "red")

    def finish() -> None:
        request("back", "请在 Nova 应用中按一次系统返回。", ("keyevent", "KEYCODE_BACK"))
        watch.until("clean release", lambda e: e.get("event") == "release")

    def center_of(surface: dict) -> tuple[str, str]:
        width, height = surface["width"], surface["height"]
        _require(_is_int(width) and width > 1 and _is_int(height) and height > 1, "invalid presented surface")
        return str(width // 2), str(height // 2)

    def tap_to_green(surface: dict) -> dict:
        first_event = len(watch.events)
        request("tap", "请在 Nova 应用中点按一次画面中央。", ("tap", *center_of(surface)))
        return watch.until("touch changed to green", lambda e: e.get("event") == "present"
                           and e.get("revision") == pin["qRevision"] and _color_label(e) == "green",
                           first=first_event)

    first = launch()
    width, height = first["width"], first["height"]
    center = center_of(first)
    tap_to_green(first)
    request("cancel", "请在 Nova 应用内触发触摸取消，保持应用在前台。普通抬手不会计为取消。",
            ("motionevent", "DOWN", *center), ("motionevent", "CANCEL", *center))
    cancelled = watch.until("active touch cancellation", lambda e: e.get("event") == "state"
                            and e.get("flags") == (FLAG_ACTIVE | FLAG_CANCEL) and e.get("active") is True)
    _require(cancelled.get("focused") is True and cancelled.get("suspended") is False
             and cancelled.get("captured") == cancelled.get("pressed") == 0, "invalid active cancellation")
    current = watch.until("present after cancellation", lambda e: e.get("event") == "present"
                          and e.get("outfit") in (0, 1) and e["outfit"] == e.get("desired"),
                          first=watch.marks[-1]["eventIndex"] + 1)
    _require(current.get("frame", 0) > cancelled.get("frame", 0)
             and (current.get("width"), current.get("height")) == (width, height)
             and current.get("targetGeneration") == first["targetGeneration"],
             "surface changed before controlled rotation")
    # A DOWN consumed before CANCEL can switch Q back to P. Restore Q on the
    # original display before changing orientation, without guessing a mapping
    # between natural input bounds and rotated canvas coordinates.
    if current.get("revision") == pin["pRevision"] and _color_label(current) == "red":
        current = tap_to_green(current)
    _require(current.get("revision") == pin["qRevision"] and _color_label(current) == "green"
             and _is_int(current.get("mount")) and current["mount"] > 0, "missing q before rotation")
    rotate("0" if width > height else "1")
    rotated = watch.until("rotated present", lambda e: e.get("event") == "present"
                          and (e.get("width", 0) > e.get("height", 0)) != (width > height)
                          and e.get("targetGeneration", 0) > first["targetGeneration"])
    _require(rotated.get("revision") == pin["qRevision"] and _color_label(rotated) == "green"
             and rotated.get("mount") == current["mount"], "rotation must retain the active q mount")
    watch.evidence["stage"] = "home"
    home = adb.shell("am", "start", "-W", "--user", user, "-a", "android.intent.action.MAIN",
                     "-c", "android.intent.category.HOME")
    _require("Status: ok" in home, "failed to put the running application in background")
    watch.until("background surface loss", lambda e: e.get("event") == "state" and e.get("suspended") is True
                and e.get("flags", 0) & FLAG_LOST)
    _start(adb, component, user)
    recovered = watch.until("recovered present", lambda e: e.get("event") == "present")
    index = watch.marks[-1]["eventIndex"]
    state = next((e for e in reversed(watch.events[:index]) if e.get("event") == "state"), {})
    _verify_recovered_surface(rotated, recovered, state, pin)
    _require(index + 1 == len(watch.events), "unexpected app events before post-recovery tap")
    point = center_of(recovered)
    request("recovery tap", "请在恢复后的 Nova 画面中央点按一次。", ("tap", *point), recovery_index=index)
    watch.until("post-recovery touch changed to red", lambda e: e.get("event") == "present"
                and e.get("revision") == pin["pRevision"] and _color_label(e) == "red"
                and e.get("outfit") == e.get("desired") == 0, first=index + 1)
    _verify_recovery_touch(watch.events, index, pin, closed=False,
                           expected_xy=None if manual else (int(point[0]), int(point[1])))
    finish()
    _verify_recovery_touch(watch.events, index, pin, closed=True)
    watch.evidence["strictFirstLaunch"] = _strict_first_launch(watch.evidence["raw"], pin)
    confirm()
    adb.shell("am", "force-stop", "--user", user, package)
    launch()
    finish()
    if "NOVA_GLES3" in watch.evidence["raw"]:
        _require(pin["receipt"]["backend"] == "gles3", "unexpected GLES3 context on Vulkan")
        try:
            verify_gles3_contexts(watch.evidence["raw"])
        except ValueError as exc:
            raise AndroidDeviceRunError(f"GLES3 context verification failed: {exc}") from exc
    return verify_device_logs(parse_logcat(watch.evidence["raw"]), pin,
                              expected_vulkan_tier=watch.evidence["expectedVulkanTier"])


def run_device(
    *,
    package_dir: Path,
    pin: str,
    serial: str,
    adb_path: Path | str | None = None,
    adb_port: int | None = None,
    ndk: Path | None = None,
    android_sdk: Path | None = None,
    java_home: Path | None = None,
    expected_vulkan_tier: str = "auto",
    step_delay_sec: float = 0.25,
    timeout_sec: float = 25.0,
    manual_input: bool = False,
    retry_confirmed_drop: bool = False,
    evidence: dict | None = None,
    adb_runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
    sleep_fn: Callable[[float], None] | None = None,
) -> tuple[dict, str]:
    """Execute full pinned LBSHIP-04 physical ARM64 device run and return (report, raw_logcat)."""
    _require(_is_bool(retry_confirmed_drop) and not (manual_input and retry_confirmed_drop),
             "retry-confirmed-drop requires automated input")
    _require(0 <= step_delay_sec <= 30 and 0 < timeout_sec <= 300, "invalid poll delay or timeout")
    _require(expected_vulkan_tier in ("auto", "1.1", "1.3"), "invalid Vulkan tier")
    pin_info = pin_package(package_dir, pin, ndk=ndk, android_sdk=android_sdk, java_home=java_home)
    _require(expected_vulkan_tier == "auto" or pin_info["receipt"]["backend"] == "vulkan",
             "an explicit Vulkan coverage tier requires a Vulkan APK")
    resolved_adb = (adb_path or "adb") if adb_runner else _resolve_adb(
        Path(adb_path) if adb_path is not None else None, android_sdk)
    adb = AdbClient(resolved_adb, serial, adb_port=adb_port, runner=adb_runner)
    pkg = pin_info["packageName"]
    apk = pin_info["apkPath"]
    digest = pin_info["apkSha256"]
    if adb_runner is None:
        _check_manifest(apk, pkg, android_sdk or Path(resolved_adb).parent.parent)

    device = probe_physical_arm64_device(adb)
    user = adb.shell("am", "get-current-user")
    _require(user.isdecimal(), "could not establish current Android user")
    data = evidence if evidence is not None else {}
    data.update(device=device, receiptPin=pin, apkSha256=digest, packageName=pkg,
                expectedVulkanTier=expected_vulkan_tier, manualInput=manual_input, stage="preflight",
                dispatches=adb.dispatches, windowChecks=[], retryConfirmedDrop=retry_confirmed_drop,
                dropCheck={}, recoveryDropCheck={})
    saved = {k: _setting(adb, user, k) for k in ("accelerometer_rotation", "user_rotation")}
    data["originalRotation"] = saved
    _check_absent(adb, pkg)
    changed: list[str] = []
    owned: dict | None = None
    watch: _Observation | None = None
    failures: list[str] = []
    data["cleanupErrors"] = failures
    result = None

    def confirm() -> None:
        _require(owned is not None and _identity(adb, pkg, user, digest) == owned,
                 "installation no longer matches this run, refusing cleanup")

    def rotate(orientation: str) -> None:
        for key, value in (("accelerometer_rotation", "0"), ("user_rotation", orientation)):
            if saved[key] != value:
                changed.append(key)
                _set_rotation(adb, user, key, value)

    try:
        data["stage"] = "install"
        # Android's default install may replace an existing app. Explicit -R
        # also closes the race between the availability check and installation.
        install = adb.run("install", "-R", "-t", "--user", user, str(apk), timeout=120)
        _require(_positive_result(install), f"unconfirmed install of {pkg}: {install.stdout.strip()}")
        data["stage"] = "verify installed APK"
        owned = _identity(adb, pkg, user, digest)
        data["installed"] = owned
        watch = _Observation(adb, owned, pin_info, step_delay_sec, timeout_sec,
                             time.sleep if sleep_fn is None else sleep_fn, data)
        result = _exercise(adb, watch, user, rotate, confirm)
    finally:
        # Independent best-effort cleanup. Do not mask the first error, and
        # never guess ownership after an interrupted or unconfirmed install.
        if watch is not None and result is None:
            original = data.get("raw", "")
            try:
                watch.read()
            except (AndroidDeviceRunError, OSError, subprocess.SubprocessError, ValueError) as exc:
                data["lastReadError"] = str(exc)
            if original and original not in data.get("raw", ""):
                # A later read after log rollover cannot replace the failure.
                data["raw"] = original
        for key in reversed(changed):
            try:
                _set_rotation(adb, user, key, saved[key])
            except (OSError, subprocess.SubprocessError, AndroidDeviceRunError) as exc:
                failures.append(f"restore {key}: {exc}")
        data["rotationRestored"] = not failures
        if owned is not None:
            data["cleanUninstall"] = False
            try:
                confirm()
                uninstall = adb.run("uninstall", pkg, check=False)
                _require(_positive_result(uninstall), f"clean uninstall of {pkg} failed")
                _check_absent(adb, pkg)
                data["cleanUninstall"] = True
            except (OSError, subprocess.SubprocessError, AndroidDeviceRunError) as exc:
                failures.append(f"uninstall: {exc}")
        data["adbCommandCount"] = len(adb.history)

    _require(not failures, "; ".join(failures))
    raw_logcat = data["raw"]
    report = {
        "schema": "nova.platform.android.device_run.v1",
        "status": "PASSED",
        "deviceExecution": "physical_arm64",
        "backend": pin_info["receipt"]["backend"],
        "profile": pin_info["receipt"]["profile"],
        "language": pin_info["receipt"]["language"],
        "buildId": pin_info["receipt"]["buildId"],
        "receiptPin": pin_info["receiptPin"],
        "apkSha256": digest,
        "packageName": pkg,
        "activity": pin_info["activity"],
        "device": device,
        "vulkan": result["vulkan"],
        "scenarios": dict(result["scenarios"], cleanUninstall=data["cleanUninstall"]),
        "launches": result["launches"],
        "adbCommandCount": len(adb.history),
        "capture": {k: data[k] for k in ("since", "steps", "installed", "originalRotation",
                                          "rotationRestored", "manualInput", "windowChecks", "dispatches",
                                          "retryConfirmedDrop", "dropCheck", "recoveryDropCheck",
                                          "strictFirstLaunch")},
        "logcatSha256": hashlib.sha256(raw_logcat.encode("utf-8")).hexdigest(),
    }
    return report, raw_logcat


def _resolve_adb(adb_arg: Path | None, android_sdk: Path | None) -> Path:
    if adb_arg is not None:
        return adb_arg.resolve()
    if android_sdk is not None:
        for name in ("adb.exe", "adb"):
            candidate = android_sdk / "platform-tools" / name
            if candidate.is_file():
                return candidate.resolve()
    found = shutil.which("adb")
    if found:
        return Path(found).resolve()
    raise AndroidDeviceRunError("adb executable not found; pass --adb or --android-sdk")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True, help="Pinned Android package directory")
    parser.add_argument("--pin", required=True, help="Expected SHA-256 of receipt.json")
    parser.add_argument("--serial", required=True, help="Explicit physical ARM64 ADB device serial")
    parser.add_argument("--adb", type=Path, help="Path to adb executable")
    parser.add_argument("--adb-port", type=int, help="Optional ADB server port (-P)")
    parser.add_argument("--ndk", type=Path, help="Optional Android NDK path for extra offline ELF/symbol verification")
    parser.add_argument("--android-sdk", type=Path, help="Optional Android SDK path")
    parser.add_argument("--java", type=Path, help="Optional JDK path for apksigner verification")
    parser.add_argument(
        "--expected-vulkan-tier",
        choices=("auto", "1.1", "1.3"),
        default="auto",
        help=("1.1 requires classic on a physical Vulkan 1.1.x device. "
              "1.3 requires enhanced on a physical 1.3+ device. "
              "auto also accepts diagnostic paths, including experimental modern."),
    )
    parser.add_argument("--step-delay", type=float, default=0.25, help="Poll interval in seconds (zero checks once)")
    parser.add_argument("--timeout", type=float, default=25.0, help="Readiness timeout per action in seconds")
    parser.add_argument("--manual-input", action="store_true",
                        help="Prompt for a physical tap, active cancellation and Back. Never inject input events.")
    parser.add_argument("--retry-confirmed-drop", action="store_true",
                        help="Allow one replacement tap after launch or recovery only on confirmed display-0 drops.")
    parser.add_argument("--out", type=Path, help="Write JSON verdict report to a new file")
    parser.add_argument("--logcat-out", type=Path, help="Write raw captured logcat to a new file")
    args = parser.parse_args(argv)

    for out_path in (args.out, args.logcat_out):
        if out_path is not None and os.path.lexists(out_path):
            print(f"refusing to overwrite existing output: {out_path}", file=sys.stderr)
            return 1

    if args.out and args.logcat_out and args.out.resolve() == args.logcat_out.resolve():
        parser.error("--out and --logcat-out must name separate files")
    evidence: dict = {}
    try:
        report, raw_logcat = run_device(
            package_dir=args.package, pin=args.pin, serial=args.serial,
            adb_path=args.adb, adb_port=args.adb_port,
            ndk=args.ndk, android_sdk=args.android_sdk, java_home=args.java,
            expected_vulkan_tier=args.expected_vulkan_tier,
            step_delay_sec=args.step_delay, timeout_sec=args.timeout, manual_input=args.manual_input,
            retry_confirmed_drop=args.retry_confirmed_drop, evidence=evidence,
        )
    except (ValueError, OSError, KeyError, TypeError, subprocess.SubprocessError, KeyboardInterrupt) as exc:
        raw_logcat = evidence.pop("raw", "")
        report = {
            "schema": "nova.platform.android.device_run.v1", "status": "FAILED",
            "error": str(exc) or type(exc).__name__, "evidence": evidence,
            "logcatSha256": hashlib.sha256(raw_logcat.encode("utf-8")).hexdigest(),
        }
        print(f"Android device run failed: {exc}", file=sys.stderr)
    encoded = json.dumps(report, indent=2, sort_keys=True) + "\n"
    for path, text in ((args.logcat_out, raw_logcat), (args.out, encoded)):
        if path is not None:
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("x", encoding="utf-8", newline="\n") as stream:
                stream.write(text)
    print(encoded, end="")
    return 0 if report["status"] == "PASSED" else 1


if __name__ == "__main__":
    raise SystemExit(main())
