"""Pure-Python 3.11+ verifier for mobile Web touch-coordinate/DPR scaling,
portrait<->landscape orientation resize invariants, pagehide/visibilitychange
pause/resume transitions, and stale-pointer cancellation (LBSHIP-05).

Matches the exact NovaEngine Web host contract in templates/library/web/main.js
and shells/web/library/host.cpp across Android Chrome and iOS Safari capture
logs. Enforces strict JSON parsing (duplicate-key and NaN/Infinity rejection),
strict int-vs-bool typing, pre-.resolve() symlink/reparse-point checks, and
Windows drive-relative path rejection.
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

LOG_SCHEMA = "nova.platform.mobile_web.touch_rotation_log.v1"
SESSION_SCHEMA = "nova.platform.mobile_web.session.v1"
MANIFEST_SCHEMA = "nova.platform.mobile_web.touch_rotation_manifest.v1"
VERDICT_SCHEMA = "nova.platform.mobile_web.touch_rotation_verdict.v1"
MANIFEST_VERDICT_SCHEMA = "nova.platform.mobile_web.touch_rotation_manifest_verdict.v1"

VALID_TARGETS = ("android-chrome", "ios-safari")
VALID_PACKAGES = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)

# Exact host state bitmask from templates/library/web/main.js and shells/web/library/host.cpp
FLAG_FOCUS = 1
FLAG_VISIBLE = 2
FLAG_LOST = 4
FLAG_SIZED = 8
FLAG_CANCEL = 16
FLAG_ACTIVE_MASK = FLAG_FOCUS | FLAG_VISIBLE | FLAG_SIZED

# Backing canvas pixel ceiling from templates/library/web/main.js (RGBA8 fits in wasm32 size_t)
MAX_CANVAS_PIXELS = 0x3FFFFFFF
MAX_SANE_DPR = 8.0
_COORD_EPS = 1e-9

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_RELATIVE_RE = re.compile(r"^[A-Za-z]:(?![\\/])")
_NOVA_WEB_LINE_RE = re.compile(r"\bNOVA_WEB\s+(\{.*\})\s*$")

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


class TouchRotationLifecycleError(vm.MobileWebError):
    """Raised when mobile touch/DPR, orientation, pause/resume, or stale-pointer checks fail."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise TouchRotationLifecycleError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_number(value: object) -> bool:
    return vm._is_number(value)


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _js_round(value: float) -> int:
    return int(math.floor(value + 0.5))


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
        raise TouchRotationLifecycleError(f"cannot stat path {path}: {exc}") from exc
    if stat.S_ISLNK(st.st_mode) or (
        getattr(st, "st_file_attributes", 0)
        & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise TouchRotationLifecycleError(f"linked or reparse entry rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise TouchRotationLifecycleError(f"unsupported file type: {path}")


def resolve_safe_member_path(base_dir: Path, raw_member: object) -> Path:
    """Resolve a manifest-relative file under base_dir, blocking escapes, drive paths, and links."""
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

    check_plain_entry(base_dir)
    _require(base_dir.is_dir(), f"manifest base directory is not a directory: {base_dir}")
    resolved_base = base_dir.resolve()
    check_plain_entry(resolved_base)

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
        raise TouchRotationLifecycleError(f"invalid UTF-8 in {label}: {exc}") from exc

    def _reject_constant(token: str) -> Any:
        raise TouchRotationLifecycleError(f"non-standard JSON constant {token!r} rejected in {label}")

    def _unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for key, value in pairs:
            if key in obj:
                raise TouchRotationLifecycleError(f"duplicate JSON key {key!r} in {label}")
            obj[key] = value
        return obj

    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_pairs,
            parse_constant=_reject_constant,
        )
    except json.JSONDecodeError as exc:
        raise TouchRotationLifecycleError(f"invalid JSON in {label}: {exc}") from exc


def load_pinned_bytes(path: Path, expected_sha256: str) -> bytes:
    """Check pre-.resolve() path safety and verify exact SHA-256 of a regular file."""
    _require(_is_digest(expected_sha256), f"invalid sha256 pin for {path}")
    check_plain_entry(path)
    resolved = path.resolve()
    check_plain_entry(resolved)
    _require(resolved.is_file(), f"missing regular file: {path}")
    raw = resolved.read_bytes()
    actual = sha256_bytes(raw)
    _require(actual == expected_sha256,
             f"digest mismatch for {path}: expected {expected_sha256}, got {actual}")
    return raw


def load_pinned_json(path: Path, expected_sha256: str) -> dict[str, Any]:
    """Load, pin-verify, and strictly parse a JSON object file."""
    raw = load_pinned_bytes(path, expected_sha256)
    parsed = loads_strict_json(raw, str(path))
    _require(isinstance(parsed, dict), f"expected JSON object in {path}")
    return parsed


def parse_nova_web_console_log(raw: bytes | str, label: str = "console log") -> list[dict[str, Any]]:
    """Extract and strictly parse `NOVA_WEB {...}` JSON event lines from console text."""
    try:
        text = raw.decode("utf-8") if isinstance(raw, bytes) else raw
    except UnicodeDecodeError as exc:
        raise TouchRotationLifecycleError(f"invalid UTF-8 in {label}: {exc}") from exc
    events: list[dict[str, Any]] = []
    for lineno, line in enumerate(text.splitlines(), start=1):
        match = _NOVA_WEB_LINE_RE.search(line)
        if not match:
            continue
        parsed = loads_strict_json(match.group(1), f"{label}:{lineno}")
        _require(isinstance(parsed, dict), f"NOVA_WEB payload at {label}:{lineno} must be a JSON object")
        events.append(parsed)
    return events


def _verify_mobile_environment(target: str, env: object) -> dict[str, Any]:
    _require(target in VALID_TARGETS, f"unsupported browserTarget: {target!r}")
    _require(isinstance(env, dict), "environment must be an object")
    if "webdriver" in env:
        _require(_is_bool(env["webdriver"]) and env["webdriver"] is False,
                 "automated webdriver browser rejected")
    try:
        summary = vm._verify_device_environment(target, env)
    except vm.MobileWebError as exc:
        raise TouchRotationLifecycleError(str(exc)) from exc

    renderer = env["webglRenderer"]
    ren_low = renderer.casefold()
    for bad in _EXTRA_SOFTWARE_OR_SIM_RENDERERS:
        _require(bad not in ren_low, f"simulator or software WebGL renderer rejected: {renderer!r}")

    ua_low = env["userAgent"].casefold()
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


def _validate_surface_dims(width: object, height: object, dpr: object, label: str) -> tuple[int, int, float]:
    _require(_is_int(width) and width > 0, f"{label}: invalid width {width!r}")
    _require(_is_int(height) and height > 0, f"{label}: invalid height {height!r}")
    _require(width * height <= MAX_CANVAS_PIXELS,
             f"{label}: canvas pixel count {width}x{height} exceeds wasm32 limit {MAX_CANVAS_PIXELS}")
    _require(_is_number(dpr) and 0.0 < float(dpr) <= MAX_SANE_DPR,
             f"{label}: invalid dpr {dpr!r} (expected finite (0, {MAX_SANE_DPR}])")
    return width, height, float(dpr)


def _validate_dpr_scaling(
    width: int,
    height: int,
    css_width: object,
    css_height: object,
    dpr: float,
    label: str,
) -> None:
    _require(_is_number(css_width) and float(css_width) > 0.0,
             f"{label}: invalid cssWidth {css_width!r}")
    _require(_is_number(css_height) and float(css_height) > 0.0,
             f"{label}: invalid cssHeight {css_height!r}")
    exp_w = _js_round(float(css_width) * dpr)
    exp_h = _js_round(float(css_height) * dpr)
    _require(abs(width - exp_w) <= 1,
             f"{label}: DPR width scaling mismatch (width={width}, cssWidth={css_width}, dpr={dpr}, expected~={exp_w})")
    _require(abs(height - exp_h) <= 1,
             f"{label}: DPR height scaling mismatch (height={height}, cssHeight={css_height}, dpr={dpr}, expected~={exp_h})")


def _validate_touch_coordinates(
    evt: dict[str, Any],
    cur_width: int,
    cur_height: int,
    cur_dpr: float,
    is_down: bool,
    idx: int,
) -> None:
    label = f"events[{idx}] ({evt['event']})"
    x = evt.get("x")
    y = evt.get("y")
    client_x = evt.get("clientX")
    client_y = evt.get("clientY")
    left = evt.get("left")
    top = evt.get("top")
    css_w = evt.get("cssWidth")
    css_h = evt.get("cssHeight")
    ew = evt.get("width")
    eh = evt.get("height")

    _require(_is_int(x) and _is_int(y), f"{label}: integer canvas x/y coordinates required")
    _require(_is_number(client_x) and _is_number(client_y), f"{label}: numeric clientX/clientY required")
    _require(_is_number(left) and _is_number(top), f"{label}: numeric canvas left/top bounds required")
    _require(_is_int(ew) and _is_int(eh), f"{label}: integer canvas width/height required")
    _require(ew == cur_width and eh == cur_height,
             f"{label}: touch canvas dimensions ({ew}x{eh}) disagree with active surface ({cur_width}x{cur_height})")

    _validate_dpr_scaling(ew, eh, css_w, css_h, cur_dpr, label)

    raw_x = (float(client_x) - float(left)) * float(ew) / float(css_w)
    raw_y = (float(client_y) - float(top)) * float(eh) / float(css_h)
    min_x, max_x = math.floor(raw_x - _COORD_EPS), math.floor(raw_x + _COORD_EPS)
    min_y, max_y = math.floor(raw_y - _COORD_EPS), math.floor(raw_y + _COORD_EPS)
    _require(min_x <= x <= max_x,
             f"{label}: canvas x={x} disagrees with floor((clientX-left)*width/cssWidth)={raw_x:.6f}")
    _require(min_y <= y <= max_y,
             f"{label}: canvas y={y} disagrees with floor((clientY-top)*height/cssHeight)={raw_y:.6f}")

    if is_down:
        _require(0 <= x < cur_width and 0 <= y < cur_height,
                 f"{label}: pointerdown coordinate ({x},{y}) out of canvas bounds ({cur_width}x{cur_height})")


def _orientation(width: int, height: int) -> str:
    if height > width:
        return "portrait"
    if width > height:
        return "landscape"
    return "square"


def verify_touch_rotation_events(
    events: object,
    *,
    target: str,
    require_touch_coords: bool = True,
    observation: object = None,
    require_android_rotation: bool = False,
) -> dict[str, Any]:
    """Verify touch/DPR scaling, orientation resize, pause/resume, and stale-pointer invariants."""
    _require(target in VALID_TARGETS, f"unsupported browserTarget: {target!r}")
    _require(isinstance(events, list) and len(events) >= 8,
             "insufficient NOVA_WEB events for touch/rotation/lifecycle verification")

    prev_now_ms = -1.0
    prev_frame = -1

    startup_seen = False
    cur_width = 0
    cur_height = 0
    cur_dpr = 0.0
    initial_orientation: str | None = None
    cur_orientation: str | None = None
    orientations_seen: set[str] = set()

    # Pointer & stale-pointer state machine
    active_pointer_id: int | None = None
    cancelled_pointers: set[int] = set()
    pending_cancel_ack = False
    pending_cancel_reason: str | None = None
    explicit_cancel_verified = False
    post_cancel_touch_verified = False
    clean_touch_pairs = 0
    touch_downs = 0
    touch_ups = 0
    coord_checks = 0
    last_input_generation: int | None = None

    # Orientation & targetGeneration state machine
    last_target_gen = 0
    last_device_gen = 0
    resize_count = 0
    orientation_flips = 0
    pending_resize_state = False
    pending_resize_present = False
    rotated_present_verified = False
    rotated_dims: tuple[int, int] | None = None

    # Pause/resume (visibilitychange + pagehide/pageshow) state machine
    hidden_by_visibility = False
    hidden_by_pagehide = False
    terminating_pagehide = False
    suspended_ack_seen = False
    pause_cycles_completed = 0
    resumed_awaiting_state = False
    resumed_awaiting_focus = False
    resumed_awaiting_present = False
    resumed_present_verified = False
    pause_triggers_seen: set[str] = set()
    resume_triggers_seen: set[str] = set()

    # Clean teardown
    release_seen = False
    stopped_seen = False
    present_count = 0

    for idx, evt in enumerate(events):
        _require(isinstance(evt, dict), f"events[{idx}] must be an object")
        name = evt.get("event")
        _require(_is_str(name) and bool(name), f"events[{idx}] missing event name")

        now_ms = evt.get("nowMs")
        frame = evt.get("frame")
        _require(_is_number(now_ms) and float(now_ms) >= 0.0, f"events[{idx}] invalid nowMs: {now_ms!r}")
        _require(_is_int(frame) and frame >= 0, f"events[{idx}] invalid frame: {frame!r}")
        _require(float(now_ms) >= prev_now_ms - vm.NOW_MS_EPSILON,
                 f"events[{idx}] non-monotonic nowMs: {now_ms} < {prev_now_ms}")
        _require(frame >= prev_frame,
                 f"events[{idx}] non-monotonic frame: {frame} < {prev_frame}")
        prev_now_ms = max(prev_now_ms, float(now_ms))
        prev_frame = frame

        is_paused = hidden_by_visibility or hidden_by_pagehide
        if resumed_awaiting_state:
            _require(name not in ("pointerdown", "pointerup", "input", "visibilitychange", "pagehide"),
                     f"events[{idx}]: {name} before post-resume active state")

        if name == "error":
            raise TouchRotationLifecycleError(f"runtime reported error event: {evt.get('message')!r}")

        elif name == "startup":
            _require(not startup_seen, "duplicate startup event")
            cur_width, cur_height, cur_dpr = _validate_surface_dims(
                evt.get("width"), evt.get("height"), evt.get("dpr"), f"events[{idx}] (startup)",
            )
            if "cssWidth" in evt or "cssHeight" in evt:
                _validate_dpr_scaling(
                    cur_width, cur_height, evt.get("cssWidth"), evt.get("cssHeight"),
                    cur_dpr, f"events[{idx}] (startup)",
                )
            initial_orientation = _orientation(cur_width, cur_height)
            _require(initial_orientation in ("portrait", "landscape"),
                     f"startup surface must be portrait or landscape (non-square), got {cur_width}x{cur_height}")
            cur_orientation = initial_orientation
            orientations_seen.add(initial_orientation)
            startup_seen = True

        elif name == "pointerdown":
            _require(startup_seen, f"events[{idx}]: pointerdown before startup")
            _require(not is_paused, f"events[{idx}]: pointerdown accepted while page is hidden/paused")
            _require(not terminating_pagehide, f"events[{idx}]: pointerdown after non-persisted pagehide")
            _require(not pending_cancel_ack,
                     f"events[{idx}]: pointerdown before prior cancellation ({pending_cancel_reason}) cleared state")
            _require(evt.get("pointerType") == "touch",
                     f"events[{idx}]: real touch input required, got pointerType={evt.get('pointerType')!r}")
            pid = evt.get("pointerId")
            _require(_is_int(pid), f"events[{idx}]: pointerdown missing integer pointerId")
            _require(active_pointer_id is None,
                     f"events[{idx}]: overlapping pointerdown ({pid}) while pointer {active_pointer_id} still captured")
            if require_touch_coords or any(k in evt for k in ("x", "y", "clientX", "clientY", "cssWidth", "cssHeight")):
                _validate_touch_coordinates(evt, cur_width, cur_height, cur_dpr, is_down=True, idx=idx)
                coord_checks += 1
            active_pointer_id = pid
            cancelled_pointers.discard(pid)
            touch_downs += 1

        elif name == "pointerup":
            _require(startup_seen, f"events[{idx}]: pointerup before startup")
            _require(not is_paused, f"events[{idx}]: pointerup accepted while page is hidden/paused")
            _require(evt.get("pointerType") == "touch",
                     f"events[{idx}]: real touch input required, got pointerType={evt.get('pointerType')!r}")
            pid = evt.get("pointerId")
            _require(_is_int(pid), f"events[{idx}]: pointerup missing integer pointerId")
            _require(pid not in cancelled_pointers,
                     f"events[{idx}]: stale pointerup received for previously cancelled pointerId={pid}")
            _require(active_pointer_id is not None and active_pointer_id == pid,
                     f"events[{idx}]: unmatched/stale pointerup pointerId={pid} (active={active_pointer_id})")
            if require_touch_coords or any(k in evt for k in ("x", "y", "clientX", "clientY", "cssWidth", "cssHeight")):
                _validate_touch_coordinates(evt, cur_width, cur_height, cur_dpr, is_down=False, idx=idx)
                coord_checks += 1
            active_pointer_id = None
            touch_ups += 1
            clean_touch_pairs += 1
            if explicit_cancel_verified:
                post_cancel_touch_verified = True

        elif name in ("pointercancel", "lostpointercapture"):
            _require(startup_seen, f"events[{idx}]: {name} before startup")
            pid = evt.get("pointerId")
            _require(_is_int(pid), f"events[{idx}]: {name} missing integer pointerId")
            _require(active_pointer_id == pid,
                     f"events[{idx}]: {name} for uncaptured/stale pointerId={pid} (active={active_pointer_id})")
            cancelled_pointers.add(pid)
            active_pointer_id = None
            pending_cancel_ack = True
            pending_cancel_reason = name

        elif name == "resize":
            _require(startup_seen, f"events[{idx}]: resize before startup")
            new_w, new_h, new_dpr = _validate_surface_dims(
                evt.get("width"), evt.get("height"), evt.get("dpr"), f"events[{idx}] (resize)",
            )
            if "cssWidth" in evt or "cssHeight" in evt:
                _validate_dpr_scaling(
                    new_w, new_h, evt.get("cssWidth"), evt.get("cssHeight"),
                    new_dpr, f"events[{idx}] (resize)",
                )
            _require((new_w, new_h) != (cur_width, cur_height),
                     f"events[{idx}]: redundant resize with unchanged dimensions {new_w}x{new_h}")
            cur_width, cur_height, cur_dpr = new_w, new_h, new_dpr
            resize_count += 1
            pending_resize_state = True
            pending_resize_present = True
            if active_pointer_id is not None:
                cancelled_pointers.add(active_pointer_id)
                active_pointer_id = None
                pending_cancel_ack = True
                pending_cancel_reason = "resize"

            new_orient = _orientation(new_w, new_h)
            if new_orient in ("portrait", "landscape"):
                orientations_seen.add(new_orient)
                if cur_orientation is not None and new_orient != cur_orientation:
                    orientation_flips += 1
                    rotated_dims = (new_w, new_h)
                cur_orientation = new_orient

        elif name == "visibilitychange":
            _require(startup_seen, f"events[{idx}]: visibilitychange before startup")
            hidden = evt.get("hidden")
            _require(_is_bool(hidden), f"events[{idx}]: visibilitychange.hidden must be boolean")
            if hidden:
                if not is_paused:
                    suspended_ack_seen = False
                hidden_by_visibility = True
                pause_triggers_seen.add("visibilitychange")
                if active_pointer_id is not None:
                    cancelled_pointers.add(active_pointer_id)
                    active_pointer_id = None
                    pending_cancel_ack = True
                    pending_cancel_reason = "visibilitychange"
            else:
                _require(hidden_by_visibility,
                         f"events[{idx}]: visibilitychange(hidden=false) without prior hidden=true")
                _require(suspended_ack_seen,
                         f"events[{idx}]: visibility resumed without prior suspended state transition")
                hidden_by_visibility = False
                resume_triggers_seen.add("visibilitychange")
                if not hidden_by_pagehide:
                    pause_cycles_completed += 1
                    resumed_awaiting_state = True
                    resumed_awaiting_present = True

        elif name == "pagehide":
            _require(startup_seen, f"events[{idx}]: pagehide before startup")
            persisted = evt.get("persisted")
            _require(_is_bool(persisted), f"events[{idx}]: pagehide.persisted must be boolean")
            if active_pointer_id is not None:
                cancelled_pointers.add(active_pointer_id)
                active_pointer_id = None
                pending_cancel_ack = True
                pending_cancel_reason = "pagehide"
            if persisted:
                if not is_paused:
                    suspended_ack_seen = False
                hidden_by_pagehide = True
                pause_triggers_seen.add("pagehide")
            else:
                terminating_pagehide = True

        elif name == "pageshow":
            _require(startup_seen, f"events[{idx}]: pageshow before startup")
            _require(not terminating_pagehide,
                     f"events[{idx}]: invalid pageshow after non-persisted pagehide(persisted=false)")
            _require(hidden_by_pagehide,
                     f"events[{idx}]: pageshow without prior pagehide(persisted=true)")
            _require(suspended_ack_seen,
                     f"events[{idx}]: pageshow resumed without prior suspended state transition")
            hidden_by_pagehide = False
            resume_triggers_seen.add("pageshow")
            if not hidden_by_visibility:
                pause_cycles_completed += 1
                resumed_awaiting_state = True
                resumed_awaiting_present = True

        elif name == "focus":
            resumed_awaiting_focus = False

        elif name in ("blur", "webglcontextlost", "inputCapacity"):
            if active_pointer_id is not None:
                cancelled_pointers.add(active_pointer_id)
                active_pointer_id = None
                pending_cancel_ack = True
                pending_cancel_reason = name

        elif name == "state":
            _require(startup_seen, f"events[{idx}]: state before startup")
            active = evt.get("active")
            suspended = evt.get("suspended")
            captured = evt.get("captured")
            pressed = evt.get("pressed")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            sw = evt.get("width")
            sh = evt.get("height")
            _require(_is_bool(active) and _is_bool(suspended), f"events[{idx}]: state missing booleans")
            _require(all(_is_int(v) for v in (captured, pressed, device, tgen, sw, sh)),
                     f"events[{idx}]: state missing integer counters/dimensions")
            _require(captured >= 0 and pressed >= 0 and device >= 1 and tgen >= 1,
                     f"events[{idx}]: invalid negative/zero state counter")
            _require(device >= last_device_gen,
                     f"events[{idx}]: device generation regressed ({device} < {last_device_gen})")
            _require(tgen >= last_target_gen,
                     f"events[{idx}]: targetGeneration regressed ({tgen} < {last_target_gen})")

            if "flags" in evt:
                flags = evt["flags"]
                _require(_is_int(flags) and flags >= 0, f"events[{idx}]: invalid state.flags {flags!r}")
                if is_paused:
                    _require((flags & FLAG_VISIBLE) == 0,
                             f"events[{idx}]: state.flags still has visible bit set while paused (flags={flags})")

            if "generation" in evt:
                igen = evt["generation"]
                _require(_is_int(igen) and igen >= 0, f"events[{idx}]: invalid input generation {igen!r}")
                if last_input_generation is not None:
                    _require(igen >= last_input_generation,
                             f"events[{idx}]: input generation regressed ({igen} < {last_input_generation})")
                    if pending_cancel_ack and pending_cancel_reason in ("pointercancel", "lostpointercapture"):
                        _require(igen > last_input_generation,
                                 f"events[{idx}]: input generation did not advance on {pending_cancel_reason}")
                last_input_generation = igen

            if pending_cancel_ack:
                _require(captured == 0 and pressed == 0,
                         f"events[{idx}]: stale capture/press leaked after {pending_cancel_reason} (captured={captured}, pressed={pressed})")
                if pending_cancel_reason in ("pointercancel", "lostpointercapture"):
                    explicit_cancel_verified = True
                pending_cancel_ack = False
                pending_cancel_reason = None

            if pending_resize_state:
                _require(sw == cur_width and sh == cur_height,
                         f"events[{idx}]: state dimensions ({sw}x{sh}) disagree with resized surface ({cur_width}x{cur_height})")
                _require(tgen > last_target_gen,
                         f"events[{idx}]: resize did not increment targetGeneration ({tgen} <= {last_target_gen})")
                _require(captured == 0 and pressed == 0,
                         f"events[{idx}]: resize must release input capture/press")
                pending_resize_state = False

            if is_paused:
                _require(not active and suspended and captured == 0 and pressed == 0,
                         f"events[{idx}]: paused state must be active=false, suspended=true, captured=0, pressed=0")
                suspended_ack_seen = True
            elif resumed_awaiting_state:
                # Chrome can announce visibility before dispatching focus.
                # This intermediate, still-suspended state must not count as
                # resumption or permit input/presentation.
                if evt.get("flags") == (FLAG_VISIBLE | FLAG_SIZED):
                    _require(not active and suspended and evt.get("focused") is False
                             and captured == 0 and pressed == 0,
                             f"events[{idx}]: unfocused visible state must remain suspended with input cleared")
                    resumed_awaiting_focus = True
                else:
                    _require(not resumed_awaiting_focus and active and not suspended
                             and evt.get("focused", True) is True,
                             f"events[{idx}]: post-resume state must restore focus and active=true, suspended=false")
                    if "flags" in evt:
                        _require((evt["flags"] & FLAG_ACTIVE_MASK) == FLAG_ACTIVE_MASK,
                                 f"events[{idx}]: post-resume state.flags missing active bits (flags={evt['flags']})")
                    resumed_awaiting_state = False

            last_device_gen = device
            last_target_gen = tgen

        elif name == "input":
            _require(not is_paused, f"events[{idx}]: input receipt emitted while paused")
            if "generation" in evt and last_input_generation is not None:
                igen = evt["generation"]
                _require(_is_int(igen) and igen >= last_input_generation,
                         f"events[{idx}]: stale input receipt generation ({igen} < {last_input_generation})")

        elif name == "present":
            _require(startup_seen, f"events[{idx}]: present before startup")
            _require(not is_paused, f"events[{idx}]: present submitted while page is hidden/paused")
            _require(not pending_resize_state,
                     f"events[{idx}]: present emitted before resize state/targetGeneration update")
            _require(not resumed_awaiting_state,
                     f"events[{idx}]: present emitted before post-resume active state transition")
            pw = evt.get("width")
            ph = evt.get("height")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            _require(all(_is_int(v) for v in (pw, ph, device, tgen)),
                     f"events[{idx}]: present missing integer width/height/device/targetGeneration")
            _require(pw == cur_width and ph == cur_height,
                     f"events[{idx}]: present dimensions ({pw}x{ph}) stale vs current surface ({cur_width}x{cur_height})")
            _require(device >= last_device_gen and device >= 1,
                     f"events[{idx}]: present device generation regressed ({device} < {last_device_gen})")
            if last_target_gen > 0:
                _require(tgen == last_target_gen,
                         f"events[{idx}]: present targetGeneration ({tgen}) stale vs active ({last_target_gen})")
            else:
                _require(tgen >= 1, f"events[{idx}]: invalid present targetGeneration ({tgen})")
                last_target_gen = tgen
            if pending_resize_present:
                pending_resize_present = False
                if rotated_dims is not None and (pw, ph) == rotated_dims:
                    rotated_present_verified = True
            if resumed_awaiting_present:
                resumed_awaiting_present = False
                resumed_present_verified = True
            last_device_gen = device
            present_count += 1

        elif name == "release":
            _require(not release_seen, "duplicate release event")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "release.status != 0")
            _require(_is_int(evt.get("runtime")) and evt["runtime"] == 0, "release.runtime leaked")
            _require(_is_bool(evt.get("display")) and evt["display"] is False, "release.display leaked")
            _require(_is_bool(evt.get("state")) and evt["state"] is False, "release.state leaked")
            _require(_is_int(evt.get("sourceReferences")) and evt["sourceReferences"] == 0,
                     "release.sourceReferences leaked")
            release_seen = True

        elif name == "stopped":
            _require(not stopped_seen, "duplicate stopped event")
            _require(_is_bool(evt.get("ok")) and evt["ok"] is True, "stopped.ok must be true")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "stopped.status != 0")
            stopped_seen = True

    _require(startup_seen, "missing startup event")
    _require(present_count >= 2, "expected at least 2 present events")
    _require(active_pointer_id is None, f"unreleased pointer capture left open at end of log: {active_pointer_id}")
    _require(not pending_cancel_ack, f"unacknowledged pointer cancellation ({pending_cancel_reason}) at end of log")
    _require(clean_touch_pairs >= 1, "missing valid touch pointerdown/pointerup pair")
    _require(explicit_cancel_verified, "missing explicit pointercancel/lostpointercapture stale-pointer verification")
    _require(post_cancel_touch_verified, "missing fresh valid touch cycle after pointer cancellation")
    try:
        measured = vm.verify_viewport_rotation(
            events, observation, required=require_android_rotation and target == "android-chrome",
        )
    except vm.MobileWebError as exc:
        raise TouchRotationLifecycleError(str(exc)) from exc
    if measured is None:
        _require(orientation_flips >= 1 and orientations_seen == {"portrait", "landscape"},
                 "missing portrait<->landscape orientation flip")
        _require(rotated_present_verified, "missing matching present after canvas rotation")
    else:
        # A measured pair covers a single screen rotation. Other resizes
        # (e.g. Chrome controls hiding) must not count as extra rotations.
        directions = [s["type"].split("-")[0] for s in observation["rotation"]]
        orientations_seen = set(directions)
        orientation_flips = len(orientations_seen) - 1
    _require(not pending_resize_state and not pending_resize_present,
             "missing post-rotation targetGeneration update and matching present frame")
    _require(not hidden_by_visibility and not hidden_by_pagehide,
             "log ended while page was still hidden/paused without resume")
    _require(pause_cycles_completed >= 1 and resumed_present_verified
             and not resumed_awaiting_state and not resumed_awaiting_present,
             "missing completed visibilitychange/pagehide pause->suspend->resume->present cycle")
    _require(release_seen and stopped_seen, "missing clean release/stopped teardown events")
    try:
        vm.verify_teardown(events)
    except vm.MobileWebError as exc:
        raise TouchRotationLifecycleError(str(exc)) from exc

    return {
        "presentCount": present_count,
        "touchDowns": touch_downs,
        "touchUps": touch_ups,
        "cleanTouchPairs": clean_touch_pairs,
        "coordinateChecks": coord_checks,
        "resizeCount": resize_count,
        "orientationFlips": orientation_flips,
        "orientationsSeen": sorted(orientations_seen),
        "rotationSource": "viewport" if measured else "legacy-canvas",
        "finalTargetGeneration": last_target_gen,
        "finalDeviceGeneration": last_device_gen,
        "pauseCyclesCompleted": pause_cycles_completed,
        "pauseTriggers": sorted(pause_triggers_seen),
        "resumeTriggers": sorted(resume_triggers_seen),
    }


