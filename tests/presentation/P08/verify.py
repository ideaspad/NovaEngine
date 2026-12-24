#!/usr/bin/env python3
"""Standalone P08 verification harness (out-of-tree evidence in $env:TEMP/nova-swarm-p08)."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
from pathlib import Path
import stat
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
SHADER_COMPILER_DIR = REPO_ROOT / "tools" / "shader_compiler"

if str(SHADER_COMPILER_DIR) not in sys.path:
    sys.path.insert(0, str(SHADER_COMPILER_DIR))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_shader.toolchain import Toolchain


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be out-of-tree ({root}): {candidate}")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(tempfile.gettempdir()) / "nova-swarm-p08",
        help="Out-of-tree output directory for P08 verification artifacts",
    )
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    os.environ["NOVA_P08_TEMP"] = str(out_dir)

    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    suite.addTests(loader.discover(start_dir=str(HERE), pattern="test_*.py"))
    suite.addTests(loader.discover(start_dir=str(SHADER_COMPILER_DIR), pattern="test_*.py"))

    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite)

    probe = Toolchain.probe()
    report = {
        "errors": len(result.errors),
        "failures": len(result.failures),
        "liveSdkAvailable": bool(probe["available"]),
        "missingSdkBinaries": sorted(str(item) for item in probe["missing"]),
        "ok": result.wasSuccessful(),
        "package": "P08",
        "skipped": len(result.skipped),
        "testsRun": result.testsRun,
    }
    report_path = out_dir / "p08_verify_report.json"
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    report_path.write_text(report_text, encoding="utf-8")
    print(f"Report written: {report_path}")
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
