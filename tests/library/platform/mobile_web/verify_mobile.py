"""Offline verifier for LBSHIP-05 mobile browser acceptance.

Binds mobile browser evidence strictly to a frozen LBSHIP-03 desktop matrix.json
and rejects desktop emulation, software WebGL, swapped site bytes, incomplete
touch/rotation/visibility/context-loss coverage, or missing Android Chrome /
iOS Safari physical device evidence.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys

REQUIRED_TARGETS = ("android-chrome", "ios-safari")
REQUIRED_PACKAGES = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)
_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_SOFTWARE_RENDERERS = (
    "swiftshader",
    "llvmpipe",
    "softpipe",
    "mesa offscreen",
    "microsoft basic render",
    "apple software",
    "software rasterizer",
    "google swiftshader",
)
_DESKTOP_UA_TOKENS = (
    "headlesschrome",
    "windows nt",
    "win64",
    "wow64",
    "macintosh",
    "x11;",
    "cros ",
)


class MobileWebError(ValueError):
    """Raised when a frozen matrix, package, or mobile evidence record fails checks."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise MobileWebError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_number(value: object) -> bool:
    return type(value) in (int, float)


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _check_plain(path: Path) -> None:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)):
        raise MobileWebError(f"linked or reparse entry rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise MobileWebError(f"unsupported file type: {path}")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _load_pinned_json(path: Path, pin: str) -> dict:
    _require(_is_digest(pin), f"invalid sha256 pin for {path}")
    _check_plain(path)
    _require(path.is_file(), f"missing regular file: {path}")
    raw = path.read_bytes()
    actual = _sha256_bytes(raw)
    _require(actual == pin, f"digest mismatch for {path}: expected {pin}, got {actual}")

    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise MobileWebError(f"duplicate JSON key {k!r} in {path}")
            obj[k] = v
        return obj

    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MobileWebError(f"invalid JSON in {path}: {exc}") from exc
    _require(isinstance(parsed, dict), f"expected JSON object in {path}")
    return parsed


def load_frozen_web_matrix(matrix_path: Path, matrix_pin: str) -> dict:
    """Validate and extract the four frozen Web builds from an LBSHIP-03 matrix.json."""
    matrix = _load_pinned_json(matrix_path, matrix_pin)
    builds = matrix.get("builds")
    _require(isinstance(builds, dict), "matrix.json missing builds map")
    web_builds = {}
    kits = set()
    for key in REQUIRED_PACKAGES:
        entry = builds.get(key)
        _require(isinstance(entry, dict), f"matrix.json missing frozen build {key}")
        _, expected_profile, expected_lang = key.split("/")
        _require(entry.get("target") == "web", f"{key}: expected target=web")
        _require(entry.get("profile") == expected_profile, f"{key}: profile mismatch")
        _require(entry.get("language") == expected_lang, f"{key}: language mismatch")
        _require(_is_digest(entry.get("buildId")), f"{key}: invalid buildId")
        _require(_is_digest(entry.get("receipt")), f"{key}: invalid receipt sha256")
        _require(_is_digest(entry.get("kit")), f"{key}: invalid kit sha256")
        kits.add(entry["kit"])
        files = entry.get("files")
        _require(isinstance(files, dict) and files, f"{key}: missing files map")
        for rel, digest in files.items():
            _require(_is_str(rel) and rel and not rel.startswith("/") and ".." not in rel.split("/"),
                     f"{key}: invalid file path {rel!r}")
            _require(_is_digest(digest), f"{key}: invalid digest for {rel}")
        for req in ("index.html", "main.js", "bootstrap.js",
                    "p/delivery.json", "p/catalog.json", "p/startup.pack", "p/onDemand.pack",
                    "q/delivery.json", "q/catalog.json", "q/startup.pack", "q/onDemand.pack"):
            _require(req in files, f"{key}: missing required file {req}")
        if expected_profile == "shipping":
            _require("p/sources.json" not in files and "q/sources.json" not in files,
                     f"{key}: shipping build must not contain sources.json")
        if expected_lang == "native":
            _require("nova.wasm" in files and "nova.js" in files, f"{key}: native build missing nova.wasm/js")
            _require(not any(name.startswith("_framework/") for name in files),
                     f"{key}: native build must not include _framework/")
        else:
            _require("_framework/dotnet.js" in files, f"{key}: managed build missing _framework/dotnet.js")
        content = entry.get("content")
        _require(isinstance(content, dict) and set(content.keys()) == {"p", "q"},
                 f"{key}: content must contain p and q")
        for slot in ("p", "q"):
            c = content[slot]
            _require(isinstance(c, dict), f"{key}: invalid content.{slot}")
            for field in ("buildId", "compatibility", "contentRevision", "delivery"):
                _require(_is_digest(c.get(field)), f"{key}: invalid content.{slot}.{field}")
            _require(c["contentRevision"] == files[f"{slot}/catalog.json"],
                     f"{key}: content.{slot}.contentRevision mismatch with catalog.json")
            _require(c["delivery"] == files[f"{slot}/delivery.json"],
                     f"{key}: content.{slot}.delivery mismatch with delivery.json")
        _require(content["p"]["buildId"] == content["q"]["buildId"], f"{key}: p/q content buildId mismatch")
        _require(content["p"]["compatibility"] == content["q"]["compatibility"],
                 f"{key}: p/q compatibility mismatch")
        _require(content["p"]["contentRevision"] != content["q"]["contentRevision"],
                 f"{key}: p/q contentRevision must differ")
        web_builds[key] = entry
    _require(len(kits) == 1, "all four frozen Web builds must share the same kit sha256")
    return {
        "matrixPin": matrix_pin,
        "kit": next(iter(kits)),
        "builds": web_builds,
    }


def _verify_device_environment(target: str, env: dict) -> dict:
    _require(target in REQUIRED_TARGETS, f"unsupported mobile target: {target}")
    _require(isinstance(env, dict), "session.environment must be an object")
    _require(_is_bool(env.get("emulated")) and env["emulated"] is False,
             "emulated browser environment is rejected")
    ua = env.get("userAgent")
    _require(_is_str(ua) and len(ua.strip()) >= 12, "missing userAgent")
    ua_low = ua.casefold()
    for bad in _DESKTOP_UA_TOKENS:
        _require(bad not in ua_low, f"desktop or headless userAgent token rejected: {bad}")
    platform = env.get("platform")
    _require(_is_str(platform) and platform.strip(), "missing navigator.platform")
    plat_low = platform.casefold()
    _require(not any(tok in plat_low for tok in ("win32", "win64", "macintel", "linux x86_64", "linux i686")),
             f"desktop navigator.platform rejected: {platform}")
    touch_points = env.get("maxTouchPoints")
    _require(_is_int(touch_points) and touch_points >= 1, "physical touch capability (maxTouchPoints >= 1) required")
    model = env.get("deviceModel")
    _require(_is_str(model) and model.strip() and "simulator" not in model.casefold()
             and "emulator" not in model.casefold(),
             f"invalid or simulated deviceModel: {model!r}")
    os_ver = env.get("osVersion")
    _require(_is_str(os_ver) and os_ver.strip(), "missing osVersion")
    browser_ver = env.get("browserVersion")
    _require(_is_str(browser_ver) and browser_ver.strip(), "missing browserVersion")
    renderer = env.get("webglRenderer")
    vendor = env.get("webglVendor")
    _require(_is_str(renderer) and renderer.strip(), "missing webglRenderer")
    _require(_is_str(vendor) and vendor.strip(), "missing webglVendor")
    ren_low = renderer.casefold()
    for bad in _SOFTWARE_RENDERERS:
        _require(bad not in ren_low, f"software WebGL renderer rejected: {renderer}")

    if target == "android-chrome":
        _require("android" in ua_low and "chrome/" in ua_low,
                 f"android-chrome requires Android Chrome userAgent, got: {ua}")
        _require("edga/" not in ua_low and "firefox" not in ua_low,
                 f"non-Chrome Android browser rejected: {ua}")
        serial = env.get("deviceId")
        _require(_is_str(serial) and serial.strip() and not serial.startswith("emulator-"),
                 f"android-chrome requires physical deviceId, got: {serial!r}")
    else:
        _require(("iphone" in ua_low or "ipad" in ua_low) and "safari/" in ua_low,
                 f"ios-safari requires iPhone/iPad Safari userAgent, got: {ua}")
        _require(not any(tok in ua_low for tok in ("crios/", "fxios/", "edgios/", "chrome/")),
                 f"non-Safari iOS browser rejected: {ua}")
        _require("simulator" not in os_ver.casefold(), "iOS Simulator rejected")

    return {
        "deviceModel": model,
        "osVersion": os_ver,
        "browserVersion": browser_ver,
        "webglRenderer": renderer,
        "webglVendor": vendor,
        "maxTouchPoints": touch_points,
    }


def _verify_http_responses(responses: object, expected_files: dict, profile: str) -> dict:
    _require(isinstance(responses, list) and len(responses) > 0, "missing served HTTP responses")
    served = set()
    total_bytes = 0
    for idx, item in enumerate(responses):
        _require(isinstance(item, dict), f"httpResponses[{idx}] must be an object")
        rel = item.get("path")
        status = item.get("status")
        digest = item.get("sha256")
        size = item.get("bytes")
        _require(_is_str(rel) and rel, f"httpResponses[{idx}] missing path")
        _require(_is_int(status) and status in (200, 304), f"httpResponses[{idx}] unexpected status {status}")
        _require(_is_int(size) and size >= 0, f"httpResponses[{idx}] invalid bytes")
        if profile == "shipping":
            _require(not rel.endswith("sources.json"), f"shipping run served sources.json: {rel}")
        _require(rel in expected_files, f"served file not in frozen LBSHIP-03 package: {rel}")
        if status == 200:
            _require(_is_digest(digest), f"httpResponses[{idx}] missing sha256")
            _require(digest == expected_files[rel],
                     f"served byte mismatch for {rel}: expected {expected_files[rel]}, got {digest}")
            total_bytes += size
        served.add(rel)
    for req in ("index.html", "main.js", "bootstrap.js",
                "p/delivery.json", "p/catalog.json", "p/startup.pack", "p/onDemand.pack",
                "q/delivery.json", "q/catalog.json", "q/startup.pack", "q/onDemand.pack"):
        _require(req in served, f"frozen package file was never served: {req}")
    return {"responses": len(responses), "uniqueFiles": len(served), "transferredBytes": total_bytes}


def _color_label(event: dict) -> str:
    r, g, b, a = event.get("r"), event.get("g"), event.get("b"), event.get("a")
    if not all(_is_int(v) for v in (r, g, b, a)):
        raise MobileWebError("present event missing integer RGBA channels")
    if (r, g, b, a) == (255, 0, 0, 255):
        return "red"
    if (r, g, b, a) == (0, 255, 0, 255):
        return "green"
    raise MobileWebError(f"unexpected center pixel RGBA=({r},{g},{b},{a})")


def _verify_events(events: object, build: dict, observation: object) -> dict:
    _require(isinstance(events, list) and len(events) >= 10, "insufficient NOVA_WEB events")
    profile = build["profile"]
    language = build["language"]
    expected_abi = 1 if profile == "development" else 3
    p_rev = build["content"]["p"]["contentRevision"]
    q_rev = build["content"]["q"]["contentRevision"]
    c_build = build["content"]["p"]["buildId"]

    app_evt = None
    startup_evt = None
    release_evt = None
    stopped_evt = None
    touch_down = 0
    touch_up = 0
    touch_cancel_idx = -1
    cancel_verified = False
    rotation_idx = -1
    rotation_verified = False
    vis_hidden_idx = -1
    vis_resumed_idx = -1
    vis_suspended_seen = False
    vis_resumed_present = False
    ctx_lost_idx = -1
    ctx_restored_idx = -1
    device_before_loss = None
    device_after_recovery = None
    post_recovery_touch_idx = -1
    post_recovery_color_before = None
    post_recovery_verified = False

    colors_seen = set()
    revisions_seen = set()
    initial_aspect = None
    rotated_dims = None
    rotated_target_gen = None
    last_present = None
    present_count = 0

    for idx, evt in enumerate(events):
        _require(isinstance(evt, dict), f"events[{idx}] must be an object")
        name = evt.get("event")
        _require(_is_str(name) and name, f"events[{idx}] missing event name")
        _require(_is_number(evt.get("nowMs")), f"events[{idx}] missing numeric nowMs")
        _require(_is_int(evt.get("frame")) and evt["frame"] >= 0, f"events[{idx}] invalid frame")

        if name == "error":
            raise MobileWebError(f"runtime reported error event: {evt.get('message')}")
        elif name == "application":
            _require(app_evt is None, "duplicate application event")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "application status != 0")
            _require(evt.get("appBuildId") == build["buildId"], "application buildId mismatch")
            _require(_is_int(evt.get("abi")) and evt["abi"] == expected_abi, "application abi mismatch")
            app_evt = evt
        elif name == "startup":
            _require(startup_evt is None, "duplicate startup event")
            _require(evt.get("language") == language, "startup language mismatch")
            _require(evt.get("profile") == profile, "startup profile mismatch")
            w, h, dpr = evt.get("width"), evt.get("height"), evt.get("dpr")
            _require(_is_int(w) and w > 0 and _is_int(h) and h > 0 and _is_number(dpr) and dpr > 0,
                     "invalid startup dimensions/dpr")
            initial_aspect = w > h
            startup_evt = evt
        elif name == "pointerdown":
            _require(evt.get("pointerType") == "touch",
                     f"LBSHIP-05 requires real touch input, got pointerType={evt.get('pointerType')!r}")
            touch_down += 1
            if ctx_restored_idx >= 0 and device_after_recovery is not None and post_recovery_touch_idx < 0:
                post_recovery_touch_idx = idx
                if last_present is not None:
                    post_recovery_color_before = _color_label(last_present)
        elif name == "pointerup":
            _require(evt.get("pointerType") == "touch",
                     f"LBSHIP-05 requires real touch input, got pointerType={evt.get('pointerType')!r}")
            touch_up += 1
        elif name in ("pointercancel", "lostpointercapture"):
            if touch_cancel_idx < 0:
                touch_cancel_idx = idx
        elif name == "resize":
            w, h = evt.get("width"), evt.get("height")
            _require(_is_int(w) and w > 0 and _is_int(h) and h > 0, "invalid resize dimensions")
            if initial_aspect is not None and (w > h) != initial_aspect and rotation_idx < 0:
                rotation_idx = idx
                rotated_dims = (w, h)
        elif name == "visibilitychange":
            hidden = evt.get("hidden")
            _require(_is_bool(hidden), "visibilitychange.hidden must be boolean")
            if hidden and vis_hidden_idx < 0:
                vis_hidden_idx = idx
            elif (not hidden) and vis_hidden_idx >= 0 and vis_resumed_idx < 0:
                vis_resumed_idx = idx
        elif name == "pagehide":
            if evt.get("persisted") is True and vis_hidden_idx < 0:
                vis_hidden_idx = idx
        elif name == "pageshow":
            if vis_hidden_idx >= 0 and vis_resumed_idx < 0:
                vis_resumed_idx = idx
        elif name == "webglcontextlost":
            if ctx_lost_idx < 0:
                ctx_lost_idx = idx
                if last_present is not None:
                    device_before_loss = last_present["device"]
        elif name == "webglcontextrestored":
            if ctx_lost_idx >= 0 and ctx_restored_idx < 0:
                ctx_restored_idx = idx
        elif name == "state":
            active = evt.get("active")
            suspended = evt.get("suspended")
            captured = evt.get("captured")
            pressed = evt.get("pressed")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            _require(_is_bool(active) and _is_bool(suspended), "state missing booleans")
            _require(_is_int(captured) and _is_int(pressed) and _is_int(device) and _is_int(tgen),
                     "state missing integer counters")
            if touch_cancel_idx >= 0 and idx > touch_cancel_idx and not cancel_verified:
                if captured == 0 and pressed == 0:
                    cancel_verified = True
            if rotation_idx >= 0 and idx > rotation_idx and rotated_target_gen is None:
                if evt.get("width") == rotated_dims[0] and evt.get("height") == rotated_dims[1] and tgen >= 2:
                    rotated_target_gen = tgen
            if vis_hidden_idx >= 0 and idx > vis_hidden_idx and vis_resumed_idx < 0:
                if not active and suspended:
                    vis_suspended_seen = True
            if ctx_restored_idx >= 0 and idx > ctx_restored_idx and device_before_loss is not None:
                if device > device_before_loss and active:
                    device_after_recovery = device
        elif name == "present":
            present_count += 1
            _require(evt.get("build") == c_build, "present content buildId mismatch")
            rev = evt.get("revision")
            _require(rev in (p_rev, q_rev), f"present revision {rev!r} not in frozen p/q")
            revisions_seen.add(rev)
            color = _color_label(evt)
            colors_seen.add(color)
            if rev == p_rev:
                _require(color == "red", "p revision must render red center pixel")
            else:
                _require(color == "green", "q revision must render green center pixel")
            _require(_is_bool(evt.get("managed")) and evt["managed"] == (language == "managed"),
                     "present managed flag mismatch")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            _require(_is_int(device) and device >= 1 and _is_int(tgen) and tgen >= 1,
                     "present invalid device/targetGeneration")
            if rotation_idx >= 0 and idx > rotation_idx and rotated_dims is not None:
                if evt.get("width") == rotated_dims[0] and evt.get("height") == rotated_dims[1] and tgen >= 2:
                    rotation_verified = True
            if vis_resumed_idx >= 0 and idx > vis_resumed_idx:
                vis_resumed_present = True
            if ctx_restored_idx >= 0 and idx > ctx_restored_idx and device_before_loss is not None:
                if device > device_before_loss:
                    device_after_recovery = device
            if (post_recovery_touch_idx >= 0 and idx > post_recovery_touch_idx
                    and device_after_recovery is not None and device >= device_after_recovery):
                if post_recovery_color_before is None or color != post_recovery_color_before:
                    post_recovery_verified = True
            last_present = evt
        elif name == "release":
            _require(release_evt is None, "duplicate release event")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "release status != 0")
            _require(_is_int(evt.get("runtime")) and evt["runtime"] == 0, "runtime token leaked at release")
            _require(_is_bool(evt.get("display")) and evt["display"] is False, "display leaked at release")
            _require(_is_bool(evt.get("state")) and evt["state"] is False, "state leaked at release")
            _require(_is_int(evt.get("sourceReferences")) and evt["sourceReferences"] == 0,
                     "sourceReferences leaked at release")
            release_evt = evt
        elif name == "stopped":
            _require(stopped_evt is None, "duplicate stopped event")
            _require(_is_bool(evt.get("ok")) and evt["ok"] is True, "stopped.ok must be true")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "stopped.status != 0")
            stopped_evt = evt

    _require(app_evt is not None, "missing application event")
    _require(startup_evt is not None, "missing startup event")
    _require(present_count >= 2, "expected at least 2 present events")
    _require(colors_seen == {"red", "green"} and revisions_seen == {p_rev, q_rev},
             "mobile run must verify both p (red) and q (green) content revisions")
    _require(touch_down >= 1 and touch_up >= 1, "missing touch pointerdown/pointerup pair")
    _require(touch_cancel_idx >= 0 and cancel_verified, "missing touch cancel recovery check")
    _require(rotation_idx >= 0 and rotation_verified, "missing orientation rotation resize/present check")
    _require(vis_hidden_idx >= 0 and vis_suspended_seen and vis_resumed_idx > vis_hidden_idx and vis_resumed_present,
             "missing page hide/suspend/resume present cycle")
    _require(ctx_lost_idx >= 0 and ctx_restored_idx > ctx_lost_idx
             and device_before_loss is not None and device_after_recovery is not None
             and device_after_recovery > device_before_loss,
             "missing WebGL2 context loss and device generation recovery")
    _require(post_recovery_touch_idx >= 0 and post_recovery_verified,
             "missing post-recovery valid touch input and color change")
    _require(release_evt is not None and stopped_evt is not None, "missing clean release/stopped events")

    _require(isinstance(observation, dict), "missing observation block")
    has_inspect = observation.get("novaInspectPresent")
    _require(_is_bool(has_inspect), "observation.novaInspectPresent must be boolean")
    if profile == "shipping":
        _require(has_inspect is False, "shipping package must not expose novaInspect")
    else:
        _require(has_inspect is True, "development package must expose novaInspect")
        _require(observation.get("novaInspectAfterStop") is None,
                 "development novaInspect must return null after stop")

    return {
        "presents": present_count,
        "touchDowns": touch_down,
        "touchUps": touch_up,
        "deviceBeforeLoss": device_before_loss,
        "deviceAfterRecovery": device_after_recovery,
        "rotatedDimensions": list(rotated_dims),
    }


