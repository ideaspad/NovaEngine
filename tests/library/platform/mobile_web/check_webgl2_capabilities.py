"""Pure-Python 3.11+ verifier for mobile WebGL2 capabilities, context lifecycle,
memory-pressure bounds, and iOS Safari first-gesture audio-unlock telemetry.

Built for SPEC-010 LBSHIP-05 mobile browser acceptance (Android Chrome and
iOS Safari). Enforces strict JSON parsing (duplicate-key and NaN/Infinity
rejection), strict int-vs-bool typing, pre-.resolve() symlink/reparse-point
rejection, and Windows drive-relative path rejection.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_mobile as vm  # noqa: E402

REPORT_SCHEMA = "nova.platform.mobile_web.webgl2_capabilities.v1"
MANIFEST_SCHEMA = "nova.platform.mobile_web.webgl2_manifest.v1"
VERDICT_SCHEMA = "nova.platform.mobile_web.webgl2_verdict.v1"
MANIFEST_VERDICT_SCHEMA = "nova.platform.mobile_web.webgl2_manifest_verdict.v1"

VALID_TARGETS = ("android-chrome", "ios-safari")
VALID_PACKAGES = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)

# Minimum WebGL2 mobile capability baselines (WebGL 2.0 / OpenGL ES 3.0)
MIN_MAX_TEXTURE_SIZE = 4096
MAX_SANE_TEXTURE_SIZE = 65536
MIN_MAX_CUBE_MAP_TEXTURE_SIZE = 4096
MIN_MAX_RENDERBUFFER_SIZE = 4096
MIN_MAX_VIEWPORT_DIM = 4096
MIN_MAX_COMBINED_TEXTURE_UNITS = 32
MIN_MAX_TEXTURE_IMAGE_UNITS = 16
MIN_MAX_VERTEX_ATTRIBS = 16
MIN_MAX_VARYING_VECTORS = 15
MIN_MAX_UNIFORM_BUFFER_BINDINGS = 24
MIN_MAX_COLOR_ATTACHMENTS = 4
MIN_MAX_DRAW_BUFFERS = 4
MIN_MAX_SAMPLES = 4
MIN_MAX_3D_TEXTURE_SIZE = 256
MIN_MAX_ARRAY_TEXTURE_LAYERS = 256

# Mobile OOM / memory-pressure ceilings
MAX_WASM_PEAK_BYTES_NATIVE = 128 * 1024 * 1024
MAX_WASM_PEAK_BYTES_MANAGED = 256 * 1024 * 1024
MAX_WASM_RECOVERY_GROWTH_BYTES = 32 * 1024 * 1024
MAX_JS_HEAP_PEAK_BYTES = 256 * 1024 * 1024
MAX_GPU_TRACKED_PEAK_BYTES = 128 * 1024 * 1024
MAX_RECOVERY_DURATION_MS = 10_000.0
MAX_AUDIO_UNLOCK_LATENCY_MS = 2_000.0
MIN_AUDIO_SAMPLE_RATE = 8_000
MAX_AUDIO_SAMPLE_RATE = 192_000

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_RELATIVE_RE = re.compile(r"^[A-Za-z]:(?![\\/])")

_VALID_POWER_PREFERENCES = ("default", "high-performance", "low-power")
_VALID_LOSS_TRIGGERS = ("WEBGL_lose_context", "os_background_reclaim")
_VALID_PRESSURE_LEVELS = ("nominal", "moderate", "critical", "jetsam-warning", "low-memory")
_VALID_AUDIO_APIS = ("AudioContext", "webkitAudioContext")
_VALID_AUDIO_GESTURES = ("touchstart", "touchend", "pointerdown", "pointerup", "click")
_VALID_INTERRUPTED_STATES = ("interrupted", "suspended")
_VALID_STOPPED_AUDIO_STATES = ("closed", "suspended")
_LIFECYCLE_PHASE_ORDER = (
    "lost",
    "suspended",
    "restored",
    "rebound",
    "presented",
    "input_verified",
    "released",
)

_EXTRA_SOFTWARE_OR_SIM_RENDERERS = (
    "apple software",
    "paravirtual",
    "simulator",
    "emulator",
    "swiftshader",
    "llvmpipe",
    "softpipe",
    "mesa offscreen",
    "microsoft basic render",
    "software rasterizer",
)

_NON_SAFARI_IOS_UA_TOKENS = (
    "crios/",
    "fxios/",
    "edgios/",
    "opios/",
    "chrome/",
    "firefox/",
    "duckduckgo/",
    "gsa/",
)


class WebGL2CapabilityError(vm.MobileWebError):
    """Raised when mobile WebGL2 capability, lifecycle, memory, or audio checks fail."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise WebGL2CapabilityError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_number(value: object) -> bool:
    return type(value) in (int, float) and math.isfinite(value)


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def reject_drive_relative_path(raw_path: str | os.PathLike[str], label: str = "path") -> None:
    """Reject Windows drive-relative paths (e.g. 'C:foo.json') and NUL bytes."""
    text = os.fspath(raw_path)
    _require(isinstance(text, str) and bool(text.strip()), f"empty {label} rejected")
    _require("\x00" not in text, f"NUL byte in {label} rejected")
    _require(_DRIVE_RELATIVE_RE.match(text) is None,
             f"Windows drive-relative {label} rejected: {text!r}")


