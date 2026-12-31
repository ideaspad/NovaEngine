"""Offline 8-cell mobile browser matrix aggregator for LBSHIP-05.

Binds all 8 required mobile browser acceptance cells:
  {android-chrome, ios-safari} x
  {web/development/native, web/development/managed,
   web/shipping/native, web/shipping/managed}
strictly to one frozen LBSHIP-03 desktop matrix.json pin, integrating
verify_mobile.py (session + gate verification) and check_screenshots.py
(portrait/landscape 25-point red/green pixel verification).

Every paired screenshot set must match the same cell's independently pinned
session events, including the displayed frames and capture windows.
Explicit synthetic screenshot controls are for offline checks only.
For a Chrome capture, pass --session, --screenshots and --capture for the
same run, each pinned independently. The capture binds the full CDP exchange
and driver actions to both the session and its screenshot manifest.
For Safari, --safari-replay adds a byte-for-byte reconstruction from pinned
HTTP, observation and console files to the session and screenshot checks.

Honestly emits verdict="BLOCKED" (exit 2) whenever physical mobile runs or
pinned screenshot sets are absent or incomplete, verdict="PASSED" (exit 0)
only when all 8 cells pass both session and screenshot verification, and
exits 1 on any tamper, emulation, spoofing, schema, pin, or path violation.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import sys
import tempfile
from typing import Any

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_screenshots as cs
import run_ios_safari as safari
import verify_mobile as vm

MATRIX_REPORT_SCHEMA = "nova.platform.mobile_web.matrix_report.v1"
MATRIX_INPUTS_SCHEMA = "nova.platform.mobile_web.matrix_inputs.v1"

REQUIRED_TARGETS = vm.REQUIRED_TARGETS
REQUIRED_PACKAGES = vm.REQUIRED_PACKAGES
REQUIRED_CELLS: tuple[tuple[str, str], ...] = tuple(
    (target, pkg) for target in REQUIRED_TARGETS for pkg in REQUIRED_PACKAGES
)
DEFAULT_FROZEN_B3_MATRIX = Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json")
DEFAULT_FROZEN_B3_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_RELATIVE_RE = re.compile(r"^[A-Za-z]:(?![\\/])")
_REQUIRED_ORIENTATIONS = sorted(cs.VALID_ORIENTATIONS)
_REQUIRED_COLORS = sorted(cs.VALID_COLORS)
PinnedFile = tuple[Path, str]
SafariInputs = tuple[PinnedFile, PinnedFile, PinnedFile]


class MobileMatrixError(vm.MobileWebError):
    """Raised when the frozen matrix, inputs, sessions, or screenshots fail validation."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise MobileMatrixError(message)


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _reject_drive_relative(path: Path, label: str) -> None:
    raw = str(path)
    _require("\x00" not in raw, f"{label} contains NUL byte")
    # Windows drive-relative path like "C:relative\\file.json" (drive present, not absolute)
    if _DRIVE_RELATIVE_RE.match(raw) or (path.drive and not path.is_absolute()):
        raise MobileMatrixError(f"drive-relative path rejected for {label}: {raw!r}")


def _check_plain_input(path: Path, label: str) -> None:
    _reject_drive_relative(path, label)
    try:
        vm._check_plain(path)
    except OSError as exc:
        raise MobileMatrixError(f"cannot stat {label} ({path}): {exc}") from exc
    except vm.MobileWebError as exc:
        raise MobileMatrixError(f"{label}: {exc}") from exc
    _require(path.is_file(), f"missing regular file for {label}: {path}")


def _loads_strict_json(raw: bytes, source: str) -> dict[str, Any]:
    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for key, value in pairs:
            if key in obj:
                raise MobileMatrixError(f"duplicate JSON key {key!r} in {source}")
            obj[key] = value
        return obj

    def reject_constant(token: str) -> Any:
        raise MobileMatrixError(f"non-standard JSON constant {token!r} in {source}")

    try:
        parsed = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=reject_constant,
        )
    except MobileMatrixError:
        raise
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MobileMatrixError(f"invalid JSON in {source}: {exc}") from exc
    _require(isinstance(parsed, dict), f"expected JSON object in {source}")
    return parsed


def _load_pinned_strict_json(path: Path, pin: str, label: str) -> dict[str, Any]:
    _require(_is_digest(pin), f"invalid sha256 pin for {label}: {pin!r}")
    _check_plain_input(path, label)
    raw = path.read_bytes()
    actual = _sha256_bytes(raw)
    _require(actual == pin, f"digest mismatch for {label} ({path}): expected {pin}, got {actual}")
    return _loads_strict_json(raw, f"{label} ({path})")


