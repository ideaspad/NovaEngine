"""HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED: macOS xcrun devicectl physical iOS
device runner and NOVA_IOS / NOVA_METAL log verifier for LBSHIP-02 (ADR-0031).

Requires Apple Silicon macOS (26.6+) with Xcode 27+ and a physical iPhone/iPad
(arm64, iOS/iPadOS >= 15.0, Metal Apple3+, MSL 2.4) for live device execution.
Non-macOS hosts fail closed immediately with a MAC-HANDOFF-REQUIRED diagnostic.

Key guarantees:
- Pins receipt.json and NovaGame.ipa / NovaGame.app offline FIRST (via verify_ipa.py)
  before invoking xcrun devicectl or accepting any device log.
- Refuses Simulator, non-arm64, iOS < 15.0, unpaired devices, and Apple1/Apple2
  hardware (explicitly rejecting iPad mini 4 / iPad Air 2 / A8 / A7 per ADR-0031).
- Enforces ADR-0031 debugging boundary: Xcode 27 direct devicectl launch/attach
  applies to iOS 17+; iOS 15.x / 16.x devices must use signed distribution plus
  on-device log verification (--logs, --log-pin for an independent raw byte pin)
  without raising the 15.0 deployment floor.
- Verifies structured NOVA_IOS and NOVA_METAL logs with strict JSON duplicate-key,
  non-finite (NaN/Infinity), and bool-as-int rejection: touch capture/uncapture
  switching p (red) <-> q (green), touch cancel, orientation/resize, system
  interruption, first touch after background/resume, Metal surface/device recovery, relaunch, clean
  release (sourceReferences=0), zero OpenGLES/MoltenVK fallback, and clean uninstall.
"""
from __future__ import annotations

import argparse
from collections import deque
from collections.abc import Callable
from contextlib import contextmanager
import hashlib
import io
import json
import math
import os
from pathlib import Path
import platform as py_platform
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_ipa as vi

MAC_HANDOFF_TAG = "MAC-HANDOFF-REQUIRED"

# Mirrors shells/ios/library/host.hpp
FLAG_FOCUS = 1
FLAG_VISIBLE = 2
FLAG_LOST = 4
FLAG_SIZED = 8
FLAG_CANCEL = 16
FLAG_INTERRUPTED = 32
FLAG_ACTIVE = FLAG_FOCUS | FLAG_VISIBLE | FLAG_SIZED
FLAG_ALL = FLAG_ACTIVE | FLAG_LOST | FLAG_CANCEL | FLAG_INTERRUPTED

KIND_PRESS = 0
KIND_RELEASE = 1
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

IOS_MIN_VERSION = (15, 0, 0)
IOS_DIRECT_DEBUG_MIN_VERSION = (17, 0, 0)
XCODE_MIN_VERSION = (27, 0, 0)
MSL_MIN_VERSION = (2, 4, 0)
METAL_MIN_APPLE_FAMILY = 3
METAL_MAX_APPLE_FAMILY = 9
NVSH_EXPECTED_VERSION = 2

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_HEX_U32 = re.compile(r"^0x[0-9a-fA-F]{1,8}$")
_VERSION_RE = re.compile(r"^[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}$", re.ASCII)
_XCODE_VER_RE = re.compile(
    r"Xcode\s+([1-9]\d{0,4}\.(?:0|[1-9]\d{0,2})(?:\.(?:0|[1-9]\d{0,2}))?)",
    re.ASCII,
)
_PRODUCT_TYPE_RE = re.compile(r"(?:iPhone|iPad)[1-9]\d*,[1-9]\d*", re.ASCII)
_UDID_RE = re.compile(r"(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16})", re.ASCII)
_APPLE_FAMILY_STR_RE = re.compile(r"^(?:MTLGPUFamily)?Apple([1-9]\d?)$", re.IGNORECASE)
_NOVA_IOS_RE = re.compile(r"NOVA_IOS\s+(\{.*\})\s*$")
_NOVA_METAL_RE = re.compile(r"NOVA_METAL\s+(\{.*\})\s*$")

_FATAL_PATTERNS = (
    "NovaIosStart failed",
    "NovaIosTick failed",
    "bundled p/ and q/ content packages were not found",
    "missing bundled startup content",
    "unexpected native backend",
    "NSInvalidArgumentException",
    "EXC_BAD_ACCESS",
    "SIGSEGV",
    "SIGABRT",
    "dyld: Library not loaded",
    "staticPolicyViolation",
)

# ADR-0031 explicit non-Apple3 hardware blocklist (can run iOS/iPadOS 15 yet lacks Apple3).
_UNSUPPORTED_PRODUCT_TYPES = frozenset({
    "iPad5,1", "iPad5,2",  # iPad mini 4 (A8, Apple2)
    "iPad5,3", "iPad5,4",  # iPad Air 2 (A8X, Apple2)
    "iPhone7,1", "iPhone7,2",  # iPhone 6 Plus / iPhone 6 (A8, Apple2)
    "iPod7,1",  # iPod touch 6th gen (A8, Apple2)
    "iPhone6,1", "iPhone6,2",  # iPhone 5s (A7, Apple1)
    "iPad4,1", "iPad4,2", "iPad4,3",  # iPad Air 1st gen (A7, Apple1)
    "iPad4,4", "iPad4,5", "iPad4,6",  # iPad mini 2 (A7, Apple1)
    "iPad4,7", "iPad4,8", "iPad4,9",  # iPad mini 3 (A7, Apple1)
})
_UNSUPPORTED_MARKETING_TOKENS = (
    "ipad mini 4",
    "ipad air 2",
    "ipad mini 2",
    "ipad mini 3",
    "iphone 5s",
    "ipod touch (6th",
)
_IPHONE6_NON_S_RE = re.compile(r"\biphone\s*6(?:\s*plus)?\b(?!s)", re.IGNORECASE)
_SIMULATOR_TOKENS = ("simulator", "coresimulator", "iphonesimulator", "virtual")
_FORBIDDEN_BACKENDS = frozenset({"gles", "gles3", "opengles", "opengl", "moltenvk", "vulkan", "software"})


class IosDeviceRunError(ValueError):
    """Raised when pinning, device probing, devicectl execution, or log checks fail."""


