"""Strict parser and verifier for Android GLES3 NOVA_ANDROID log streams.

Companion to verify_vulkan_log.py for LBSHIP-04 dual-backend Android runs.
Enforces strict GLES3 vs Vulkan backend separation (rejects any NOVA_VULKAN
record or silent fallback from Vulkan to GLES3), strict JSON duplicate-key,
non-finite constant, and bool-as-int rejection, full touch / cancel / rotation /
surface-loss recovery with device generation advance, p/q outfit readback, and
clean release (sourceReferences=0).
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any

# Host state bitmask flags from shells/android/library/host.cpp
FLAG_FOCUS = 1
FLAG_VISIBLE = 2
FLAG_LOST = 4
FLAG_SIZED = 8
FLAG_CANCEL = 16
FLAG_ACTIVE = FLAG_FOCUS | FLAG_VISIBLE | FLAG_SIZED  # 11
FLAG_ALL_MASK = FLAG_ACTIVE | FLAG_LOST | FLAG_CANCEL  # 31

# nova::InputKind from engine/library/public/nova/frame.hpp
INPUT_PRESS = 0
INPUT_RELEASE = 1
INPUT_CAPTURE = 2
INPUT_UNCAPTURE = 3

# nova::InputResult from engine/library/public/nova/frame.hpp
INPUT_RESULT_CANCELLED = 0
INPUT_RESULT_UI = 1
INPUT_RESULT_GAME = 2
INPUT_RESULT_IGNORED = 3

# nova::graphics::State from engine/rendering/library/public/nova/graphics.hpp
GPU_STATE_OFFLINE = 0
GPU_STATE_READY = 1
GPU_STATE_LOST = 2
GPU_STATE_QUARANTINED = 3
GPU_STATE_STOPPING = 4

VALID_BACKENDS = ("gles3", "vulkan")

# Known software adapter vendor/device IDs when adapter IDs are reported non-zero
SOFTWARE_ADAPTERS = frozenset({
    (0x1AE0, 0xC0DE),   # Google SwiftShader
    (0x10005, 0x0000),  # Mesa llvmpipe / lavapipe
})

# Exact JSON schemas emitted by shells/android/library/host.cpp
ANDROID_EVENT_KEYS: dict[str, frozenset[str]] = {
    "application": frozenset({
        "event",
        "backend",
        "appBuildId",
        "runtime",
        "generation",
        "abi",
        "managed",
        "development",
        "status",
    }),
    "state": frozenset({
        "event",
        "backend",
        "frame",
        "flags",
        "active",
        "suspended",
        "focused",
        "generation",
        "pressed",
        "captured",
        "width",
        "height",
        "device",
        "targetGeneration",
        "gpuState",
        "vendor",
        "adapter",
    }),
    "input": frozenset({
        "event",
        "frame",
        "serial",
        "kind",
        "code",
        "x",
        "y",
        "generation",
    }),
    "receipt": frozenset({
        "event",
        "frame",
        "serial",
        "result",
        "deliveredFrame",
    }),
    "present": frozenset({
        "event",
        "backend",
        "frame",
        "width",
        "height",
        "elapsedNs",
        "mount",
        "build",
        "revision",
        "device",
        "targetGeneration",
        "submission",
        "present",
        "outfit",
        "desired",
        "r",
        "g",
        "b",
        "a",
        "managed",
        "sdkCalls",
        "batched",
        "copiedBytes",
        "managedBytes",
        "gc0",
        "gc1",
        "gc2",
        "callbacks",
        "settled",
    }),
    "release": frozenset({
        "event",
        "backend",
        "frame",
        "status",
        "runtime",
        "display",
        "state",
        "gameFrames",
        "callbacks",
        "settled",
        "cancelled",
        "sourceReferences",
    }),
}

_MARKER_RE = re.compile(r"\b(NOVA_VULKAN|NOVA_ANDROID|NOVA_GLES3)\b")
GLES3_CONTEXT_KEYS = frozenset({
    "backend", "targetGeneration", "width", "height", "realEgl", "pbuffer",
    "vendorHex", "rendererHex", "versionHex",
})
_CONTEXT_HEADER = re.compile(
    r"\s*\d\d-\d\d \d\d:\d\d:\d\d\.\d+\s+([1-9]\d*)\s+([1-9]\d*)\s+I\s+"
    r"(NovaAndroid|NovaGraphics)\s*:\s*(NOVA_ANDROID|NOVA_GLES3)\s+\{"
)
_HEX_U32_RE = re.compile(r"^0x[0-9a-f]{1,8}$")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_UINT64_MAX = (1 << 64) - 1
_UINT32_MAX = (1 << 32) - 1


class Gles3LogVerifyError(ValueError):
    """Raised when an Android GLES3 NOVA_ANDROID log stream fails strict checks."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise Gles3LogVerifyError(message)


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_int(value: object) -> bool:
    """Strict integer check: explicitly rejects bool and float."""
    return type(value) is int


def _is_str(value: object) -> bool:
    return type(value) is str


def _require_bool(obj: dict[str, Any], key: str, ctx: str) -> bool:
    val = obj.get(key)
    _require(_is_bool(val), f"{ctx}: {key!r} must be a JSON boolean, got {type(val).__name__}")
    return val


def _require_int(
    obj: dict[str, Any],
    key: str,
    ctx: str,
    *,
    min_val: int | None = None,
    max_val: int | None = None,
) -> int:
    val = obj.get(key)
    _require(_is_int(val), f"{ctx}: {key!r} must be a JSON integer (not bool), got {type(val).__name__}")
    if min_val is not None:
        _require(val >= min_val, f"{ctx}: {key!r} must be >= {min_val}, got {val}")
    if max_val is not None:
        _require(val <= max_val, f"{ctx}: {key!r} must be <= {max_val}, got {val}")
    return val