def _resolve_safe_relative_file(base_dir: Path, raw_rel: object, label: str) -> Path:
    _require(_is_str(raw_rel) and raw_rel.strip() != "", f"{label} must be a non-empty relative path")
    _require(
        not raw_rel.startswith("/")
        and "\\" not in raw_rel
        and ":" not in raw_rel
        and "\x00" not in raw_rel,
        f"{label} must use POSIX relative path without drive letters: {raw_rel!r}",
    )
    rel_path = Path(raw_rel)
    _require(
        not rel_path.is_absolute() and rel_path.drive == "",
        f"{label} must not be absolute or drive-qualified: {raw_rel!r}",
    )
    parts = raw_rel.split("/")
    _require(all(part not in ("", ".", "..") for part in parts), f"unsafe relative path in {label}: {raw_rel!r}")

    _reject_drive_relative(base_dir, f"{label} base_dir")
    try:
        vm._check_plain(base_dir)
    except OSError as exc:
        raise MobileMatrixError(f"cannot stat base_dir for {label}: {exc}") from exc
    _require(base_dir.is_dir(), f"base_dir is not a directory for {label}: {base_dir}")

    cur = base_dir
    for part in parts[:-1]:
        cur = cur / part
        try:
            vm._check_plain(cur)
        except OSError as exc:
            raise MobileMatrixError(f"cannot stat directory {cur} for {label}: {exc}") from exc
        _require(cur.is_dir(), f"expected directory component in {label}: {cur}")

    target = cur / parts[-1]
    _check_plain_input(target, label)
    _require(
        target.resolve().is_relative_to(base_dir.resolve()),
        f"{label} escaped base_dir: {raw_rel!r}",
    )
    return target


def parse_pinned_spec(value: str, label: str) -> tuple[Path, str]:
    """Parse a CLI `<path>=<sha256>` argument without dereferencing symlinks."""
    _require(_is_str(value) and "=" in value, f"expected <path>=<sha256> for {label}, got: {value!r}")
    raw_path, pin = value.rsplit("=", 1)
    _require(raw_path.strip() != "", f"empty path in {label}: {value!r}")
    _require(_is_digest(pin), f"invalid sha256 pin in {label}: {pin!r}")
    path = Path(raw_path)
    _reject_drive_relative(path, label)
    return path, pin


def load_pinned_matrix_inputs(
    inputs_path: Path,
    inputs_pin: str,
    *,
    expected_matrix_pin: str | None = None,
) -> tuple[list[tuple[Path, str]], list[tuple[Path, str]]]:
    """Load session and screenshot manifest specs from a pinned matrix_inputs.v1 JSON file."""
    doc = _load_pinned_strict_json(inputs_path, inputs_pin, "matrix inputs")
    _require(
        doc.get("schema") == MATRIX_INPUTS_SCHEMA,
        f"unexpected matrix inputs schema: {doc.get('schema')!r}",
    )
    if "matrixPin" in doc:
        _require(_is_digest(doc["matrixPin"]), "invalid matrixPin in matrix inputs")
        if expected_matrix_pin is not None:
            _require(
                doc["matrixPin"] == expected_matrix_pin,
                f"matrix inputs matrixPin ({doc['matrixPin']}) does not match --matrix-pin ({expected_matrix_pin})",
            )

    base_dir = inputs_path.parent
    sessions_raw = doc.get("sessions", [])
    screenshots_raw = doc.get("screenshots", [])
    _require(isinstance(sessions_raw, list), "matrix inputs 'sessions' must be a list")
    _require(isinstance(screenshots_raw, list), "matrix inputs 'screenshots' must be a list")

    sessions: list[tuple[Path, str]] = []
    for idx, entry in enumerate(sessions_raw):
        _require(isinstance(entry, dict), f"inputs.sessions[{idx}] must be an object")
        pin = entry.get("sha256")
        _require(_is_digest(pin), f"inputs.sessions[{idx}] missing valid sha256")
        path = _resolve_safe_relative_file(base_dir, entry.get("file"), f"inputs.sessions[{idx}].file")
        sessions.append((path, pin))

    screenshots: list[tuple[Path, str]] = []
    for idx, entry in enumerate(screenshots_raw):
        _require(isinstance(entry, dict), f"inputs.screenshots[{idx}] must be an object")
        pin = entry.get("sha256")
        _require(_is_digest(pin), f"inputs.screenshots[{idx}] missing valid sha256")
        path = _resolve_safe_relative_file(base_dir, entry.get("file"), f"inputs.screenshots[{idx}].file")
        screenshots.append((path, pin))

    return sessions, screenshots