def verify_session(matrix_info: dict, session_path: Path, session_pin: str) -> dict:
    """Verify one physical mobile browser session against the frozen desktop Web matrix."""
    session = _load_pinned_json(session_path, session_pin)
    _require(session.get("schema") == "nova.platform.mobile_web.session.v1",
             f"unexpected session schema: {session.get('schema')!r}")
    _require(session.get("matrixPin") == matrix_info["matrixPin"],
             "session matrixPin does not match frozen LBSHIP-03 matrix")
    target = session.get("browserTarget")
    pkg_key = session.get("packageKey")
    _require(pkg_key in matrix_info["builds"], f"unknown packageKey: {pkg_key!r}")
    build = matrix_info["builds"][pkg_key]
    _require(session.get("receiptPin") == build["receipt"],
             f"{pkg_key}: session receiptPin does not match frozen LBSHIP-03 receipt")
    _require(session.get("buildId") == build["buildId"],
             f"{pkg_key}: session buildId does not match frozen LBSHIP-03 buildId")
    _require(_is_bool(session.get("serverClosed")) and session["serverClosed"] is True,
             "local HTTP server must be verified closed")

    env_summary = _verify_device_environment(target, session.get("environment"))
    http_summary = _verify_http_responses(session.get("httpResponses"), build["files"], build["profile"])
    event_summary = _verify_events(session.get("events"), build, session.get("observation"))

    return {
        "schema": "nova.platform.mobile_web.session_verdict.v1",
        "status": "PASSED",
        "browserTarget": target,
        "packageKey": pkg_key,
        "matrixPin": matrix_info["matrixPin"],
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "sessionPin": session_pin,
        "environment": env_summary,
        "http": http_summary,
        "events": event_summary,
    }