def _require_uint(obj: dict[str, Any], key: str, ctx: str, *, max_val: int = _UINT64_MAX) -> int:
    return _require_int(obj, key, ctx, min_val=0, max_val=max_val)


def _require_str(obj: dict[str, Any], key: str, ctx: str) -> str:
    val = obj.get(key)
    _require(_is_str(val), f"{ctx}: {key!r} must be a JSON string, got {type(val).__name__}")
    return val


def _require_hex_u32(obj: dict[str, Any], key: str, ctx: str) -> tuple[str, int]:
    raw = _require_str(obj, key, ctx)
    _require(_HEX_U32_RE.fullmatch(raw) is not None, f"{ctx}: {key!r} must be lowercase 0x hex uint32, got {raw!r}")
    return raw, int(raw, 16)


def _require_hex64(obj: dict[str, Any], key: str, ctx: str, *, nonzero: bool = True) -> str:
    raw = _require_str(obj, key, ctx)
    _require(_HEX64_RE.fullmatch(raw) is not None, f"{ctx}: {key!r} must be 64-char lowercase hex digest, got {raw!r}")
    if nonzero:
        _require(int(raw, 16) != 0, f"{ctx}: {key!r} must be non-zero digest")
    return raw


def _require_exact_keys(obj: dict[str, Any], expected: frozenset[str], ctx: str) -> None:
    actual = frozenset(obj.keys())
    if actual != expected:
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        parts = []
        if missing:
            parts.append(f"missing={missing}")
        if extra:
            parts.append(f"unexpected={extra}")
        raise Gles3LogVerifyError(f"{ctx}: schema key mismatch ({', '.join(parts)})")