def check_plain_entry(path: Path) -> None:
    """Verify an un-resolved path is a plain file/dir (no symlink or Windows reparse point)."""
    reject_drive_relative_path(path)
    try:
        st = path.lstat()
    except OSError as exc:
        raise WebGL2CapabilityError(f"cannot stat path {path}: {exc}") from exc
    if stat.S_ISLNK(st.st_mode) or (
        getattr(st, "st_file_attributes", 0)
        & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise WebGL2CapabilityError(f"linked or reparse entry rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise WebGL2CapabilityError(f"unsupported file type: {path}")


def resolve_safe_member_path(base_dir: Path, raw_member: object) -> Path:
    """Resolve a manifest-relative path under base_dir, blocking escapes, drive paths, and links."""
    _require(_is_str(raw_member) and bool(raw_member), "manifest member file path must be a non-empty string")
    _require("\x00" not in raw_member, f"NUL byte in member path rejected: {raw_member!r}")
    _require("\\" not in raw_member, f"backslash in relative member path rejected: {raw_member!r}")
    _require(":" not in raw_member, f"drive or colon in relative member path rejected: {raw_member!r}")
    low = raw_member.casefold()
    _require("%2e" not in low and "%2f" not in low and "%5c" not in low,
             f"percent-encoded path traversal rejected: {raw_member!r}")
    _require(not raw_member.startswith("/"), f"absolute member path rejected: {raw_member!r}")
    rel_path = Path(raw_member)
    _require(not rel_path.drive and not rel_path.is_absolute(),
             f"drive-qualified or absolute member path rejected: {raw_member!r}")
    parts = raw_member.split("/")
    _require(all(part not in ("", ".", "..") for part in parts),
             f"path traversal or empty segment rejected: {raw_member!r}")

    # Check base_dir BEFORE resolving
    check_plain_entry(base_dir)
    _require(base_dir.is_dir(), f"manifest base directory is not a directory: {base_dir}")
    resolved_base = base_dir.resolve()
    check_plain_entry(resolved_base)

    # Check every intermediate component BEFORE resolving the final path
    cursor = base_dir
    for part in parts:
        cursor = cursor / part
        check_plain_entry(cursor)

    resolved_target = cursor.resolve()
    check_plain_entry(resolved_target)
    _require(resolved_target.is_relative_to(resolved_base),
             f"member path escapes base directory: {raw_member!r}")
    _require(resolved_target.is_file(), f"member path is not a regular file: {raw_member!r}")
    return resolved_target


def loads_strict_json(raw: bytes | str, label: str = "JSON") -> Any:
    """Parse JSON while rejecting duplicate keys, NaN, Infinity, and -Infinity."""
    try:
        text = raw.decode("utf-8") if isinstance(raw, bytes) else raw
    except UnicodeDecodeError as exc:
        raise WebGL2CapabilityError(f"invalid UTF-8 in {label}: {exc}") from exc

    def _reject_constant(token: str) -> Any:
        raise WebGL2CapabilityError(f"non-standard JSON constant {token!r} rejected in {label}")

    def _unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for key, value in pairs:
            if key in obj:
                raise WebGL2CapabilityError(f"duplicate JSON key {key!r} in {label}")
            obj[key] = value
        return obj

    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_pairs,
            parse_constant=_reject_constant,
        )
    except json.JSONDecodeError as exc:
        raise WebGL2CapabilityError(f"invalid JSON in {label}: {exc}") from exc


def load_pinned_json(path: Path, expected_sha256: str) -> dict[str, Any]:
    """Check pre-.resolve() path safety, verify exact SHA-256, and strictly parse JSON object."""
    _require(_is_digest(expected_sha256), f"invalid sha256 pin for {path}")
    check_plain_entry(path)
    resolved = path.resolve()
    check_plain_entry(resolved)
    _require(resolved.is_file(), f"missing regular file: {path}")
    raw = resolved.read_bytes()
    actual = sha256_bytes(raw)
    _require(actual == expected_sha256,
             f"digest mismatch for {path}: expected {expected_sha256}, got {actual}")
    parsed = loads_strict_json(raw, str(path))
    _require(isinstance(parsed, dict), f"expected JSON object in {path}")
    return parsed


def _verify_mobile_environment(target: str, env: object) -> dict[str, Any]:
    _require(target in VALID_TARGETS, f"unsupported browserTarget: {target!r}")
    _require(isinstance(env, dict), "environment must be an object")
    if "webdriver" in env:
        _require(_is_bool(env["webdriver"]) and env["webdriver"] is False,
                 "automated webdriver browser rejected")
    try:
        summary = vm._verify_device_environment(target, env)
    except vm.MobileWebError as exc:
        raise WebGL2CapabilityError(str(exc)) from exc

    renderer = env["webglRenderer"]
    ren_low = renderer.casefold()
    for bad in _EXTRA_SOFTWARE_OR_SIM_RENDERERS:
        _require(bad not in ren_low, f"simulator or software WebGL renderer rejected: {renderer!r}")

    ua = env["userAgent"]
    ua_low = ua.casefold()
    browser_ver_low = env["browserVersion"].casefold()
    if target == "ios-safari":
        for bad in _NON_SAFARI_IOS_UA_TOKENS:
            _require(bad not in ua_low, f"non-Safari iOS browser rejected: {bad}")
        _require("safari" in browser_ver_low and not any(
            tok in browser_ver_low for tok in ("chrome", "crios", "firefox", "fxios", "edge", "simulator")
        ), f"ios-safari requires Safari browserVersion, got: {env['browserVersion']!r}")
        _require(env["platform"].strip() in ("iPhone", "iPad"),
                 f"ios-safari requires navigator.platform iPhone/iPad, got: {env['platform']!r}")
        _require("simulator" not in ua_low and "simulator" not in env["osVersion"].casefold(),
                 "iOS Simulator rejected")
    else:
        _require("chrome" in browser_ver_low and "headless" not in browser_ver_low
                 and "firefox" not in browser_ver_low and "edge" not in browser_ver_low,
                 f"android-chrome requires Chrome browserVersion, got: {env['browserVersion']!r}")
    return summary


def verify_webgl2_capabilities_block(caps: object) -> dict[str, Any]:
    """Validate WebGL2 context version, hardware limits, attributes, and required extensions."""
    _require(isinstance(caps, dict), "capabilities must be an object")
    _require(caps.get("contextType") == "webgl2",
             f"WebGL2 context required (no WebGL1 fallback), got: {caps.get('contextType')!r}")

    version = caps.get("version")
    _require(_is_str(version) and version.strip().startswith("WebGL 2.0"),
             f"expected WebGL 2.0 version string, got: {version!r}")

    glsl = caps.get("shadingLanguageVersion")
    _require(_is_str(glsl) and glsl.strip().startswith("WebGL GLSL ES 3.00"),
             f"expected WebGL GLSL ES 3.00 shadingLanguageVersion, got: {glsl!r}")

    _require(_is_bool(caps.get("isFallbackSoftware")) and caps["isFallbackSoftware"] is False,
             "software fallback WebGL2 context rejected")
    _require(_is_bool(caps.get("majorPerformanceCaveat")) and caps["majorPerformanceCaveat"] is False,
             "WebGL2 majorPerformanceCaveat context rejected")
    _require(_is_bool(caps.get("shaderCompileOk")) and caps["shaderCompileOk"] is True,
             "WebGL2 GLSL ES 3.00 shader compilation check failed")
    gl_errors = caps.get("glErrorCount")
    _require(_is_int(gl_errors) and gl_errors == 0,
             f"WebGL2 capability probe reported non-zero glErrorCount: {gl_errors!r}")

    limits = caps.get("limits")
    _require(isinstance(limits, dict), "capabilities.limits must be an object")

    int_minimums = (
        ("maxTextureSize", MIN_MAX_TEXTURE_SIZE, MAX_SANE_TEXTURE_SIZE),
        ("maxCubeMapTextureSize", MIN_MAX_CUBE_MAP_TEXTURE_SIZE, MAX_SANE_TEXTURE_SIZE),
        ("maxRenderbufferSize", MIN_MAX_RENDERBUFFER_SIZE, MAX_SANE_TEXTURE_SIZE),
        ("maxCombinedTextureImageUnits", MIN_MAX_COMBINED_TEXTURE_UNITS, 4096),
        ("maxTextureImageUnits", MIN_MAX_TEXTURE_IMAGE_UNITS, 1024),
        ("maxVertexAttribs", MIN_MAX_VERTEX_ATTRIBS, 1024),
        ("maxVaryingVectors", MIN_MAX_VARYING_VECTORS, 1024),
        ("maxUniformBufferBindings", MIN_MAX_UNIFORM_BUFFER_BINDINGS, 4096),
        ("maxColorAttachments", MIN_MAX_COLOR_ATTACHMENTS, 64),
        ("maxDrawBuffers", MIN_MAX_DRAW_BUFFERS, 64),
        ("maxSamples", MIN_MAX_SAMPLES, 64),
        ("max3dTextureSize", MIN_MAX_3D_TEXTURE_SIZE, MAX_SANE_TEXTURE_SIZE),
        ("maxArrayTextureLayers", MIN_MAX_ARRAY_TEXTURE_LAYERS, MAX_SANE_TEXTURE_SIZE),
    )
    checked_limits: dict[str, Any] = {}
    for field, low, high in int_minimums:
        val = limits.get(field)
        _require(_is_int(val) and low <= val <= high,
                 f"capabilities.limits.{field} must be int in [{low}, {high}], got: {val!r}")
        checked_limits[field] = val

    vp = limits.get("maxViewportDims")
    _require(isinstance(vp, list) and len(vp) == 2 and all(_is_int(x) for x in vp),
             f"capabilities.limits.maxViewportDims must be [int, int], got: {vp!r}")
    _require(MIN_MAX_VIEWPORT_DIM <= vp[0] <= MAX_SANE_TEXTURE_SIZE
             and MIN_MAX_VIEWPORT_DIM <= vp[1] <= MAX_SANE_TEXTURE_SIZE,
             f"capabilities.limits.maxViewportDims below mobile WebGL2 baseline: {vp!r}")
    checked_limits["maxViewportDims"] = list(vp)

    attrs = caps.get("contextAttributes")
    _require(isinstance(attrs, dict), "capabilities.contextAttributes must be an object")
    for bool_attr in ("alpha", "antialias", "depth", "stencil", "preserveDrawingBuffer"):
        _require(_is_bool(attrs.get(bool_attr)),
                 f"capabilities.contextAttributes.{bool_attr} must be boolean")
    if "desynchronized" in attrs:
        _require(_is_bool(attrs["desynchronized"]),
                 "capabilities.contextAttributes.desynchronized must be boolean")
    power_pref = attrs.get("powerPreference")
    _require(_is_str(power_pref) and power_pref in _VALID_POWER_PREFERENCES,
             f"invalid capabilities.contextAttributes.powerPreference: {power_pref!r}")

    extensions = caps.get("extensions")
    _require(isinstance(extensions, list) and len(extensions) > 0,
             "capabilities.extensions must be a non-empty list")
    ext_set: set[str] = set()
    for idx, ext in enumerate(extensions):
        _require(_is_str(ext) and bool(ext.strip()), f"capabilities.extensions[{idx}] must be non-empty string")
        _require(ext not in ext_set, f"duplicate WebGL2 extension entry: {ext!r}")
        ext_set.add(ext)
    _require("WEBGL_lose_context" in ext_set,
             "WEBGL_lose_context extension is required for LBSHIP-05 context recovery verification")

    return {
        "contextType": "webgl2",
        "version": version.strip(),
        "shadingLanguageVersion": glsl.strip(),
        "extensionCount": len(ext_set),
        "hasDisjointTimerQuery": "EXT_disjoint_timer_query_webgl2" in ext_set,
        "hasColorBufferFloat": "EXT_color_buffer_float" in ext_set,
        "limits": checked_limits,
    }


def verify_context_lifecycle(lifecycle: object) -> dict[str, Any]:
    """Validate WebGL2 context-loss, suspension, restore, resource rebind, and clean teardown."""
    _require(isinstance(lifecycle, dict), "contextLifecycle must be an object")

    trigger = lifecycle.get("triggerMechanism")
    _require(_is_str(trigger) and trigger in _VALID_LOSS_TRIGGERS,
             f"invalid context loss triggerMechanism (must be browser-driven): {trigger!r}")

    init_gen = lifecycle.get("initialDeviceGeneration")
    post_gen = lifecycle.get("postRestoreDeviceGeneration")
    _require(_is_int(init_gen) and init_gen >= 1, f"invalid initialDeviceGeneration: {init_gen!r}")
    _require(_is_int(post_gen) and post_gen > init_gen,
             f"postRestoreDeviceGeneration ({post_gen!r}) must strictly exceed initialDeviceGeneration ({init_gen!r})")

    tgen_before = lifecycle.get("targetGenerationBeforeLoss")
    tgen_after = lifecycle.get("targetGenerationAfterRestore")
    _require(_is_int(tgen_before) and tgen_before >= 1,
             f"invalid targetGenerationBeforeLoss: {tgen_before!r}")
    _require(_is_int(tgen_after) and tgen_after >= tgen_before,
             f"targetGenerationAfterRestore ({tgen_after!r}) must be >= before ({tgen_before!r})")

    lost_ms = lifecycle.get("lostTimestampMs")
    restored_ms = lifecycle.get("restoredTimestampMs")
    present_ms = lifecycle.get("firstPresentAfterRestoreMs")
    dur_ms = lifecycle.get("recoveryDurationMs")
    _require(_is_number(lost_ms) and lost_ms >= 0.0, f"invalid lostTimestampMs: {lost_ms!r}")
    _require(_is_number(restored_ms) and restored_ms > lost_ms,
             f"restoredTimestampMs ({restored_ms!r}) must be > lostTimestampMs ({lost_ms!r})")
    _require(_is_number(present_ms) and present_ms >= restored_ms,
             f"firstPresentAfterRestoreMs ({present_ms!r}) must be >= restoredTimestampMs ({restored_ms!r})")
    _require(_is_number(dur_ms) and 0.0 < dur_ms <= MAX_RECOVERY_DURATION_MS,
             f"recoveryDurationMs out of bounds (0, {MAX_RECOVERY_DURATION_MS}]: {dur_ms!r}")
    computed_dur = restored_ms - lost_ms
    _require(abs(dur_ms - computed_dur) <= 1.0,
             f"recoveryDurationMs ({dur_ms}) disagrees with restoredTimestampMs - lostTimestampMs ({computed_dur:.3f})")

    _require(_is_bool(lifecycle.get("preventDefaultCalled")) and lifecycle["preventDefaultCalled"] is True,
             "webglcontextlost handler must call event.preventDefault()")
    subs_lost = lifecycle.get("submissionsWhileLost")
    _require(_is_int(subs_lost) and subs_lost == 0,
             f"submissions to lost WebGL2 target forbidden (got {subs_lost!r})")
    _require(_is_bool(lifecycle.get("staleReadbacksDiscarded")) and lifecycle["staleReadbacksDiscarded"] is True,
             "stale readbacks from pre-loss device generation must be discarded")
    _require(_is_bool(lifecycle.get("resourcesRebound")) and lifecycle["resourcesRebound"] is True,
             "GPU resources must be rebound after WebGL2 context restore")
    _require(_is_bool(lifecycle.get("postRecoveryInputVerified")) and lifecycle["postRecoveryInputVerified"] is True,
             "post-recovery touch input verification required")
    _require(_is_bool(lifecycle.get("contextLostDuringTeardown")) and lifecycle["contextLostDuringTeardown"] is False,
             "unexpected context loss during teardown rejected")

    release = lifecycle.get("cleanRelease")
    _require(isinstance(release, dict), "contextLifecycle.cleanRelease must be an object")
    _require(_is_int(release.get("status")) and release["status"] == 0, "cleanRelease.status != 0")
    _require(_is_int(release.get("runtime")) and release["runtime"] == 0, "cleanRelease.runtime leaked")
    _require(_is_bool(release.get("display")) and release["display"] is False, "cleanRelease.display leaked")
    _require(_is_bool(release.get("state")) and release["state"] is False, "cleanRelease.state leaked")
    _require(_is_int(release.get("sourceReferences")) and release["sourceReferences"] == 0,
             "cleanRelease.sourceReferences leaked")
    _require(_is_int(release.get("glErrorsAfterRestore")) and release["glErrorsAfterRestore"] == 0,
             "non-zero glErrorsAfterRestore rejected")

    timeline_count = 0
    if "events" in lifecycle:
        events = lifecycle["events"]
        _require(isinstance(events, list) and len(events) >= len(_LIFECYCLE_PHASE_ORDER),
                 "contextLifecycle.events must list all lifecycle phases")
        prev_ms = -1.0
        phase_pos: dict[str, int] = {}
        for idx, item in enumerate(events):
            _require(isinstance(item, dict), f"contextLifecycle.events[{idx}] must be an object")
            phase = item.get("phase")
            ts = item.get("nowMs")
            gen = item.get("deviceGeneration")
            _require(_is_str(phase) and phase in _LIFECYCLE_PHASE_ORDER,
                     f"unknown lifecycle phase at events[{idx}]: {phase!r}")
            _require(_is_number(ts) and ts >= prev_ms,
                     f"non-monotonic timestamp at contextLifecycle.events[{idx}]: {ts!r}")
            _require(_is_int(gen) and gen >= init_gen,
                     f"invalid deviceGeneration at contextLifecycle.events[{idx}]: {gen!r}")
            if phase in ("restored", "rebound", "presented", "input_verified", "released"):
                _require(gen >= post_gen,
                         f"phase {phase!r} must use restored deviceGeneration >= {post_gen}, got {gen}")
            if phase not in phase_pos:
                phase_pos[phase] = idx
            prev_ms = float(ts)
        _require(set(phase_pos.keys()) == set(_LIFECYCLE_PHASE_ORDER),
                 "contextLifecycle.events missing required phases")
        ordered_indices = [phase_pos[p] for p in _LIFECYCLE_PHASE_ORDER]
        _require(ordered_indices == sorted(ordered_indices),
                 "contextLifecycle.events phases are out of lifecycle order")
        timeline_count = len(events)

    return {
        "triggerMechanism": trigger,
        "initialDeviceGeneration": init_gen,
        "postRestoreDeviceGeneration": post_gen,
        "recoveryDurationMs": dur_ms,
        "firstPresentDeltaMs": round(present_ms - restored_ms, 3),
        "timelineEvents": timeline_count,
    }


def verify_memory_pressure(memory: object, language: str) -> dict[str, Any]:
    """Validate OOM counters, WASM/JS/GPU memory ceilings, and memory-pressure handling."""
    _require(isinstance(memory, dict), "memoryPressure must be an object")
    _require(language in ("native", "managed"), f"unsupported package language: {language!r}")

    for zero_field in ("oomEvents", "wasmMemoryAllocFailures", "glOutOfMemoryCount"):
        val = memory.get(zero_field)
        _require(_is_int(val) and val == 0, f"memoryPressure.{zero_field} must be 0, got: {val!r}")

    wasm = memory.get("wasmHeapBytes")
    _require(isinstance(wasm, dict), "memoryPressure.wasmHeapBytes must be an object")
    for k in ("initial", "peak", "steady", "afterContextRestore", "afterRelease", "limitBytes"):
        _require(_is_int(wasm.get(k)) and wasm[k] >= 0,
                 f"memoryPressure.wasmHeapBytes.{k} must be non-negative int")
    _require(wasm["initial"] > 0, "memoryPressure.wasmHeapBytes.initial must be > 0")
    max_wasm_ceiling = MAX_WASM_PEAK_BYTES_MANAGED if language == "managed" else MAX_WASM_PEAK_BYTES_NATIVE
    _require(wasm["limitBytes"] <= max_wasm_ceiling,
             f"wasmHeapBytes.limitBytes ({wasm['limitBytes']}) exceeds {language} mobile ceiling ({max_wasm_ceiling})")
    _require(wasm["initial"] <= wasm["peak"] <= wasm["limitBytes"],
             f"wasmHeapBytes out of bounds: initial={wasm['initial']} peak={wasm['peak']} limit={wasm['limitBytes']}")
    _require(wasm["steady"] <= wasm["peak"], "wasmHeapBytes.steady exceeds peak")
    _require(wasm["afterContextRestore"] <= wasm["peak"], "wasmHeapBytes.afterContextRestore exceeds peak")
    _require(wasm["afterRelease"] <= wasm["peak"], "wasmHeapBytes.afterRelease exceeds peak")
    recovery_growth = wasm["afterContextRestore"] - wasm["steady"]
    _require(recovery_growth <= MAX_WASM_RECOVERY_GROWTH_BYTES,
             f"excessive WASM heap growth across context restore ({recovery_growth} B > {MAX_WASM_RECOVERY_GROWTH_BYTES} B)")

    js_heap = memory.get("jsHeapBytes")
    if js_heap == "Unavailable":
        js_summary: Any = "Unavailable"
    else:
        _require(isinstance(js_heap, dict),
                 "memoryPressure.jsHeapBytes must be 'Unavailable' or an object")
        for k in ("baseline", "peak", "steady", "afterRelease"):
            _require(_is_int(js_heap.get(k)) and js_heap[k] >= 0,
                     f"memoryPressure.jsHeapBytes.{k} must be non-negative int")
        _require(js_heap["baseline"] <= js_heap["peak"] <= MAX_JS_HEAP_PEAK_BYTES,
                 f"jsHeapBytes.peak out of bounds: {js_heap['peak']}")
        _require(js_heap["steady"] <= js_heap["peak"], "jsHeapBytes.steady exceeds peak")
        _require(js_heap["afterRelease"] <= js_heap["peak"], "jsHeapBytes.afterRelease exceeds peak")
        js_summary = {
            "baseline": js_heap["baseline"],
            "peak": js_heap["peak"],
            "steady": js_heap["steady"],
            "afterRelease": js_heap["afterRelease"],
        }

    gpu = memory.get("gpuTrackedBytes")
    _require(isinstance(gpu, dict), "memoryPressure.gpuTrackedBytes must be an object")
    for k in ("peak", "steady", "afterContextRestore", "afterRelease"):
        _require(_is_int(gpu.get(k)) and gpu[k] >= 0,
                 f"memoryPressure.gpuTrackedBytes.{k} must be non-negative int")
    _require(gpu["peak"] <= MAX_GPU_TRACKED_PEAK_BYTES,
             f"gpuTrackedBytes.peak ({gpu['peak']}) exceeds ceiling ({MAX_GPU_TRACKED_PEAK_BYTES})")
    _require(gpu["steady"] <= gpu["peak"], "gpuTrackedBytes.steady exceeds peak")
    _require(gpu["afterContextRestore"] <= gpu["peak"], "gpuTrackedBytes.afterContextRestore exceeds peak")
    _require(gpu["afterRelease"] == 0,
             f"gpuTrackedBytes.afterRelease leaked {gpu['afterRelease']} bytes")

    signals = memory.get("pressureSignals")
    _require(isinstance(signals, list), "memoryPressure.pressureSignals must be a list")
    total_evicted = 0
    for idx, sig in enumerate(signals):
        _require(isinstance(sig, dict), f"memoryPressure.pressureSignals[{idx}] must be an object")
        level = sig.get("level")
        _require(_is_str(level) and level in _VALID_PRESSURE_LEVELS,
                 f"invalid pressureSignals[{idx}].level: {level!r}")
        _require(_is_number(sig.get("nowMs")) and sig["nowMs"] >= 0.0,
                 f"invalid pressureSignals[{idx}].nowMs")
        _require(_is_bool(sig.get("handled")) and sig["handled"] is True,
                 f"unhandled memory pressure signal at pressureSignals[{idx}]")
        _require(_is_bool(sig.get("survived")) and sig["survived"] is True,
                 f"memory pressure signal caused termination at pressureSignals[{idx}]")
        evicted = sig.get("evictedBytes")
        _require(_is_int(evicted) and evicted >= 0,
                 f"invalid pressureSignals[{idx}].evictedBytes")
        total_evicted += evicted

    guard = memory.get("textureAllocationGuard")
    _require(isinstance(guard, dict), "memoryPressure.textureAllocationGuard must be an object")
    _require(_is_bool(guard.get("oversizedAllocRejectedGracefully"))
             and guard["oversizedAllocRejectedGracefully"] is True,
             "oversized texture allocation guard must reject gracefully")
    _require(_is_bool(guard.get("glErrorClearedAfterGuard"))
             and guard["glErrorClearedAfterGuard"] is True,
             "GL error queue must be cleared after texture allocation guard")

    return {
        "wasmPeakBytes": wasm["peak"],
        "wasmSteadyBytes": wasm["steady"],
        "wasmRecoveryGrowthBytes": recovery_growth,
        "jsHeapBytes": js_summary,
        "gpuTrackedPeakBytes": gpu["peak"],
        "pressureSignalCount": len(signals),
        "totalEvictedBytes": total_evicted,
    }


def verify_audio_unlock(audio: object, target: str) -> dict[str, Any] | None:
    """Validate mobile first-gesture WebAudio unlock telemetry (mandatory on iOS Safari)."""
    if audio is None:
        _require(target != "ios-safari", "ios-safari requires first-gesture audioUnlock telemetry")
        return None

    _require(isinstance(audio, dict), "audioUnlock must be an object")
    api = audio.get("api")
    _require(_is_str(api) and api in _VALID_AUDIO_APIS, f"unsupported audioUnlock.api: {api!r}")

    init_state = audio.get("initialState")
    _require(init_state == "suspended",
             f"mobile browser audioUnlock.initialState must be 'suspended' prior to user gesture, got: {init_state!r}")

    gesture = audio.get("gestureEvent")
    _require(_is_str(gesture) and gesture in _VALID_AUDIO_GESTURES,
             f"audioUnlock.gestureEvent must be a user touch/click gesture, got: {gesture!r}")
    if gesture.startswith("pointer"):
        _require(audio.get("pointerType") == "touch",
                 f"pointer audio-unlock gesture must have pointerType='touch', got: {audio.get('pointerType')!r}")

    _require(_is_bool(audio.get("isTrusted")) and audio["isTrusted"] is True,
             "audioUnlock gesture event must be trusted (isTrusted=true)")
    _require(_is_bool(audio.get("resumeCalledInsideGesture")) and audio["resumeCalledInsideGesture"] is True,
             "AudioContext.resume() must be called synchronously inside the user gesture handler")

    gest_ms = audio.get("gestureTimestampMs")
    unlock_ms = audio.get("unlockedTimestampMs")
    latency_ms = audio.get("unlockLatencyMs")
    _require(_is_number(gest_ms) and gest_ms >= 0.0, f"invalid gestureTimestampMs: {gest_ms!r}")
    _require(_is_number(unlock_ms) and unlock_ms >= gest_ms,
             f"unlockedTimestampMs ({unlock_ms!r}) must be >= gestureTimestampMs ({gest_ms!r})")
    _require(_is_number(latency_ms) and 0.0 <= latency_ms <= MAX_AUDIO_UNLOCK_LATENCY_MS,
             f"unlockLatencyMs out of bounds [0, {MAX_AUDIO_UNLOCK_LATENCY_MS}]: {latency_ms!r}")
    computed_lat = unlock_ms - gest_ms
    _require(abs(latency_ms - computed_lat) <= 1.0,
             f"unlockLatencyMs ({latency_ms}) disagrees with unlockedTimestampMs - gestureTimestampMs ({computed_lat:.3f})")

    _require(audio.get("stateAfterGesture") == "running",
             f"audioUnlock.stateAfterGesture must be 'running', got: {audio.get('stateAfterGesture')!r}")

    sample_rate = audio.get("sampleRate")
    _require(_is_int(sample_rate) and MIN_AUDIO_SAMPLE_RATE <= sample_rate <= MAX_AUDIO_SAMPLE_RATE,
             f"audioUnlock.sampleRate out of bounds: {sample_rate!r}")

    if "baseLatencySec" in audio and audio["baseLatencySec"] is not None:
        bl = audio["baseLatencySec"]
        _require(_is_number(bl) and 0.0 <= bl <= 1.0, f"invalid audioUnlock.baseLatencySec: {bl!r}")

    if "silentBufferPlayed" in audio:
        _require(_is_bool(audio["silentBufferPlayed"]), "audioUnlock.silentBufferPlayed must be boolean")

    interruption = audio.get("interruptionRecovery")
    if target == "ios-safari" or interruption is not None:
        _require(isinstance(interruption, dict),
                 "ios-safari requires audioUnlock.interruptionRecovery object")
        _require(_is_bool(interruption.get("tested")) and interruption["tested"] is True,
                 "audioUnlock.interruptionRecovery.tested must be true")
        obs_state = interruption.get("interruptedStateObserved")
        _require(_is_str(obs_state) and obs_state in _VALID_INTERRUPTED_STATES,
                 f"invalid interruptedStateObserved: {obs_state!r}")
        _require(interruption.get("recoveredState") == "running",
                 f"audio interruption must recover to 'running', got: {interruption.get('recoveredState')!r}")
        _require(_is_bool(interruption.get("recoveryGestureTrusted"))
                 and interruption["recoveryGestureTrusted"] is True,
                 "audio interruption recovery gesture must be trusted")

    stopped_state = audio.get("stateAfterStop")
    _require(_is_str(stopped_state) and stopped_state in _VALID_STOPPED_AUDIO_STATES,
             f"audioUnlock.stateAfterStop must be 'closed' or 'suspended', got: {stopped_state!r}")

    return {
        "api": api,
        "gestureEvent": gesture,
        "unlockLatencyMs": latency_ms,
        "sampleRate": sample_rate,
        "stateAfterStop": stopped_state,
        "interruptionTested": isinstance(interruption, dict),
    }


def verify_capability_report_data(
    report: object,
    *,
    report_pin: str | None = None,
    matrix_info: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Validate an already-parsed mobile WebGL2 capability report dict."""
    _require(isinstance(report, dict), "report must be a JSON object")
    _require(report.get("schema") == REPORT_SCHEMA,
             f"unexpected report schema: {report.get('schema')!r}")

    target = report.get("browserTarget")
    _require(target in VALID_TARGETS, f"unsupported browserTarget: {target!r}")
    pkg_key = report.get("packageKey")
    _require(pkg_key in VALID_PACKAGES, f"unsupported packageKey: {pkg_key!r}")
    _, profile, language = pkg_key.split("/")

    matrix_pin = report.get("matrixPin")
    receipt_pin = report.get("receiptPin")
    build_id = report.get("buildId")
    _require(_is_digest(matrix_pin), f"invalid matrixPin: {matrix_pin!r}")
    _require(_is_digest(receipt_pin), f"invalid receiptPin: {receipt_pin!r}")
    _require(_is_digest(build_id), f"invalid buildId: {build_id!r}")

    if matrix_info is not None:
        _require(matrix_pin == matrix_info["matrixPin"],
                 "report matrixPin does not match frozen LBSHIP-03 matrix")
        build = matrix_info["builds"][pkg_key]
        _require(receipt_pin == build["receipt"],
                 f"{pkg_key}: report receiptPin does not match frozen LBSHIP-03 receipt")
        _require(build_id == build["buildId"],
                 f"{pkg_key}: report buildId does not match frozen LBSHIP-03 buildId")

    env_summary = _verify_mobile_environment(target, report.get("environment"))
    caps_summary = verify_webgl2_capabilities_block(report.get("capabilities"))
    lifecycle_summary = verify_context_lifecycle(report.get("contextLifecycle"))
    memory_summary = verify_memory_pressure(report.get("memoryPressure"), language)
    audio_summary = verify_audio_unlock(report.get("audioUnlock"), target)

    verdict: dict[str, Any] = {
        "schema": VERDICT_SCHEMA,
        "status": "PASSED",
        "browserTarget": target,
        "packageKey": pkg_key,
        "profile": profile,
        "language": language,
        "matrixPin": matrix_pin,
        "receiptPin": receipt_pin,
        "buildId": build_id,
        "matrixBound": matrix_info is not None,
        "environment": env_summary,
        "capabilities": caps_summary,
        "contextLifecycle": lifecycle_summary,
        "memoryPressure": memory_summary,
        "audioUnlock": audio_summary,
    }
    if report_pin is not None:
        verdict["reportPin"] = report_pin
    return verdict


def verify_capability_report_file(
    report_path: Path,
    report_pin: str,
    *,
    matrix_info: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Load, SHA-256 verify, and validate one mobile WebGL2 capability report file."""
    report = load_pinned_json(report_path, report_pin)
    return verify_capability_report_data(report, report_pin=report_pin, matrix_info=matrix_info)


def verify_capability_manifest(
    manifest_path: Path,
    manifest_pin: str,
    *,
    base_dir: Path | None = None,
    matrix_info: dict[str, Any] | None = None,
    require_both_targets: bool = False,
) -> dict[str, Any]:
    """Verify a pinned manifest referencing multiple mobile WebGL2 capability reports."""
    manifest = load_pinned_json(manifest_path, manifest_pin)
    _require(manifest.get("schema") == MANIFEST_SCHEMA,
             f"unexpected manifest schema: {manifest.get('schema')!r}")

    raw_base = base_dir if base_dir is not None else manifest_path.parent
    check_plain_entry(raw_base)
    _require(raw_base.is_dir(), f"manifest base directory missing: {raw_base}")

    entries = manifest.get("reports")
    _require(isinstance(entries, list), "manifest.reports must be a list")

    verified: list[dict[str, Any]] = []
    seen_pins: set[str] = set()
    coverage: dict[str, dict[str, str]] = {t: {} for t in VALID_TARGETS}

    for idx, entry in enumerate(entries):
        _require(isinstance(entry, dict), f"manifest.reports[{idx}] must be an object")
        raw_file = entry.get("file")
        pin = entry.get("sha256")
        _require(_is_digest(pin), f"manifest.reports[{idx}] invalid sha256 pin")
        _require(pin not in seen_pins, f"duplicate report sha256 pin in manifest: {pin}")
        seen_pins.add(pin)

        resolved_file = resolve_safe_member_path(raw_base, raw_file)
        verdict = verify_capability_report_file(resolved_file, pin, matrix_info=matrix_info)

        target = verdict["browserTarget"]
        pkg = verdict["packageKey"]
        if "browserTarget" in entry:
            _require(entry["browserTarget"] == target,
                     f"manifest.reports[{idx}] browserTarget mismatch")
        if "packageKey" in entry:
            _require(entry["packageKey"] == pkg,
                     f"manifest.reports[{idx}] packageKey mismatch")
        _require(pkg not in coverage[target],
                 f"duplicate capability report for {target} / {pkg}")
        coverage[target][pkg] = pin
        verified.append(verdict)

    missing_targets = [t for t in VALID_TARGETS if not coverage[t]]
    blocked = require_both_targets and (len(missing_targets) > 0 or len(verified) == 0)
    if not require_both_targets:
        _require(len(verified) > 0, "manifest.reports must contain at least one report")

    return {
        "schema": MANIFEST_VERDICT_SCHEMA,
        "verdict": "BLOCKED" if blocked else "PASSED",
        "manifestPin": manifest_pin,
        "matrixBound": matrix_info is not None,
        "verifiedCount": len(verified),
        "missingTargets": missing_targets,
        "coverage": coverage,
        "reports": verified,
    }


def _write_json_new(out_path: Path, payload: dict[str, Any]) -> None:
    reject_drive_relative_path(out_path, label="--out")
    _require(not os.path.lexists(out_path), f"refusing to overwrite existing output: {out_path}")
    for ancestor in out_path.parents:
        if os.path.lexists(ancestor):
            check_plain_entry(ancestor)
            _require(ancestor.is_dir(), f"output ancestor is not a directory: {ancestor}")
            break
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def _load_optional_matrix(matrix: Path | None, matrix_pin: str | None) -> dict[str, Any] | None:
    if matrix is None and matrix_pin is None:
        return None
    _require(matrix is not None and matrix_pin is not None,
             "--matrix and --matrix-pin must be provided together")
    assert matrix is not None and matrix_pin is not None
    check_plain_entry(matrix)
    try:
        return vm.load_frozen_web_matrix(matrix.resolve(), matrix_pin)
    except vm.MobileWebError as exc:
        raise WebGL2CapabilityError(str(exc)) from exc


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_rep = sub.add_parser("check-report", help="Verify one pinned mobile WebGL2 capability report")
    p_rep.add_argument("--report", type=Path, required=True)
    p_rep.add_argument("--report-pin", required=True)
    p_rep.add_argument("--matrix", type=Path)
    p_rep.add_argument("--matrix-pin")
    p_rep.add_argument("--out", type=Path)

    p_man = sub.add_parser("check-manifest", help="Verify a manifest of mobile WebGL2 capability reports")
    p_man.add_argument("--manifest", type=Path, required=True)
    p_man.add_argument("--manifest-pin", required=True)
    p_man.add_argument("--base-dir", type=Path)
    p_man.add_argument("--matrix", type=Path)
    p_man.add_argument("--matrix-pin")
    p_man.add_argument("--require-both-targets", action="store_true")
    p_man.add_argument("--out", type=Path)

    args = parser.parse_args(argv)
    try:
        matrix_info = _load_optional_matrix(args.matrix, args.matrix_pin)
        if args.command == "check-report":
            result = verify_capability_report_file(
                args.report, args.report_pin, matrix_info=matrix_info,
            )
            if args.out is not None:
                _write_json_new(args.out, result)
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0

        result = verify_capability_manifest(
            args.manifest,
            args.manifest_pin,
            base_dir=args.base_dir,
            matrix_info=matrix_info,
            require_both_targets=args.require_both_targets,
        )
        if args.out is not None:
            _write_json_new(args.out, result)
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0 if result["verdict"] == "PASSED" else 2
    except WebGL2CapabilityError as exc:
        print(f"mobile WebGL2 capability check failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