def verify_gate(matrix_path: Path, matrix_pin: str, session_specs: list[tuple[Path, str]]) -> dict:
    """Evaluate full LBSHIP-05 gate across Android Chrome and iOS Safari."""
    matrix_info = load_frozen_web_matrix(matrix_path, matrix_pin)
    coverage = {target: {} for target in REQUIRED_TARGETS}
    verified = []
    seen_pins = set()

    for session_path, session_pin in session_specs:
        verdict = verify_session(matrix_info, session_path, session_pin)
        _require(session_pin not in seen_pins, f"duplicate session pin supplied: {session_pin}")
        seen_pins.add(session_pin)
        target = verdict["browserTarget"]
        pkg = verdict["packageKey"]
        _require(pkg not in coverage[target], f"duplicate session for {target} / {pkg}")
        coverage[target][pkg] = session_pin
        verified.append(verdict)

    missing = {}
    for target in REQUIRED_TARGETS:
        absent = [pkg for pkg in REQUIRED_PACKAGES if pkg not in coverage[target]]
        if absent:
            missing[target] = absent

    passed = len(missing) == 0
    return {
        "schema": "nova.platform.mobile_web.gate.v1",
        "verdict": "PASSED" if passed else "BLOCKED",
        "matrixPin": matrix_info["matrixPin"],
        "kit": matrix_info["kit"],
        "requiredTargets": list(REQUIRED_TARGETS),
        "requiredPackages": list(REQUIRED_PACKAGES),
        "verifiedCount": len(verified),
        "missing": missing,
        "coverage": coverage,
        "sessions": verified,
    }