def verify_capture_log_data(
    record: object,
    *,
    log_pin: str | None = None,
    matrix_info: dict[str, Any] | None = None,
    require_touch_coords: bool = True,
    require_android_rotation: bool = False,
) -> dict[str, Any]:
    """Validate an already-parsed touch/rotation/lifecycle log or session dict."""
    _require(isinstance(record, dict), "capture log must be a JSON object")
    schema = record.get("schema")
    _require(schema in (LOG_SCHEMA, SESSION_SCHEMA),
             f"unexpected schema: {schema!r} (expected {LOG_SCHEMA!r} or {SESSION_SCHEMA!r})")

    target = record.get("browserTarget")
    _require(target in VALID_TARGETS, f"unsupported browserTarget: {target!r}")
    pkg_key = record.get("packageKey")
    _require(pkg_key in VALID_PACKAGES, f"unsupported packageKey: {pkg_key!r}")

    matrix_pin = record.get("matrixPin")
    receipt_pin = record.get("receiptPin")
    build_id = record.get("buildId")
    _require(_is_digest(matrix_pin), f"invalid matrixPin: {matrix_pin!r}")
    _require(_is_digest(receipt_pin), f"invalid receiptPin: {receipt_pin!r}")
    _require(_is_digest(build_id), f"invalid buildId: {build_id!r}")

    if matrix_info is not None:
        _require(matrix_pin == matrix_info["matrixPin"],
                 "log matrixPin does not match frozen LBSHIP-03 matrix")
        build = matrix_info["builds"][pkg_key]
        _require(receipt_pin == build["receipt"],
                 f"{pkg_key}: log receiptPin does not match frozen LBSHIP-03 receipt")
        _require(build_id == build["buildId"],
                 f"{pkg_key}: log buildId does not match frozen LBSHIP-03 buildId")

    env_summary = _verify_mobile_environment(target, record.get("environment"))
    lifecycle_summary = verify_touch_rotation_events(
        record.get("events"),
        target=target,
        require_touch_coords=require_touch_coords,
        observation=record.get("observation"),
        require_android_rotation=require_android_rotation,
    )
    if schema == SESSION_SCHEMA and lifecycle_summary["rotationSource"] == "viewport":
        launches = [e for e in record["events"] if e["event"] in ("application", "startup")]
        _require(len(launches) == 2, "expected a single application/startup pair")
        _, profile, language = pkg_key.split("/")
        try:
            vm.verify_launch_identity(*launches, profile=profile, language=language,
                                      build_id=build_id, require_wire_profile=True)
            if any(e["event"] in ("webglcontextlost", "webglcontextrestored") for e in record["events"]):
                lifecycle_summary["contextLossOrder"] = vm.verify_context_recovery(record["events"])
        except vm.MobileWebError as exc:
            raise TouchRotationLifecycleError(str(exc)) from exc

    verdict: dict[str, Any] = {
        "schema": VERDICT_SCHEMA,
        "status": "PASSED",
        "sourceSchema": schema,
        "browserTarget": target,
        "packageKey": pkg_key,
        "matrixPin": matrix_pin,
        "receiptPin": receipt_pin,
        "buildId": build_id,
        "matrixBound": matrix_info is not None,
        "environment": env_summary,
        "lifecycle": lifecycle_summary,
    }
    if log_pin is not None:
        verdict["logPin"] = log_pin
    return verdict