def parse_strict_json_object(raw: str, *, context: str = "JSON") -> dict[str, Any]:
    """Parse a JSON object while rejecting duplicate keys, NaN/Infinity, and non-objects."""

    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        out: dict[str, Any] = {}
        for key, value in pairs:
            if key in out:
                raise Gles3LogVerifyError(f"{context}: duplicate JSON key {key!r}")
            out[key] = value
        return out

    def reject_constant(token: str) -> None:
        raise Gles3LogVerifyError(f"{context}: non-standard JSON constant rejected: {token!r}")

    try:
        parsed = json.loads(raw, object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except json.JSONDecodeError as exc:
        raise Gles3LogVerifyError(f"{context}: invalid JSON ({exc})") from exc
    _require(type(parsed) is dict, f"{context}: expected JSON object, got {type(parsed).__name__}")
    return parsed


def parse_log_stream(text: str) -> list[dict[str, Any]]:
    """Extract and strictly parse all NOVA_ANDROID (and detect any NOVA_VULKAN) records."""
    _require(_is_str(text), "log stream must be a string")
    records: list[dict[str, Any]] = []
    for line_no, raw_line in enumerate(text.splitlines(), 1):
        matches = list(_MARKER_RE.finditer(raw_line))
        if not matches:
            continue
        _require(len(matches) == 1, f"line {line_no}: multiple NOVA stream markers on one line")
        match = matches[0]
        stream = match.group(1)
        tail = raw_line[match.end():]
        _require(bool(tail) and tail[0].isspace(), f"line {line_no}: expected whitespace after {stream}")
        payload_text = tail.strip()
        _require(payload_text.startswith("{"), f"line {line_no}: {stream} payload must be a JSON object")
        payload = parse_strict_json_object(payload_text, context=f"line {line_no} ({stream})")
        records.append({"stream": stream, "line": line_no, "payload": payload})
    return records


def _validate_android_event(
    payload: dict[str, Any],
    line: int,
    *,
    reject_software_adapter: bool = True,
) -> dict[str, Any]:
    """Validate schema and field types for a single NOVA_ANDROID event."""
    ctx = f"line {line} NOVA_ANDROID"
    _require(type(payload) is dict, f"{ctx}: payload must be a dict")
    event = _require_str(payload, "event", ctx)
    _require(event in ANDROID_EVENT_KEYS, f"{ctx}: unknown NOVA_ANDROID event {event!r}")
    _require_exact_keys(payload, ANDROID_EVENT_KEYS[event], ctx)

    if event == "application":
        backend = _require_str(payload, "backend", ctx)
        _require(backend in VALID_BACKENDS, f"{ctx}: invalid backend {backend!r}")
        app_build_id = _require_hex64(payload, "appBuildId", ctx)
        runtime_id = _require_uint(payload, "runtime", ctx, max_val=_UINT32_MAX)
        gen = _require_uint(payload, "generation", ctx, max_val=_UINT32_MAX)
        abi = _require_uint(payload, "abi", ctx, max_val=_UINT32_MAX)
        managed = _require_bool(payload, "managed", ctx)
        development = _require_bool(payload, "development", ctx)
        status = _require_int(payload, "status", ctx, min_val=0, max_val=_UINT32_MAX)
        expected_abi = 1 if development else 3
        _require(abi == expected_abi,
                 f"{ctx}: abi={abi} disagrees with development={development} (expected {expected_abi})")
        return {
            "event": event,
            "line": line,
            "backend": backend,
            "appBuildId": app_build_id,
            "runtime": runtime_id,
            "generation": gen,
            "abi": abi,
            "managed": managed,
            "development": development,
            "status": status,
        }

    if event == "state":
        backend = _require_str(payload, "backend", ctx)
        _require(backend in VALID_BACKENDS, f"{ctx}: invalid backend {backend!r}")
        frame = _require_uint(payload, "frame", ctx)
        flags = _require_int(payload, "flags", ctx, min_val=0, max_val=FLAG_ALL_MASK)
        active = _require_bool(payload, "active", ctx)
        suspended = _require_bool(payload, "suspended", ctx)
        focused = _require_bool(payload, "focused", ctx)
        generation = _require_uint(payload, "generation", ctx)
        _require(generation >= 1, f"{ctx}: input generation must be >= 1")
        pressed = _require_uint(payload, "pressed", ctx)
        captured = _require_uint(payload, "captured", ctx)
        width = _require_uint(payload, "width", ctx, max_val=_UINT32_MAX)
        height = _require_uint(payload, "height", ctx, max_val=_UINT32_MAX)
        device = _require_uint(payload, "device", ctx)
        target_gen = _require_uint(payload, "targetGeneration", ctx)
        _require(target_gen >= 1, f"{ctx}: targetGeneration must be >= 1")
        gpu_state = _require_uint(payload, "gpuState", ctx, max_val=GPU_STATE_STOPPING)
        vendor_hex, vendor_id = _require_hex_u32(payload, "vendor", ctx)
        adapter_hex, adapter_id = _require_hex_u32(payload, "adapter", ctx)

        if reject_software_adapter and (vendor_id != 0 or adapter_id != 0):
            _require((vendor_id, adapter_id) not in SOFTWARE_ADAPTERS,
                     f"{ctx}: software adapter rejected ({vendor_hex}:{adapter_hex})")

        if flags & FLAG_LOST:
            _require(active is False and suspended is True,
                     f"{ctx}: lost surface state (flags={flags}) must have active=false, suspended=true")
        if flags & FLAG_CANCEL:
            _require(pressed == 0 and captured == 0,
                     f"{ctx}: cancel state (flags={flags}) must clear pressed/captured masks")
        if active:
            _require(not suspended and focused,
                     f"{ctx}: active=true requires suspended=false and focused=true")
            _require((flags & FLAG_LOST) == 0 and (flags & FLAG_ACTIVE) == FLAG_ACTIVE,
                     f"{ctx}: active=true inconsistent with flags={flags}")
            _require(width > 0 and height > 0, f"{ctx}: active=true requires positive dimensions")
            _require(device >= 1, f"{ctx}: active=true requires device >= 1")
            _require(gpu_state == GPU_STATE_READY,
                     f"{ctx}: active=true requires gpuState={GPU_STATE_READY} (Ready), got {gpu_state}")
        else:
            _require(suspended is True, f"{ctx}: active=false requires suspended=true")

        return {
            "event": event,
            "line": line,
            "backend": backend,
            "frame": frame,
            "flags": flags,
            "active": active,
            "suspended": suspended,
            "focused": focused,
            "generation": generation,
            "pressed": pressed,
            "captured": captured,
            "width": width,
            "height": height,
            "device": device,
            "targetGeneration": target_gen,
            "gpuState": gpu_state,
            "vendor": vendor_hex,
            "vendorInt": vendor_id,
            "adapter": adapter_hex,
            "adapterInt": adapter_id,
        }

    if event == "input":
        frame = _require_uint(payload, "frame", ctx)
        serial = _require_uint(payload, "serial", ctx)
        _require(serial >= 1, f"{ctx}: input serial must be >= 1")
        kind = _require_int(payload, "kind", ctx, min_val=INPUT_PRESS, max_val=INPUT_UNCAPTURE)
        code = _require_int(payload, "code", ctx, min_val=0, max_val=1)
        _require(code == kind // 2, f"{ctx}: input code={code} must equal kind//2 ({kind // 2})")
        x = _require_int(payload, "x", ctx)
        y = _require_int(payload, "y", ctx)
        generation = _require_uint(payload, "generation", ctx)
        _require(generation >= 1, f"{ctx}: input generation must be >= 1")
        return {
            "event": event,
            "line": line,
            "frame": frame,
            "serial": serial,
            "kind": kind,
            "code": code,
            "x": x,
            "y": y,
            "generation": generation,
        }

    if event == "receipt":
        frame = _require_uint(payload, "frame", ctx)
        serial = _require_uint(payload, "serial", ctx)
        _require(serial >= 1, f"{ctx}: receipt serial must be >= 1")
        result = _require_int(payload, "result", ctx, min_val=INPUT_RESULT_CANCELLED, max_val=INPUT_RESULT_IGNORED)
        delivered_frame = _require_uint(payload, "deliveredFrame", ctx)
        if result == INPUT_RESULT_GAME:
            _require(delivered_frame >= 1 and delivered_frame <= frame,
                     f"{ctx}: Game receipt requires 1 <= deliveredFrame ({delivered_frame}) <= frame ({frame})")
        return {
            "event": event,
            "line": line,
            "frame": frame,
            "serial": serial,
            "result": result,
            "deliveredFrame": delivered_frame,
        }

    if event == "present":
        backend = _require_str(payload, "backend", ctx)
        _require(backend in VALID_BACKENDS, f"{ctx}: invalid backend {backend!r}")
        frame = _require_uint(payload, "frame", ctx)
        _require(frame >= 1, f"{ctx}: present frame must be >= 1")
        width = _require_uint(payload, "width", ctx, max_val=_UINT32_MAX)
        height = _require_uint(payload, "height", ctx, max_val=_UINT32_MAX)
        _require(width > 0 and height > 0, f"{ctx}: present requires positive width/height")
        elapsed_ns = _require_uint(payload, "elapsedNs", ctx)
        mount = _require_uint(payload, "mount", ctx)
        _require(mount >= 1, f"{ctx}: present mount must be >= 1")
        build = _require_hex64(payload, "build", ctx)
        revision = _require_hex64(payload, "revision", ctx)
        device = _require_uint(payload, "device", ctx)
        _require(device >= 1, f"{ctx}: present device must be >= 1")
        target_gen = _require_uint(payload, "targetGeneration", ctx)
        _require(target_gen >= 1, f"{ctx}: present targetGeneration must be >= 1")
        submission = _require_uint(payload, "submission", ctx)
        _require(submission >= 1, f"{ctx}: present submission must be >= 1")
        present_count = _require_uint(payload, "present", ctx)
        _require(present_count >= 1, f"{ctx}: present counter must be >= 1")
        outfit = _require_int(payload, "outfit", ctx, min_val=0, max_val=1)
        desired = _require_int(payload, "desired", ctx, min_val=0, max_val=1)
        r = _require_uint(payload, "r", ctx, max_val=255)
        g = _require_uint(payload, "g", ctx, max_val=255)
        b = _require_uint(payload, "b", ctx, max_val=255)
        a = _require_uint(payload, "a", ctx, max_val=255)
        managed = _require_bool(payload, "managed", ctx)
        counters = {
            name: _require_uint(payload, name, ctx, max_val=_UINT32_MAX if name.startswith("gc") else _UINT64_MAX)
            for name in ("sdkCalls", "batched", "copiedBytes", "managedBytes",
                         "gc0", "gc1", "gc2", "callbacks", "settled")
        }
        expected_rgba = (255, 0, 0, 255) if outfit == 0 else (0, 255, 0, 255)
        _require((r, g, b, a) == expected_rgba,
                 f"{ctx}: outfit={outfit} expected center pixel RGBA={expected_rgba}, got {(r, g, b, a)}")
        return {
            "event": event,
            "line": line,
            "backend": backend,
            "frame": frame,
            "width": width,
            "height": height,
            "elapsedNs": elapsed_ns,
            "mount": mount,
            "build": build,
            "revision": revision,
            "device": device,
            "targetGeneration": target_gen,
            "submission": submission,
            "present": present_count,
            "outfit": outfit,
            "desired": desired,
            "rgba": (r, g, b, a),
            "managed": managed,
            **counters,
        }

    # event == "release"
    backend = _require_str(payload, "backend", ctx)
    _require(backend in VALID_BACKENDS, f"{ctx}: invalid backend {backend!r}")
    frame = _require_uint(payload, "frame", ctx)
    status = _require_int(payload, "status", ctx, min_val=0, max_val=_UINT32_MAX)
    runtime_id = _require_uint(payload, "runtime", ctx, max_val=_UINT32_MAX)
    display = _require_bool(payload, "display", ctx)
    state_flag = _require_bool(payload, "state", ctx)
    game_frames = _require_uint(payload, "gameFrames", ctx)
    callbacks = _require_uint(payload, "callbacks", ctx)
    settled = _require_uint(payload, "settled", ctx)
    cancelled = _require_uint(payload, "cancelled", ctx)
    source_refs = _require_uint(payload, "sourceReferences", ctx)
    return {
        "event": event,
        "line": line,
        "backend": backend,
        "frame": frame,
        "status": status,
        "runtime": runtime_id,
        "display": display,
        "state": state_flag,
        "gameFrames": game_frames,
        "callbacks": callbacks,
        "settled": settled,
        "cancelled": cancelled,
        "sourceReferences": source_refs,
    }


def _check_gles3_isolation(
    vulkan_records: list[dict[str, Any]],
    android_events: list[dict[str, Any]],
) -> None:
    """Enforce strict GLES3 vs Vulkan isolation (ADR-0028): no NOVA_VULKAN and no backend=vulkan."""
    if vulkan_records:
        first_vk = vulkan_records[0]
        ready_val = first_vk["payload"].get("ready")
        if ready_val is False:
            raise Gles3LogVerifyError(
                f"ADR-0028 violation: failed NOVA_VULKAN negotiation at line {first_vk['line']} "
                "must not silently fall back to GLES3"
            )
        raise Gles3LogVerifyError(
            f"GLES3 backend isolation violation: unexpected NOVA_VULKAN record at line {first_vk['line']}"
        )
    vk_android = [ev for ev in android_events if ev.get("backend") == "vulkan"]
    if vk_android:
        first_bad = vk_android[0]
        raise Gles3LogVerifyError(
            f"GLES3 backend isolation violation: unexpected backend='vulkan' at line {first_bad['line']} "
            f"(event={first_bad['event']})"
        )


def _driver_strings(event: dict, label: str) -> dict[str, str]:
    _require_exact_keys(event, GLES3_CONTEXT_KEYS, label)
    _require(event["backend"] == "gles3" and event["realEgl"] is True and event["pbuffer"] is False,
             f"{label}: expected real GLES3 window EGL context")
    identity = {}
    for name, capacity in (("vendor", 128), ("renderer", 256), ("version", 128)):
        raw = _require_str(event, name + "Hex", label)
        _require(len(raw) < capacity * 2 and re.fullmatch(r"(?:[0-9a-f]{2})+", raw),
                 f"{label}: invalid {name}Hex")
        try:
            value = bytes.fromhex(raw).decode("utf-8")
        except UnicodeDecodeError as exc:
            raise Gles3LogVerifyError(f"{label}: invalid {name} encoding") from exc
        _require(value.strip() and value.isprintable(), f"{label}: empty or invalid {name}")
        _require(not any(token in value.casefold() for token in
                         ("swiftshader", "llvmpipe", "lavapipe", "softpipe", "software rasterizer",
                          "android emulator", "novamockgles3", "contract driver")),
                 f"{label}: software or mock GLES3 context")
        identity[name] = value
    _require(re.match(r"^OpenGL ES 3\.\d+\b", identity["version"]), f"{label}: invalid GLES3 version")
    return identity


def verify_gles3_contexts(text: str, *, launches: int = 2, required: bool = False) -> dict | None:
    """Bind real EGL opens to the owning thread, device generation and NOVA_ANDROID surface.

    Old APKs expose only numeric adapter fields (often both zero). Never infer
    a renderer from these, or treat a partial context sequence as a legacy log.
    """
    if "NOVA_GLES3" not in text:
        _require(not required, "missing NOVA_GLES3 context evidence")
        return None
    lines = text.splitlines()
    identity = owner = pending = None
    processes = set()
    started = False
    current_device = opens = 0
    for rec in parse_log_stream(text):
        number = rec["line"]
        label = f"line {number} {rec['stream']}"
        header = _CONTEXT_HEADER.match(lines[number - 1])
        graphics = rec["stream"] == "NOVA_GLES3"
        _require(header and header[4] == rec["stream"] and header[3] == ("NovaGraphics" if graphics else "NovaAndroid"),
                 f"{label}: unscoped or foreign context log")
        thread = (header[1], header[2])
        event = rec["payload"]
        if owner is None:
            _require(graphics and thread[0] not in processes, f"{label}: missing GLES3 startup or reused process")
            owner = thread
            processes.add(thread[0])
        _require(owner == thread, f"{label}: GLES3 process/thread mismatch")
        if graphics:
            _require(pending is None, f"{label}: duplicate GLES3 context")
            driver = _driver_strings(event, label)
            if identity is None:
                identity = driver
            _require(driver == identity, f"{label}: GLES3 driver changed")
            pending = tuple(_require_int(event, k, label, min_val=1, max_val=_UINT64_MAX)
                            for k in ("targetGeneration", "width", "height"))
            opens += 1
            continue
        name = event.get("event")
        if name == "application":
            _require(not started and pending is not None, f"{label}: unexpected application")
            started = True
            continue
        _require(started, f"{label}: missing application")
        if name == "state":
            new_device = _require_uint(event, "device", label)
            if pending is not None:
                _require(new_device > current_device and _require_uint(event, "gpuState", label) == GPU_STATE_READY
                         and pending == tuple(_require_uint(event, k, label)
                                              for k in ("targetGeneration", "width", "height")),
                         f"{label}: GLES3 context does not match new device and surface")
                current_device, pending = new_device, None
            elif new_device:
                _require(new_device == current_device, f"{label}: device changed without GLES3 context")
        else:
            _require(pending is None, f"{label}: missing state for GLES3 context")
            if name == "release":
                _require(opens >= (2 if len(processes) == 1 else 1), f"{label}: missing GLES3 recovery context")
                owner, started, current_device, opens = None, False, 0, 0
    _require(identity is not None and owner is None and len(processes) == launches,
             "incomplete GLES3 context evidence")
    return identity


def verify_gles3_log(
    text: str,
    *,
    expected_profile: str | None = None,
    expected_language: str | None = None,
    expected_build_id: str | None = None,
    expected_revisions: tuple[str, str] | None = None,
    reject_software_adapter: bool = True,
    require_post_recovery_touch: bool = True,
    require_context: bool = False,
) -> dict[str, Any]:
    """Verify a complete Android GLES3 physical-run NOVA_ANDROID log stream."""
    if expected_profile is not None:
        _require(expected_profile in ("development", "shipping"), f"invalid expected_profile: {expected_profile!r}")
    if expected_language is not None:
        _require(expected_language in ("native", "managed"), f"invalid expected_language: {expected_language!r}")
    if expected_build_id is not None:
        _require(_HEX64_RE.fullmatch(expected_build_id) is not None, f"invalid expected_build_id: {expected_build_id!r}")
    if expected_revisions is not None:
        _require(
            len(expected_revisions) == 2
            and all(_is_str(r) and _HEX64_RE.fullmatch(r) is not None for r in expected_revisions)
            and expected_revisions[0] != expected_revisions[1],
            "expected_revisions must be two distinct 64-char hex digests",
        )

    raw_records = parse_log_stream(text)
    _require(bool(raw_records), "no NOVA_ANDROID records found in log stream")

    vulkan_records: list[dict[str, Any]] = []
    android_events: list[dict[str, Any]] = []

    for rec in raw_records:
        if rec["stream"] == "NOVA_VULKAN":
            vulkan_records.append(rec)
        elif rec["stream"] == "NOVA_ANDROID":
            android_events.append(
                _validate_android_event(rec["payload"], rec["line"], reject_software_adapter=reject_software_adapter)
            )

    # 1. Strict GLES3 vs Vulkan isolation
    _check_gles3_isolation(vulkan_records, android_events)
    context = verify_gles3_contexts(text, launches=1, required=require_context)
    _require(bool(android_events), "no NOVA_ANDROID events found in log stream")

    # 2. Walk chronological timeline to verify lifecycle invariants
    app_evt: dict[str, Any] | None = None
    release_evt: dict[str, Any] | None = None

    surface_active = False
    surface_lost = False
    surface_width = 0
    surface_height = 0
    initial_dims: tuple[int, int] | None = None
    initial_target_gen: int | None = None
    prev_active_target_gen = 0
    max_target_gen = 0
    last_device = 0
    last_input_gen = 0
    last_input_serial = 0
    inputs_by_serial: dict[int, dict[str, Any]] = {}
    receipted_serials: set[int] = set()
    adapter_identity: tuple[int, int] | None = None
    adapter_hex_pair: tuple[str, str] = ("0x0", "0x0")

    touch_captures = 0
    touch_uncaptures = 0
    game_delivered_captures = 0

    cancel_verified = False
    cancel_gen_before: int | None = None
    cancel_gen_after: int | None = None
    cancel_min_gen = 0

    rotated_dims: tuple[int, int] | None = None
    rotation_state_seen = False
    rotation_present_verified = False

    loss_seen = False
    device_before_loss: int | None = None
    target_gen_before_loss: int | None = None
    recovery_state_seen = False
    device_after_recovery: int | None = None
    target_gen_after_recovery: int | None = None
    recovery_present_verified = False
    post_recovery_capture_serial: int | None = None
    post_recovery_capture_delivered = False
    post_recovery_outfit_before: int | None = None
    post_recovery_present_verified = False

    present_count = 0
    last_present: dict[str, Any] | None = None
    content_build: str | None = None
    revisions_by_outfit: dict[int, str] = {}

    for item in android_events:
        line = item["line"]
        event = item["event"]
        _require(release_evt is None, f"line {line}: NOVA_ANDROID event {event!r} emitted after release")

        if event == "application":
            _require(app_evt is None, f"line {line}: duplicate application event")
            _require(item["status"] == 0, f"line {line}: application startup failed with status={item['status']}")
            _require(item["runtime"] >= 1 and item["generation"] >= 1,
                     f"line {line}: application requires non-zero runtime/generation")
            if expected_profile is not None:
                want_dev = expected_profile == "development"
                _require(item["development"] is want_dev,
                         f"line {line}: expected profile={expected_profile}, got development={item['development']}")
            if expected_language is not None:
                want_managed = expected_language == "managed"
                _require(item["managed"] is want_managed,
                         f"line {line}: expected language={expected_language}, got managed={item['managed']}")
            if expected_build_id is not None:
                _require(item["appBuildId"] == expected_build_id, f"line {line}: appBuildId mismatch")
            app_evt = item
            continue

        _require(app_evt is not None, f"line {line}: {event!r} event appeared before application event")

        if event == "state":
            _require(item["targetGeneration"] >= max_target_gen,
                     f"line {line}: targetGeneration regressed ({item['targetGeneration']} < {max_target_gen})")
            max_target_gen = item["targetGeneration"]
            if item["device"] > 0:
                _require(item["device"] >= last_device,
                         f"line {line}: device generation regressed ({item['device']} < {last_device})")
            if item["gpuState"] == GPU_STATE_READY:
                pair = (item["vendorInt"], item["adapterInt"])
                if adapter_identity is None:
                    adapter_identity = pair
                    adapter_hex_pair = (item["vendor"], item["adapter"])
                else:
                    _require(
                        pair == adapter_identity,
                        f"line {line}: state vendor/adapter ({item['vendor']}/{item['adapter']}) changed from "
                        f"{adapter_hex_pair[0]}/{adapter_hex_pair[1]}",
                    )
            _require(item["generation"] >= last_input_gen,
                     f"line {line}: input generation regressed ({item['generation']} < {last_input_gen})")

            # Track explicit touch cancel recovery (distinct from surface-loss FLAG_LOST | FLAG_CANCEL)
            if (
                (item["flags"] & FLAG_CANCEL)
                and not (item["flags"] & FLAG_LOST)
                and not cancel_verified
                and last_input_gen >= 1
            ):
                if item["generation"] > last_input_gen and item["pressed"] == 0 and item["captured"] == 0:
                    cancel_verified = True
                    cancel_gen_before = last_input_gen
                    cancel_gen_after = item["generation"]
                    cancel_min_gen = item["generation"]

            last_input_gen = item["generation"]

            if item["flags"] & FLAG_LOST:
                if not loss_seen and last_device >= 1:
                    loss_seen = True
                    device_before_loss = last_device
                    target_gen_before_loss = item["targetGeneration"]
                surface_lost = True
                surface_active = False
            else:
                if surface_lost and item["active"]:
                    _require(device_before_loss is not None and item["device"] > device_before_loss,
                             f"line {line}: surface recovery must advance device generation "
                             f"(before={device_before_loss}, after={item['device']})")
                    _require(target_gen_before_loss is not None and item["targetGeneration"] > target_gen_before_loss,
                             f"line {line}: surface recovery must advance targetGeneration "
                             f"(before={target_gen_before_loss}, after={item['targetGeneration']})")
                    surface_lost = False
                    recovery_state_seen = True
                    device_after_recovery = item["device"]
                    target_gen_after_recovery = item["targetGeneration"]
                elif not surface_lost:
                    surface_active = item["active"]

                if item["active"]:
                    surface_active = True
                    next_dims = (item["width"], item["height"])
                    if surface_width > 0 and next_dims != (surface_width, surface_height):
                        _require(
                            item["targetGeneration"] > prev_active_target_gen,
                            f"line {line}: surface resize/rotation {surface_width}x{surface_height} -> "
                            f"{next_dims[0]}x{next_dims[1]} must advance targetGeneration "
                            f"(got {item['targetGeneration']} <= {prev_active_target_gen})",
                        )
                    surface_width, surface_height = next_dims
                    prev_active_target_gen = item["targetGeneration"]
                    if initial_dims is None:
                        initial_dims = (surface_width, surface_height)
                        initial_target_gen = item["targetGeneration"]
                    elif (
                        not rotation_state_seen
                        and initial_dims[0] != initial_dims[1]
                        and surface_width != surface_height
                        and (surface_width > surface_height) != (initial_dims[0] > initial_dims[1])
                        and initial_target_gen is not None
                        and item["targetGeneration"] > initial_target_gen
                    ):
                        rotation_state_seen = True
                        rotated_dims = (surface_width, surface_height)

            if item["device"] > 0:
                last_device = item["device"]
            continue

        if event == "input":
            _require(not surface_lost, f"line {line}: input accepted while surface is lost")
            _require(surface_active, f"line {line}: input accepted while host is inactive")
            _require(item["serial"] > last_input_serial,
                     f"line {line}: input serial must strictly increase ({item['serial']} <= {last_input_serial})")
            _require(item["generation"] >= last_input_gen,
                     f"line {line}: stale input generation ({item['generation']} < {last_input_gen})")
            if cancel_min_gen:
                _require(item["generation"] >= cancel_min_gen,
                         f"line {line}: post-cancel input reused retired generation {item['generation']} < {cancel_min_gen}")
            if item["kind"] == INPUT_CAPTURE:
                _require(0 <= item["x"] < surface_width and 0 <= item["y"] < surface_height,
                         f"line {line}: touch capture ({item['x']},{item['y']}) outside {surface_width}x{surface_height}")
                touch_captures += 1
                if recovery_present_verified and post_recovery_capture_serial is None:
                    post_recovery_capture_serial = item["serial"]
                    if last_present is not None:
                        post_recovery_outfit_before = last_present["outfit"]
            elif item["kind"] == INPUT_UNCAPTURE:
                touch_uncaptures += 1
            last_input_serial = item["serial"]
            last_input_gen = item["generation"]
            inputs_by_serial[item["serial"]] = item
            continue

        if event == "receipt":
            serial = item["serial"]
            _require(serial in inputs_by_serial, f"line {line}: receipt references unknown input serial {serial}")
            _require(serial not in receipted_serials, f"line {line}: duplicate receipt for input serial {serial}")
            receipted_serials.add(serial)
            src_input = inputs_by_serial[serial]
            if item["result"] == INPUT_RESULT_GAME and src_input["kind"] == INPUT_CAPTURE:
                game_delivered_captures += 1
                if post_recovery_capture_serial == serial:
                    post_recovery_capture_delivered = True
            continue

        if event == "present":
            _require(not surface_lost, f"line {line}: present emitted while surface is lost")
            _require(item["managed"] is app_evt["managed"],
                     f"line {line}: present.managed disagrees with application.managed")
            if surface_width > 0 and surface_height > 0:
                _require(item["width"] == surface_width and item["height"] == surface_height,
                         f"line {line}: present extent {item['width']}x{item['height']} disagrees with active surface "
                         f"{surface_width}x{surface_height}")
            _require(item["device"] >= last_device,
                     f"line {line}: present device generation regressed ({item['device']} < {last_device})")
            _require(item["targetGeneration"] >= max_target_gen,
                     f"line {line}: present targetGeneration regressed ({item['targetGeneration']} < {max_target_gen})")
            last_device = item["device"]
            max_target_gen = item["targetGeneration"]

            if last_present is not None:
                _require(item["frame"] > last_present["frame"],
                         f"line {line}: present frame must strictly increase ({item['frame']} <= {last_present['frame']})")
                _require(item["present"] > last_present["present"],
                         f"line {line}: present count must strictly increase ({item['present']} <= {last_present['present']})")
                _require(item["mount"] >= last_present["mount"],
                         f"line {line}: present mount regressed ({item['mount']} < {last_present['mount']})")
                for counter in ("sdkCalls", "batched", "copiedBytes", "managedBytes",
                                "gc0", "gc1", "gc2", "callbacks", "settled"):
                    _require(item[counter] >= last_present[counter],
                             f"line {line}: present counter {counter} regressed ({item[counter]} < {last_present[counter]})")

            if content_build is None:
                content_build = item["build"]
            else:
                _require(item["build"] == content_build, f"line {line}: content buildId changed mid-run")

            outfit = item["outfit"]
            prev_rev = revisions_by_outfit.get(outfit)
            if prev_rev is None:
                revisions_by_outfit[outfit] = item["revision"]
            else:
                _require(prev_rev == item["revision"],
                         f"line {line}: outfit={outfit} content revision changed mid-run")

            if initial_dims is None:
                initial_dims = (item["width"], item["height"])
                initial_target_gen = item["targetGeneration"]

            if rotation_state_seen and rotated_dims is not None and not rotation_present_verified:
                if (
                    item["width"] == rotated_dims[0]
                    and item["height"] == rotated_dims[1]
                    and initial_target_gen is not None
                    and item["targetGeneration"] > initial_target_gen
                ):
                    rotation_present_verified = True

            if recovery_state_seen and device_after_recovery is not None and not recovery_present_verified:
                if (
                    item["device"] >= device_after_recovery
                    and target_gen_after_recovery is not None
                    and item["targetGeneration"] >= target_gen_after_recovery
                ):
                    recovery_present_verified = True

            if (
                post_recovery_capture_delivered
                and device_after_recovery is not None
                and item["device"] >= device_after_recovery
                and not post_recovery_present_verified
            ):
                if post_recovery_outfit_before is None or item["outfit"] != post_recovery_outfit_before:
                    post_recovery_present_verified = True

            present_count += 1
            last_present = item
            continue

        if event == "release":
            _require(item["status"] == 0, f"line {line}: release failed with status={item['status']}")
            _require(item["runtime"] == 0, f"line {line}: leaked runtime token at release ({item['runtime']})")
            _require(item["display"] is False, f"line {line}: leaked display at release")
            _require(item["state"] is False, f"line {line}: leaked state at release")
            _require(item["sourceReferences"] == 0,
                     f"line {line}: leaked sourceReferences={item['sourceReferences']} at release (expected 0)")
            _require(item["gameFrames"] >= 1, f"line {line}: release reported zero gameFrames")
            if last_present is not None:
                _require(item["frame"] >= last_present["frame"],
                         f"line {line}: release frame ({item['frame']}) < last present frame ({last_present['frame']})")
                _require(item["gameFrames"] >= last_present["frame"],
                         f"line {line}: release gameFrames ({item['gameFrames']}) < last present frame")
                _require(item["callbacks"] >= last_present["callbacks"],
                         f"line {line}: release callbacks regressed")
                _require(item["settled"] >= last_present["settled"],
                         f"line {line}: release settled regressed")
            release_evt = item
            continue

    # 3. Final completeness assertions
    _require(app_evt is not None, "missing application event")
    _require(present_count >= 2, f"expected at least 2 present events, got {present_count}")
    _require(set(revisions_by_outfit.keys()) == {0, 1},
             "GLES3 run must render both outfit 0 (red) and outfit 1 (green)")
    _require(revisions_by_outfit[0] != revisions_by_outfit[1],
             "outfit 0 and outfit 1 must correspond to distinct p/q content revisions")
    if expected_revisions is not None:
        _require(set(revisions_by_outfit.values()) == set(expected_revisions),
                 "rendered content revisions do not match expected p/q revisions")
    _require(touch_captures >= 1 and touch_uncaptures >= 1 and game_delivered_captures >= 1,
             "missing verified touch capture/uncapture input and game receipt")
    _require(cancel_verified, "missing verified touch cancel recovery with input generation advance")
    _require(rotation_state_seen and rotation_present_verified,
             "missing verified orientation rotation with targetGeneration advance and rotated present")
    _require(
        loss_seen
        and recovery_state_seen
        and recovery_present_verified
        and device_before_loss is not None
        and device_after_recovery is not None
        and device_after_recovery > device_before_loss,
        "missing verified surface-loss recovery with device generation advance",
    )
    if require_post_recovery_touch:
        _require(
            post_recovery_capture_delivered and post_recovery_present_verified,
            "missing verified post-recovery touch input and color-change present",
        )
    _require(release_evt is not None, "missing clean release event (sourceReferences=0)")

    return {
        "schema": "nova.platform.android.gles3_log_verdict.v1",
        "status": "PASSED",
        "mode": "run",
        "backend": "gles3",
        "gles3": {
            "vulkanRecords": 0,
            "vendor": adapter_hex_pair[0],
            "adapter": adapter_hex_pair[1],
            **({"context": context} if context is not None else {}),
        },
        "application": {
            "appBuildId": app_evt["appBuildId"],
            "profile": "development" if app_evt["development"] else "shipping",
            "language": "managed" if app_evt["managed"] else "native",
            "abi": app_evt["abi"],
            "runtime": app_evt["runtime"],
            "generation": app_evt["generation"],
        },
        "lifecycle": {
            "presents": present_count,
            "touchCaptures": touch_captures,
            "touchUncaptures": touch_uncaptures,
            "gameDeliveredCaptures": game_delivered_captures,
            "cancelGenerationBefore": cancel_gen_before,
            "cancelGenerationAfter": cancel_gen_after,
            "initialDimensions": list(initial_dims),
            "rotatedDimensions": list(rotated_dims),
            "deviceBeforeLoss": device_before_loss,
            "deviceAfterRecovery": device_after_recovery,
            "maxTargetGeneration": max_target_gen,
            "contentBuild": content_build,
            "revisions": [revisions_by_outfit[0], revisions_by_outfit[1]],
            "sourceReferences": release_evt["sourceReferences"],
        },
    }


def verify_gles3_rejection(
    text: str,
    *,
    expected_status: int | None = None,
) -> dict[str, Any]:
    """Verify an explicit Android GLES3 startup rejection stream (zero Vulkan fallback/presents)."""
    if expected_status is not None:
        _require(_is_int(expected_status) and expected_status > 0,
                 f"expected_status must be positive integer, got {expected_status!r}")

    raw_records = parse_log_stream(text)
    _require(bool(raw_records), "no NOVA_ANDROID records found in rejection log")

    vulkan_records: list[dict[str, Any]] = []
    android_events: list[dict[str, Any]] = []
    for rec in raw_records:
        if rec["stream"] == "NOVA_VULKAN":
            vulkan_records.append(rec)
        else:
            android_events.append(_validate_android_event(rec["payload"], rec["line"], reject_software_adapter=False))

    _check_gles3_isolation(vulkan_records, android_events)

    presents = [ev for ev in android_events if ev["event"] == "present"]
    _require(not presents, f"rejected GLES3 run must emit zero present events, got {len(presents)}")

    apps = [ev for ev in android_events if ev["event"] == "application"]
    _require(len(apps) == 1, f"expected 1 application rejection event, got {len(apps)}")
    app_evt = apps[0]
    _require(app_evt["status"] != 0, "rejected GLES3 application event must report non-zero status")
    if expected_status is not None:
        _require(app_evt["status"] == expected_status,
                 f"expected application status={expected_status}, got {app_evt['status']}")

    return {
        "schema": "nova.platform.android.gles3_log_verdict.v1",
        "status": "PASSED_EXPLICIT_REJECTION",
        "mode": "rejection",
        "backend": "gles3",
        "vulkanRecords": 0,
        "rejection": {
            "applicationStatus": app_evt["status"],
            "profile": "development" if app_evt["development"] else "shipping",
            "language": "managed" if app_evt["managed"] else "native",
            "appBuildId": app_evt["appBuildId"],
        },
    }


def _check_plain(path: Path) -> None:
    """Reject symlinks, Windows reparse points/junctions, and non-regular files."""
    try:
        st = path.lstat()
    except OSError as exc:
        raise Gles3LogVerifyError(f"missing or unreadable path: {path} ({exc})") from exc
    if stat.S_ISLNK(st.st_mode) or (
        getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise Gles3LogVerifyError(f"linked or reparse entry rejected: {path}")
    if not stat.S_ISREG(st.st_mode):
        raise Gles3LogVerifyError(f"expected regular file: {path}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", type=Path, required=True, help="Path to captured Android logcat text file")
    parser.add_argument("--mode", choices=("run", "rejection"), default="run")
    parser.add_argument("--expected-profile", choices=("development", "shipping"))
    parser.add_argument("--expected-language", choices=("native", "managed"))
    parser.add_argument("--expected-build-id")
    parser.add_argument("--expected-status", type=int)
    parser.add_argument("--allow-software-adapter", action="store_true")
    parser.add_argument("--require-gles3-context", action="store_true", help="require driver records for each EGL open")
    parser.add_argument("--out", type=Path, help="Optional path to write JSON verdict (must not exist)")
    args = parser.parse_args(argv)

    try:
        _check_plain(args.log)
        text = args.log.read_text(encoding="utf-8")
        if args.mode == "run":
            result = verify_gles3_log(
                text,
                expected_profile=args.expected_profile,
                expected_language=args.expected_language,
                expected_build_id=args.expected_build_id,
                reject_software_adapter=not args.allow_software_adapter,
                require_context=args.require_gles3_context,
            )
        else:
            _require(not args.require_gles3_context, "context verification requires run mode")
            result = verify_gles3_rejection(text, expected_status=args.expected_status)

        rendered = json.dumps(result, indent=2, sort_keys=True) + "\n"
        if args.out is not None:
            _require(not os.path.lexists(args.out), f"refusing to overwrite existing output: {args.out}")
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(rendered, encoding="utf-8")
        print(rendered, end="")
        return 0
    except Gles3LogVerifyError as exc:
        print(f"Android GLES3 log verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