def _cell_key(target: str, package_key: str) -> str:
    return f"{target}:{package_key}"


def _verify_actions(actions: list[dict], commands: list[dict], replies: list[dict],
                    events: list[dict], shots: list[dict]) -> None:
    """Bind the Chrome driver's interactions to the already paired CDP stream."""
    import cdp_capture as cdp

    # Driver v1 has seven screenshots, four taps (including cancel and quit)
    # and a single navigation. Other screenshot formats use the legacy path.
    expected = (
        "navigation first composited touchStart touchEnd touch composited "
        "touchStart touchCancel cancel composited rotate rotatedSurface rotated composited "
        "background foreground resumed composited loseContext lossConfirmed restoreContext "
        "restored composited touchStart touchEnd recoveredTouch composited touchStart touchEnd stopped"
    ).split()
    _require([a.get("action") for a in actions] == expected, "Chrome driver action order mismatch")
    for key in ("eventCount", "monotonicNs"):
        numbers = [a.get(key) for a in actions]
        _require(all(type(n) is int and n >= 0 for n in numbers) and numbers == sorted(numbers),
                 f"invalid Chrome driver {key} sequence")
    _require(actions[-1]["eventCount"] == len(events) and actions[-1]["frame"] == events[-1]["frame"],
             "driver did not finish at session stop")
    _require(cdp._same_json([a["shot"] for a in actions if a["action"] == "composited"], shots),
             "composited actions differ from the screenshot manifest")

    # The same page may have reloaded at the same URL between observations.
    nav = [c for c in commands if c["method"] == "Page.navigate"]
    _require(len(nav) == 1, "one game navigation required")
    owner = "window.top === window && location.href === " + json.dumps(nav[0]["params"]["url"])
    epoch = actions[0].get("timeOrigin")
    _require(type(epoch) in (float, int) and math.isfinite(epoch) and epoch > 0, "invalid time origin")
    query = "(" + owner + ") ? (({epoch:performance.timeOrigin})) : ({wrongPage:true})"
    origins = [i for i, c in enumerate(commands) if c["method"] == "Runtime.evaluate"
               and c["params"].get("expression") == query]
    _require(len(origins) == 1 and origins[0] >= nav[0]["id"]
             and cdp._same_json(replies[origins[0]]["result"]["result"]["value"], {"epoch": epoch}),
             "time origin does not match the navigation response")
    prefix = "(" + owner + " && performance.timeOrigin === " + json.dumps(epoch) + ") ? ("

    def guarded(i: int) -> str:
        _require(origins[0] < i < len(commands) and commands[i]["method"] == "Runtime.evaluate",
                 "missing Chrome page check")
        expr = commands[i]["params"]["expression"]
        _require(_is_str(expr) and expr.startswith(prefix) and expr.endswith(") : ({wrongPage:true})"),
                 "Chrome page URL or time origin changed")
        return expr

    # Use command order as well as touch IDs. The fourth touch is the quit
    # button and must not be counted as another game input.
    indices = [i for i, c in enumerate(commands)
               if c["method"] == "Page.captureScreenshot" or c["method"].startswith("Input.")]
    steps = [(a, b["eventCount"]) for a, b in zip(actions, actions[1:])
             if a["action"] in ("composited", "touchStart", "touchEnd", "touchCancel")]
    _require(len(indices) == len(steps) == 15, "missing or additional Chrome interactions")
    pointer_id = None
    touch_id = 0
    for i, (a, end) in zip(indices, steps, strict=True):
        cmd, kind = commands[i], a["action"]
        check = guarded(i - 1)
        if kind == "composited":
            _require(cmd["method"] == "Page.captureScreenshot" and guarded(i + 1) == check,
                     "screenshot and touch order mismatch")
            continue
        value = replies[i - 1]["result"]["result"]["value"]
        points = []
        if kind == "touchStart":
            touch_id += 1
            point = a["point"]
            element = "canvas" if touch_id <= 3 else "quit"
            _require(isinstance(point, dict) and set(point) == {"x", "y"}
                     and all(type(v) is int and v >= 0 for v in point.values())
                     and f"document.getElementById('{element}')" in check
                     and cdp._same_json(value, dict(point, hit=True)), "wrong touch hit test")
            points.append(dict(point, id=touch_id))
        else:
            _require(a["point"] is None and value.get("visible") is True, "missing touch focus check")
        _require(type(a["touchId"]) is int and a["touchId"] == touch_id
                 and cmd["method"] == "Input.dispatchTouchEvent"
                 and cdp._same_json(cmd["params"], {"type": kind, "touchPoints": points})
                 and replies[i]["result"] == {}, "dispatch does not match driver touch")
        edges = [e for e in events[a["eventCount"]:end]
                 if e["event"] in ("pointerdown", "pointerup", "pointercancel", "quit")]
        if touch_id == 4:
            _require(not edges if kind == "touchStart" else
                     len(edges) == 1 and edges[0]["event"] == "quit" and edges[0]["reason"] == "button",
                     "quit touch mismatch")
        else:
            event = {"touchStart": "pointerdown", "touchEnd": "pointerup", "touchCancel": "pointercancel"}[kind]
            _require(len(edges) == 1 and edges[0]["event"] == event, "driver touch has no matching game input")
            _require(type(edges[0].get("pointerId")) is int, "invalid pointer identity")
            if kind == "touchStart":
                pointer_id = edges[0]["pointerId"]
                _require(cdp._same_json(point, {"x": edges[0]["clientX"], "y": edges[0]["clientY"]}),
                         "game touch coordinates differ from CDP")
            else:
                _require(edges[0]["pointerId"] == pointer_id, "game released a different pointer")


