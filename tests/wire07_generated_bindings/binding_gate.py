#!/usr/bin/env python3
"""WIRE-07 build gate wrapping tools/binding_generator/ (read-only).

Enforces backwards-compatibility of required persisted/bound fields against a
baseline canonical api_schema.json BEFORE invoking generate.py to overwrite any
generated binding artifacts. Exits non-zero without touching existing outputs
whenever a required stableFieldId, property type, Save flag, enum member,
method signature, or type layout is removed, broken, or malformed.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
import re
import stat
import subprocess
import tempfile
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
GEN_DIR = REPO_ROOT / "tools" / "binding_generator"
if str(GEN_DIR) not in sys.path:
    sys.path.insert(0, str(GEN_DIR))

from export_schema import (  # noqa: E402
    SchemaError,
    canonicalize,
    check_schema_compatibility,
)

MAX_SCHEMA_BYTES = 32 * 1024 * 1024
MAX_OUTPUT_BYTES = 32 * 1024 * 1024
TOOL_TIMEOUT_SECONDS = 120
SHA256_HEX_RE = re.compile(r"^[0-9a-f]{64}$")
GENERATED_FILES = ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md")


def sha256_bytes(data: bytes) -> str:
    if not isinstance(data, (bytes, bytearray)):
        raise ValueError("expected bytes for sha256_bytes")
    return hashlib.sha256(data).hexdigest()


def _has_surrogate(text: str) -> bool:
    return any(0xD800 <= ord(ch) <= 0xDFFF for ch in text)


def _check_json_string(text: str) -> str:
    if "\x00" in text:
        raise ValueError("NUL byte is not allowed in JSON string")
    if _has_surrogate(text):
        raise ValueError("lone UTF-16 surrogate is not allowed in JSON string")
    return text


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        _check_json_string(key)
        if key in out:
            raise ValueError(f"duplicate JSON key {key!r}")
        out[key] = value
    return out


def decode_strict_json(raw: bytes, *, max_bytes: int = MAX_SCHEMA_BYTES, what: str = "JSON") -> Any:
    if not isinstance(raw, (bytes, bytearray)):
        raise ValueError(f"{what}: expected raw bytes")
    if len(raw) > max_bytes:
        raise ValueError(f"{what}: payload exceeds {max_bytes} byte limit")
    if b"\x00" in raw:
        raise ValueError(f"{what}: NUL byte is not allowed")
    try:
        text = raw.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{what}: invalid UTF-8: {exc}") from exc
    if text.startswith("\ufeff"):
        raise ValueError(f"{what}: UTF-8 BOM is not allowed in strict JSON")
    if "\x00" in text:
        raise ValueError(f"{what}: NUL byte is not allowed")

    def reject_constant(token: str) -> Any:
        raise ValueError(f"{what}: non-standard JSON constant {token!r} is not allowed")

    def strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"{what}: non-finite JSON number {token!r} is not allowed")
        return val

    try:
        parsed = json.loads(
            text,
            object_pairs_hook=_unique_object,
            parse_constant=reject_constant,
            parse_float=strict_float,
        )
    except (json.JSONDecodeError, RecursionError) as exc:
        raise ValueError(f"{what}: invalid JSON: {exc}") from exc

    stack: list[Any] = [parsed]
    while stack:
        current = stack.pop()
        if type(current) is str:
            _check_json_string(current)
        elif type(current) is dict:
            for k, v in current.items():
                _check_json_string(k)
                stack.append(v)
        elif type(current) is list:
            stack.extend(current)
    return parsed


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _validate_path_syntax(raw_path: str | Path, *, what: str) -> Path:
    if not isinstance(raw_path, (str, Path)):
        raise ValueError(f"{what}: expected path string or Path")
    text = str(raw_path)
    if not text or not text.strip():
        raise ValueError(f"{what}: path must be non-empty")
    if "\x00" in text:
        raise ValueError(f"{what}: NUL byte is not allowed in path")
    if any(ord(ch) < 32 or ord(ch) == 127 or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{what}: control or surrogate character is not allowed in path")
    path = Path(text)
    if ".." in path.parts:
        raise ValueError(f"{what}: path traversal ('..') is not allowed")
    non_drive = path.parts[1:] if path.drive else path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{what}: alternate data stream or invalid colon in path")
    return path


def _reject_reparse_chain(path: Path, *, what: str) -> None:
    if _is_reparse_point(path):
        raise ValueError(f"{what}: symlink or NTFS junction is not allowed: {path}")
    if path.is_absolute():
        anchor = Path(path.anchor) if path.anchor else None
        for ancestor in path.parents:
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {ancestor}")
    else:
        for idx in range(1, len(path.parts)):
            prefix = Path(*path.parts[:idx])
            if str(prefix) == ".":
                continue
            if _is_reparse_point(prefix):
                raise ValueError(f"{what}: symlink or NTFS junction in ancestor path: {prefix}")
        cwd = Path.cwd()
        anchor = Path(cwd.anchor) if cwd.anchor else None
        for ancestor in (cwd, *cwd.parents):
            if anchor is not None and ancestor == anchor:
                break
            if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(ancestor):
                raise ValueError(f"{what}: symlink or NTFS junction in cwd ancestor: {ancestor}")


def _safe_existing_file(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{what}: cannot access file '{path}': {exc}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: expected a regular file: {path}")
    return path


def _safe_output_dir(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return path
    except OSError as exc:
        raise ValueError(f"{what}: cannot inspect directory '{path}': {exc}") from exc
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{what}: expected a directory: {path}")
    return path


def _safe_output_file(raw_path: str | Path, *, what: str) -> Path:
    path = _validate_path_syntax(raw_path, what=what)
    _reject_reparse_chain(path, what=what)
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return path
    except OSError as exc:
        raise ValueError(f"{what}: cannot inspect output path '{path}': {exc}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{what}: output path exists and is not a regular file: {path}")
    return path


def _read_safe_bytes(raw_path: str | Path, *, max_bytes: int, what: str) -> bytes:
    path = _safe_existing_file(raw_path, what=what)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    try:
        fd = os.open(path, flags)
    except OSError as exc:
        raise ValueError(f"{what}: failed to open '{path}': {exc}") from exc
    try:
        stream = os.fdopen(fd, "rb")
    except Exception:
        os.close(fd)
        raise
    with stream:
        st = os.fstat(stream.fileno())
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"{what}: expected a regular file: {path}")
        if st.st_size > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        data = stream.read(max_bytes + 1)
        if len(data) > max_bytes:
            raise ValueError(f"{what}: file exceeds {max_bytes} byte limit")
        return data


def _load_strict_json_object(raw_path: str | Path, *, what: str) -> dict[str, Any]:
    raw = _read_safe_bytes(raw_path, max_bytes=MAX_SCHEMA_BYTES, what=what)
    obj = decode_strict_json(raw, max_bytes=MAX_SCHEMA_BYTES, what=what)
    if type(obj) is not dict:
        raise ValueError(f"{what}: top-level JSON value must be an object")
    return obj


def _atomic_write_bytes(dest: Path, data: bytes, *, what: str) -> None:
    safe_dest = _safe_output_file(dest, what=what)
    parent = safe_dest.parent
    parent.mkdir(parents=True, exist_ok=True)
    _reject_reparse_chain(safe_dest, what=what)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{safe_dest.name}.tmp_", dir=str(parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
        os.replace(tmp_path, safe_dest)
    except Exception:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def _validate_canonical_layouts(schema_obj: dict[str, Any], *, what: str) -> list[str]:
    errors: list[str] = []
    for t in schema_obj.get("types", []):
        name = str(t.get("name", "<unknown>"))
        guid = str(t.get("guid", "<unknown>"))
        size = t.get("size")
        align = t.get("alignment")
        reloc = t.get("triviallyRelocatable")
        if type(size) is not int or size < 0:
            errors.append(f"{what}: type '{name}' (guid={guid}) has invalid size={size!r}")
            continue
        if type(align) is not int or align < 0:
            errors.append(f"{what}: type '{name}' (guid={guid}) has invalid alignment={align!r}")
            continue
        if type(reloc) is not bool:
            errors.append(
                f"{what}: type '{name}' (guid={guid}) has invalid triviallyRelocatable={reloc!r}"
            )
            continue
        if align != 0 and (align & (align - 1)) != 0:
            errors.append(
                f"{what}: type '{name}' (guid={guid}) alignment={align} is not a power of two"
            )
        if size != 0 and align != 0 and (size % align) != 0:
            errors.append(
                f"{what}: type '{name}' (guid={guid}) size={size} is not a multiple of alignment={align}"
            )
    return errors


def check_gate_compatibility(
    baseline_obj: dict[str, Any],
    candidate_obj: dict[str, Any],
) -> list[str]:
    """Return deterministically sorted compatibility and layout errors."""
    baseline = canonicalize(baseline_obj)
    candidate = canonicalize(candidate_obj)
    errors: list[str] = []
    errors.extend(_validate_canonical_layouts(baseline, what="baseline"))
    errors.extend(_validate_canonical_layouts(candidate, what="candidate"))
    errors.extend(check_schema_compatibility(baseline, candidate))

    # CORE-27: enforce type layout (size/alignment/triviallyRelocatable) stability against baseline.
    cand_types_by_guid = {str(t["guid"]): t for t in candidate.get("types", [])}
    for bt in baseline.get("types", []):
        guid = str(bt["guid"])
        ct = cand_types_by_guid.get(guid)
        if ct is None:
            continue
        if (
            ct["size"] != bt["size"]
            or ct["alignment"] != bt["alignment"]
            or ct["triviallyRelocatable"] != bt["triviallyRelocatable"]
        ):
            errors.append(
                f"type '{bt['name']}' (guid={guid}) layout changed: "
                f"size={bt['size']} align={bt['alignment']} reloc={bt['triviallyRelocatable']} -> "
                f"size={ct['size']} align={ct['alignment']} reloc={ct['triviallyRelocatable']}"
            )
    return sorted(set(errors))


def run_tool(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    if not cmd or any(not isinstance(arg, str) or not arg or "\x00" in arg for arg in cmd):
        raise ValueError("subprocess command must consist of non-empty NUL-free strings")
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PYTHONUTF8"] = "1"
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        shell=False,
        env=env,
        timeout=TOOL_TIMEOUT_SECONDS,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="Candidate raw schema JSON")
    parser.add_argument("--out-dir", required=True, type=Path, help="Binding output directory")
    parser.add_argument(
        "--baseline",
        type=Path,
        default=None,
        help="Baseline canonical api_schema.json for compat gate",
    )
    parser.add_argument(
        "--schema-out",
        type=Path,
        default=None,
        help="Where to write canonical api_schema.json",
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=None,
        help="Where to write bindings manifest JSON",
    )
    args = parser.parse_args(argv)

    try:
        input_path = _safe_existing_file(args.input, what="--input")
        out_dir = _safe_output_dir(args.out_dir, what="--out-dir")
        baseline_path = (
            _safe_existing_file(args.baseline, what="--baseline")
            if args.baseline is not None
            else None
        )
        schema_out = (
            _safe_output_file(args.schema_out, what="--schema-out")
            if args.schema_out is not None
            else None
        )
        manifest_out = (
            _safe_output_file(args.manifest, what="--manifest")
            if args.manifest is not None
            else None
        )
        # Validate candidate and baseline JSON strictly before invoking tools/binding_generator.
        _load_strict_json_object(input_path, what="--input")
        baseline_obj = (
            _load_strict_json_object(baseline_path, what="--baseline")
            if baseline_path is not None
            else None
        )
        export_script = _safe_existing_file(GEN_DIR / "export_schema.py", what="export_schema.py")
        generate_script = _safe_existing_file(GEN_DIR / "generate.py", what="generate.py")
    except ValueError as exc:
        sys.stderr.write(f"BINDING_GATE_ERROR invalid input: {exc}\n")
        return 2

    python = sys.executable
    with tempfile.TemporaryDirectory(prefix="wire07_gate_") as tmp_str:
        tmp_dir = Path(tmp_str)
        staged_schema = tmp_dir / "api_schema.json"
        staged_digest = tmp_dir / "api_schema.sha256"

        try:
            exp = run_tool(
                [
                    python,
                    "-B",
                    str(export_script),
                    "--input",
                    str(input_path),
                    "--output",
                    str(staged_schema),
                    "--digest-out",
                    str(staged_digest),
                ]
            )
        except (OSError, subprocess.TimeoutExpired, ValueError) as exc:
            sys.stderr.write(f"BINDING_GATE_ERROR export_schema execution failed: {exc}\n")
            return 2

        if exp.returncode != 0:
            err_lines = sorted(ln.strip() for ln in exp.stderr.splitlines() if ln.strip())
            err_body = "\n".join(err_lines) if err_lines else exp.stderr.strip()
            sys.stderr.write(f"BINDING_GATE_ERROR export_schema failed:\n{err_body}\n")
            return 2

        try:
            staged_schema_bytes = _read_safe_bytes(
                staged_schema, max_bytes=MAX_SCHEMA_BYTES, what="staged api_schema.json"
            )
            candidate_obj = decode_strict_json(
                staged_schema_bytes, max_bytes=MAX_SCHEMA_BYTES, what="staged api_schema.json"
            )
            if type(candidate_obj) is not dict:
                raise ValueError("staged api_schema.json: top-level JSON value must be an object")
            digest = _read_safe_bytes(
                staged_digest, max_bytes=256, what="staged api_schema.sha256"
            ).decode("utf-8", errors="strict").strip()
            expected_digest = sha256_bytes(staged_schema_bytes)
            if not SHA256_HEX_RE.fullmatch(digest) or digest != expected_digest:
                raise ValueError(
                    f"staged api_schema.sha256 mismatch: got {digest!r}, expected {expected_digest!r}"
                )
        except (ValueError, UnicodeDecodeError) as exc:
            sys.stderr.write(f"BINDING_GATE_ERROR invalid staged schema: {exc}\n")
            return 2

        if baseline_obj is not None:
            try:
                compat_errors = check_gate_compatibility(baseline_obj, candidate_obj)
            except SchemaError as exc:
                sys.stderr.write(f"BINDING_GATE_ERROR baseline compatibility check failed: {exc}\n")
                return 2
            if compat_errors:
                sys.stderr.write(f"BINDING_GATE_FIRST_INCOMPATIBLE: {compat_errors[0]}\n")
                for err in compat_errors:
                    sys.stderr.write(f"BINDING_GATE_REJECTED: {err}\n")
                return 2
        else:
            try:
                candidate_canon = canonicalize(candidate_obj)
                candidate_layout_errors = sorted(
                    set(_validate_canonical_layouts(candidate_canon, what="candidate"))
                )
            except SchemaError as exc:
                sys.stderr.write(f"BINDING_GATE_ERROR schema canonicalization failed: {exc}\n")
                return 2
            if candidate_layout_errors:
                sys.stderr.write(f"BINDING_GATE_FIRST_INCOMPATIBLE: {candidate_layout_errors[0]}\n")
                for err in candidate_layout_errors:
                    sys.stderr.write(f"BINDING_GATE_REJECTED: {err}\n")
                return 2

        staged_bindings = tmp_dir / "bindings"
        staged_manifest = tmp_dir / "manifest.json"
        try:
            gen = run_tool(
                [
                    python,
                    "-B",
                    str(generate_script),
                    "--schema",
                    str(staged_schema),
                    "--out-dir",
                    str(staged_bindings),
                    "--manifest",
                    str(staged_manifest),
                ]
            )
        except (OSError, subprocess.TimeoutExpired, ValueError) as exc:
            sys.stderr.write(f"BINDING_GATE_ERROR generate.py execution failed: {exc}\n")
            return 2

        if gen.returncode != 0:
            err_lines = sorted(ln.strip() for ln in gen.stderr.splitlines() if ln.strip())
            err_body = "\n".join(err_lines) if err_lines else gen.stderr.strip()
            sys.stderr.write(f"BINDING_GATE_ERROR generate.py failed:\n{err_body}\n")
            return 2

        # Read and verify all staged artifacts in memory before publishing anything.
        try:
            staged_payloads: dict[str, bytes] = {}
            for name in GENERATED_FILES:
                payload = _read_safe_bytes(
                    staged_bindings / name, max_bytes=MAX_OUTPUT_BYTES, what=f"staged {name}"
                )
                if not payload or b"\x00" in payload:
                    raise ValueError(f"staged {name}: empty or contains NUL bytes")
                staged_payloads[name] = payload
            manifest_bytes = _read_safe_bytes(
                staged_manifest, max_bytes=MAX_SCHEMA_BYTES, what="staged manifest.json"
            )
            manifest_obj = decode_strict_json(
                manifest_bytes, max_bytes=MAX_SCHEMA_BYTES, what="staged manifest.json"
            )
            if type(manifest_obj) is not dict:
                raise ValueError("staged manifest.json: top-level JSON value must be an object")
            if manifest_obj.get("apiSchemaSha256") != digest:
                raise ValueError("staged manifest.json: apiSchemaSha256 mismatch")
            for name, payload in staged_payloads.items():
                if manifest_obj.get(name) != sha256_bytes(payload):
                    raise ValueError(f"staged manifest.json: digest mismatch for {name}")
        except ValueError as exc:
            sys.stderr.write(f"BINDING_GATE_ERROR staged artifact verification failed: {exc}\n")
            return 2

        # All checks passed: atomically publish staged outputs without following symlinks/junctions.
        try:
            out_dir.mkdir(parents=True, exist_ok=True)
            _safe_output_dir(out_dir, what="--out-dir")
            for name in GENERATED_FILES:
                _atomic_write_bytes(out_dir / name, staged_payloads[name], what=f"output {name}")
            if schema_out is not None:
                _atomic_write_bytes(schema_out, staged_schema_bytes, what="--schema-out")
            if manifest_out is not None:
                _atomic_write_bytes(manifest_out, manifest_bytes, what="--manifest")
        except (OSError, ValueError) as exc:
            sys.stderr.write(f"BINDING_GATE_ERROR failed to publish outputs: {exc}\n")
            return 2

        print(f"PASS binding_gate schema_sha256={digest}")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
