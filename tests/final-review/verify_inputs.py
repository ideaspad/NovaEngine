"""Compare the source inputs of two clean builds and a release engineering run.

Run after verify.py --verify-archive. This only checks source identity. It
does not certify suite results, performance, or a release.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
import runpy
import sys

sys.dont_write_bytecode = True


ROOT = Path(__file__).resolve().parents[2]
CLEAN = runpy.run_path(str(ROOT / "ci" / "verify_clean_build.py"))


# Keep in sync with verify.freeze. A relocation may change tool locations only.
RELOCATABLE = {f"tests/{name}/verify.py" for name in ("bundle", "diagnostics", "export", "reload")}
RELOCATABLE.add("tools/project_builder/nova_builder/pipeline.py")
TOOL_DIRS = {"F:/emsdk/upstream/emscripten", "F:/emsdk/upstream/bin", "F:/ninja-win"}

HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
MAX_INT64 = (1 << 63) - 1
RETIRED_KEYS = {"native", "windows-x64-mingw", "vulkan", "vulkanVsWebgl2Parity", "desktop", "mock"}
DISHONEST_FLAGS = (
    "blocked", "blockers", "skipped", "untested", "failures",
    "mock", "simulated", "extrapolated", "physicalDeviceExecuted",
)
FORBIDDEN_SCOPES = {
    "backend-archive-only", "inventory_only", "diagnostic",
    "mock", "partial", "blocked", "untested",
}


def _is_reparse(path: Path) -> bool:
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _reject_constant(token: str):
    raise ValueError(f"non-finite JSON constant: {token}")


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key: {key!r}")
        obj[key] = value
    return obj


def _is_hex64(value) -> bool:
    return type(value) is str and bool(HEX64_RE.fullmatch(value))


def _nonempty_line(value) -> bool:
    return type(value) is str and bool(value.strip()) and not any(c in value for c in "\r\n\0")


def _strict_int(value, *, min_val: int = 0, max_val: int = MAX_INT64, label: str = "value") -> int:
    if type(value) is not int or not (min_val <= value <= max_val):
        raise ValueError(f"{label}: expected int in [{min_val}, {max_val}], got {value!r}")
    return value


def _safe_rel_posix_path(rel, label: str = "relative path") -> str:
    if (type(rel) is not str or not rel or any(c in rel for c in "\r\n\0\\")
            or rel.startswith("/") or rel.endswith("/")):
        raise ValueError(f"{label}: invalid relative path {rel!r}")
    if (PurePosixPath(rel).is_absolute() or PureWindowsPath(rel).is_absolute()
            or PureWindowsPath(rel).drive):
        raise ValueError(f"{label}: absolute path not allowed {rel!r}")
    parts = rel.split("/")
    if any(not part or part in (".", "..") for part in parts):
        raise ValueError(f"{label}: path traversal not allowed {rel!r}")
    return rel


def _safe_dir(path, label: str = "directory", *, parent_root: Path | None = None) -> Path:
    if not isinstance(path, (Path, str)):
        raise ValueError(f"{label}: path required")
    raw = str(path)
    if not raw or "\x00" in raw:
        raise ValueError(f"{label}: invalid path characters")
    directory = Path(path)
    if parent_root is not None:
        parent_resolved = parent_root.resolve()
        try:
            rel_parts = directory.relative_to(parent_root).parts
        except ValueError as exc:
            raise ValueError(f"{label}: path outside expected root {parent_root}") from exc
        cur = parent_root
        for part in rel_parts:
            cur = cur / part
            if _is_reparse(cur):
                raise ValueError(f"{label}: symlink or junction not allowed: {cur}")
        if not directory.resolve().is_relative_to(parent_resolved):
            raise ValueError(f"{label}: directory escapes expected root: {directory}")
    if _is_reparse(directory) or not directory.is_dir():
        raise ValueError(f"{label}: must be an existing non-symlink directory: {directory}")
    return directory


def _safe_child_file(base_dir: Path, *parts: str) -> Path:
    base_resolved = base_dir.resolve()
    cur = base_dir
    for part in parts:
        if (type(part) is not str or not part or any(c in part for c in "\r\n\0/\\")
                or part in (".", "..")):
            raise ValueError(f"invalid path component: {part!r}")
        cur = cur / part
        if _is_reparse(cur):
            raise ValueError(f"symlink or junction not allowed: {cur}")
    if not cur.resolve().is_relative_to(base_resolved):
        raise ValueError(f"file escapes expected root: {cur}")
    if not cur.is_file():
        raise ValueError(f"missing regular file: {cur}")
    return cur


def _check_no_reparse_in_tree(folder: Path) -> None:
    root_resolved = folder.resolve()
    stack = [folder]
    while stack:
        current = stack.pop()
        with os.scandir(current) as entries:
            for entry in entries:
                entry_path = Path(entry.path)
                if _is_reparse(entry_path):
                    raise ValueError(f"symlink or junction forbidden in source tree: {entry_path}")
                if entry.is_dir(follow_symlinks=False):
                    stack.append(entry_path)
                elif entry.is_file(follow_symlinks=False):
                    if not entry_path.resolve().is_relative_to(root_resolved):
                        raise ValueError(f"source file escapes tree: {entry_path}")
                else:
                    raise ValueError(f"non-regular entry in source tree: {entry_path}")


def _check_honest_doc(doc: dict, label: str) -> None:
    if any(k in RETIRED_KEYS or k.startswith(("native", "windows-", "vulkan")) for k in doc):
        raise ValueError(f"{label}: retired platform evidence")
    if "status" in doc and doc["status"] not in ("pass", "PASS"):
        raise ValueError(f"{label}: non-pass status {doc['status']!r}")
    if "result" in doc and doc["result"] not in ("pass", "PASS"):
        raise ValueError(f"{label}: non-pass result {doc['result']!r}")
    if "scope" in doc:
        scope = doc["scope"]
        if type(scope) is not str or "\x00" in scope or scope in FORBIDDEN_SCOPES:
            raise ValueError(f"{label}: non-qualifying scope {scope!r}")
    for flag in DISHONEST_FLAGS:
        if flag in doc and doc[flag]:
            raise ValueError(f"{label}: dishonest or blocked field {flag!r} set")


def read(path: Path, *, expected_root: Path | None = None) -> dict:
    if not isinstance(path, (Path, str)) or not str(path) or "\x00" in str(path):
        raise ValueError(f"invalid JSON path: {path!r}")
    target = Path(path)
    if expected_root is not None:
        try:
            rel_parts = target.relative_to(expected_root).parts
        except ValueError as exc:
            raise ValueError(f"JSON path outside expected root {expected_root}: {target}") from exc
        target = _safe_child_file(expected_root, *rel_parts)
    else:
        if _is_reparse(target) or not target.is_file():
            raise ValueError(f"missing or symlinked JSON file: {target}")
    try:
        raw = target.read_text(encoding="utf-8-sig")
    except UnicodeDecodeError as exc:
        raise ValueError(f"invalid UTF-8 in {target}: {exc}") from exc
    if "\x00" in raw:
        raise ValueError(f"NUL byte in JSON file {target}")
    data = json.loads(
        raw,
        parse_constant=_reject_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    if type(data) is not dict:
        raise ValueError(f"object required in {target}")
    return data


def sources(folder: Path) -> dict[str, str]:
    folder = _safe_dir(folder, "source directory")
    _check_no_reparse_in_tree(folder)
    files, excluded = CLEAN["scan_source_tree"](folder)
    if not files or excluded:
        raise ValueError(f"missing files or unexpected exclusions in {folder}: {excluded[:5]}")
    result = {}
    for key, value in files.items():
        safe_key = _safe_rel_posix_path(key, f"source entry in {folder}")
        digest = value[0]
        if not _is_hex64(digest):
            raise ValueError(f"invalid digest for {safe_key} in {folder}")
        result[safe_key] = digest
    return result


def clean_inputs(folder: Path, chrome: bool) -> dict[str, str]:
    if type(chrome) is not bool:
        raise ValueError(f"chrome flag must be bool, got {chrome!r}")
    folder = _safe_dir(folder, "clean build folder")
    report = read(folder / "clean_build_report.json", expected_root=folder)
    _check_honest_doc(report, f"clean_build_report in {folder}")
    tree = report.get("source_tree")
    if type(tree) is not dict:
        raise ValueError(f"failed or malformed source_tree in {folder}")
    if (report.get("ok") is not True or tree.get("post_run_clean") is not True
            or type(tree.get("post_run_drift")) is not list or tree["post_run_drift"] != []
            or type(report.get("evidence_errors")) is not list or report["evidence_errors"] != []):
        raise ValueError(f"failed or dirty build in {folder}")
    rt = report.get("runtime2d_integration")
    if type(rt) is not dict:
        raise ValueError(f"wrong integration mode in {folder}")
    if rt.get("enabled") is not chrome:
        raise ValueError(f"wrong integration mode in {folder}")
    if chrome:
        if rt.get("skip_chrome") is not False or rt.get("status") != "pass":
            raise ValueError(f"wrong integration mode in {folder}")
        if "validation_errors" in rt and (type(rt["validation_errors"]) is not list or rt["validation_errors"] != []):
            raise ValueError(f"integration validation errors in {folder}")
        if "wasm_tests" in rt and rt["wasm_tests"] != "PASS":
            raise ValueError(f"integration wasm_tests did not pass in {folder}")
        if "wasm_webgl2_gpu" in rt and rt["wasm_webgl2_gpu"] != "PASS":
            raise ValueError(f"integration wasm_webgl2_gpu did not pass in {folder}")
    else:
        if "status" in rt and rt["status"] not in ("not_requested", "pass"):
            raise ValueError(f"wrong integration mode in {folder}")
        if "validation_errors" in rt and (type(rt["validation_errors"]) is not list or rt["validation_errors"] != []):
            raise ValueError(f"integration validation errors in {folder}")
    if "steps" in report:
        steps = report["steps"]
        if type(steps) is not list:
            raise ValueError(f"malformed steps in {folder}")
        for step in steps:
            if type(step) is not dict or step.get("status") != "pass" or step.get("error"):
                raise ValueError(f"failed or non-pass step in {folder}")
    if "junit" in report:
        junit = report["junit"]
        if type(junit) is not dict:
            raise ValueError(f"malformed junit in {folder}")
        for prof, stats in junit.items():
            if type(stats) is not dict or stats.get("ok") is not True:
                raise ValueError(f"failed junit profile {prof!r} in {folder}")
            for zero_key in ("failed", "errors", "skipped"):
                if zero_key in stats:
                    _strict_int(stats[zero_key], min_val=0, max_val=0, label=f"junit.{prof}.{zero_key}")
            if "passed" in stats:
                _strict_int(stats["passed"], min_val=1, label=f"junit.{prof}.passed")
    if "android_ndk" in report:
        ndk = report["android_ndk"]
        if type(ndk) is not dict or type(ndk.get("enabled")) is not bool:
            raise ValueError(f"malformed android_ndk section in {folder}")
        if ndk["enabled"] and ndk.get("status") != "pass":
            raise ValueError(f"failed android_ndk build in {folder}")
        if not ndk["enabled"] and "status" in ndk and ndk["status"] not in ("not_requested", "pass"):
            raise ValueError(f"invalid android_ndk status in {folder}")
    file_count = _strict_int(tree.get("file_count"), min_val=1, label="source_tree.file_count")
    combined_sha = tree.get("combined_sha256")
    if not _is_hex64(combined_sha):
        raise ValueError(f"invalid source_tree.combined_sha256 in {folder}")
    src_dir = _safe_dir(folder / "src", "clean source directory", parent_root=folder)
    files = sources(src_dir)
    if file_count != len(files) or combined_sha != CLEAN["combined_tree_sha256"](files):
        raise ValueError(f"clean source changed in {folder}")
    return files


def _validate_file_map(mapping, label: str) -> dict[str, str]:
    if type(mapping) is not dict or not mapping:
        raise ValueError(f"{label}: non-empty mapping required")
    checked = {}
    for key, digest in mapping.items():
        safe_key = _safe_rel_posix_path(key, label)
        if not _is_hex64(digest):
            raise ValueError(f"{label}: invalid sha256 for {safe_key}")
        checked[safe_key] = digest
    return checked


def compare(base: Path, integration: Path, review: Path) -> dict:
    base = _safe_dir(base, "base")
    integration = _safe_dir(integration, "integration")
    review = _safe_dir(review, "review")
    if len({base.resolve(), integration.resolve(), review.resolve()}) != 3:
        raise ValueError("base, integration, and review must be distinct directories")
    original = clean_inputs(base, False)
    if clean_inputs(integration, True) != original:
        raise ValueError("Chrome integration used different source files")
    inputs = read(review / "inputs.json", expected_root=review)
    plan = read(review / "plan.json", expected_root=review)
    _check_honest_doc(inputs, "inputs.json")
    _check_honest_doc(plan, "plan.json")
    batch_id = plan.get("batch_id")
    if not _nonempty_line(batch_id):
        raise ValueError("plan.json: invalid batch_id")
    inputs_rev = inputs.get("revision")
    plan_rev = plan.get("revision")
    if not _is_hex64(inputs_rev) or not _is_hex64(plan_rev):
        raise ValueError("invalid revision digest in inputs.json or plan.json")
    inputs_source = _validate_file_map(inputs.get("source"), "inputs.source")
    inputs_relocated = _validate_file_map(inputs.get("relocated"), "inputs.relocated")
    if inputs_source != original:
        raise ValueError("final review used different source files")
    review_s = _safe_dir(review / "s", "review/s", parent_root=review)
    review_ge = _safe_dir(review_s / "ge", "review/s/ge", parent_root=review_s)
    frozen = sources(review_ge)
    revision = sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()
    if (frozen != inputs_relocated or revision != inputs_rev
            or revision != plan_rev or original.keys() != frozen.keys()):
        raise ValueError("relocated source or its revision changed")
    paths_map = inputs.get("paths")
    if type(paths_map) is not dict:
        raise ValueError("inputs.paths must be an object")
    for key in paths_map:
        _safe_rel_posix_path(key, "inputs.paths")
    # Derive all file paths from a local scan. Never open a path from the report.
    changed = {key for key in original if original[key] != frozen[key]}
    if changed != set(paths_map):
        raise ValueError("unreported source relocation")
    if not changed <= RELOCATABLE:
        raise ValueError("unexpected relocation target")
    base_src = _safe_dir(base / "src", "base/src", parent_root=base)
    locations = {}
    for key in sorted(changed):
        mapping = paths_map[key]
        if type(mapping) is not dict or not mapping:
            raise ValueError(f"unexpected tool relocation mapping in {key}")
        data = _safe_child_file(base_src, *key.split("/")).read_bytes()
        for old, new in mapping.items():
            if type(old) is not str or type(new) is not str:
                raise ValueError(f"unexpected tool relocation in {key}")
            tool = old.replace("\\", "/")
            if (tool not in TOOL_DIRS or old not in {tool, tool.replace("/", "\\")}
                    or old == new or old.encode("utf-8") not in data
                    or not new or new != new.strip() or new.startswith("//")
                    or not (Path(new).is_absolute() or PureWindowsPath(new).is_absolute())
                    or any(c in new for c in "\r\n\0\\\"")
                    or any(ord(c) < 32 or ord(c) == 127 for c in new)
                    or ".." in PureWindowsPath(new).parts or ".." in PurePosixPath(new).parts
                    or locations.setdefault(tool, new) != new):
                raise ValueError(f"unexpected tool relocation in {key}")
            data = data.replace(old.encode("utf-8"), new.encode("utf-8"))
        if sha256(data).hexdigest() != frozen[key]:
            raise ValueError(f"relocation does not explain the change in {key}")
    return dict(source_sha256=CLEAN["combined_tree_sha256"](original), file_count=len(original),
                relocated_files=sorted(changed), revision=revision, batch_id=batch_id)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("base", "integration", "review"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args(argv)
    try:
        print(json.dumps(compare(args.base, args.integration, args.review), indent=2, allow_nan=False))
    except (OSError, ValueError, KeyError, AttributeError, TypeError) as exc:
        print(f"input comparison failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