def _validate_driver(base: Path, files: dict, verdict: dict, session: dict) -> None:
    import cdp_capture as cdp

    def records(name: str) -> list[dict]:
        return cdp.load_pinned_cdp_messages(base / name, files[name])

    manifest = "drive/screenshots.json"
    shots = _load_pinned_strict_json(base / manifest, files[manifest], "screenshot manifest")["shots"]
    driver = _load_pinned_strict_json(base / "driver.json", files["driver.json"], "Chrome driver")
    count = driver.get("events")
    _require(type(count) is int and count == len(session["events"]), "Chrome driver event count mismatch")
    for name, key in (("commands.ndjson", "commandsPin"), ("cdp.ndjson", "cdpPin")):
        _require(verdict["capture"][key] == files[name], f"replay did not use captured {name}")
    _verify_actions(records("drive/actions.jsonl"), records("commands.ndjson"),
                    [x for x in records("cdp.ndjson") if "id" in x], session["events"], shots)


def _replay_capture(
    matrix_path: Path,
    info: dict,
    capture_path: Path,
    capture_pin: str,
    sessions: dict,
    manifests: dict[str, Path],
) -> dict:
    """Reassemble one physical Chrome session. Never trust a previous review directory."""
    import run_chrome_session as chrome

    meta = _load_pinned_strict_json(capture_path, capture_pin, "Chrome capture")
    package = meta.get("packageKey")
    _require(meta.get("schema") == "nova.platform.mobile_web.chrome_capture.v1", "wrong Chrome capture schema")
    _require(_is_str(package) and package in info["builds"], "unknown Chrome capture package")
    cell = ("android-chrome", package)
    _require(cell in sessions, f"capture requires its matching --session for {package}")
    session = sessions[cell]
    _require(all(meta.get(k) == session[k] for k in ("matrixPin", "buildId", "receiptPin")),
             "capture and session refer to different builds")
    files = meta.get("files")
    _require(isinstance(files, dict), "missing Chrome capture files")
    manifest = "drive/screenshots.json"
    mpin = files.get(manifest)
    _require(_is_digest(mpin) and mpin in manifests, f"capture requires matching --screenshots for {package}")
    base = capture_path.parent
    for name, digest in files.items():
        _require(_is_digest(digest), f"invalid capture file pin: {name}")
        _resolve_safe_relative_file(base, name, "Chrome capture file")
    _check_plain_input(manifests[mpin], "screenshot manifest")
    _require((base / manifest).resolve() == manifests[mpin].resolve(),
             "capture must use its own screenshot manifest and images")
    # Keep the independent session pin. A valid session from a second run of
    # precisely this build must not be paired with the first run's images.
    with tempfile.TemporaryDirectory(prefix="nova-web-matrix-") as scratch:
        review = Path(scratch) / "review"
        result = chrome.review(matrix_path, info["matrixPin"], capture_path, capture_pin, review)
        _require(result["sessionPin"] == session["sessionPin"], "capture did not reproduce the supplied session")
        _require(result["scope"] == "android-chrome" and result["result"] == "PASSED"
                 and result["capturePin"] == capture_pin and result["packageKey"] == package,
                 "capture replay returned the wrong identity or result")
        verdict = _loads_strict_json((review / "screens.json").read_bytes(), "replayed screenshot verdict")
        _require(verdict.get("sessionPin") == session["sessionPin"] and verdict["manifestPin"] == mpin,
                 "screenshot replay did not bind the supplied session and manifest")
        _validate_driver(base, files, verdict, _load_pinned_strict_json(
            review / "session.json", session["sessionPin"], "replayed session",
        ))
    verdict["capturePin"] = capture_pin
    return verdict