class IosHostRequirementError(IosDeviceRunError):
    """Raised when the current host or Xcode toolchain cannot drive physical iOS devices."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise IosDeviceRunError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _reject_drive_relative(path: Path | str) -> None:
    raw = str(path)
    # Catch Windows drive-relative paths like "C:foo" (drive letter followed by ':' without separator).
    if len(raw) >= 2 and raw[0].isalpha() and raw[1] == ":" and (len(raw) == 2 or raw[2] not in ("/", "\\")):
        raise IosDeviceRunError(f"drive-relative path rejected: {raw!r}")


def _check_plain(path: Path) -> None:
    _reject_drive_relative(path)
    if not os.path.lexists(path):
        raise IosDeviceRunError(f"missing path: {path}")
    st = path.lstat()
    reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & reparse):
        raise IosDeviceRunError(f"symlink or reparse point rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise IosDeviceRunError(f"unsupported file type: {path}")


def _parse_json_strict(raw: str, label: str) -> dict:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict:
        obj: dict = {}
        for k, v in pairs:
            if k in obj:
                raise IosDeviceRunError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> None:
        raise IosDeviceRunError(f"non-finite JSON constant {token!r} in {label}")

    try:
        parsed = json.loads(raw, object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except json.JSONDecodeError as exc:
        raise IosDeviceRunError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(parsed, dict), f"{label} must decode to a JSON object")
    return parsed


def _parse_hex_u32(value: object, label: str) -> int:
    _require(
        _is_str(value) and _HEX_U32.fullmatch(value) is not None,
        f"{label} must be a 0x-prefixed 32-bit hex string, got {value!r}",
    )
    parsed = int(value, 16)
    _require(0 <= parsed <= 0xFFFFFFFF, f"{label} out of uint32 range: {value!r}")
    return parsed


def parse_version_tuple(value: object, label: str = "version") -> tuple[int, int, int]:
    """Parse strict major.minor[.patch] version strings."""
    _require(_is_str(value) and _VERSION_RE.fullmatch(value.strip()) is not None,
             f"{label} must be major.minor[.patch], got {value!r}")
    parts = [int(x) for x in value.strip().split(".")]
    if len(parts) == 2:
        parts.append(0)
    major, minor, patch = parts
    _require(major <= 65535 and minor <= 255 and patch <= 255, f"{label} component overflow: {value!r}")
    return major, minor, patch


def parse_apple_gpu_family(value: object, label: str = "gpuFamily") -> int:
    """Parse Apple GPU family integer (3..9) or string ('Apple3' / 'MTLGPUFamilyApple3')."""
    if _is_int(value):
        _require(1 <= value <= METAL_MAX_APPLE_FAMILY, f"{label} out of range: {value!r}")
        return value
    if _is_str(value):
        m = _APPLE_FAMILY_STR_RE.fullmatch(value.strip())
        _require(m is not None, f"unrecognized {label}: {value!r}")
        family = int(m.group(1))
        _require(1 <= family <= METAL_MAX_APPLE_FAMILY, f"{label} out of range: {value!r}")
        return family
    raise IosDeviceRunError(f"{label} must be integer or Apple<N> string, got {value!r}")


def parse_xcode_version_output(text: str) -> tuple[int, int, int]:
    """Extract and validate Xcode version from `xcodebuild -version` output."""
    _require(_is_str(text) and bool(text.strip()), "empty xcodebuild -version output")
    m = _XCODE_VER_RE.search(text)
    _require(m is not None, f"unable to parse Xcode version from: {text.strip()!r}")
    ver = parse_version_tuple(m.group(1), "Xcode version")
    if ver < XCODE_MIN_VERSION:
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires Xcode >= 27.0, found Xcode {m.group(1)}"
        )
    return ver


def require_macos_host(*, sys_platform: str | None = None, machine: str | None = None) -> dict:
    """Fail closed with MAC-HANDOFF-REQUIRED on non-macOS or non-Apple-Silicon hosts."""
    plat = sys.platform if sys_platform is None else sys_platform
    arch = py_platform.machine() if machine is None else machine
    if plat != "darwin":
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: physical iOS device execution requires Apple Silicon macOS (26.6+) "
            f"with Xcode 27+ and xcrun devicectl; current host platform is {plat!r}."
        )
    if arch.lower() not in ("arm64", "aarch64"):
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires an Apple Silicon (arm64) macOS host; found {arch!r}."
        )
    return {"platform": plat, "machine": arch}


def _color_label(event: dict) -> str:
    r, g, b, a = event.get("r"), event.get("g"), event.get("b"), event.get("a")
    _require(all(_is_int(v) for v in (r, g, b, a)), "present event missing integer RGBA channels")
    if (r, g, b, a) == (255, 0, 0, 255):
        return "red"
    if (r, g, b, a) == (0, 255, 0, 255):
        return "green"
    raise IosDeviceRunError(f"unexpected center pixel RGBA=({r},{g},{b},{a})")


def pin_package(package_dir: Path, pin: str) -> dict:
    """Pin and verify receipt.json + NovaGame.ipa/.app offline before touching devicectl."""
    _require(_is_digest(pin), f"invalid receipt pin: {pin!r}")
    _check_plain(package_dir)
    package_dir = package_dir.resolve()
    receipt_path = package_dir / "receipt.json"
    app_dir = package_dir / "app"
    _check_plain(receipt_path)
    _check_plain(app_dir)

    try:
        receipt = vi._load_receipt(package_dir, pin)
        verified = vi.verify_package(package_dir, pin)
    except vi.IosVerifyError as exc:
        raise IosDeviceRunError(str(exc)) from exc

    entry_name = receipt["entry"]
    entry_path = app_dir / entry_name
    _check_plain(entry_path)

    files_map = receipt.get("files")
    _require(isinstance(files_map, dict), "receipt.json missing files map")
    content = receipt.get("content")
    _require(
        isinstance(content, dict) and set(content.keys()) == {"p", "q"},
        "receipt.json must contain content slots p and q",
    )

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

    info_plist = verified["infoPlist"]
    return {
        "packageDir": package_dir,
        "receiptPath": receipt_path,
        "entryPath": entry_path,
        "entryName": entry_name,
        "receiptPin": pin,
        "receipt": receipt,
        "offlineVerify": verified,
        "packageSha256": verified["package"]["sha256"],
        "bundleId": info_plist["bundleIdentifier"],
        "executable": info_plist["executable"],
        "pRevision": revisions["p"],
        "qRevision": revisions["q"],
        "contentBuildId": content_build_id,
    }


def validate_udid(udid: str) -> str:
    """Validate explicit physical iOS UDID and reject simulator/wildcard placeholders."""
    _require(
        _is_str(udid) and bool(udid.strip()) and udid == udid.strip() and not any(ch.isspace() for ch in udid),
        f"explicit non-empty physical --udid required, got {udid!r}",
    )
    low = udid.casefold()
    _require(low not in ("booted", "any", "auto", "default"), f"wildcard/pseudo UDID rejected: {udid!r}")
    for tok in _SIMULATOR_TOKENS:
        _require(tok not in low, f"simulator UDID rejected: {udid!r}")
    _require(_UDID_RE.fullmatch(udid) is not None and udid.strip("0-"),
             "physical iOS UDID must be nonzero (40 hex or 8-16 hex)")
    return udid


def _diagnostic_tail(output: str) -> list[dict]:
    """Keep bounded event summaries, never device identifiers, user strings or replayable log lines."""
    tail = deque(maxlen=64)
    for line in output.splitlines():
        match = _NOVA_IOS_RE.search(line)
        if not match:
            if _NOVA_METAL_RE.search(line):
                tail.append({"event": "metal"})
            elif any(pattern in line for pattern in _FATAL_PATTERNS):
                tail.append({"event": "fatal"})
            elif "NOVA_IOS" in line or "NOVA_METAL" in line:
                tail.append({"event": "malformed"})
            continue
        try:
            payload = _parse_json_strict(match[1], "diagnostic")
        except (ValueError, RecursionError):
            tail.append({"event": "malformed"})
            continue
        name = payload.get("event")
        if name not in ("application", "input", "receipt", "state", "interrupted", "present", "release"):
            tail.append({"event": "unknown"})
            continue
        summary = {"event": name}
        for key in ("status", "frame"):
            value = payload.get(key)
            if _is_int(value) and 0 <= value <= 0x7fffffff:
                summary[key] = value
        tail.append(summary)
    return list(tail)


def _console_until_release(
    cmd: list[str], timeout: float, *, diagnostic: dict | None = None
) -> subprocess.CompletedProcess[str]:
    """Keep the console attached through the operator's scenario and the app's release.

    UIKit need not exit after disconnecting its scene. Only stop the local
    console once the host has reported release. A timeout is never a pass.
    """
    deadline = time.monotonic() + timeout
    with tempfile.TemporaryDirectory(prefix="nova-console-") as tmp:
        log = Path(tmp) / "console.log"
        with log.open("xb") as writer, log.open("rb") as reader, subprocess.Popen(
                cmd, stdin=subprocess.DEVNULL, stdout=writer, stderr=subprocess.STDOUT) as proc:
            pending = b""
            released = False
            try:
                while time.monotonic() < deadline:
                    finished = proc.poll() is not None
                    chunk = reader.read(65536)
                    if chunk:
                        *lines, pending = (pending + chunk).split(b"\n")
                        for line in lines:
                            match = _NOVA_IOS_RE.search(line.decode("utf-8", errors="replace").strip())
                            if match and _parse_json_strict(match[1], "live console").get("event") == "release":
                                released = True
                        if released:
                            break
                    elif finished:
                        break
                    else:
                        time.sleep(0.1)
                else:
                    if diagnostic is not None:
                        diagnostic["timedOut"] = True
                    raise IosDeviceRunError(f"console timed out after {timeout:g}s without a release record")
            finally:
                returncode = proc.poll()
                if returncode is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                if diagnostic is not None:
                    # A timeout or malformed record leaves no CompletedProcess.
                    # Summarize before TemporaryDirectory removes the private capture.
                    reader.seek(0)
                    diagnostic["events"] = _diagnostic_tail(reader.read().decode("utf-8", "replace"))
        output = log.read_bytes().decode("utf-8")
        return subprocess.CompletedProcess(cmd, returncode or 0, output, "")


def _default_subprocess_runner(
    cmd: list[str], *, timeout: float | None = None
) -> subprocess.CompletedProcess[str]:
    if "--console" in cmd:
        return _console_until_release(cmd, timeout if timeout is not None else 900)
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        check=False,
    )


def _observe_commands(runner: Callable | None, diagnostics: list[dict]) -> Callable:
    """Trace only installation, the two launches and cleanup. Omit all inventories and command arguments."""
    execute = runner or _default_subprocess_runner

    def observe(cmd: list[str], *, timeout: float) -> subprocess.CompletedProcess[str]:
        if "--console" in cmd:
            phase = "launch"
        elif len(cmd) > 3 and cmd[1:3] == ["devicectl", "device"] and cmd[3] in ("install", "uninstall"):
            phase = cmd[3]
        else:
            return execute(cmd, timeout=timeout)
        record = {"phase": phase}
        diagnostics.append(record)
        try:
            if phase == "launch" and runner is None:
                proc = _console_until_release(cmd, timeout, diagnostic=record)
            else:
                proc = execute(cmd, timeout=timeout)
                if phase == "launch":
                    record["events"] = _diagnostic_tail(proc.stdout or "")
        except subprocess.TimeoutExpired:
            record["timedOut"] = True
            raise
        record["returncode"] = proc.returncode
        return proc

    return observe


class DevicectlClient:
    """Explicit-UDID `xcrun devicectl` wrapper with command history and mockable runner."""

    def __init__(
        self,
        xcrun_path: Path | str,
        udid: str,
        *,
        runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
        timeout_sec: float = 60.0,
    ) -> None:
        self.xcrun_path = str(xcrun_path)
        self.udid = validate_udid(udid)
        self._runner = runner or _default_subprocess_runner
        self.timeout_sec = timeout_sec
        self.history: list[dict] = []

    def run_xcrun(
        self, *args: str, check: bool = True, timeout: float | None = None
    ) -> subprocess.CompletedProcess[str]:
        cmd = [self.xcrun_path, *args]
        proc = self._runner(cmd, timeout=self.timeout_sec if timeout is None else timeout)
        self.history.append({"args": list(args), "returncode": proc.returncode})
        if check and proc.returncode != 0:
            detail = (proc.stderr or proc.stdout or "").strip()
            raise IosDeviceRunError(f"xcrun {' '.join(args)} failed ({proc.returncode}): {detail}")
        return proc

    def devicectl(
        self, *args: str, check: bool = True, timeout: float | None = None
    ) -> subprocess.CompletedProcess[str]:
        return self.run_xcrun("devicectl", *args, check=check, timeout=timeout)

    def list_devices_json(self) -> dict:
        with tempfile.TemporaryDirectory() as tmp:
            json_path = Path(tmp) / "devices.json"
            proc = self.devicectl("list", "devices", "--json-output", str(json_path))
            if json_path.is_file():
                raw = json_path.read_text(encoding="utf-8")
            else:
                raw = proc.stdout or ""
            _require(bool(raw.strip()), "xcrun devicectl list devices produced empty JSON output")
            return _parse_json_strict(raw, "devicectl list devices")

    def has_app(self, bundle: str) -> bool:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "apps.json"
            self.devicectl("device", "info", "apps", "--device", self.udid,
                           "--bundle-id", bundle, "--json-output", str(path))
            _require(path.is_file(), "missing app inventory from devicectl")
            data = _parse_json_strict(path.read_text("utf-8"), "devicectl app inventory")
        result = data.get("result")
        apps = result.get("apps") if isinstance(result, dict) else None
        _require(isinstance(apps, list) and all(isinstance(item, dict)
                 and item.get("bundleIdentifier") == bundle for item in apps),
                 "malformed or unfiltered app inventory from devicectl")
        return bool(apps)

    def probe_xcode(self) -> tuple[int, int, int]:
        proc = self.run_xcrun("xcodebuild", "-version")
        return parse_xcode_version_output(proc.stdout or "")


def validate_physical_ios_device_record(device: dict, expected_udid: str) -> dict:
    """Validate one devicectl device entry against ADR-0031 physical arm64 Apple3+ rules."""
    validate_udid(expected_udid)
    _require(isinstance(device, dict), "device record must be a JSON object")
    hw = device.get("hardwareProperties") or {}
    dp = device.get("deviceProperties") or {}
    conn = device.get("connectionProperties") or {}
    _require(isinstance(hw, dict) and isinstance(dp, dict) and isinstance(conn, dict),
             "devicectl device record missing hardwareProperties/deviceProperties/connectionProperties")

    udid = hw.get("udid") or device.get("identifier") or ""
    _require(_is_str(udid) and udid == expected_udid,
             f"device UDID mismatch: expected {expected_udid!r}, got {udid!r}")

    # Reject Simulators unconditionally (ADR-0031 / LBPORT-03 / LBSHIP-02).
    reality = hw.get("reality")
    _require(_is_str(reality) and reality.casefold() == "physical",
             f"device {udid} reality={reality!r} rejected (only physical hardware allowed)")
    if "isSimulator" in hw:
        _require(_is_bool(hw["isSimulator"]) and hw["isSimulator"] is False,
                 f"device {udid} reported isSimulator={hw['isSimulator']!r} (simulator rejected)")
    device_type = str(hw.get("deviceType") or "")
    platform_name = str(hw.get("platform") or "")
    product_type = hw.get("productType")
    _require(_is_str(product_type) and _PRODUCT_TYPE_RE.fullmatch(product_type) is not None,
             f"device {udid} missing or unsupported hardwareProperties.productType")
    marketing_name = str(hw.get("marketingName") or dp.get("name") or "")
    for field_name, text_val in (
        ("deviceType", device_type),
        ("platform", platform_name),
        ("productType", product_type),
        ("marketingName", marketing_name),
        ("name", str(dp.get("name") or "")),
    ):
        low = text_val.casefold()
        for tok in _SIMULATOR_TOKENS:
            _require(tok not in low, f"device {udid} rejected as simulator ({field_name}={text_val!r})")

    _require(platform_name in ("iOS", "iPadOS"),
             f"device {udid} platform must be 'iOS' or 'iPadOS', got {platform_name!r}")

    # Pairing & availability check.
    pairing_state = conn.get("pairingState")
    _require(_is_str(pairing_state) and pairing_state.casefold() == "paired",
             f"device {udid} is not paired (pairingState={pairing_state!r})")

    # Architecture check: arm64 only.
    cpu = hw.get("cpuType") or {}
    cpu_name = cpu.get("name") if isinstance(cpu, dict) else (cpu if _is_str(cpu) else "")
    _require(_is_str(cpu_name) and cpu_name.casefold() in ("arm64", "arm64e"),
             f"device {udid} CPU architecture must be arm64, got {cpu_name!r}")

    # OS deployment floor check (ADR-0031: >= 15.0).
    os_ver_str = dp.get("osVersionNumber")
    os_ver = parse_version_tuple(os_ver_str, f"device {udid} osVersionNumber")
    _require(os_ver >= IOS_MIN_VERSION,
             f"device {udid} OS version {os_ver_str!r} is below ADR-0031 minimum 15.0")
    os_build = dp.get("osBuildUpdate")
    _require(_is_str(os_build) and bool(os_build.strip()), f"device {udid} missing osBuildUpdate")

    # Hardware GPU family / Apple2 / iPad mini 4 rejection (ADR-0031).
    _require(
        product_type not in _UNSUPPORTED_PRODUCT_TYPES,
        f"device {udid} ({product_type} / {marketing_name!r}) lacks Metal Apple3 support "
        "(ADR-0031 explicitly rejects Apple1/Apple2 devices such as iPad mini 4)",
    )
    mkt_low = marketing_name.casefold()
    for bad_tok in _UNSUPPORTED_MARKETING_TOKENS:
        _require(
            bad_tok not in mkt_low,
            f"device {udid} ({marketing_name!r}) rejected as pre-Apple3 hardware per ADR-0031",
        )
    _require(
        _IPHONE6_NON_S_RE.search(marketing_name) is None,
        f"device {udid} ({marketing_name!r}) rejected as A8/Apple2 hardware per ADR-0031",
    )

    gpu_family_raw = hw.get("appleGpuFamily", hw.get("gpuFamily"))
    gpu_family: int | None = None
    if gpu_family_raw is not None:
        gpu_family = parse_apple_gpu_family(gpu_family_raw, f"device {udid} gpuFamily")
        _require(
            gpu_family >= METAL_MIN_APPLE_FAMILY,
            f"device {udid} GPU family Apple{gpu_family} is below ADR-0031 minimum Apple3",
        )

    debug_mode = (
        "devicectl_direct" if os_ver >= IOS_DIRECT_DEBUG_MIN_VERSION else "signed_distribution_log_verify"
    )
    return {
        "udid": udid,
        "identifier": str(device.get("identifier") or udid),
        "name": str(dp.get("name") or marketing_name),
        "marketingName": marketing_name,
        "productType": product_type,
        "platform": platform_name,
        "osVersion": str(os_ver_str),
        "osVersionTuple": list(os_ver),
        "osBuild": os_build,
        "cpuArchitecture": cpu_name,
        "gpuFamily": f"Apple{gpu_family}" if gpu_family is not None else "unknown_until_metal_log",
        "pairingState": pairing_state,
        "debugMode": debug_mode,
        "directDevicectlSupported": os_ver >= IOS_DIRECT_DEBUG_MIN_VERSION,
    }


def _probe_device(client: DevicectlClient) -> tuple[dict, dict]:
    """Return the validated summary and just the selected devicectl record."""
    payload = client.list_devices_json()
    result = payload.get("result")
    _require(isinstance(result, dict), "devicectl JSON missing 'result' object")
    devices = result.get("devices")
    _require(isinstance(devices, list), "devicectl JSON missing 'result.devices' list")

    matched: list[dict] = []
    for entry in devices:
        if not isinstance(entry, dict):
            continue
        hw = entry.get("hardwareProperties")
        hw_udid = hw.get("udid") if isinstance(hw, dict) else None
        if hw_udid == client.udid or entry.get("identifier") == client.udid:
            matched.append(entry)

    _require(len(matched) == 1,
             f"expected exactly 1 physical device matching UDID {client.udid!r}, found {len(matched)}")
    return validate_physical_ios_device_record(matched[0], client.udid), matched[0]


def probe_physical_ios_device(client: DevicectlClient) -> dict:
    """Locate and validate the explicit physical UDID via `xcrun devicectl list devices`."""
    return _probe_device(client)[0]


def parse_ios_logs(raw_logs: str) -> dict:
    """Extract structured NOVA_IOS and NOVA_METAL JSON records from device logs."""
    ios_events: list[dict] = []
    metal_events: list[dict] = []
    timeline: list[dict] = []
    errors: list[str] = []

    for line_no, raw_line in enumerate(raw_logs.splitlines(), start=1):
        line = raw_line.strip()
        if not line:
            continue
        m_ios = _NOVA_IOS_RE.search(line)
        if m_ios:
            payload = _parse_json_strict(m_ios.group(1), f"NOVA_IOS line {line_no}")
            rec = {"seq": len(timeline), "line": line_no, "stream": "NOVA_IOS", "data": payload}
            ios_events.append(payload)
            timeline.append(rec)
            if payload.get("event") == "staticPolicyViolation":
                errors.append(f"line {line_no}: staticPolicyViolation ({payload.get('reason')!r})")
            continue
        m_mtl = _NOVA_METAL_RE.search(line)
        if m_mtl:
            payload = _parse_json_strict(m_mtl.group(1), f"NOVA_METAL line {line_no}")
            rec = {"seq": len(timeline), "line": line_no, "stream": "NOVA_METAL", "data": payload}
            metal_events.append(payload)
            timeline.append(rec)
            continue
        for pat in _FATAL_PATTERNS:
            if pat in line:
                errors.append(f"line {line_no}: {line}")
                break

    return {
        "iosEvents": ios_events,
        "metalEvents": metal_events,
        "timeline": timeline,
        "errors": errors,
    }


def _verify_metal_records(metal_events: list[dict], expected_launches: int) -> dict:
    _require(
        len(metal_events) >= expected_launches,
        f"expected at least {expected_launches} NOVA_METAL capability records, got {len(metal_events)}",
    )
    families: set[int] = set()
    msl_versions: set[tuple[int, int, int]] = set()
    device_names: set[str] = set()
    os_versions: set[tuple[int, int, int]] = set()
    first_summary: dict | None = None

    for idx, evt in enumerate(metal_events):
        ready = evt.get("ready")
        _require(_is_bool(ready), f"NOVA_METAL[{idx}].ready must be boolean")
        _require(
            ready is True,
            f"NOVA_METAL[{idx}] reported ready=false (reason={evt.get('reason')!r}); Metal admission failed",
        )

        if "backend" in evt:
            backend = evt["backend"]
            _require(_is_str(backend), f"NOVA_METAL[{idx}].backend must be string")
            low_b = backend.casefold()
            _require(low_b not in _FORBIDDEN_BACKENDS,
                     f"NOVA_METAL[{idx}] forbidden non-Metal backend fallback: {backend!r}")
            _require(low_b == "metal", f"NOVA_METAL[{idx}] expected backend='metal', got {backend!r}")

        if "simulator" in evt:
            _require(_is_bool(evt["simulator"]) and evt["simulator"] is False,
                     f"NOVA_METAL[{idx}] simulator execution rejected")

        family = parse_apple_gpu_family(evt.get("gpuFamily"), f"NOVA_METAL[{idx}].gpuFamily")
        _require(
            family >= METAL_MIN_APPLE_FAMILY,
            f"NOVA_METAL[{idx}] GPU family Apple{family} rejected (ADR-0031 requires >= Apple3)",
        )

        msl_raw = evt.get("mslVersion")
        msl_ver = parse_version_tuple(msl_raw, f"NOVA_METAL[{idx}].mslVersion")
        _require(
            msl_ver >= MSL_MIN_VERSION,
            f"NOVA_METAL[{idx}] MSL version {msl_raw!r} is below ADR-0031 minimum 2.4",
        )

        os_raw = evt.get("osVersion")
        os_ver = parse_version_tuple(os_raw, f"NOVA_METAL[{idx}].osVersion")
        _require(
            os_ver >= IOS_MIN_VERSION,
            f"NOVA_METAL[{idx}] osVersion {os_raw!r} is below ADR-0031 minimum 15.0",
        )

        device_name = evt.get("deviceName")
        _require(_is_str(device_name) and bool(device_name.strip()),
                 f"NOVA_METAL[{idx}].deviceName must be a non-empty GPU/device string")
        dlow = device_name.casefold()
        for tok in (*_SIMULATOR_TOKENS, *_UNSUPPORTED_MARKETING_TOKENS, "apple a8", "apple a7", "software", "moltenvk"):
            _require(tok not in dlow, f"NOVA_METAL[{idx}] unsupported/simulator GPU rejected: {device_name!r}")

        if "nvshVersion" in evt:
            _require(
                _is_int(evt["nvshVersion"]) and evt["nvshVersion"] == NVSH_EXPECTED_VERSION,
                f"NOVA_METAL[{idx}] expected nvshVersion={NVSH_EXPECTED_VERSION}, got {evt['nvshVersion']!r}",
            )
        if "readbackSupported" in evt:
            _require(evt["readbackSupported"] is True,
                     f"NOVA_METAL[{idx}].readbackSupported disagrees with the required pixel evidence")

        families.add(family)
        msl_versions.add(msl_ver)
        device_names.add(device_name)
        os_versions.add(os_ver)
        if first_summary is None:
            first_summary = {
                "ready": True,
                "backend": "metal",
                "gpuFamily": f"Apple{family}",
                "gpuFamilyNumber": family,
                "mslVersion": str(msl_raw),
                "osVersion": str(os_raw),
                "deviceName": device_name,
                "nvshVersion": evt.get("nvshVersion"),
                "readbackSupported": evt.get("readbackSupported"),
                "fallbackDetected": False,
                "recordCount": len(metal_events),
            }

    _require(
        len(families) == 1 and len(msl_versions) == 1 and len(device_names) == 1 and len(os_versions) == 1,
        "inconsistent NOVA_METAL device/capability parameters across launches",
    )
    assert first_summary is not None
    return first_summary


def _split_launch_sessions(ios_events: list[dict]) -> list[list[dict]]:
    sessions: list[list[dict]] = []
    current: list[dict] | None = None
    for evt in ios_events:
        name = evt.get("event")
        _require(_is_str(name) and bool(name), f"NOVA_IOS event missing event name: {evt!r}")
        if name == "application":
            if current is not None:
                sessions.append(current)
            current = [evt]
        else:
            _require(current is not None, f"NOVA_IOS {name!r} observed before application event")
            current.append(evt)
    if current is not None:
        sessions.append(current)
    return sessions


def _verify_first_resume_touch(events: list[dict]) -> dict:
    """Bind the first foreground tap to its own Game receipts and settled pixels.

    Called after per-event validation, including the pinned revision/outfit/color
    checks. NovaIosTick drains receipts before Present. Capture toggles desired
    immediately, but publication and uncapture may occur on different frames.
    """
    def check(condition: bool, detail: str) -> None:
        _require(condition, f"first touch after background/resume: {detail}")

    previous_present = None
    generation = None
    resumed = False
    last_frame = 0
    last_serial = 0
    inputs: list[dict] = []
    receipts = 0
    next_readback = None
    target = None
    switched = False
    detached = None
    replacement = None
    for index, evt in enumerate(events[1:], start=1):
        name = evt["event"]
        frame = evt["frame"]
        if generation is None:
            if name == "present":
                previous_present = evt
            elif name in ("input", "receipt"):
                last_serial = max(last_serial, evt["serial"])
            elif (name == "state" and previous_present is not None and evt["suspended"]
                  and not (evt["active"] or evt["interrupted"] or evt["lost"])
                  and not (evt["flags"] & (FLAG_VISIBLE | FLAG_FOCUS | FLAG_INTERRUPTED | FLAG_LOST))):
                # Resigning focus alone (e.g. opening Control Center) isn't backgrounding.
                generation = evt.get("generation")
                prior = previous_present.get("generation")
                check(_is_int(prior) and _is_int(generation) and generation > prior > 0,
                      "background did not retire the previous input generation")
                check(not evt["focused"] and evt["captured"] == evt["pressed"] == 0,
                      "background retained focus or input")
                check(frame >= previous_present["frame"], "stale background frame")
                last_frame = frame
            continue

        check(frame >= last_frame, "non-monotonic frame")
        last_frame = frame
        if name == "state":
            check(_is_int(evt.get("generation")) and evt["generation"] == generation,
                  "input generation changed during recovery")
            if not resumed and evt["suspended"] and not evt["active"]:
                check(not (evt["focused"] or evt["interrupted"] or evt["captured"] or evt["pressed"]),
                      "interrupted or dirty background state")
                if evt["lost"] or evt["flags"] & FLAG_LOST:
                    check(detached is None and evt["lost"]
                          and evt["flags"] == FLAG_VISIBLE | FLAG_SIZED | FLAG_LOST | FLAG_CANCEL,
                          "unexpected Metal layer replacement")
                    detached = (evt["device"], evt["targetGeneration"])
                    check(detached == (previous_present["device"], previous_present["targetGeneration"]),
                          "wrong detached Metal surface")
                elif detached is not None:
                    check(False, "replacement was not followed by an active surface")
                continue  # WillEnterForeground may precede DidBecomeActive.
            check(evt["active"] and evt["focused"] and not (evt["suspended"] or evt["lost"] or evt["interrupted"])
                  and (evt["flags"] & FLAG_ACTIVE) == FLAG_ACTIVE and not (evt["flags"] & (FLAG_LOST | FLAG_INTERRUPTED)),
                  "foreground did not remain active and focused")
            if not resumed:
                check(evt["captured"] == evt["pressed"] == 0, "foreground retained stale input")
                check(detached is not None, "first resume did not replace the background Metal layer")
                replacement = (evt["device"], evt["targetGeneration"])
                check(all(new > old for new, old in zip(replacement, detached)),
                      "Metal device and target must both advance on replacement")
            elif inputs:
                check(not (evt["flags"] & FLAG_CANCEL), "first tap cancelled")
            if replacement is not None:
                check(replacement == (evt["device"], evt["targetGeneration"]),
                      "Metal surface changed again during first tap")
            resumed = True
        elif name in ("input", "present"):
            check(resumed, "input or present before foreground")
            check(_is_int(evt.get("generation")) and evt["generation"] == generation,
                  f"stale {name} generation")
            if name == "present" and replacement is not None:
                check((evt["device"], evt["targetGeneration"]) == replacement,
                      "first tap on a different Metal surface")
            if name == "input":
                check(len(inputs) < 2 and evt["kind"] == (KIND_CAPTURE if not inputs else KIND_UNCAPTURE),
                      "expected first capture then uncapture without a retry")
                check(next_readback is None or next_readback == frame + 1, "missing capture present")
                next_readback = frame + 1
                check(evt["serial"] == last_serial + 1, "missing or replayed input serial")
                last_serial = evt["serial"]
                if not inputs:
                    outfit = previous_present["outfit"]
                    check(_is_int(previous_present.get("desired")) and previous_present["desired"] == outfit,
                          "previous outfit change still pending")
                    target = 1 - outfit
                inputs.append(evt)
            elif not inputs:
                previous_present = evt
            else:
                check(receipts == len(inputs), "missing Game receipt before present")
                check(next_readback is None or frame == next_readback, "missing input present")
                next_readback = None
                check(_is_int(evt.get("desired")) and evt["desired"] == target, "capture did not toggle desired")
                check(_is_int(evt.get("captured")) and evt["captured"] == (2 if len(inputs) == 1 else 0)
                      and _is_int(evt.get("pressed")) and evt["pressed"] == 0, "incorrect held input after tap")
                check(not switched or evt["outfit"] == target, "switched outfit reverted")
                switched = evt["outfit"] == target
                if len(inputs) == 2 and switched:
                    check(not any(later["event"] in ("input", "receipt") and later["serial"] <= last_serial
                                  for later in events[index + 1:]), "replayed input or receipt after tap")
                    return {
                        "generation": generation,
                        "captureSerial": inputs[0]["serial"],
                        "uncaptureSerial": inputs[1]["serial"],
                        "settledFrame": frame,
                        "revision": evt["revision"],
                    }
        elif name == "receipt":
            check(receipts < len(inputs) and evt["serial"] == inputs[receipts]["serial"],
                  "unexpected receipt serial or order")
            check(evt["result"] == INPUT_RESULT_GAME and evt["deliveredFrame"] == frame == inputs[receipts]["frame"] + 1,
                  "first tap not delivered to Game on the next frame")
            receipts += 1
        else:
            break
    raise IosDeviceRunError("first touch after background/resume: no complete tap and settled p/q switch")


def verify_device_logs(
    parsed: dict,
    pin_info: dict,
    *,
    device_info: dict | None = None,
) -> dict:
    """Verify structured NOVA_IOS and NOVA_METAL logs against pinned receipt."""
    _require(not parsed["errors"], f"fatal iOS/host errors in device logs: {parsed['errors'][:3]}")

    receipt = pin_info["receipt"]
    expected_managed = receipt["language"] == "managed"
    expected_dev = receipt["profile"] == "development"
    expected_abi = 1 if expected_dev else 3
    p_rev = pin_info["pRevision"]
    q_rev = pin_info["qRevision"]
    content_build_id = pin_info["contentBuildId"]

    ios_events = parsed["iosEvents"]
    metal_events = parsed["metalEvents"]
    _require(len(ios_events) >= 6, f"insufficient NOVA_IOS events ({len(ios_events)})")

    # Strict Metal-only isolation across ALL NOVA_IOS events.
    for idx, evt in enumerate(ios_events):
        if "backend" in evt:
            got_backend = evt["backend"]
            _require(_is_str(got_backend), f"NOVA_IOS[{idx}].backend must be string")
            if got_backend.casefold() in _FORBIDDEN_BACKENDS:
                raise IosDeviceRunError(
                    f"NOVA_IOS[{idx}] reported forbidden non-Metal backend {got_backend!r} (ADR-0031 violation)"
                )
            _require(
                got_backend == "metal",
                f"NOVA_IOS[{idx}] backend mismatch: expected 'metal', got {got_backend!r}",
            )

    sessions = _split_launch_sessions(ios_events)
    _require(len(sessions) >= 2,
             f"relaunch verification requires at least 2 application launches, got {len(sessions)}")

    metal_summary = _verify_metal_records(metal_events, len(sessions))
    if device_info is not None:
        dev_os = parse_version_tuple(device_info["osVersion"], "device.osVersion")
        log_os = parse_version_tuple(metal_summary["osVersion"], "NOVA_METAL.osVersion")
        _require(dev_os == log_os, "device and Metal OS version disagree")
        _require(device_info.get("gpuFamily") in ("unknown_until_metal_log", metal_summary["gpuFamily"]),
                 "device and Metal GPU family disagree")

    observed_content_build = content_build_id
    launch_summaries: list[dict] = []

    touch_ok = False
    cancel_ok = False
    rotate_ok = False
    interruption_ok = False
    pause_resume_ok = False
    surface_recovery_ok = False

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
        _require(_is_int(app_evt.get("generation")) and app_evt["generation"] > 0,
                 f"launch {launch_idx + 1}: invalid runtime generation")

        release_evt = None
        last_frame = 0
        latest_event_frame = 0
        present_count = 0
        colors_seen: set[str] = set()
        revisions_seen: set[str] = set()
        capture_serials: set[int] = set()
        uncapture_serials: set[int] = set()
        game_receipt_serials: set[int] = set()

        initial_aspect: bool | None = None
        initial_target_gen: int | None = None
        rotated_dims: tuple[int, int] | None = None
        rotated_state_seen = False
        rotated_present_seen = False

        paused_seen = False
        resumed_state_seen = False
        resumed_present_seen = False

        interrupted_state_seen = False
        interruption_recovered_state = False
        interruption_recovered_present = False

        lost_seen = False
        lost_prev_device = 0
        lost_prev_tgen = 0
        last_surface = None
        recovery_surface = None
        recovery_state_seen = False
        recovery_present_seen = False

        pending_capture = False
        touch_extent = None
        cancel_state_seen = False
        touch_switched_color = False
        first_color: str | None = None

        for evt in events[1:]:
            name = evt["event"]
            _require(release_evt is None, f"launch {launch_idx + 1}: event {name!r} emitted after release")
            frame = evt.get("frame")
            _require(_is_int(frame) and frame >= 0, f"launch {launch_idx + 1}: invalid frame in {name}")
            latest_event_frame = max(latest_event_frame, frame)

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
                _require(all(_is_int(v) and -(1 << 31) <= v < (1 << 31) for v in (x, y)),
                         f"launch {launch_idx + 1}: invalid input coords ({x!r}, {y!r})")
                if kind == KIND_CAPTURE or not pending_capture:
                    _require(touch_extent and 0 <= x < touch_extent[0] and 0 <= y < touch_extent[1],
                             f"launch {launch_idx + 1}: uncaptured input outside active drawable")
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
                         f"launch {launch_idx + 1}: invalid InputResult={result!r}")
                _require(_is_int(delivered) and delivered >= 0,
                         f"launch {launch_idx + 1}: invalid deliveredFrame={delivered!r}")
                if result == INPUT_RESULT_GAME:
                    _require(delivered >= 1,
                             f"launch {launch_idx + 1}: Game input receipt requires deliveredFrame >= 1")
                    game_receipt_serials.add(serial)
                elif result == INPUT_RESULT_UI:
                    _require(delivered >= 1,
                             f"launch {launch_idx + 1}: Ui input receipt requires deliveredFrame >= 1")

            elif name == "state":
                flags = evt.get("flags")
                active = evt.get("active")
                suspended = evt.get("suspended")
                focused = evt.get("focused")
                lost = evt.get("lost")
                interrupted = evt.get("interrupted")
                pressed = evt.get("pressed")
                captured = evt.get("captured")
                w, h = evt.get("width"), evt.get("height")
                device = evt.get("device")
                tgen = evt.get("targetGeneration")
                _require(_is_int(flags) and (flags & ~FLAG_ALL) == 0,
                         f"launch {launch_idx + 1}: invalid state flags={flags!r}")
                _require(
                    all(_is_bool(v) for v in (active, suspended, focused, lost, interrupted)),
                    f"launch {launch_idx + 1}: state missing required boolean fields",
                )
                _require(
                    all(_is_int(v) for v in (pressed, captured, device, tgen)),
                    f"launch {launch_idx + 1}: state missing required integer counters",
                )
                _require(device > 0 and tgen > 0 and pressed >= 0 and captured >= 0,
                         f"launch {launch_idx + 1}: invalid state counters")
                _require(_is_int(w) and _is_int(h) and w > 0 and h > 0,
                         f"launch {launch_idx + 1}: invalid state dimensions ({w!r}x{h!r})")
                touch_extent = (w, h) if active and not (suspended or interrupted or lost) else None
                if "vendor" in evt:
                    _parse_hex_u32(evt["vendor"], f"launch {launch_idx + 1}: state.vendor")
                if "adapter" in evt:
                    _parse_hex_u32(evt["adapter"], f"launch {launch_idx + 1}: state.adapter")

                if initial_aspect is None:
                    initial_aspect = w > h
                    initial_target_gen = tgen

                if (flags & FLAG_CANCEL) != 0:
                    _require(
                        captured == 0 and pressed == 0,
                        f"launch {launch_idx + 1}: leaked captured={captured}/pressed={pressed} on FLAG_CANCEL",
                    )
                    if pending_capture and not interrupted and not lost:
                        cancel_state_seen = True
                    pending_capture = False
                elif suspended or interrupted or lost:
                    pending_capture = False

                _require(bool(flags & FLAG_INTERRUPTED) == interrupted,
                         f"launch {launch_idx + 1}: interruption flag disagrees with state")
                if interrupted:
                    _require(
                        not active and suspended and not focused and not (flags & FLAG_FOCUS)
                        and captured == 0 and pressed == 0,
                        f"launch {launch_idx + 1}: interrupted state must suspend and clear held input",
                    )
                    interrupted_state_seen = True
                elif interrupted_state_seen and active and not suspended and not interrupted:
                    interruption_recovered_state = True

                if (flags & FLAG_LOST) != 0 or lost:
                    _require(not active and suspended and not focused and lost and not captured and not pressed,
                             f"launch {launch_idx + 1}: lost surface must suspend and clear input")
                    _require(last_surface == (device, tgen),
                             f"launch {launch_idx + 1}: loss of unknown surface")
                    lost_seen = True
                    lost_prev_device, lost_prev_tgen = device, tgen
                    recovery_surface = None
                    recovery_state_seen = recovery_present_seen = False
                elif lost_seen and not recovery_state_seen and active and not suspended:
                    _require(device > lost_prev_device and tgen > lost_prev_tgen,
                             f"launch {launch_idx + 1}: stale device or target after Metal surface loss")
                    recovery_surface = (device, tgen)
                    recovery_state_seen = True
                last_surface = (device, tgen)

                if (w > h) != initial_aspect and initial_target_gen is not None and tgen > initial_target_gen:
                    rotated_state_seen = True
                    rotated_dims = (w, h)

                if present_count >= 1 and not active and suspended and not interrupted and not lost:
                    paused_seen = True
                elif paused_seen and active and not suspended and not interrupted and not lost:
                    resumed_state_seen = True

            elif name == "interrupted":
                device = evt.get("device")
                consumed = evt.get("consumed")
                submitted = evt.get("submitted")
                status = evt.get("status")
                _require(_is_int(device) and device >= 1,
                         f"launch {launch_idx + 1}: interrupted event invalid device={device!r}")
                _require(_is_bool(consumed) and _is_bool(submitted),
                         f"launch {launch_idx + 1}: interrupted event missing booleans")
                _require(_is_int(status), f"launch {launch_idx + 1}: interrupted event invalid status={status!r}")
                _require(last_surface and device == last_surface[0],
                         f"launch {launch_idx + 1}: interrupted an unknown Metal device")
                lost_seen = True
                lost_prev_device, lost_prev_tgen = last_surface
                recovery_surface = None
                recovery_state_seen = recovery_present_seen = False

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
                if interruption_recovered_state:
                    interruption_recovered_present = True
                if resumed_state_seen:
                    resumed_present_seen = True
                if lost_seen and not recovery_present_seen:
                    _require(recovery_surface == (device, tgen),
                             f"launch {launch_idx + 1}: present does not match recovered Metal surface")
                    recovery_present_seen = True
                last_surface = (device, tgen)

            elif name == "release":
                _require(frame == latest_event_frame and _is_int(evt.get("gameFrames"))
                         and evt["gameFrames"] == frame,
                         f"launch {launch_idx + 1}: release frame disagrees with observed frames or gameFrames")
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
                raise IosDeviceRunError(f"launch {launch_idx + 1}: unknown NOVA_IOS event {name!r}")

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
            interruption_ok = interrupted_state_seen and interruption_recovered_state and interruption_recovered_present
            pause_resume_ok = paused_seen and resumed_state_seen and resumed_present_seen
            surface_recovery_ok = lost_seen and recovery_state_seen and recovery_present_seen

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
    _require(interruption_ok, "system interruption (FLAG_INTERRUPTED -> recovery -> present) not verified")
    _require(pause_resume_ok, "background/resume cycle (suspended -> active -> present) not verified")
    _require(surface_recovery_ok, "Metal surface/device recovery (FLAG_LOST -> advanced generation/device -> present) not verified")
    launch_summaries[0]["firstResumeTouch"] = _verify_first_resume_touch(sessions[0])

    # A duplicate capability line in one launch cannot cover a missing
    # record in a later launch. Older captures log it before application.
    metal_seen = False
    for entry in parsed["timeline"]:
        if entry["stream"] == "NOVA_METAL":
            metal_seen = True
        elif entry["data"]["event"] == "present":
            _require(metal_seen, "missing NOVA_METAL before first present in launch")
        elif entry["data"]["event"] == "release":
            metal_seen = False

    return {
        "metal": metal_summary,
        "launches": launch_summaries,
        "scenarios": {
            "touch": touch_ok,
            "touchCancel": cancel_ok,
            "rotate": rotate_ok,
            "interruption": interruption_ok,
            "pauseResume": pause_resume_ok,
            "firstResumeTouch": True,
            "surfaceRecovery": surface_recovery_ok,
            "relaunch": len(sessions) >= 2,
            "cleanRelease": all(item["cleanRelease"] for item in launch_summaries),
        },
    }


@contextmanager
def _install_bundle(pinned: dict):
    """Give devicectl a .app even when the distribution entry is a signed IPA."""
    entry = pinned["entryPath"]
    _check_plain(entry)
    if entry.is_dir():
        # The inventory probe may have taken time. Verify the whole tree
        # immediately before handing its path to the installer.
        pin_package(pinned["packageDir"], pinned["receiptPin"])
        yield entry
        return

    data = entry.read_bytes()
    _require(hashlib.sha256(data).hexdigest() == pinned["packageSha256"],
             "IPA changed after offline verification")
    # Only materialize the bytes checked by verify_ipa, including the signature
    # and provisioning profile. Never pass archive paths to extractall().
    name = pinned["offlineVerify"]["package"]["appBundle"]
    prefix = f"Payload/{name}/"
    with tempfile.TemporaryDirectory(prefix="nova-ios-install-") as tmp:
        app = Path(tmp) / name
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            for member in archive.infolist():
                if member.is_dir():
                    continue
                _require(member.filename.startswith(prefix), "unexpected file outside verified .app")
                relative = member.filename[len(prefix):]
                target = app / relative
                _require(target.is_relative_to(app) and ".." not in target.parts, "unsafe .app file")
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open("xb") as stream:
                    stream.write(archive.read(member))
                target.chmod(0o755 if relative == pinned["executable"] else 0o644)
        yield app


def _resolve_xcrun(xcrun_arg: Path | None) -> Path:
    if xcrun_arg is not None:
        _check_plain(xcrun_arg)
        return xcrun_arg.resolve()
    found = shutil.which("xcrun")
    if found:
        return Path(found).resolve()
    raise IosHostRequirementError(
        f"{MAC_HANDOFF_TAG}: xcrun executable not found; install Xcode 27+ command-line tools on Apple Silicon macOS."
    )


def _sleep(seconds: float) -> None:
    if seconds > 0:
        time.sleep(seconds)


def run_device(
    *,
    package_dir: Path,
    pin: str,
    udid: str,
    xcrun_path: Path | str | None = None,
    device_out: Path | None = None,
    diagnostics: list[dict] | None = None,
    step_delay_sec: float = 1.5,
    console_timeout_sec: float = 900.0,
    runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
    sleep_fn: Callable[[float], None] | None = None,
    sys_platform: str | None = None,
    machine: str | None = None,
) -> tuple[dict, str]:
    """Execute full pinned LBSHIP-02 physical iOS device run via `xcrun devicectl`."""
    # 1. Fail closed immediately on non-macOS / non-Apple-Silicon hosts.
    host_info = require_macos_host(sys_platform=sys_platform, machine=machine)
    _require(math.isfinite(step_delay_sec) and step_delay_sec >= 0, "invalid launch delay")
    _require(math.isfinite(console_timeout_sec) and console_timeout_sec > 0, "invalid console timeout")

    # 2. Pin receipt.json and NovaGame.ipa/.app FIRST before touching devicectl.
    pin_info = pin_package(package_dir, pin)
    if device_out is not None:
        _reject_drive_relative(device_out)
        _require(not os.path.lexists(device_out), f"refusing to overwrite existing output: {device_out}")
        _require(not device_out.resolve().is_relative_to(package_dir.resolve()),
                 "device output must be outside the pinned package")

    # 3. Validate explicit UDID, Xcode 27+, and physical Apple3+ iOS device.
    resolved_xcrun: Path | str = (
        (xcrun_path if xcrun_path is not None else "xcrun")
        if runner is not None
        else _resolve_xcrun(Path(xcrun_path) if xcrun_path is not None else None)
    )
    if diagnostics is not None:
        runner = _observe_commands(runner, diagnostics)
    client = DevicectlClient(resolved_xcrun, udid, runner=runner)
    xcode_ver = client.probe_xcode()
    device, record = _probe_device(client)

    # ADR-0031: Xcode 27 direct devicectl launch/attach requires iOS 17+.
    if not device["directDevicectlSupported"]:
        raise IosDeviceRunError(
            f"device {device['udid']} runs {device['platform']} {device['osVersion']} (< 17.0): "
            "per ADR-0031, Xcode 27 direct devicectl attach requires iOS 17+; distribute a signed "
            "package and verify device-side logs with --logs instead."
        )

    wait = _sleep if sleep_fn is None else sleep_fn
    bundle_id = pin_info["bundleId"]
    installed = False
    uninstalled = False
    captured_chunks: list[str] = []
    main_error: BaseException | None = None

    try:
        # Never replace or later uninstall a copy owned by someone else.
        _require(not client.has_app(bundle_id), f"refusing to replace existing application {bundle_id}")
        with _install_bundle(pin_info) as app:
            client.devicectl("device", "install", "app", "--device", client.udid, str(app))
            installed = True
        _require(client.has_app(bundle_id), f"installed application {bundle_id} not found")

        for launch in (1, 2):
            if launch == 2:
                wait(step_delay_sec)
            console = client.devicectl("device", "process", "launch", "--device", client.udid, "--console",
                                      "--terminate-existing", bundle_id, timeout=console_timeout_sec)
            chunk = console.stdout or ""
            parsed_chunk = parse_ios_logs(chunk)
            events = parsed_chunk["iosEvents"]
            _require(events and len(_split_launch_sessions(events)) == 1,
                     f"expected at least 2 application launches, missing or repeated launch {launch}")
            _require(not parsed_chunk["errors"] and events[-1].get("event") == "release"
                     and type(events[-1].get("status")) is int and events[-1]["status"] == 0,
                     f"launch {launch} did not reach a successful release")
            captured_chunks.append(chunk)

        raw_logs = "\n".join(chunk for chunk in captured_chunks if chunk)
        parsed = parse_ios_logs(raw_logs)
        verified_logs = verify_device_logs(parsed, pin_info, device_info=device)
    except BaseException as exc:
        main_error = exc
        raise
    finally:
        if installed:
            uninst = client.devicectl(
                "device", "uninstall", "app", "--device", client.udid, bundle_id, check=False
            )
            uninstalled = uninst.returncode == 0
            if uninstalled and main_error is None:
                removed = not client.has_app(bundle_id)
                if diagnostics:
                    diagnostics[-1]["removalConfirmed"] = removed
                _require(removed, f"clean uninstall failed: {bundle_id} still installed")
            if not uninstalled and main_error is None:
                detail = (uninst.stderr or uninst.stdout or "").strip()
                raise IosDeviceRunError(
                    f"clean uninstall of {bundle_id} on {client.udid} failed ({uninst.returncode}): {detail}"
                )

    scenarios = dict(verified_logs["scenarios"], cleanUninstall=uninstalled)
    report = {
        "schema": "nova.platform.ios.device_run.v1",
        "status": "PASSED",
        "deviceExecution": "physical_arm64_devicectl",
        "host": {
            **host_info,
            "xcodeVersion": f"{xcode_ver[0]}.{xcode_ver[1]}.{xcode_ver[2]}",
        },
        "backend": "metal",
        "profile": pin_info["receipt"]["profile"],
        "language": pin_info["receipt"]["language"],
        "buildId": pin_info["receipt"]["buildId"],
        "receiptPin": pin_info["receiptPin"],
        "packageSha256": pin_info["packageSha256"],
        "bundleIdentifier": bundle_id,
        "executable": pin_info["executable"],
        "device": device,
        "metal": verified_logs["metal"],
        "scenarios": scenarios,
        "launches": verified_logs["launches"],
        "devicectlCommandCount": len(client.history),
        "logSha256": hashlib.sha256(raw_logs.encode("utf-8")).hexdigest(),
    }
    if device_out is not None:
        # Keep the original field structure for check_device_matrix. Never
        # persist the full devicectl list or publish an unsuccessful run.
        data = (json.dumps(record, sort_keys=True, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
        device_out.parent.mkdir(parents=True, exist_ok=True)
        with device_out.open("xb") as stream:
            stream.write(data)
        report["deviceSha256"] = hashlib.sha256(data).hexdigest()
    return report, raw_logs


def verify_captured_device_logs(
    *,
    package_dir: Path,
    pin: str,
    logs_path: Path,
    log_pin: str | None = None,
    device_json_path: Path | None = None,
    device_pin: str | None = None,
    udid: str | None = None,
) -> dict:
    """Offline/signed-distribution verifier for captured physical iOS 15.x/16.x/17+ logs."""
    pin_info = pin_package(package_dir, pin)
    _check_plain(logs_path)
    try:
        raw_bytes = logs_path.read_bytes()
    except OSError as exc:
        raise IosDeviceRunError(f"cannot read captured logs: {exc}") from exc
    log_digest = hashlib.sha256(raw_bytes).hexdigest()
    if log_pin is not None:
        _require(_is_digest(log_pin), "--log-pin must be a lowercase SHA-256 digest")
        _require(log_digest == log_pin, "captured log SHA-256 mismatch")
    try:
        raw_logs = raw_bytes.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise IosDeviceRunError(f"captured logs must be UTF-8: {exc}") from exc

    device_info: dict | None = None
    device_digest: str | None = None
    _require(device_json_path is not None or device_pin is None, "--device-pin requires --device-json")
    _require(device_json_path is not None or udid is None, "--udid requires --device-json in log mode")
    if device_json_path is not None:
        _check_plain(device_json_path)
        raw_device = device_json_path.read_bytes()
        device_digest = hashlib.sha256(raw_device).hexdigest()
        if device_pin is not None:
            _require(_is_digest(device_pin), "--device-pin must be a lowercase SHA-256 digest")
            _require(device_digest == device_pin, "device metadata SHA-256 mismatch")
        rec = _parse_json_strict(raw_device.decode("utf-8"), "device metadata JSON")
        hardware = rec.get("hardwareProperties")
        _require(isinstance(hardware, dict), "missing hardwareProperties in device metadata")
        expected_udid = validate_udid(
            udid
            if udid is not None
            else str(hardware.get("udid") or rec.get("identifier") or "")
        )
        device_info = validate_physical_ios_device_record(rec, expected_udid)

    parsed = parse_ios_logs(raw_logs)
    verified_logs = verify_device_logs(parsed, pin_info, device_info=device_info)
    return {
        "schema": "nova.platform.ios.device_log_verify.v1",
        "status": "PASSED_LOG_VERIFY_ONLY",
        "deviceExecution": (
            "signed_distribution_log_verify"
            if (device_info is not None and not device_info["directDevicectlSupported"])
            else "captured_device_log_verify"
        ),
        "backend": "metal",
        "profile": pin_info["receipt"]["profile"],
        "language": pin_info["receipt"]["language"],
        "buildId": pin_info["receipt"]["buildId"],
        "receiptPin": pin_info["receiptPin"],
        "packageSha256": pin_info["packageSha256"],
        "bundleIdentifier": pin_info["bundleId"],
        "device": device_info,
        "metal": verified_logs["metal"],
        "scenarios": verified_logs["scenarios"],
        "launches": verified_logs["launches"],
        "logSha256": log_digest,
        "logPinVerified": log_pin is not None,
        "deviceSha256": device_digest,
        "devicePinVerified": device_pin is not None,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True, help="Pinned iOS package directory")
    parser.add_argument("--pin", required=True, help="Expected 64-hex SHA-256 of receipt.json")
    parser.add_argument("--udid", help="Explicit physical iPhone/iPad UDID (required for live devicectl runs)")
    parser.add_argument("--xcrun", type=Path, help="Optional path to xcrun executable on macOS")
    parser.add_argument(
        "--logs",
        type=Path,
        help="Verify captured physical device NOVA_IOS/NOVA_METAL log file (used for iOS 15.x/16.x signed distribution)",
    )
    parser.add_argument("--log-pin", help="Independent SHA-256 of the exact --logs file bytes")
    parser.add_argument(
        "--device-json",
        type=Path,
        help="Optional physical device metadata JSON (devicectl schema) paired with --logs",
    )
    parser.add_argument("--device-pin", help="Independent SHA-256 of the exact --device-json file bytes")
    parser.add_argument("--device-out", type=Path, help="Save only the selected devicectl record (live mode)")
    parser.add_argument("--step-delay", type=float, default=1.5, help="Delay in seconds between launches")
    parser.add_argument("--console-timeout", type=float, default=900.0,
                        help="Seconds allowed for each interactive launch and clean release")
    parser.add_argument("--out", type=Path, help="Write JSON verdict report to a new file")
    parser.add_argument("--log-out", type=Path, help="Write raw captured logs to a new file (live mode)")
    parser.add_argument("--failure-log-out", type=Path,
                        help="Write a redacted diagnostic only on a failed live install, launch or cleanup")
    args = parser.parse_args(argv)

    if args.logs is not None and (args.log_out or args.device_out or args.failure_log_out):
        print("--log-out, --device-out and --failure-log-out require live mode", file=sys.stderr)
        return 1
    if args.logs is None and (args.device_json is not None or args.device_pin is not None):
        print("--device-json and --device-pin require --logs", file=sys.stderr)
        return 1

    diagnostics = [] if args.failure_log_out else None
    try:
        outputs: list[Path] = []
        for path in (args.out, args.log_out, args.device_out, args.failure_log_out):
            if path is None:
                continue
            _reject_drive_relative(path)
            _require(not os.path.lexists(path), f"refusing to overwrite existing output: {path}")
            target = path.resolve()
            if path == args.failure_log_out:
                _require(not target.is_relative_to(_HERE.parents[3]), "failure log must be outside the checkout")
                _require(path.parent.is_dir(), "failure log parent must already exist")
                for parent in path.absolute().parents:
                    _check_plain(parent)
            _require(not target.is_relative_to(args.package.resolve()), "outputs must be outside the pinned package")
            _require(all(not (target.is_relative_to(p) or p.is_relative_to(target)) for p in outputs),
                     "--out, --log-out, --device-out and --failure-log-out must be distinct files")
            outputs.append(target)
        raw_logs: str | None = None
        if args.logs is not None:
            report = verify_captured_device_logs(
                package_dir=args.package,
                pin=args.pin,
                logs_path=args.logs,
                log_pin=args.log_pin,
                device_json_path=args.device_json,
                device_pin=args.device_pin,
                udid=args.udid,
            )
        else:
            if args.log_pin is not None:
                raise IosDeviceRunError("--log-pin requires --logs")
            if not args.udid:
                raise IosDeviceRunError("explicit physical --udid is required when --logs is not provided")
            report, raw_logs = run_device(
                package_dir=args.package,
                pin=args.pin,
                udid=args.udid,
                xcrun_path=args.xcrun,
                device_out=args.device_out,
                diagnostics=diagnostics,
                step_delay_sec=args.step_delay,
                console_timeout_sec=args.console_timeout,
            )
    except (IosDeviceRunError, OSError, UnicodeError, subprocess.TimeoutExpired) as exc:
        print(f"iOS device run failed: {exc}", file=sys.stderr)
        if diagnostics:
            try:
                with args.failure_log_out.open("x", encoding="utf-8", newline="\n") as stream:
                    json.dump({"diagnosticOnly": True, "commands": diagnostics}, stream, indent=2)
                    stream.write("\n")
            except OSError:
                print("iOS failure diagnostic could not be saved", file=sys.stderr)
        return 1

    payload = json.dumps(report, indent=2, sort_keys=True)
    try:
        for path, text in ((args.log_out, raw_logs), (args.out, payload + "\n")):
            if path is not None and text is not None:
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open("x", encoding="utf-8", newline="\n") as stream:
                    stream.write(text)
    except OSError as exc:
        print(f"iOS evidence write failed: {exc}", file=sys.stderr)
        return 1

    print(payload)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
