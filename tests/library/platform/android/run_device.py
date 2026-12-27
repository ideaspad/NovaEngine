"""Physical ARM64 ADB device runner and logcat verifier for LBSHIP-04.

Pins receipt.json and NovaGame.apk first (via verify_apk.py), refuses
emulators (emulator-* serials, ro.kernel.qemu=1, or non-arm64 ABIs),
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

PACKAGE_NATIVE = "org.novaengine.library.nativeapp"
ACTIVITY_NATIVE = "android.app.NativeActivity"
PACKAGE_MANAGED = "org.novaengine.library"
ACTIVITY_MANAGED = "org.novaengine.library.MainActivity"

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
_WM_SIZE_RE = re.compile(r"(?:Override|Physical)\s+size:\s*(\d+)x(\d+)")
_NOVA_ANDROID_RE = re.compile(r"NOVA_ANDROID\s+(\{.*\})\s*$")
_NOVA_VULKAN_RE = re.compile(r"NOVA_VULKAN\s+(\{.*\})\s*$")
_FATAL_PATTERNS = (
    "FATAL EXCEPTION",
    "NovaAndroidStart failed",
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
            android_sdk=android_sdk,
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

    if receipt["language"] == "managed":
        package_name = PACKAGE_MANAGED
        activity = ACTIVITY_MANAGED
    else:
        package_name = PACKAGE_NATIVE
        activity = ACTIVITY_NATIVE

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
        _require(_is_str(serial) and bool(serial.strip()) and serial == serial.strip()
                 and not any(ch.isspace() for ch in serial),
                 f"explicit non-empty --serial required, got {serial!r}")
        _require(not serial.casefold().startswith("emulator-"),
                 f"emulator serial rejected: {serial!r}")
        if adb_port is not None:
            _require(_is_int(adb_port) and 1 <= adb_port <= 65535, f"invalid adb port: {adb_port!r}")
        self.adb_path = str(adb_path)
        self.serial = serial
        self.adb_port = adb_port
        self._runner = runner or _default_subprocess_runner
        self.timeout_sec = timeout_sec
        self.history: list[dict] = []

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

    qemu = adb.getprop("ro.kernel.qemu")
    _require(qemu != "1" and qemu.casefold() != "true",
             f"device {adb.serial} reported ro.kernel.qemu={qemu!r} (emulator rejected)")
    boot_qemu = adb.getprop("ro.boot.qemu")
    _require(boot_qemu != "1" and boot_qemu.casefold() != "true",
             f"device {adb.serial} reported ro.boot.qemu={boot_qemu!r} (emulator rejected)")

    hardware = adb.getprop("ro.hardware")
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

    wm_out = adb.shell("wm", "size", check=False)
    matches = _WM_SIZE_RE.findall(wm_out)
    if matches:
        width, height = int(matches[-1][0]), int(matches[-1][1])
        _require(width > 0 and height > 0, f"invalid display size from wm size: {wm_out!r}")
    else:
        width, height = 1080, 1920

    return {
        "serial": adb.serial,
        "model": model,
        "manufacturer": manufacturer,
        "osVersion": f"Android {release}" if release else "Android",
        "sdkInt": sdk_int,
        "abi": abi,
        "hardware": hardware,
        "fingerprint": fingerprint,
        "displaySize": [width, height],
    }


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
        for pat in _FATAL_PATTERNS:
            if pat in line:
                errors.append(f"line {line_no}: {line}")
                break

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

        if expected_tier != "auto":
            _require(tier == expected_tier,
                     f"NOVA_VULKAN[{idx}] negotiated Vulkan {tier} ({policy}), expected tier {expected_tier}")

        vendor_id = _parse_hex_u32(evt.get("vendor"), f"NOVA_VULKAN[{idx}].vendor")
        device_id = _parse_hex_u32(evt.get("device"), f"NOVA_VULKAN[{idx}].device")
        _parse_hex_u32(evt.get("driver"), f"NOVA_VULKAN[{idx}].driver")
        _require(vendor_id != 0, f"NOVA_VULKAN[{idx}] missing hardware vendor ID (0x0)")
        _require(vendor_id not in _SOFTWARE_VK_VENDOR_IDS and (vendor_id, device_id) not in _SOFTWARE_VK_PAIRS,
                 f"NOVA_VULKAN[{idx}] software Vulkan ICD rejected (vendor={vendor_id:#x}, device={device_id:#x})")

        tiers.add(tier)
        policies.add(policy)
        vendors.add(vendor_id)
        devices.add(device_id)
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

    _require(len(tiers) == 1 and len(policies) == 1 and len(vendors) == 1 and len(devices) == 1,
             "inconsistent Vulkan negotiation parameters across launches")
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
    _require(len(sessions) >= 2,
             f"relaunch verification requires at least 2 application launches, got {len(sessions)}")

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
        pending_capture = False
        cancel_state_seen = False
        touch_switched_color = False
        first_color: str | None = None

        for evt in events[1:]:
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

                if present_count >= 1 and not active and suspended:
                    paused_seen = True
                elif paused_seen and active and not suspended:
                    resumed_state_seen = True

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
                if resumed_state_seen:
                    resumed_present_seen = True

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
            "relaunch": len(sessions) >= 2,
            "cleanRelease": all(item["cleanRelease"] for item in launch_summaries),
        },
    }


def _sleep(seconds: float) -> None:
    if seconds > 0:
        time.sleep(seconds)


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
    step_delay_sec: float = 1.5,
    adb_runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
    sleep_fn: Callable[[float], None] | None = None,
) -> tuple[dict, str]:
    """Execute full pinned LBSHIP-04 physical ARM64 device run and return (report, raw_logcat)."""
    # 1. Pin receipt.json and NovaGame.apk FIRST before touching ADB.
    pin_info = pin_package(
        package_dir,
        pin,
        ndk=ndk,
        android_sdk=android_sdk,
        java_home=java_home,
    )

    # 2. Construct explicit-serial ADB client and refuse emulators / non-ARM64.
    if adb_runner is not None:
        resolved_adb: Path | str = adb_path if adb_path is not None else "adb"
    else:
        resolved_adb = _resolve_adb(Path(adb_path) if adb_path is not None else None, android_sdk)
    adb = AdbClient(resolved_adb, serial, adb_port=adb_port, runner=adb_runner)
    device = probe_physical_arm64_device(adb)

    wait = _sleep if sleep_fn is None else sleep_fn
    pkg = pin_info["packageName"]
    component = pin_info["component"]
    apk_path = pin_info["apkPath"]
    width, height = device["displaySize"]
    cx, cy = max(1, width // 2), max(1, height // 2)

    orig_accel = adb.shell("settings", "get", "system", "accelerometer_rotation", check=False)
    orig_rot = adb.shell("settings", "get", "system", "user_rotation", check=False)
    rotation_modified = False
    installed = False
    uninstalled = False
    raw_logcat = ""
    main_error: BaseException | None = None

    try:
        # Clean previous state and clear logcat buffer.
        adb.shell("am", "force-stop", pkg, check=False)
        adb.run("logcat", "-c")

        # 3. Install pinned APK on explicit --serial.
        installed = True
        inst = adb.run("install", "-r", "-t", str(apk_path))
        inst_out = f"{inst.stdout}\n{inst.stderr}"
        _require("Failure" not in inst_out and "INSTALL_FAILED" not in inst_out,
                 f"adb install reported failure: {inst_out.strip()}")

        # 4. Launch 1: initial start & present (p/red).
        start1 = adb.shell("am", "start", "-W", "-n", component)
        _require("Error" not in start1 and "Exception" not in start1,
                 f"am start failed: {start1}")
        wait(step_delay_sec)

        # 5. Touch tap -> capture + uncapture -> outfit switch (p -> q).
        adb.shell("input", "tap", str(cx), str(cy))
        wait(step_delay_sec)

        # 6. Touch cancel -> pointer down + cancel -> capture revoked cleanly.
        adb.shell("input", "motionevent", "DOWN", str(cx), str(cy))
        adb.shell("input", "motionevent", "CANCEL", str(cx), str(cy))
        wait(step_delay_sec)

        # 7. Orientation rotation -> disable auto-rotate, switch to landscape (90 deg).
        rotation_modified = True
        adb.shell("settings", "put", "system", "accelerometer_rotation", "0")
        adb.shell("settings", "put", "system", "user_rotation", "1")
        wait(step_delay_sec)

        # 8. Pause (background via HOME) & Resume (foreground via am start).
        adb.shell("input", "keyevent", "KEYCODE_HOME")
        wait(step_delay_sec)
        resume = adb.shell("am", "start", "-W", "-n", component)
        _require("Error" not in resume and "Exception" not in resume,
                 f"am start (resume) failed: {resume}")
        wait(step_delay_sec)

        # 9. Clean stop of Launch 1 (BACK triggers onDestroy -> NovaAndroidStop -> release).
        adb.shell("input", "keyevent", "KEYCODE_BACK")
        wait(step_delay_sec)
        adb.shell("am", "force-stop", pkg, check=False)
        wait(step_delay_sec * 0.5)

        # 10. Relaunch (Launch 2) -> verify clean restart & second clean release.
        start2 = adb.shell("am", "start", "-W", "-n", component)
        _require("Error" not in start2 and "Exception" not in start2,
                 f"am start (relaunch) failed: {start2}")
        wait(step_delay_sec)
        adb.shell("input", "keyevent", "KEYCODE_BACK")
        wait(step_delay_sec)

        # 11. Capture structured logcat.
        dump = adb.run("logcat", "-d", "-v", "threadtime")
        raw_logcat = dump.stdout or ""

        # 12. Parse and verify NOVA_ANDROID + NOVA_VULKAN records.
        parsed = parse_logcat(raw_logcat)
        verified_logs = verify_device_logs(
            parsed,
            pin_info,
            expected_vulkan_tier=expected_vulkan_tier,
        )
    except BaseException as exc:
        main_error = exc
        raise
    finally:
        if rotation_modified:
            if orig_rot in ("0", "1", "2", "3"):
                adb.shell("settings", "put", "system", "user_rotation", orig_rot, check=False)
            else:
                adb.shell("settings", "put", "system", "user_rotation", "0", check=False)
            if orig_accel in ("0", "1"):
                adb.shell("settings", "put", "system", "accelerometer_rotation", orig_accel, check=False)
        if installed:
            adb.shell("am", "force-stop", pkg, check=False)
            uninst = adb.run("uninstall", pkg, check=False)
            uninst_out = f"{uninst.stdout}\n{uninst.stderr}".strip()
            uninstalled = uninst.returncode == 0 and "Failure" not in uninst_out
            if not uninstalled and main_error is None:
                raise AndroidDeviceRunError(
                    f"clean uninstall of {pkg} failed ({uninst.returncode}): {uninst_out}"
                )

    scenarios = dict(verified_logs["scenarios"], cleanUninstall=uninstalled)
    report = {
        "schema": "nova.platform.android.device_run.v1",
        "status": "PASSED",
        "deviceExecution": "physical_arm64",
        "backend": pin_info["receipt"]["backend"],
        "profile": pin_info["receipt"]["profile"],
        "language": pin_info["receipt"]["language"],
        "buildId": pin_info["receipt"]["buildId"],
        "receiptPin": pin_info["receiptPin"],
        "apkSha256": pin_info["apkSha256"],
        "packageName": pkg,
        "activity": pin_info["activity"],
        "device": device,
        "vulkan": verified_logs["vulkan"],
        "scenarios": scenarios,
        "launches": verified_logs["launches"],
        "adbCommandCount": len(adb.history),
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
        help="Expected Vulkan negotiation tier for Vulkan APKs (default: auto)",
    )
    parser.add_argument("--step-delay", type=float, default=1.5, help="Delay in seconds between device actions")
    parser.add_argument("--out", type=Path, help="Write JSON verdict report to a new file")
    parser.add_argument("--logcat-out", type=Path, help="Write raw captured logcat to a new file")
    args = parser.parse_args(argv)

    for out_path in (args.out, args.logcat_out):
        if out_path is not None and os.path.lexists(out_path):
            print(f"refusing to overwrite existing output: {out_path}", file=sys.stderr)
            return 1

    try:
        report, raw_logcat = run_device(
            package_dir=args.package,
            pin=args.pin,
            serial=args.serial,
            adb_path=args.adb,
            adb_port=args.adb_port,
            ndk=args.ndk,
            android_sdk=args.android_sdk,
            java_home=args.java,
            expected_vulkan_tier=args.expected_vulkan_tier,
            step_delay_sec=args.step_delay,
        )
    except AndroidDeviceRunError as exc:
        print(f"Android device run failed: {exc}", file=sys.stderr)
        return 1

    if args.logcat_out is not None:
        args.logcat_out.parent.mkdir(parents=True, exist_ok=True)
        args.logcat_out.write_text(raw_logcat, encoding="utf-8", newline="\n")
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")

    print(json.dumps(report, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