def _reject_synthetic_screenshot(item: dict, label: str) -> None:
    marker = item.get("syntheticControlOnly", False)
    _require(type(marker) is bool, f"{label}.syntheticControlOnly must be a boolean")
    _require(not marker, f"{label}.syntheticControlOnly=true cannot be used for mobile acceptance")


def _verify_bound_screenshot_manifest(
    matrix_info: dict[str, Any],
    manifest_path: Path,
    manifest_pin: str,
    session_inputs: dict[tuple[str, str], tuple[Path, str]],
    replay: dict | None = None,
    *,
    safari_cells: set[tuple[str, str]] | None = None,
) -> tuple[str, str, dict[str, Any]]:
    # Select the verified session by identity, never by input order. A
    # standalone manifest still contributes to the missing-evidence report.
    manifest = _load_pinned_strict_json(manifest_path, manifest_pin, "screenshot manifest")
    _reject_synthetic_screenshot(manifest, "screenshot manifest")
    shots = manifest.get("shots")
    if isinstance(shots, list):
        for index, shot in enumerate(shots):
            if isinstance(shot, dict):
                _reject_synthetic_screenshot(shot, f"shots[{index}]")
    target, pkg_key = manifest.get("browserTarget"), manifest.get("packageKey")
    _require(_is_str(target) and _is_str(pkg_key), "missing screenshot target or package")
    session_path, session_pin = session_inputs.get((target, pkg_key), (None, None))
    if safari_cells and (target, pkg_key) in safari_cells:
        _require("sessionPin" in manifest, "Safari replay requires sessionPin in screenshot manifest")
    if "sessionPin" in manifest:
        _require(_is_digest(manifest["sessionPin"]) and
                 (session_pin is None or manifest["sessionPin"] == session_pin),
                 f"screenshot sessionPin mismatch for {target} / {pkg_key}")

    if replay is not None:
        verdict = replay
    else:
        try:
            verdict = cs.verify_screenshot_manifest(
                manifest_path, manifest_pin, session_path=session_path, session_pin=session_pin,
            )
        except cs.ScreenshotError as exc:
            raise MobileMatrixError(f"screenshot manifest verification failed ({manifest_path}): {exc}") from exc

    _require(verdict.get("browserTarget") == target and verdict.get("packageKey") == pkg_key,
             "screenshot verdict disagrees with the pinned manifest")
    _require(verdict.get("sessionPin") == session_pin,
             f"screenshot verdict not bound to the supplied session for {target} / {pkg_key}")
    _require(
        target in REQUIRED_TARGETS,
        f"screenshot manifest ({manifest_path}) must bind a valid browserTarget in {REQUIRED_TARGETS}, got {target!r}",
    )
    _require(
        pkg_key in matrix_info["builds"],
        f"screenshot manifest ({manifest_path}) must bind a valid packageKey, got {pkg_key!r}",
    )
    build = matrix_info["builds"][pkg_key]
    _require(
        verdict.get("matrixPin") == matrix_info["matrixPin"],
        f"screenshot manifest ({manifest_path}) matrixPin does not match frozen LBSHIP-03 matrix",
    )
    _require(
        verdict.get("receiptPin") == build["receipt"],
        f"screenshot manifest ({manifest_path}) receiptPin does not match frozen build {pkg_key}",
    )
    _require(
        verdict.get("buildId") == build["buildId"],
        f"screenshot manifest ({manifest_path}) buildId does not match frozen build {pkg_key}",
    )
    _require(
        verdict.get("orientations") == _REQUIRED_ORIENTATIONS,
        f"screenshot manifest ({manifest_path}) must verify both portrait and landscape orientations, "
        f"got {verdict.get('orientations')!r}",
    )
    _require(
        verdict.get("colors") == _REQUIRED_COLORS,
        f"screenshot manifest ({manifest_path}) must verify both red and green swatches, "
        f"got {verdict.get('colors')!r}",
    )
    return target, pkg_key, verdict