def _parse_session_arg(value: str) -> tuple[Path, str]:
    if "=" not in value:
        raise MobileWebError(f"expected <session.json>=<sha256>, got: {value!r}")
    raw_path, pin = value.rsplit("=", 1)
    return Path(raw_path).resolve(), pin


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_mat = sub.add_parser("check-matrix", help="Validate frozen LBSHIP-03 desktop matrix.json")
    p_mat.add_argument("--matrix", type=Path, required=True)
    p_mat.add_argument("--matrix-pin", required=True)

    p_ses = sub.add_parser("verify-session", help="Verify one mobile browser session record")
    p_ses.add_argument("--matrix", type=Path, required=True)
    p_ses.add_argument("--matrix-pin", required=True)
    p_ses.add_argument("--session", type=Path, required=True)
    p_ses.add_argument("--session-pin", required=True)
    p_ses.add_argument("--out", type=Path)

    p_gate = sub.add_parser("verify-gate", help="Evaluate full LBSHIP-05 gate across Android Chrome & iOS Safari")
    p_gate.add_argument("--matrix", type=Path, required=True)
    p_gate.add_argument("--matrix-pin", required=True)
    p_gate.add_argument("--session", action="append", default=[], metavar="PATH=SHA256")
    p_gate.add_argument("--out", type=Path)

    args = parser.parse_args(argv)
    try:
        if args.command == "check-matrix":
            info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
            summary = {
                "schema": "nova.platform.mobile_web.matrix_check.v1",
                "status": "OK",
                "matrixPin": info["matrixPin"],
                "kit": info["kit"],
                "packages": {k: {"buildId": v["buildId"], "receipt": v["receipt"], "fileCount": len(v["files"])}
                             for k, v in info["builds"].items()},
            }
            print(json.dumps(summary, indent=2, sort_keys=True))
            return 0
        if args.command == "verify-session":
            info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
            result = verify_session(info, args.session.resolve(), args.session_pin)
            if args.out:
                _require(not os.path.lexists(args.out), f"refusing to overwrite existing {args.out}")
                args.out.parent.mkdir(parents=True, exist_ok=True)
                args.out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0
        specs = [_parse_session_arg(item) for item in args.session]
        result = verify_gate(args.matrix.resolve(), args.matrix_pin, specs)
        if args.out:
            _require(not os.path.lexists(args.out), f"refusing to overwrite existing {args.out}")
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0 if result["verdict"] == "PASSED" else 2
    except MobileWebError as exc:
        print(f"LBSHIP-05 verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