def verify_capture_log_file(
    log_path: Path,
    log_pin: str,
    *,
    matrix_info: dict[str, Any] | None = None,
    require_touch_coords: bool = True,
    require_android_rotation: bool = False,
) -> dict[str, Any]:
    """Load, SHA-256 verify, and validate a pinned mobile capture JSON file."""
    record = load_pinned_json(log_path, log_pin)
    return verify_capture_log_data(
        record,
        log_pin=log_pin,
        matrix_info=matrix_info,
        require_touch_coords=require_touch_coords,
        require_android_rotation=require_android_rotation,
    )


def verify_console_log_file(
    console_path: Path,
    console_pin: str,
    *,
    target: str,
    require_touch_coords: bool = True,
) -> dict[str, Any]:
    """Load, SHA-256 verify, parse NOVA_WEB lines, and verify touch/rotation/lifecycle invariants."""
    raw = load_pinned_bytes(console_path, console_pin)
    events = parse_nova_web_console_log(raw, str(console_path))
    lifecycle_summary = verify_touch_rotation_events(
        events, target=target, require_touch_coords=require_touch_coords,
    )
    return {
        "schema": VERDICT_SCHEMA,
        "status": "PASSED",
        "sourceSchema": "nova.platform.mobile_web.console_log.v1",
        "browserTarget": target,
        "logPin": console_pin,
        "lifecycle": lifecycle_summary,
    }


