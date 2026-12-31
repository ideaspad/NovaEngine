"""Single-command LBSHIP-05 pre-device readiness CLI for mobile browser acceptance.

Verifies all offline and host-side prerequisites before physical Android Chrome
and iOS Safari execution:
  1. Frozen LBSHIP-03 desktop matrix.json SHA-256 pin & 4-package kit binding
  2. Local loopback TCP bind/roundtrip/close capability (127.0.0.1:0)
  3. ADB physical ARM64 Android device discovery (filtering out emulators /
     unauthorized / offline devices) and optional read-only iOS device probe
  4. check_screenshots.py PNG decoder + 25-point pixel verifier self-check
  5. check_webgl2_capabilities.py WebGL2/lifecycle/memory/audio verifier
     self-check (plus optional pinned capability report/manifest validation)
  6. check_mobile_matrix.py 8-cell matrix aggregation

Outputs deterministic text or `--json` (optional exclusive `--out`), honestly
reporting verdict="BLOCKED" (exit 2) whenever physical Android Chrome / iOS
Safari devices or verified 8-cell runs are absent, verdict="PASSED" (exit 0)
only when all 8/8 physical cells pass, and exit 1 on any hard error/tamper.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
from typing import Any, Callable

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_mobile_matrix as cmm
import check_screenshots as cs
import check_webgl2_capabilities as wgl
import verify_mobile as vm

PREFLIGHT_SCHEMA = "nova.platform.mobile_web.preflight.v1"
DEFAULT_FROZEN_B3_MATRIX = cmm.DEFAULT_FROZEN_B3_MATRIX
DEFAULT_FROZEN_B3_PIN = cmm.DEFAULT_FROZEN_B3_PIN

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_RELATIVE_RE = re.compile(r"^[A-Za-z]:(?![\\/])")


class PreflightError(vm.MobileWebError):
    """Raised when preflight inputs, paths, or exclusive output guards fail."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise PreflightError(message)


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _reject_drive_relative(path: Path, label: str) -> None:
    raw = str(path)
    _require("\x00" not in raw, f"{label} contains NUL byte")
    if _DRIVE_RELATIVE_RE.match(raw) or (path.drive and not path.is_absolute()):
        raise PreflightError(f"drive-relative path rejected for {label}: {raw!r}")


def _check_plain_input(path: Path, label: str) -> None:
    _reject_drive_relative(path, label)
    try:
        vm._check_plain(path)
    except OSError as exc:
        raise PreflightError(f"cannot stat {label} ({path}): {exc}") from exc
    except vm.MobileWebError as exc:
        raise PreflightError(f"{label}: {exc}") from exc
    _require(path.is_file(), f"missing regular file for {label}: {path}")


# ---------------------------------------------------------------------------
# Individual preflight checks
# ---------------------------------------------------------------------------


def check_frozen_matrix(matrix_path: Path, matrix_pin: str) -> tuple[dict[str, Any], dict[str, Any] | None]:
    """Validate frozen LBSHIP-03 matrix.json without premature .resolve()."""
    try:
        _require(_is_digest(matrix_pin), f"invalid matrix pin: {matrix_pin!r}")
        _check_plain_input(matrix_path, "matrix.json")
        info = vm.load_frozen_web_matrix(matrix_path, matrix_pin)
    except vm.MobileWebError as exc:
        return (
            {
                "status": "FAILED",
                "matrixPin": matrix_pin,
                "error": str(exc),
            },
            None,
        )

    return (
        {
            "status": "PASSED",
            "matrixPin": info["matrixPin"],
            "kit": info["kit"],
            "packageCount": len(info["builds"]),
            "packages": {
                pkg: {
                    "buildId": build["buildId"],
                    "receipt": build["receipt"],
                    "fileCount": len(build["files"]),
                }
                for pkg, build in info["builds"].items()
            },
        },
        info,
    )