def _replay_safari(
    info: dict[str, Any],
    specs: list[SafariInputs],
    sessions: dict[tuple[str, str], dict[str, Any]],
) -> dict[tuple[str, str], dict[str, str]]:
    results = {}
    for capture, observations, console in specs:
        _require(info.get("archives") is not None, "Safari replay requires a frozen desktop archive")
        try:
            session = safari.replay_safari_session(info, capture, observations, console)
            pin = _sha256_bytes(safari.canonical_json_bytes(session))
        except (OSError, ValueError, TypeError, KeyError, RecursionError, OverflowError) as exc:
            raise MobileMatrixError(f"Safari replay failed ({capture[0]}): {exc}") from exc
        cell = session["browserTarget"], session["packageKey"]
        _require(cell not in results, f"duplicate Safari replay for {cell}")
        _require(cell in sessions, f"Safari replay requires matching --session for {cell}")
        _require(pin == sessions[cell]["sessionPin"], f"Safari replay sessionPin mismatch for {cell}")
        results[cell] = {
            "deviceExecution": "not_run",
            "capturePin": capture[1],
            "observationsPin": observations[1],
            "consolePin": console[1],
            "sessionPin": pin,
        }
    return results


def evaluate_mobile_matrix(
    matrix_path: Path,
    matrix_pin: str,
    session_specs: list[tuple[Path, str]] | None = None,
    screenshot_specs: list[tuple[Path, str]] | None = None,
    *,
    capture_specs: list[tuple[Path, str]] | None = None,
    safari_specs: list[SafariInputs] | None = None,
) -> dict[str, Any]:
    """Evaluate the 8-cell LBSHIP-05 mobile browser matrix against a frozen LBSHIP-03 matrix.json."""
    _require(_is_digest(matrix_pin), f"invalid matrix pin: {matrix_pin!r}")
    _check_plain_input(matrix_path, "matrix.json")

    session_specs = list(session_specs or [])
    screenshot_specs = list(screenshot_specs or [])

    for idx, (sp, spin) in enumerate(session_specs):
        _check_plain_input(sp, f"session[{idx}]")
        _require(_is_digest(spin), f"invalid sha256 pin for session[{idx}]")

    try:
        matrix_info = vm.load_frozen_web_matrix(matrix_path, matrix_pin)
        gate_result = vm.verify_gate(matrix_path, matrix_pin, session_specs)
    except (vm.MobileWebError, OSError) as exc:
        raise MobileMatrixError(str(exc)) from exc

    sessions_by_cell: dict[tuple[str, str], dict[str, Any]] = {}
    session_paths = {pin: path for path, pin in session_specs}
    session_inputs: dict[tuple[str, str], tuple[Path, str]] = {}
    for verdict in gate_result["sessions"]:
        cell = (verdict["browserTarget"], verdict["packageKey"])
        sessions_by_cell[cell] = verdict
        pin = verdict["sessionPin"]
        session_inputs[cell] = (session_paths[pin], pin)

    replays = {}
    manifests = {}
    for path, pin in screenshot_specs:
        _require(_is_digest(pin), f"invalid screenshot manifest pin: {pin!r}")
        manifests[pin] = path
    for path, pin in capture_specs or ():
        try:
            replay = _replay_capture(matrix_path, matrix_info, path, pin, sessions_by_cell, manifests)
        except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError, OverflowError) as exc:
            raise MobileMatrixError(f"Chrome capture verification failed ({path}): {exc}") from exc
        _require(replay["manifestPin"] not in replays, "duplicate capture for the same manifest")
        replays[replay["manifestPin"]] = replay

    safari_replays = _replay_safari(matrix_info, safari_specs or [], sessions_by_cell)
    screenshots_by_cell: dict[tuple[str, str], dict[str, Any]] = {}
    seen_manifest_pins: set[str] = set()
    shot_sha_target: dict[str, str] = {}
    for mpath, mpin in screenshot_specs:
        _require(mpin not in seen_manifest_pins, f"duplicate screenshot manifest pin supplied: {mpin}")
        seen_manifest_pins.add(mpin)
        target, pkg_key, shot_verdict = _verify_bound_screenshot_manifest(
            matrix_info, mpath, mpin, session_inputs, replays.get(mpin),
            safari_cells=set(safari_replays),
        )
        cell = (target, pkg_key)
        _require(
            cell not in screenshots_by_cell,
            f"duplicate screenshot manifest for {target} / {pkg_key}",
        )
        for shot_entry in shot_verdict["shots"]:
            shot_sha = shot_entry["sha256"]
            prev_target = shot_sha_target.get(shot_sha)
            _require(
                prev_target is None or prev_target == target,
                f"screenshot sha256 {shot_sha} replayed across different targets ({prev_target} vs {target})",
            )
            shot_sha_target[shot_sha] = target
        screenshots_by_cell[cell] = shot_verdict

    for cell, replay in safari_replays.items():
        _require(cell in screenshots_by_cell, f"Safari replay requires matching --screenshots for {cell}")
        replay["manifestPin"] = screenshots_by_cell[cell]["manifestPin"]

    # Assemble canonical 8-cell table
    cells: dict[str, dict[str, Any]] = {}
    missing_by_target: dict[str, dict[str, list[str]]] = {}
    passed_cells = 0
    blocked_cells = 0
    not_run_cells = 0
    devices_by_target: dict[str, set[str]] = {t: set() for t in REQUIRED_TARGETS}

    for target, pkg_key in REQUIRED_CELLS:
        build = matrix_info["builds"][pkg_key]
        cell_id = _cell_key(target, pkg_key)
        ses = sessions_by_cell.get((target, pkg_key))
        shot = screenshots_by_cell.get((target, pkg_key))

        missing_evidence: list[str] = []
        if ses is None:
            missing_evidence.append("session")
        else:
            env = ses["environment"]
            devices_by_target[target].add(
                f"{env['deviceModel']} ({env['osVersion']}, {env['browserVersion']}, {env['webglRenderer']})"
            )
        if shot is None:
            missing_evidence.append("screenshots")

        if not missing_evidence:
            cell_status = "PASSED"
            passed_cells += 1
        elif ses is None and shot is None:
            cell_status = "NOT_RUN"
            not_run_cells += 1
            missing_by_target.setdefault(target, {})[pkg_key] = missing_evidence
        else:
            cell_status = "BLOCKED"
            blocked_cells += 1
            missing_by_target.setdefault(target, {})[pkg_key] = missing_evidence

        session_summary = None
        if ses is not None:
            session_summary = {
                "status": ses["status"],
                "sessionPin": ses["sessionPin"],
                "environment": ses["environment"],
                "http": ses["http"],
                "events": ses["events"],
            }

        screenshot_summary = None
        if shot is not None:
            screenshot_summary = {
                "status": shot["status"],
                "manifestPin": shot["manifestPin"],
                "verifiedCount": shot["verifiedCount"],
                "orientations": shot["orientations"],
                "colors": shot["colors"],
                "shotPins": {item["name"]: item["sha256"] for item in shot["shots"]},
            }

            if "capturePin" in shot:
                screenshot_summary["capturePin"] = shot["capturePin"]
                screenshot_summary["commandsPin"] = shot["capture"]["commandsPin"]
                screenshot_summary["cdpPin"] = shot["capture"]["cdpPin"]

        cells[cell_id] = {
            "browserTarget": target,
            "packageKey": pkg_key,
            "profile": build["profile"],
            "language": build["language"],
            "buildId": build["buildId"],
            "receiptPin": build["receipt"],
            "status": cell_status,
            "missingEvidence": missing_evidence,
            "session": session_summary,
            "screenshots": screenshot_summary,
        }
        if (target, pkg_key) in safari_replays:
            cells[cell_id]["safariReplay"] = safari_replays[target, pkg_key]

    verified_session_count = len(sessions_by_cell)
    verified_screenshot_count = len(screenshots_by_cell)
    total_cells = len(REQUIRED_CELLS)

    if passed_cells == total_cells:
        verdict_label = "PASSED"
        physical_execution = "complete"
    else:
        verdict_label = "BLOCKED"
        physical_execution = "not_run" if verified_session_count == 0 else "partial"

    frozen_packages = {
        pkg_key: {
            "buildId": build["buildId"],
            "receipt": build["receipt"],
            "fileCount": len(build["files"]),
            "pRevision": build["content"]["p"]["contentRevision"],
            "qRevision": build["content"]["q"]["contentRevision"],
        }
        for pkg_key, build in matrix_info["builds"].items()
    }

    return {
        "schema": MATRIX_REPORT_SCHEMA,
        "verdict": verdict_label,
        "physicalExecution": physical_execution,
        "matrixPin": matrix_info["matrixPin"],
        "kit": matrix_info["kit"],
        "requiredTargets": list(REQUIRED_TARGETS),
        "requiredPackages": list(REQUIRED_PACKAGES),
        "totalCells": total_cells,
        "passedCells": passed_cells,
        "blockedCells": blocked_cells,
        "notRunCells": not_run_cells,
        "verifiedSessionCount": verified_session_count,
        "verifiedScreenshotCount": verified_screenshot_count,
        "sessionGateVerdict": gate_result["verdict"],
        "screenshotsRequired": True,
        "frozenPackages": frozen_packages,
        "devicesObserved": {t: sorted(devs) for t, devs in devices_by_target.items()},
        "missing": missing_by_target,
        "cells": cells,
    }


