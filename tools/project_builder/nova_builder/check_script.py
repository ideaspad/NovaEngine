"""Check one trusted local Runtime2D project entry with the development interpreter.

The runner receives exactly the bytes identified by sourceSha256. A passing
check covers compilation and entry binding only, not gameplay or asset loading.
"""
from __future__ import annotations

import json
from pathlib import Path
import re
import shutil
import subprocess
from typing import Any

from .crypto import sha256_hex
from .path_safety import PathTraversalError, safe_join
from .pipeline import (
    PipelineError,
    _check_runtime_mode,
    _load_project_config,
    _reject_duplicate_json_keys,
    _resolve_runtime2d_entry,
    _resolve_web_simulation_mode,
    _validated_project_files,
)

# Match DasScriptHost2D::BuildCandidate. Keep the original UTF-8 bytes, including BOM and CRLF.
_MAX_SCRIPT_BYTES = 1024 * 1024
_TIMEOUT_SECONDS = 30
_PREFIX = b"NOVA_SCRIPT_CHECK "
_LOCATION = re.compile(r"(?<![\w./\\-])(?:res://)?main\.das(?=:([0-9]{1,10}):([0-9]{1,10}):)")


def _project_entry(root: Path) -> tuple[str, Path]:
    """Apply the exporter's project and entry rules without cooking or staging anything."""
    safe_join(root, "nova.project.json", label="project config")
    config = _load_project_config(root)
    _check_runtime_mode(config.get("runtimeMode"), "web")
    _resolve_web_simulation_mode(config)
    paths = _validated_project_files(root, config)
    entry = _resolve_runtime2d_entry(config, paths, stage="01_validate_config")
    return entry, paths[entry]


def _read_script(path: Path) -> bytes:
    with path.open("rb") as stream:
        data = stream.read(_MAX_SCRIPT_BYTES + 1)
    if len(data) > _MAX_SCRIPT_BYTES:
        raise PipelineError("check_script", "script_too_large", f"Script exceeds {_MAX_SCRIPT_BYTES} bytes")
    return data


def _invoke(runner: Path, data: bytes) -> subprocess.CompletedProcess[bytes]:
    executable = runner.resolve()
    if not executable.is_file():
        raise PipelineError("check_script", "missing_script_runner", f"Missing script runner: {executable}")
    argv = [str(executable)]
    if executable.suffix.lower() == ".js":
        node = shutil.which("node")
        if not node:
            raise PipelineError("check_script", "missing_node", "Node.js is required for a .js script runner")
        argv.insert(0, node)
    elif executable.suffix.lower() not in ("", ".exe"):
        raise PipelineError("check_script", "invalid_script_runner", "Expected a native executable or a Node.js runner")
    try:
        return subprocess.run(argv, cwd=executable.parent, input=data, capture_output=True,
                              timeout=_TIMEOUT_SECONDS, check=False)
    except subprocess.TimeoutExpired as exc:
        raise PipelineError("check_script", "script_runner_timeout",
                            f"Script runner timed out after {_TIMEOUT_SECONDS} seconds") from exc
    except OSError as exc:
        raise PipelineError("check_script", "script_runner_failed", f"Cannot start script runner: {exc}") from exc


def _receipt(proc: subprocess.CompletedProcess[bytes]) -> tuple[bool, str]:
    # Toolchain chatter may precede the receipt. Never search stderr for a success marker.
    lines = proc.stdout.rstrip(b"\r\n").split(b"\n")
    if not lines[-1].startswith(_PREFIX) or any(line.startswith(_PREFIX) for line in lines[:-1]):
        raise PipelineError("check_script", "invalid_script_receipt", "Expected one final NOVA_SCRIPT_CHECK record")
    try:
        record = json.loads(lines[-1][len(_PREFIX):].decode("utf-8"), object_pairs_hook=_reject_duplicate_json_keys)
    except (ValueError, RecursionError) as exc:
        raise PipelineError("check_script", "invalid_script_receipt", "Invalid script runner JSON") from exc
    if (not isinstance(record, dict) or type(record.get("ok")) is not bool
            or not isinstance(record.get("diagnostic"), str)
            or (not record["ok"] and not record["diagnostic"].strip())):
        raise PipelineError("check_script", "invalid_script_receipt", "Invalid script runner verdict or diagnostic")
    if proc.returncode != (0 if record["ok"] else 1):
        raise PipelineError("check_script", "script_runner_failed",
                            f"Runner exit {proc.returncode} disagrees with its verdict")
    return record["ok"], record["diagnostic"]


def check_project_script(project: Path, runner: Path) -> dict[str, Any]:
    """Return a JSON-ready verdict with compiler coordinates as reported, or null when unavailable."""
    report: dict[str, Any] = {
        "ok": False, "stage": "check_script", "project": str(project), "entryScript": None,
        "sourceSha256": None, "sourceBytes": None, "runnerExitCode": None, "details": {},
        "diagnostic": None, "rawDiagnostic": None, "line": None, "column": None,
    }
    try:
        root = project.resolve()
        report["project"] = str(root)
        entry, path = _project_entry(root)
        report["entryScript"] = entry
        source = _read_script(path)
        report.update(sourceSha256=sha256_hex(source), sourceBytes=len(source))
        try:
            text = source.decode("utf-8").removeprefix("\ufeff")
        except UnicodeDecodeError as exc:
            raise PipelineError("check_script", "invalid_script_utf8", f"Invalid UTF-8 in {entry} at byte {exc.start}") from exc
        if not text.strip() or "\0" in text:
            raise PipelineError("check_script", "invalid_script_source", f"Empty or NUL-containing script: {entry}")

        proc = _invoke(runner, source)
        report["runnerExitCode"] = proc.returncode
        ok, raw = _receipt(proc)
        diagnostic = _LOCATION.sub(lambda _: entry, raw)
        report.update(rawDiagnostic=raw, diagnostic=diagnostic)
        match = _LOCATION.search(raw)
        if match:
            report.update(line=int(match[1]), column=int(match[2]))

        # A save during compilation invalidates the result even if the compiler accepted its input.
        try:
            current_entry, current_path = _project_entry(root)
            current = current_entry == entry and current_path == path and _read_script(current_path) == source
        except (PipelineError, OSError, ValueError, RuntimeError):
            current = False
        if not current:
            raise PipelineError("check_script", "source_changed", "Project entry changed during script check. Retry.")
        report.update(ok=ok, code="ok" if ok else "script_compile_failed",
                      message="Runtime2D entry compiled and bound" if ok else diagnostic)
    except PipelineError as exc:
        report.update(stage=exc.stage, code=exc.code, message=exc.message, details=exc.details)
        if "entryScript" in exc.details:
            report["entryScript"] = exc.details["entryScript"]
    except PathTraversalError as exc:
        report.update(stage="01_validate_config", code="path_traversal_rejected", message=str(exc))
    except (OSError, ValueError, RuntimeError) as exc:
        report.update(code="script_input_error", message=str(exc))
    return report