def check_loopback_bind(host: str = "127.0.0.1") -> dict[str, Any]:
    """Verify ephemeral localhost TCP bind, listen, loopback connect/roundtrip, and clean close."""
    server_sock: socket.socket | None = None
    client_sock: socket.socket | None = None
    accepted_sock: socket.socket | None = None
    try:
        server_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server_sock.settimeout(2.0)
        server_sock.bind((host, 0))
        port = server_sock.getsockname()[1]
        _require(type(port) is int and 1 <= port <= 65535, f"invalid ephemeral port: {port!r}")
        server_sock.listen(1)

        client_sock = socket.create_connection((host, port), timeout=2.0)
        client_sock.settimeout(2.0)
        accepted_sock, _ = server_sock.accept()
        accepted_sock.settimeout(2.0)

        probe = b"NOVA_LBSHIP05_LOOPBACK"
        client_sock.sendall(probe)
        received = accepted_sock.recv(len(probe))
        _require(received == probe, "loopback roundtrip payload mismatch")
    except (OSError, vm.MobileWebError) as exc:
        return {
            "status": "FAILED",
            "bindHost": host,
            "ephemeralBindOk": False,
            "roundtripOk": False,
            "closedCleanly": False,
            "error": str(exc),
        }
    finally:
        for sock in (accepted_sock, client_sock, server_sock):
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass

    return {
        "status": "PASSED",
        "bindHost": host,
        "ephemeralBindOk": True,
        "roundtripOk": True,
        "closedCleanly": True,
    }


def _find_adb_executable(explicit_adb: Path | None) -> Path | None:
    if explicit_adb is not None:
        _reject_drive_relative(explicit_adb, "--adb")
        return explicit_adb if explicit_adb.is_file() else None
    found = shutil.which("adb")
    if found:
        return Path(found)
    for env_var in ("ANDROID_SDK_ROOT", "ANDROID_HOME"):
        root = os.environ.get(env_var)
        if not root:
            continue
        for name in ("adb.exe", "adb"):
            candidate = Path(root) / "platform-tools" / name
            if candidate.is_file():
                return candidate
    return None


def parse_adb_devices_output(stdout: str) -> list[dict[str, str]]:
    """Parse `adb devices -l` output into structured serial/state/detail records."""
    records: list[dict[str, str]] = []
    for raw_line in stdout.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("*") or line.lower().startswith("list of devices"):
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        serial = parts[0]
        state = parts[1]
        attrs: dict[str, str] = {}
        for token in parts[2:]:
            if ":" in token:
                k, v = token.split(":", 1)
                attrs[k] = v
        records.append({
            "serial": serial,
            "state": state,
            "model": attrs.get("model", ""),
            "product": attrs.get("product", ""),
            "device": attrs.get("device", ""),
        })
    return records