def write_report_exclusive(out_path: Path, report: dict[str, Any]) -> str:
    """Write deterministic canonical JSON report exclusively without following dangling symlinks."""
    _reject_drive_relative(out_path, "output path")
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
    parser.add_argument("--matrix", type=Path, required=True, help="Path to frozen LBSHIP-03 matrix.json")
    parser.add_argument("--matrix-pin", required=True, help="Expected SHA-256 of frozen matrix.json")
    parser.add_argument(
        "--session",
        action="append",
        default=[],
        metavar="PATH=SHA256",
        help="Pinned mobile session JSON (nova.platform.mobile_web.session.v1)",
    )
    parser.add_argument(
        "--screenshots",
        action="append",
        default=[],
        metavar="PATH=SHA256",
        help="Pinned mobile screenshot manifest JSON (nova.platform.mobile_web.screenshots.v1)",
    )
    parser.add_argument(
        "--capture", action="append", default=[], metavar="PATH=SHA256",
        help="Replay a Chrome capture.json with its matching --session and --screenshots",
    )
    parser.add_argument(
        "--safari-replay", action="append", default=[], nargs=3,
        metavar=("HTTP=SHA256", "OBSERVATIONS=SHA256", "CONSOLE=SHA256"),
        help="Rebuild a pinned Safari session and verify its session-bound screenshots, once per package",
    )
    parser.add_argument("--inputs", type=Path, help="Optional pinned matrix_inputs.v1 JSON bundle")
    parser.add_argument("--inputs-pin", help="Expected SHA-256 of --inputs JSON bundle")
    parser.add_argument("--out", type=Path, help="Optional exclusive output path for canonical JSON report")
    args = parser.parse_args(argv)

    try:
        session_specs = [parse_pinned_spec(item, "--session") for item in args.session]
        screenshot_specs = [parse_pinned_spec(item, "--screenshots") for item in args.screenshots]
        capture_specs = [parse_pinned_spec(item, "--capture") for item in args.capture]
        safari_specs = [
            (parse_pinned_spec(http, "Safari HTTP"), parse_pinned_spec(obs, "Safari observations"),
             parse_pinned_spec(log, "Safari console"))
            for http, obs, log in args.safari_replay
        ]
        if args.inputs is not None:
            _require(args.inputs_pin is not None, "--inputs requires --inputs-pin")
            bundle_sessions, bundle_shots = load_pinned_matrix_inputs(
                args.inputs,
                args.inputs_pin,
                expected_matrix_pin=args.matrix_pin,
            )
            session_specs.extend(bundle_sessions)
            screenshot_specs.extend(bundle_shots)
        elif args.inputs_pin is not None:
            raise MobileMatrixError("--inputs-pin requires --inputs")

        report = evaluate_mobile_matrix(
            args.matrix,
            args.matrix_pin,
            session_specs=session_specs,
            screenshot_specs=screenshot_specs,
            capture_specs=capture_specs,
            safari_specs=safari_specs,
        )
        if args.out is not None:
            write_report_exclusive(args.out, report)
        print(json.dumps(report, indent=2, sort_keys=True))
        return 0 if report["verdict"] == "PASSED" else 2
    except vm.MobileWebError as exc:
        print(f"LBSHIP-05 mobile matrix audit failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