def verify_lifecycle_manifest(
    manifest_path: Path,
    manifest_pin: str,
    *,
    base_dir: Path | None = None,
    matrix_info: dict[str, Any] | None = None,
    require_both_targets: bool = False,
    require_touch_coords: bool = True,
    require_android_rotation: bool = False,
) -> dict[str, Any]:
    """Verify a pinned manifest referencing multiple Android Chrome & iOS Safari capture logs."""
    manifest = load_pinned_json(manifest_path, manifest_pin)
    _require(manifest.get("schema") == MANIFEST_SCHEMA,
             f"unexpected manifest schema: {manifest.get('schema')!r}")

    raw_base = base_dir if base_dir is not None else manifest_path.parent
    check_plain_entry(raw_base)
    _require(raw_base.is_dir(), f"manifest base directory missing: {raw_base}")

    entries = manifest.get("logs")
    _require(isinstance(entries, list), "manifest.logs must be a list")

    verified: list[dict[str, Any]] = []
    seen_pins: set[str] = set()
    coverage: dict[str, dict[str, str]] = {t: {} for t in VALID_TARGETS}

    for idx, entry in enumerate(entries):
        _require(isinstance(entry, dict), f"manifest.logs[{idx}] must be an object")
        raw_file = entry.get("file")
        pin = entry.get("sha256")
        _require(_is_digest(pin), f"manifest.logs[{idx}] invalid sha256 pin")
        _require(pin not in seen_pins, f"duplicate log sha256 pin in manifest: {pin}")
        seen_pins.add(pin)

        resolved_file = resolve_safe_member_path(raw_base, raw_file)
        verdict = verify_capture_log_file(
            resolved_file,
            pin,
            matrix_info=matrix_info,
            require_touch_coords=require_touch_coords,
            require_android_rotation=require_android_rotation,
        )

        target = verdict["browserTarget"]
        pkg = verdict["packageKey"]
        if "browserTarget" in entry:
            _require(entry["browserTarget"] == target,
                     f"manifest.logs[{idx}] browserTarget mismatch")
        if "packageKey" in entry:
            _require(entry["packageKey"] == pkg,
                     f"manifest.logs[{idx}] packageKey mismatch")
        _require(pkg not in coverage[target],
                 f"duplicate capture log for {target} / {pkg}")
        coverage[target][pkg] = pin
        verified.append(verdict)

    missing_targets = [t for t in VALID_TARGETS if not coverage[t]]
    blocked = require_both_targets and (len(missing_targets) > 0 or len(verified) == 0)
    if not require_both_targets:
        _require(len(verified) > 0, "manifest.logs must contain at least one log")

    return {
        "schema": MANIFEST_VERDICT_SCHEMA,
        "verdict": "BLOCKED" if blocked else "PASSED",
        "manifestPin": manifest_pin,
        "matrixBound": matrix_info is not None,
        "verifiedCount": len(verified),
        "missingTargets": missing_targets,
        "coverage": coverage,
        "logs": verified,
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
        raise TouchRotationLifecycleError(str(exc)) from exc


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_log = sub.add_parser("check-log", help="Verify one pinned JSON capture log or session.v1")
    p_log.add_argument("--log", type=Path, required=True)
    p_log.add_argument("--log-pin", required=True)
    p_log.add_argument("--matrix", type=Path)
    p_log.add_argument("--matrix-pin")
    p_log.add_argument("--out", type=Path)

    p_con = sub.add_parser("check-console", help="Verify a pinned raw NOVA_WEB console log file")
    p_con.add_argument("--log", type=Path, required=True)
    p_con.add_argument("--log-pin", required=True)
    p_con.add_argument("--target", choices=VALID_TARGETS, required=True)
    p_con.add_argument("--out", type=Path)

    p_man = sub.add_parser("check-manifest", help="Verify a manifest of mobile touch/rotation logs")
    p_man.add_argument("--manifest", type=Path, required=True)
    p_man.add_argument("--manifest-pin", required=True)
    p_man.add_argument("--base-dir", type=Path)
    p_man.add_argument("--matrix", type=Path)
    p_man.add_argument("--matrix-pin")
    p_man.add_argument("--require-both-targets", action="store_true")
    p_man.add_argument("--out", type=Path)
    for command in (p_log, p_man):
        command.add_argument("--require-android-rotation", action="store_true",
                             help="Require measured screen and viewport rotation for Android Chrome")

    args = parser.parse_args(argv)
    try:
        if args.command == "check-log":
            matrix_info = _load_optional_matrix(args.matrix, args.matrix_pin)
            result = verify_capture_log_file(args.log, args.log_pin, matrix_info=matrix_info,
                                             require_android_rotation=args.require_android_rotation)
            if args.out is not None:
                _write_json_new(args.out, result)
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0

        if args.command == "check-console":
            result = verify_console_log_file(args.log, args.log_pin, target=args.target)
            if args.out is not None:
                _write_json_new(args.out, result)
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0

        matrix_info = _load_optional_matrix(args.matrix, args.matrix_pin)
        result = verify_lifecycle_manifest(
            args.manifest,
            args.manifest_pin,
            base_dir=args.base_dir,
            matrix_info=matrix_info,
            require_both_targets=args.require_both_targets,
            require_android_rotation=args.require_android_rotation,
        )
        if args.out is not None:
            _write_json_new(args.out, result)
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0 if result["verdict"] == "PASSED" else 2
    except TouchRotationLifecycleError as exc:
        print(f"mobile touch/rotation lifecycle check failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
