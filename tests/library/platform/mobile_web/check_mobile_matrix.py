"""Offline 8-cell mobile browser matrix aggregator for LBSHIP-05.

Binds all 8 required mobile browser acceptance cells:
  {android-chrome, ios-safari} x
  {web/development/native, web/development/managed,
   web/shipping/native, web/shipping/managed}
strictly to one frozen LBSHIP-03 desktop matrix.json pin, integrating
verify_mobile.py (session + gate verification) and check_screenshots.py
(portrait/landscape 25-point red/green pixel verification).

Honestly emits verdict="BLOCKED" (exit 2) whenever physical mobile runs or
pinned screenshot sets are absent or incomplete, verdict="PASSED" (exit 0)
only when all 8 cells pass both session and screenshot verification, and
exits 1 on any tamper, emulation, spoofing, schema, pin, or path violation.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys
from typing import Any

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_screenshots as cs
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


def _verify_bound_screenshot_manifest(
    matrix_info: dict[str, Any],
    manifest_path: Path,
    manifest_pin: str,
) -> tuple[str, str, dict[str, Any]]:
    _check_plain_input(manifest_path, "screenshot manifest")
    _require(_is_digest(manifest_pin), f"invalid screenshot manifest pin: {manifest_pin!r}")

    try:
        verdict = cs.verify_screenshot_manifest(manifest_path, manifest_pin)
    except cs.ScreenshotError as exc:
        raise MobileMatrixError(f"screenshot manifest verification failed ({manifest_path}): {exc}") from exc

    target = verdict.get("browserTarget")
    pkg_key = verdict.get("packageKey")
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


def evaluate_mobile_matrix(
    matrix_path: Path,
    matrix_pin: str,
    session_specs: list[tuple[Path, str]] | None = None,
    screenshot_specs: list[tuple[Path, str]] | None = None,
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
    except vm.MobileWebError as exc:
        raise MobileMatrixError(str(exc)) from exc

    sessions_by_cell: dict[tuple[str, str], dict[str, Any]] = {}
    for verdict in gate_result["sessions"]:
        cell = (verdict["browserTarget"], verdict["packageKey"])
        sessions_by_cell[cell] = verdict

    screenshots_by_cell: dict[tuple[str, str], dict[str, Any]] = {}
    seen_manifest_pins: set[str] = set()
    shot_sha_target: dict[str, str] = {}
    for mpath, mpin in screenshot_specs:
        _require(mpin not in seen_manifest_pins, f"duplicate screenshot manifest pin supplied: {mpin}")
        seen_manifest_pins.add(mpin)
        target, pkg_key, shot_verdict = _verify_bound_screenshot_manifest(matrix_info, mpath, mpin)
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
    parser.add_argument("--inputs", type=Path, help="Optional pinned matrix_inputs.v1 JSON bundle")
    parser.add_argument("--inputs-pin", help="Expected SHA-256 of --inputs JSON bundle")
    parser.add_argument("--out", type=Path, help="Optional exclusive output path for canonical JSON report")
    args = parser.parse_args(argv)

    try:
        session_specs = [parse_pinned_spec(item, "--session") for item in args.session]
        screenshot_specs = [parse_pinned_spec(item, "--screenshots") for item in args.screenshots]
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