def check_adb_devices(
    *,
    adb_path: Path | None = None,
    adb_port: int | None = None,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> dict[str, Any]:
    """Discover physical authorized ARM64 Android devices via ADB, rejecting emulators."""
    resolved_adb = _find_adb_executable(adb_path)
    if resolved_adb is None:
        return {
            "status": "BLOCKED",
            "adbAvailable": False,
            "physicalDevices": [],
            "emulators": [],
            "nonReady": [],
            "reason": "adb executable not found on host",
        }

    base = [str(resolved_adb)]
    if adb_port is not None:
        base += ["-P", str(adb_port)]

    try:
        proc = runner(
            base + ["devices", "-l"],
            capture_output=True,
            text=True,
            timeout=10.0,
            check=False,
        )
    except (OSError, subprocess.SubprocessError) as exc:
        return {
            "status": "BLOCKED",
            "adbAvailable": True,
            "physicalDevices": [],
            "emulators": [],
            "nonReady": [],
            "reason": f"adb devices failed to execute: {exc}",
        }

    if proc.returncode != 0:
        return {
            "status": "BLOCKED",
            "adbAvailable": True,
            "physicalDevices": [],
            "emulators": [],
            "nonReady": [],
            "reason": f"adb devices exited {proc.returncode}: {proc.stderr.strip()}",
        }

    parsed = parse_adb_devices_output(proc.stdout)
    physical: list[dict[str, str]] = []
    emulators: list[dict[str, str]] = []
    non_ready: list[dict[str, str]] = []

    def getprop(serial: str, prop: str) -> str:
        r = runner(base + ["-s", serial, "shell", "getprop", prop],
                   capture_output=True, text=True, timeout=5.0, check=False)
        # A failed query must not be mistaken for an unset QEMU property.
        r.check_returncode()
        return r.stdout.strip()

    for rec in sorted(parsed, key=lambda r: r["serial"]):
        serial = rec["serial"]
        state = rec["state"]
        reason = vm.android_emulator_reason(serial)
        if reason:
            emulators.append({"serial": serial, "state": state, "reason": reason})
            continue
        if state != "device":
            non_ready.append({"serial": serial, "state": state})
            continue
        try:
            model = getprop(serial, "ro.product.model")
            os_rel = getprop(serial, "ro.build.version.release")
            abi = getprop(serial, "ro.product.cpu.abi")
            reason = vm.android_emulator_reason(serial, model, hardware=getprop(serial, "ro.hardware"),
                                                kernel_qemu=getprop(serial, "ro.kernel.qemu"),
                                                boot_qemu=getprop(serial, "ro.boot.qemu"))
        except (OSError, subprocess.SubprocessError):
            non_ready.append({"serial": serial, "state": state, "reason": "getprop failed"})
            continue
        if reason:
            emulators.append({"serial": serial, "state": state, "model": model, "reason": reason})
            continue
        if abi != vm.ANDROID_DEVICE_ABI or not model or not os_rel:
            non_ready.append({"serial": serial, "state": state, "reason": "ARM64 ABI, model and OS required"})
            continue
        physical.append({
            "serial": serial,
            "model": model,
            "osVersion": f"Android {os_rel}",
            "abi": abi,
        })

    if physical:
        return {
            "status": "READY",
            "adbAvailable": True,
            "physicalDevices": physical,
            "emulators": emulators,
            "nonReady": non_ready,
            "reason": "",
        }
    reason = "no authorized physical Android device attached"
    if non_ready:
        reason = f"no ready physical Android ARM64 device ({len(non_ready)} unavailable or incompatible)"
    elif emulators:
        reason = f"only emulator device(s) detected ({len(emulators)}); physical ARM64 hardware required"
    return {
        "status": "BLOCKED",
        "adbAvailable": True,
        "physicalDevices": [],
        "emulators": emulators,
        "nonReady": non_ready,
        "reason": reason,
    }


def check_ios_devices(
    *,
    idevice_id_path: Path | None = None,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> dict[str, Any]:
    """Read-only probe for attached physical iOS devices via idevice_id (if available)."""
    tool: Path | None = None
    if idevice_id_path is not None:
        _reject_drive_relative(idevice_id_path, "--idevice-id")
        if idevice_id_path.is_file():
            tool = idevice_id_path
    else:
        found = shutil.which("idevice_id")
        if found:
            tool = Path(found)

    if tool is None:
        return {
            "status": "BLOCKED",
            "probeToolAvailable": False,
            "physicalDevices": [],
            "reason": "no physical iOS device probe tool (idevice_id) available on host",
        }

    try:
        proc = runner([str(tool), "-l"], capture_output=True, text=True, timeout=10.0, check=False)
    except (OSError, subprocess.SubprocessError) as exc:
        return {
            "status": "BLOCKED",
            "probeToolAvailable": True,
            "physicalDevices": [],
            "reason": f"idevice_id execution failed: {exc}",
        }

    if proc.returncode != 0:
        return {
            "status": "BLOCKED",
            "probeToolAvailable": True,
            "physicalDevices": [],
            "reason": f"idevice_id exited {proc.returncode}: {proc.stderr.strip()}",
        }

    udids = sorted({line for line in proc.stdout.splitlines() if line.strip()})
    if any(not vm.is_ios_udid(udid) for udid in udids):
        return {
            "status": "BLOCKED",
            "probeToolAvailable": True,
            "physicalDevices": [],
            "reason": "idevice_id returned an invalid USB UDID list",
        }
    if udids:
        return {
            "status": "READY",
            "probeToolAvailable": True,
            "physicalDevices": udids,
            "reason": "",
        }
    return {
        "status": "BLOCKED",
        "probeToolAvailable": True,
        "physicalDevices": [],
        "reason": "no physical iOS device attached",
    }


def _make_synthetic_swatch_png(width: int, height: int, *, color: str, tamper_center: bool = False) -> bytes:
    buf = bytearray(width * height * 4)
    buf[3::4] = b"\xff" * (width * height)
    sr, sg, sb, sa = cs.expected_swatch_rgba(color, 255)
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
    if tamper_center:
        cx, cy = width // 2, height // 2
        off = 4 * (cy * width + cx)
        buf[off] = 0
        buf[off + 1] = 0
        buf[off + 2] = 255
        buf[off + 3] = 255
    return cs.encode_png_rgba(width, height, bytes(buf))


def check_screenshots_self_test() -> dict[str, Any]:
    """Run deterministic in-process self-check of check_screenshots.py (positive + negative tamper)."""
    try:
        portrait_png = _make_synthetic_swatch_png(36, 64, color="red")
        landscape_png = _make_synthetic_swatch_png(64, 36, color="green")
        tampered_png = _make_synthetic_swatch_png(36, 64, color="red", tamper_center=True)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_path = root / "portrait_red.png"
            l_path = root / "landscape_green.png"
            t_path = root / "tampered.png"
            p_path.write_bytes(portrait_png)
            l_path.write_bytes(landscape_png)
            t_path.write_bytes(tampered_png)

            p_res = cs.verify_screenshot(p_path, _sha256_bytes(portrait_png), expected_color="red", orientation="portrait")
            l_res = cs.verify_screenshot(l_path, _sha256_bytes(landscape_png), expected_color="green", orientation="landscape")
            _require(p_res["status"] == "PASSED" and l_res["status"] == "PASSED", "positive screenshot self-check failed")

            tamper_rejected = False
            try:
                cs.verify_screenshot(t_path, _sha256_bytes(tampered_png), expected_color="red", orientation="portrait")
            except cs.ScreenshotError:
                tamper_rejected = True
            _require(tamper_rejected, "check_screenshots failed to reject tampered center pixel")
    except (OSError, cs.ScreenshotError, vm.MobileWebError) as exc:
        return {
            "status": "FAILED",
            "positivePortraitLandscapeOk": False,
            "negativeTamperRejected": False,
            "error": str(exc),
        }

    return {
        "status": "PASSED",
        "positivePortraitLandscapeOk": True,
        "negativeTamperRejected": True,
        "pointsVerifiedPerImage": 25,
    }


def _build_self_check_webgl2_report(matrix_info: dict[str, Any] | None) -> dict[str, Any]:
    pkg = "web/shipping/native"
    if matrix_info is not None:
        mpin = matrix_info["matrixPin"]
        rpin = matrix_info["builds"][pkg]["receipt"]
        bid = matrix_info["builds"][pkg]["buildId"]
    else:
        mpin = "a" * 64
        rpin = "b" * 64
        bid = "c" * 64

    return {
        "schema": wgl.REPORT_SCHEMA,
        "matrixPin": mpin,
        "browserTarget": "ios-safari",
        "packageKey": pkg,
        "receiptPin": rpin,
        "buildId": bid,
        "environment": {
            "emulated": False,
            "webdriver": False,
            "userAgent": (
                "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
                "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
            ),
            "platform": "iPhone",
            "maxTouchPoints": 5,
            "deviceModel": "iPhone 15",
            "deviceId": "00008120-0011223344556677",  # synthetic self-test only
            "osVersion": "iOS 18.2",
            "browserVersion": "Safari 18.2",
            "webglVendor": "Apple Inc.",
            "webglRenderer": "Apple GPU",
        },
        "capabilities": {
            "contextType": "webgl2",
            "version": "WebGL 2.0 (OpenGL ES 3.0 Metal)",
            "shadingLanguageVersion": "WebGL GLSL ES 3.00",
            "isFallbackSoftware": False,
            "majorPerformanceCaveat": False,
            "shaderCompileOk": True,
            "glErrorCount": 0,
            "limits": {
                "maxTextureSize": 8192,
                "maxCubeMapTextureSize": 8192,
                "maxRenderbufferSize": 8192,
                "maxViewportDims": [8192, 8192],
                "maxCombinedTextureImageUnits": 32,
                "maxTextureImageUnits": 16,
                "maxVertexAttribs": 16,
                "maxVaryingVectors": 16,
                "maxUniformBufferBindings": 36,
                "maxColorAttachments": 4,
                "maxDrawBuffers": 4,
                "maxSamples": 4,
                "max3dTextureSize": 2048,
                "maxArrayTextureLayers": 2048,
            },
            "contextAttributes": {
                "alpha": False,
                "antialias": False,
                "depth": True,
                "stencil": False,
                "preserveDrawingBuffer": False,
                "powerPreference": "high-performance",
                "desynchronized": False,
            },
            "extensions": ["WEBGL_lose_context", "EXT_color_buffer_float"],
        },
        "contextLifecycle": {
            "triggerMechanism": "WEBGL_lose_context",
            "initialDeviceGeneration": 1,
            "postRestoreDeviceGeneration": 2,
            "targetGenerationBeforeLoss": 2,
            "targetGenerationAfterRestore": 3,
            "lostTimestampMs": 260.0,
            "restoredTimestampMs": 292.5,
            "firstPresentAfterRestoreMs": 310.0,
            "recoveryDurationMs": 32.5,
            "preventDefaultCalled": True,
            "submissionsWhileLost": 0,
            "staleReadbacksDiscarded": True,
            "resourcesRebound": True,
            "postRecoveryInputVerified": True,
            "contextLostDuringTeardown": False,
            "cleanRelease": {
                "status": 0,
                "runtime": 0,
                "display": False,
                "state": False,
                "sourceReferences": 0,
                "glErrorsAfterRestore": 0,
            },
            "events": [
                {"phase": "lost", "nowMs": 260.0, "deviceGeneration": 1},
                {"phase": "suspended", "nowMs": 261.0, "deviceGeneration": 1},
                {"phase": "restored", "nowMs": 292.5, "deviceGeneration": 2},
                {"phase": "rebound", "nowMs": 298.0, "deviceGeneration": 2},
                {"phase": "presented", "nowMs": 310.0, "deviceGeneration": 2},
                {"phase": "input_verified", "nowMs": 350.0, "deviceGeneration": 2},
                {"phase": "released", "nowMs": 410.0, "deviceGeneration": 2},
            ],
        },
        "memoryPressure": {
            "oomEvents": 0,
            "wasmMemoryAllocFailures": 0,
            "glOutOfMemoryCount": 0,
            "wasmHeapBytes": {
                "initial": 16 * 1024 * 1024,
                "peak": 24 * 1024 * 1024,
                "steady": 20 * 1024 * 1024,
                "afterContextRestore": 24 * 1024 * 1024,
                "afterRelease": 16 * 1024 * 1024,
                "limitBytes": wgl.MAX_WASM_PEAK_BYTES_NATIVE,
            },
            "jsHeapBytes": "Unavailable",
            "gpuTrackedBytes": {
                "peak": 12 * 1024 * 1024,
                "steady": 8 * 1024 * 1024,
                "afterContextRestore": 8 * 1024 * 1024,
                "afterRelease": 0,
            },
            "pressureSignals": [
                {
                    "level": "moderate",
                    "nowMs": 210.0,
                    "handled": True,
                    "evictedBytes": 1024 * 1024,
                    "survived": True,
                }
            ],
            "textureAllocationGuard": {
                "oversizedAllocRejectedGracefully": True,
                "glErrorClearedAfterGuard": True,
            },
        },
        "audioUnlock": {
            "api": "AudioContext",
            "initialState": "suspended",
            "gestureEvent": "pointerdown",
            "pointerType": "touch",
            "isTrusted": True,
            "resumeCalledInsideGesture": True,
            "gestureTimestampMs": 120.0,
            "unlockedTimestampMs": 134.5,
            "unlockLatencyMs": 14.5,
            "stateAfterGesture": "running",
            "sampleRate": 48000,
            "baseLatencySec": 0.0053,
            "silentBufferPlayed": True,
            "interruptionRecovery": {
                "tested": True,
                "interruptedStateObserved": "interrupted",
                "recoveredState": "running",
                "recoveryGestureTrusted": True,
            },
            "stateAfterStop": "closed",
        },
    }


def check_webgl2_verifier(
    matrix_info: dict[str, Any] | None,
    *,
    report_specs: list[tuple[Path, str]] | None = None,
    manifest_spec: tuple[Path, str] | None = None,
) -> dict[str, Any]:
    """Self-check check_webgl2_capabilities.py and validate any supplied pinned reports/manifest."""
    verified_reports = 0
    try:
        sample = _build_self_check_webgl2_report(matrix_info)
        res = wgl.verify_capability_report_data(sample, matrix_info=matrix_info)
        _require(res["status"] == "PASSED", "WebGL2 positive self-check failed")

        bad = json.loads(json.dumps(sample))
        bad["environment"]["webglRenderer"] = "Google SwiftShader"
        software_rejected = False
        try:
            wgl.verify_capability_report_data(bad, matrix_info=matrix_info)
        except wgl.WebGL2CapabilityError:
            software_rejected = True
        _require(software_rejected, "check_webgl2_capabilities failed to reject software WebGL renderer")

        for rpath, rpin in (report_specs or []):
            _check_plain_input(rpath, "webgl2 report")
            wgl.verify_capability_report_file(rpath, rpin, matrix_info=matrix_info)
            verified_reports += 1

        if manifest_spec is not None:
            mpath, mpin = manifest_spec
            _check_plain_input(mpath, "webgl2 manifest")
            mres = wgl.verify_capability_manifest(mpath, mpin, matrix_info=matrix_info)
            verified_reports += mres["verifiedCount"]
    except (wgl.WebGL2CapabilityError, vm.MobileWebError) as exc:
        return {
            "status": "FAILED",
            "selfCheckOk": False,
            "softwareRendererRejected": False,
            "verifiedExternalReports": verified_reports,
            "error": str(exc),
        }

    return {
        "status": "PASSED",
        "selfCheckOk": True,
        "softwareRendererRejected": True,
        "verifiedExternalReports": verified_reports,
    }


def check_mobile_matrix_gate(
    matrix_path: Path,
    matrix_pin: str,
    *,
    session_specs: list[tuple[Path, str]] | None = None,
    screenshot_specs: list[tuple[Path, str]] | None = None,
) -> dict[str, Any]:
    """Run check_mobile_matrix.evaluate_mobile_matrix and summarize 8-cell readiness."""
    try:
        report = cmm.evaluate_mobile_matrix(
            matrix_path,
            matrix_pin,
            session_specs=session_specs,
            screenshot_specs=screenshot_specs,
        )
    except vm.MobileWebError as exc:
        return {
            "status": "FAILED",
            "verdict": "FAILED",
            "physicalExecution": "error",
            "totalCells": len(cmm.REQUIRED_CELLS),
            "passedCells": 0,
            "blockedCells": 0,
            "notRunCells": len(cmm.REQUIRED_CELLS),
            "verifiedSessionCount": 0,
            "verifiedScreenshotCount": 0,
            "error": str(exc),
        }

    return {
        "status": "PASSED" if report["verdict"] == "PASSED" else "BLOCKED",
        "verdict": report["verdict"],
        "physicalExecution": report["physicalExecution"],
        "totalCells": report["totalCells"],
        "passedCells": report["passedCells"],
        "blockedCells": report["blockedCells"],
        "notRunCells": report["notRunCells"],
        "verifiedSessionCount": report["verifiedSessionCount"],
        "verifiedScreenshotCount": report["verifiedScreenshotCount"],
        "missing": report["missing"],
    }


# ---------------------------------------------------------------------------
# End-to-end preflight orchestrator & deterministic formatter
# ---------------------------------------------------------------------------


def run_preflight(
    *,
    matrix_path: Path = DEFAULT_FROZEN_B3_MATRIX,
    matrix_pin: str = DEFAULT_FROZEN_B3_PIN,
    adb_path: Path | None = None,
    adb_port: int | None = None,
    idevice_id_path: Path | None = None,
    session_specs: list[tuple[Path, str]] | None = None,
    screenshot_specs: list[tuple[Path, str]] | None = None,
    webgl2_report_specs: list[tuple[Path, str]] | None = None,
    webgl2_manifest_spec: tuple[Path, str] | None = None,
    subprocess_runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> dict[str, Any]:
    """Execute all LBSHIP-05 preflight checks and return a deterministic canonical report."""
    matrix_check, matrix_info = check_frozen_matrix(matrix_path, matrix_pin)
    loopback_check = check_loopback_bind()
    adb_check = check_adb_devices(adb_path=adb_path, adb_port=adb_port, runner=subprocess_runner)
    ios_check = check_ios_devices(idevice_id_path=idevice_id_path, runner=subprocess_runner)
    screenshots_check = check_screenshots_self_test()
    webgl2_check = check_webgl2_verifier(
        matrix_info,
        report_specs=webgl2_report_specs,
        manifest_spec=webgl2_manifest_spec,
    )
    if matrix_info is not None:
        matrix_gate = check_mobile_matrix_gate(
            matrix_path,
            matrix_pin,
            session_specs=session_specs,
            screenshot_specs=screenshot_specs,
        )
    else:
        matrix_gate = {
            "status": "FAILED",
            "verdict": "FAILED",
            "physicalExecution": "error",
            "totalCells": len(cmm.REQUIRED_CELLS),
            "passedCells": 0,
            "blockedCells": 0,
            "notRunCells": len(cmm.REQUIRED_CELLS),
            "verifiedSessionCount": 0,
            "verifiedScreenshotCount": 0,
            "error": "skipped because frozen matrix.json validation failed",
        }

    hard_checks = (matrix_check, loopback_check, screenshots_check, webgl2_check, matrix_gate)
    any_failed = any(c["status"] == "FAILED" for c in hard_checks)
    host_tooling_ready = all(
        c["status"] == "PASSED"
        for c in (matrix_check, loopback_check, screenshots_check, webgl2_check)
    )
    android_ready = adb_check["status"] == "READY"
    ios_ready = ios_check["status"] == "READY"
    physical_devices_ready = android_ready and ios_ready

    blockers: list[str] = []
    if not any_failed:
        if matrix_gate["verdict"] != "PASSED":
            if not android_ready:
                blockers.append(f"android-chrome physical device unavailable: {adb_check['reason']}")
            if not ios_ready:
                blockers.append(f"ios-safari physical device unavailable: {ios_check['reason']}")
            blockers.append(
                f"LBSHIP-05 mobile matrix incomplete "
                f"({matrix_gate['passedCells']}/{matrix_gate['totalCells']} cells passed, "
                f"physicalExecution={matrix_gate['physicalExecution']})"
            )

    if any_failed:
        verdict = "FAILED"
        preflight_status = "FAILED"
    elif matrix_gate["verdict"] == "PASSED":
        verdict = "PASSED"
        preflight_status = "PASSED"
    elif physical_devices_ready:
        verdict = "BLOCKED"
        preflight_status = "READY_FOR_DEVICE_RUNS"
    else:
        verdict = "BLOCKED"
        preflight_status = "BLOCKED_NO_PHYSICAL_DEVICES"

    return {
        "schema": PREFLIGHT_SCHEMA,
        "verdict": verdict,
        "preflightStatus": preflight_status,
        "hostToolingReady": host_tooling_ready,
        "physicalDevicesReady": physical_devices_ready,
        "targetReadiness": {
            "android-chrome": "READY" if android_ready else "BLOCKED",
            "ios-safari": "READY" if ios_ready else "BLOCKED",
        },
        "matrixPin": matrix_pin,
        "kit": matrix_info["kit"] if matrix_info is not None else None,
        "blockers": blockers,
        "checks": {
            "frozenMatrix": matrix_check,
            "loopbackBind": loopback_check,
            "adbDiscovery": adb_check,
            "iosDiscovery": ios_check,
            "screenshotsVerifier": screenshots_check,
            "webgl2Capabilities": webgl2_check,
            "mobileMatrix": matrix_gate,
        },
    }


def format_preflight_text(report: dict[str, Any]) -> str:
    """Format a deterministic human-readable text summary of the LBSHIP-05 preflight report."""
    checks = report["checks"]
    mm = checks["mobileMatrix"]
    adb = checks["adbDiscovery"]
    ios = checks["iosDiscovery"]
    lines = [
        f"LBSHIP-05 Mobile Web Preflight ({report['schema']})",
        f"Verdict: {report['verdict']} ({report['preflightStatus']})",
        f"Host Tooling Ready: {report['hostToolingReady']}",
        f"Physical Devices Ready: {report['physicalDevicesReady']} "
        f"(android-chrome={report['targetReadiness']['android-chrome']}, "
        f"ios-safari={report['targetReadiness']['ios-safari']})",
        f"Frozen Matrix Pin: {report['matrixPin']}",
        f"Frozen Kit SHA-256: {report['kit'] or 'UNAVAILABLE'}",
        "",
        "Checks:",
        f"  [frozenMatrix]        {checks['frozenMatrix']['status']}",
        f"  [loopbackBind]        {checks['loopbackBind']['status']}",
        f"  [adbDiscovery]        {adb['status']} "
        f"(physical={len(adb['physicalDevices'])}, emulators={len(adb['emulators'])}, nonReady={len(adb['nonReady'])})",
        f"  [iosDiscovery]        {ios['status']} (physical={len(ios['physicalDevices'])})",
        f"  [screenshotsVerifier] {checks['screenshotsVerifier']['status']}",
        f"  [webgl2Capabilities]  {checks['webgl2Capabilities']['status']}",
        f"  [mobileMatrix]        {mm['status']} "
        f"(passed={mm['passedCells']}/{mm['totalCells']}, "
        f"sessions={mm['verifiedSessionCount']}, screenshots={mm['verifiedScreenshotCount']}, "
        f"physicalExecution={mm['physicalExecution']})",
    ]
    if report["blockers"]:
        lines.append("")
        lines.append("Blockers:")
        for item in report["blockers"]:
            lines.append(f"  - {item}")
    return "\n".join(lines) + "\n"


def write_output_exclusive(out_path: Path, report: dict[str, Any]) -> str:
    """Write canonical JSON preflight report exclusively without following dangling symlinks."""
    _reject_drive_relative(out_path, "--out")
    _require(not os.path.lexists(out_path), f"refusing to overwrite existing output: {out_path}")
    resolved = out_path.resolve()
    _require(not os.path.lexists(resolved), f"refusing to overwrite existing output: {resolved}")
    raw = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode("utf-8")
    resolved.parent.mkdir(parents=True, exist_ok=True)
    with open(resolved, "xb") as fh:
        fh.write(raw)
    return _sha256_bytes(raw)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--matrix",
        type=Path,
        default=DEFAULT_FROZEN_B3_MATRIX,
        help=f"Path to frozen LBSHIP-03 matrix.json (default: {DEFAULT_FROZEN_B3_MATRIX})",
    )
    parser.add_argument(
        "--matrix-pin",
        default=DEFAULT_FROZEN_B3_PIN,
        help="Expected SHA-256 of frozen matrix.json",
    )
    parser.add_argument("--adb", type=Path, help="Optional explicit path to adb executable")
    parser.add_argument("--adb-port", type=int, help="Optional ADB server port")
    parser.add_argument("--idevice-id", type=Path, help="Optional explicit path to idevice_id executable")
    parser.add_argument(
        "--session",
        action="append",
        default=[],
        metavar="PATH=SHA256",
        help="Optional pinned mobile session JSON",
    )
    parser.add_argument(
        "--screenshots",
        action="append",
        default=[],
        metavar="PATH=SHA256",
        help="Optional pinned mobile screenshot manifest JSON",
    )
    parser.add_argument("--inputs", type=Path, help="Optional pinned matrix_inputs.v1 JSON bundle")
    parser.add_argument("--inputs-pin", help="Expected SHA-256 of --inputs JSON bundle")
    parser.add_argument(
        "--webgl2-report",
        action="append",
        default=[],
        metavar="PATH=SHA256",
        help="Optional pinned WebGL2 capability report JSON",
    )
    parser.add_argument("--webgl2-manifest", type=Path, help="Optional pinned WebGL2 capability manifest JSON")
    parser.add_argument("--webgl2-manifest-pin", help="Expected SHA-256 of --webgl2-manifest JSON")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit canonical JSON instead of text")
    parser.add_argument("--out", type=Path, help="Optional exclusive output path for canonical JSON report")
    args = parser.parse_args(argv)

    try:
        session_specs = [cmm.parse_pinned_spec(item, "--session") for item in args.session]
        screenshot_specs = [cmm.parse_pinned_spec(item, "--screenshots") for item in args.screenshots]
        webgl2_reports = [cmm.parse_pinned_spec(item, "--webgl2-report") for item in args.webgl2_report]

        if args.inputs is not None:
            _require(args.inputs_pin is not None, "--inputs requires --inputs-pin")
            bundle_sessions, bundle_shots = cmm.load_pinned_matrix_inputs(
                args.inputs,
                args.inputs_pin,
                expected_matrix_pin=args.matrix_pin,
            )
            session_specs.extend(bundle_sessions)
            screenshot_specs.extend(bundle_shots)
        elif args.inputs_pin is not None:
            raise PreflightError("--inputs-pin requires --inputs")

        webgl2_manifest_spec: tuple[Path, str] | None = None
        if args.webgl2_manifest is not None:
            _require(args.webgl2_manifest_pin is not None, "--webgl2-manifest requires --webgl2-manifest-pin")
            _check_plain_input(args.webgl2_manifest, "--webgl2-manifest")
            _require(_is_digest(args.webgl2_manifest_pin), "invalid --webgl2-manifest-pin")
            webgl2_manifest_spec = (args.webgl2_manifest, args.webgl2_manifest_pin)
        elif args.webgl2_manifest_pin is not None:
            raise PreflightError("--webgl2-manifest-pin requires --webgl2-manifest")

        report = run_preflight(
            matrix_path=args.matrix,
            matrix_pin=args.matrix_pin,
            adb_path=args.adb,
            adb_port=args.adb_port,
            idevice_id_path=args.idevice_id,
            session_specs=session_specs,
            screenshot_specs=screenshot_specs,
            webgl2_report_specs=webgl2_reports,
            webgl2_manifest_spec=webgl2_manifest_spec,
        )

        if args.out is not None:
            write_output_exclusive(args.out, report)

        if args.as_json:
            print(json.dumps(report, indent=2, sort_keys=True))
        else:
            sys.stdout.write(format_preflight_text(report))

        if report["verdict"] == "PASSED":
            return 0
        if report["verdict"] == "BLOCKED":
            return 2
        return 1
    except vm.MobileWebError as exc:
        print(f"LBSHIP-05 preflight failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
