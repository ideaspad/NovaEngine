"""Read-only SPEC-010 LBAUDIT-02 subpath relocation pre-audit tool.

Analyzes every file under the two shared subtrees blocking ``needs_subpath_relocation``
callers before legacy ``engine/runtime_2d/`` can retire in ``TASK-010-14``:

  1. ``engine/runtime_2d/presentation/`` -> proposed ``engine/presentation/runtime/<submodule>/``
  2. ``engine/runtime_2d/shaders/``      -> proposed ``engine/rendering/shaders/2d/``

Cross-checks directly against ``inventory_legacy_callers.scan_repository(repo_root,
include_self_internal=True)`` to verify 100% of ``needs_subpath_relocation`` callers
map exclusively to those two subtrees, detects C/C++ ``#include``, CMake/Python/JSON
path references, and direct legacy Runtime2D symbol coupling back into legacy
``engine/runtime_2d/`` outside the two relocatable subtrees, groups migration work
into Waves 1..3, and emits a deterministic JSON, Markdown, or text blueprint with a
canonical ``planSha256``.

Strictly read-only on the scanned repository; pure Python 3.11+ standard library only.
Exit codes:
  0: Audit integrity passes (0 integrity findings, 0 unmapped relocation callers).
  1: Integrity finding detected (e.g., unmapped relocation subpath or LIB leak).
  2: Invalid input/path error (missing root, symlink/reparse point, bad arguments).
"""
from __future__ import annotations

import argparse
import ast
from collections.abc import Sequence
from dataclasses import asdict, dataclass
import hashlib
import io
import json
import os
from pathlib import Path
import posixpath
import re
import stat
import sys
import tokenize
from typing import Any

sys.dont_write_bytecode = True

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import inventory_legacy_callers as inventory_mod

SCHEMA_VERSION = "nova.library.audit.subpath_relocation.v1"

PRESENTATION_SOURCE_PREFIX = "engine/runtime_2d/presentation/"
PRESENTATION_TARGET_PREFIX = "engine/presentation/runtime/"
SHADERS_SOURCE_PREFIX = "engine/runtime_2d/shaders/"
SHADERS_TARGET_PREFIX = "engine/rendering/shaders/2d/"

RELOCATABLE_SUBTREES: dict[str, dict[str, str]] = {
    "presentation": {
        "subtree": "presentation",
        "sourcePrefix": PRESENTATION_SOURCE_PREFIX,
        "proposedTargetPrefix": PRESENTATION_TARGET_PREFIX,
    },
    "shaders": {
        "subtree": "shaders",
        "sourcePrefix": SHADERS_SOURCE_PREFIX,
        "proposedTargetPrefix": SHADERS_TARGET_PREFIX,
    },
}

VALID_RELOCATABLE_SUBTARGETS: frozenset[str] = frozenset({
    PRESENTATION_SOURCE_PREFIX,
    SHADERS_SOURCE_PREFIX,
})

# Known legacy core headers under engine/runtime_2d/ (outside presentation/ and shaders/).
# Combined dynamically with every actual non-relocatable file discovered under engine/runtime_2d/.
KNOWN_LEGACY_RUNTIME2D_HEADERS: frozenset[str] = frozenset({
    "host_frame_wait.hpp",
    "input_system_2d.hpp",
    "png_decoder_2d.hpp",
    "renderer_2d.hpp",
    "renderer_shader_v2.inc",
    "runtime2d_types.hpp",
    "runtime_app.hpp",
    "runtime_app_internal.hpp",
    "runtime_asset_api.hpp",
    "runtime_transform.hpp",
    "scene_extract.hpp",
    "script_bridge_das.hpp",
    "script_host_2d.hpp",
    "script_world_api.hpp",
    "vfx_canvas_output.hpp",
})

# Legacy Runtime2D core C++ symbols that prevent moving a header/.inl without adapter split
# even when forward-declared or textually included without a direct legacy #include.
LEGACY_RUNTIME2D_SYMBOL_RE = re.compile(
    r"\b(Runtime2DAppImpl|Runtime2DApp|Renderer2D|ScriptBridgeDas|kScriptMaxSceneOpsPerStep)\b"
)

_CPP_EXTENSIONS: frozenset[str] = frozenset({
    ".h",
    ".hh",
    ".hpp",
    ".hxx",
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".inl",
    ".inc",
    ".slang",
})

_SKIP_DIR_NAMES: frozenset[str] = frozenset({
    ".git",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    ".ruff_cache",
})

_CPP_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^">]+)[">]')
_EXPLICIT_R2D_INCLUDE_RE = re.compile(r"^(?:(?:engine|nova)/)?runtime_2d/(.+)$")
_LEGACY_HEADER_NAME_RE = re.compile(
    r"^(?:runtime(?:2d)?_|renderer_2d|script_bridge_|script_world_|script_host_|"
    r"vfx_canvas_output|input_system_2d|png_decoder_2d).*\.(?:hpp|h|inc)$"
)
_CMAKE_PATH_TOKEN_RE = re.compile(r'"([^"]+)"|([^\s()]+)')
_CMAKE_LEGACY_TARGET_RE = re.compile(
    r"\b(NOVA_BUILD_RUNTIME_2D|NOVA_RUNTIME_2D_ENABLE_[A-Z0-9_]+|"
    r"nova_runtime_2d(?:_script_das)?|libnova_runtime_2d\.a)\b"
)
_ENGINE_R2D_PATH_RE = re.compile(r"engine[/\\]runtime_2d(?:[/\\]([A-Za-z0-9_./\\-]*))?")
_PY_JOIN_LEGACY_R2D_RE = re.compile(
    r"""(?:["']engine["']\s*/\s*["']runtime_2d["']|"""
    r"""os\.path\.join\([^)]*["']engine["']\s*,\s*["']runtime_2d["'])"""
    r"""(?!\s*(?:/|,)\s*["'](?:presentation|shaders)["'])"""
)

WAVE3_CALLER_GROUP_ORDER: tuple[str, ...] = (
    "CMakeLists.txt",
    "tools/shader_compiler/",
    "tools/binding_generator/",
    "tools/project_builder/",
    "tests/presentation/",
    "other",
)


class InvalidPathError(ValueError):
    """Raised on invalid CLI arguments, missing roots, or symlink/reparse point violations."""


@dataclass(frozen=True)
class IntegrityFinding:
    rule: str
    severity: str
    file: str
    message: str
    evidence: str = ""

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


# ---------------------------------------------------------------------------
# Path safety & strict JSON helpers
# ---------------------------------------------------------------------------


def _is_symlink_or_reparse(path: Path) -> bool:
    try:
        st = path.lstat()
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
    return bool(reparse_flag and (attrs & reparse_flag))


def _reject_symlink_ancestors_and_self(path: Path, label: str) -> None:
    """Reject symlink/reparse point on path itself or any existing ancestor component."""
    raw_str = os.fspath(path)
    if not raw_str or not str(raw_str).strip() or "\x00" in str(raw_str):
        raise InvalidPathError(f"{label} path is empty or contains NUL characters")
    raw_path = Path(path)
    abs_unnormalized = Path(os.path.abspath(raw_str))
    chain: list[Path] = []
    cur = abs_unnormalized
    while True:
        chain.append(cur)
        parent = cur.parent
        if parent == cur:
            break
        cur = parent
    chain.reverse()
    for component in chain:
        if component.exists() or _is_symlink_or_reparse(component):
            if _is_symlink_or_reparse(component):
                raise InvalidPathError(
                    f"{label} traverses or targets a symlink/reparse point: {component}"
                )


def _validate_repo_root(repo_root: Path) -> Path:
    if repo_root is None:
        raise InvalidPathError("repo_root is required")
    _reject_symlink_ancestors_and_self(repo_root, "--repo-root")
    if not repo_root.exists() or not repo_root.is_dir():
        raise InvalidPathError(
            f"repository root does not exist or is not a directory: {repo_root}"
        )
    return repo_root.resolve()


def _validate_out_path(out_path: Path) -> Path:
    _reject_symlink_ancestors_and_self(out_path, "--out")
    if out_path.exists() and not out_path.is_file():
        raise InvalidPathError(f"--out target exists and is not a regular file: {out_path}")
    return out_path


def _strict_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, val in pairs:
        if key in out:
            raise InvalidPathError(f"duplicate JSON key: {key!r}")
        out[key] = val
    return out


def _reject_non_finite(token: str) -> Any:
    raise InvalidPathError(f"non-finite JSON numeric constant forbidden: {token!r}")


def load_inventory_json(path: Path) -> dict[str, Any]:
    """Load and SHA-256 verify a pre-generated inventory_legacy_callers JSON file."""
    _reject_symlink_ancestors_and_self(path, "--inventory-json")
    if not path.exists() or not path.is_file():
        raise InvalidPathError(f"inventory JSON file not found or not a regular file: {path}")
    try:
        raw = path.read_text(encoding="utf-8")
        data = json.loads(
            raw,
            object_pairs_hook=_strict_json_pairs,
            parse_constant=_reject_non_finite,
        )
    except InvalidPathError:
        raise
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise InvalidPathError(f"failed to load inventory JSON: {exc}") from exc

    if not isinstance(data, dict):
        raise InvalidPathError("inventory JSON top-level value must be an object")
    if data.get("schema") != inventory_mod.SCHEMA_VERSION:
        raise InvalidPathError(
            f"unexpected inventory schema: {data.get('schema')!r} "
            f"(expected {inventory_mod.SCHEMA_VERSION!r})"
        )
    claimed_sha = data.get("checklist_sha256")
    if not isinstance(claimed_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", claimed_sha):
        raise InvalidPathError("inventory JSON missing valid 64-hex checklist_sha256")
    verify_copy = {k: v for k, v in data.items() if k != "checklist_sha256"}
    canonical = json.dumps(
        verify_copy, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    actual_sha = hashlib.sha256(canonical).hexdigest()
    if actual_sha != claimed_sha:
        raise InvalidPathError(
            f"inventory checklist_sha256 mismatch: expected {actual_sha}, got {claimed_sha}"
        )
    return data


# ---------------------------------------------------------------------------
# Comment stripping & language-aware coupling analyzers
# ---------------------------------------------------------------------------


def _strip_cpp_comments_preserve_lines(text: str) -> str:
    """Strip C/C++ // and /* */ comments while preserving exact 1-based line numbers."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        # Raw string literal: R"delim(...)delim"
        if ch == "R" and i + 1 < n and text[i + 1] == '"':
            j = i + 2
            while j < n and text[j] != "(" and text[j] not in ("\n", "\r", '"', " ", "\t"):
                j += 1
            if j < n and text[j] == "(":
                delim = text[i + 2 : j]
                end_seq = f"){delim}\""
                end_idx = text.find(end_seq, j + 1)
                if end_idx != -1:
                    out.append(text[i : end_idx + len(end_seq)])
                    i = end_idx + len(end_seq)
                    continue
        # Regular string or char literal
        if ch in ('"', "'"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = text[i]
                out.append(c)
                if c == "\\" and i + 1 < n:
                    out.append(text[i + 1])
                    i += 2
                    continue
                if c == quote or c == "\n":
                    i += 1
                    break
                i += 1
            continue
        # Single-line comment (handling trailing backslash continuation)
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n:
                if text[i] == "\\" and i + 1 < n and text[i + 1] == "\n":
                    out.append("\n")
                    i += 2
                    continue
                if text[i] == "\\" and i + 2 < n and text[i + 1] == "\r" and text[i + 2] == "\n":
                    out.append("\n")
                    i += 3
                    continue
                if text[i] == "\n":
                    out.append("\n")
                    i += 1
                    break
                i += 1
            continue
        # Block comment
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            out.append(" ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    i += 2
                    break
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _strip_cmake_comments_preserve_lines(text: str) -> str:
    """Strip CMake # line comments and #[[...]] bracket comments preserving line numbers."""
    out: list[str] = []
    i = 0
    n = len(text)
    in_quote = False
    while i < n:
        ch = text[i]
        if in_quote:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_quote = False
            i += 1
            continue
        if ch == '"':
            in_quote = True
            out.append(ch)
            i += 1
            continue
        if ch == "#":
            # Bracket comment: #[=[...]=]
            if i + 1 < n and text[i + 1] == "[":
                j = i + 2
                while j < n and text[j] == "=":
                    j += 1
                if j < n and text[j] == "[":
                    eq_count = j - (i + 2)
                    close_seq = "]" + ("=" * eq_count) + "]"
                    end_idx = text.find(close_seq, j + 1)
                    if end_idx == -1:
                        for c in text[i:]:
                            if c == "\n":
                                out.append("\n")
                        break
                    for c in text[i : end_idx + len(close_seq)]:
                        if c == "\n":
                            out.append("\n")
                    i = end_idx + len(close_seq)
                    continue
            while i < n and text[i] != "\n":
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _is_inside_relocatable_subtree(rel_posix: str) -> bool:
    norm = rel_posix.rstrip("/")
    return (
        norm == "engine/runtime_2d/presentation"
        or norm.startswith(PRESENTATION_SOURCE_PREFIX)
        or norm == "engine/runtime_2d/shaders"
        or norm.startswith(SHADERS_SOURCE_PREFIX)
    )


def _is_legacy_runtime2d_outside_subtrees(rel_posix: str) -> bool:
    norm = rel_posix.rstrip("/")
    if norm == "engine/runtime_2d":
        return True
    if not norm.startswith("engine/runtime_2d/"):
        return False
    return not _is_inside_relocatable_subtree(norm)


def _submodule_id_for_relocatable_path(rel_posix: str) -> str | None:
    if rel_posix.startswith(PRESENTATION_SOURCE_PREFIX):
        rest = rel_posix[len(PRESENTATION_SOURCE_PREFIX) :]
        parts = [p for p in rest.split("/") if p]
        if not parts:
            return None
        return f"presentation/{parts[0]}" if len(parts) > 1 else "presentation/_root"
    if rel_posix.startswith(SHADERS_SOURCE_PREFIX) or rel_posix.rstrip("/") == "engine/runtime_2d/shaders":
        return "shaders"
    return None


def _proposed_target_path(rel_posix: str) -> str:
    if rel_posix.startswith(PRESENTATION_SOURCE_PREFIX):
        return PRESENTATION_TARGET_PREFIX + rel_posix[len(PRESENTATION_SOURCE_PREFIX) :]
    if rel_posix.startswith(SHADERS_SOURCE_PREFIX):
        return SHADERS_TARGET_PREFIX + rel_posix[len(SHADERS_SOURCE_PREFIX) :]
    raise ValueError(f"path is not in a relocatable subtree: {rel_posix}")


def _discover_tree_files(
    repo_root: Path,
    subtree_rel: str,
) -> list[tuple[str, Path]]:
    """Deterministically enumerate regular files under subtree_rel, rejecting any symlink/reparse point."""
    cur = repo_root
    for part in Path(subtree_rel.rstrip("/")).parts:
        cur = cur / part
        if _is_symlink_or_reparse(cur):
            raise InvalidPathError(
                f"symlink or reparse point rejected while traversing {subtree_rel}: {cur.relative_to(repo_root).as_posix()}"
            )
    target = repo_root / subtree_rel.rstrip("/")
    if not target.exists():
        return []
    if not target.is_dir():
        raise InvalidPathError(f"expected directory at {subtree_rel}")

    files: list[tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(target, followlinks=False):
        current_dir = Path(dirpath)
        kept_dirs: list[str] = []
        for dname in sorted(dirnames):
            if dname in _SKIP_DIR_NAMES:
                continue
            child_dir = current_dir / dname
            if _is_symlink_or_reparse(child_dir):
                raise InvalidPathError(
                    f"symlink or reparse point directory rejected: "
                    f"{child_dir.relative_to(repo_root).as_posix()}"
                )
            kept_dirs.append(dname)
        dirnames[:] = kept_dirs

        for fname in sorted(filenames):
            fpath = current_dir / fname
            rel = fpath.relative_to(repo_root).as_posix()
            if _is_symlink_or_reparse(fpath):
                raise InvalidPathError(f"symlink or reparse point file rejected: {rel}")
            if not fpath.is_file():
                continue
            files.append((rel, fpath))

    files.sort(key=lambda item: item[0])
    return files


def _discover_legacy_runtime2d_catalog(
    repo_root: Path,
) -> tuple[set[str], set[str]]:
    """Return (relative_paths_under_runtime_2d, top_level_basenames) for non-relocatable legacy files."""
    r2d_root = repo_root / "engine" / "runtime_2d"
    legacy_rel_paths: set[str] = set()
    legacy_basenames: set[str] = set(KNOWN_LEGACY_RUNTIME2D_HEADERS)

    if not r2d_root.exists():
        return legacy_rel_paths, legacy_basenames
    if _is_symlink_or_reparse(r2d_root):
        raise InvalidPathError("symlink or reparse point rejected: engine/runtime_2d")
    if not r2d_root.is_dir():
        raise InvalidPathError("engine/runtime_2d exists and is not a directory")

    for dirpath, dirnames, filenames in os.walk(r2d_root, followlinks=False):
        current_dir = Path(dirpath)
        rel_dir = current_dir.relative_to(repo_root).as_posix()
        kept_dirs: list[str] = []
        for dname in sorted(dirnames):
            if dname in _SKIP_DIR_NAMES:
                continue
            child_dir = current_dir / dname
            child_rel = child_dir.relative_to(repo_root).as_posix()
            if child_rel in ("engine/runtime_2d/presentation", "engine/runtime_2d/shaders"):
                # Audited strictly by _discover_tree_files; skip here.
                continue
            if _is_symlink_or_reparse(child_dir):
                continue
            kept_dirs.append(dname)
        dirnames[:] = kept_dirs

        for fname in sorted(filenames):
            fpath = current_dir / fname
            if _is_symlink_or_reparse(fpath) or not fpath.is_file():
                continue
            rel_from_r2d = fpath.relative_to(r2d_root).as_posix()
            legacy_rel_paths.add(rel_from_r2d)
            if "/" not in rel_from_r2d:
                legacy_basenames.add(fname)

    return legacy_rel_paths, legacy_basenames


def _analyze_cpp_file(
    rel_path: str,
    text: str,
    *,
    relocatable_files_set: set[str],
    legacy_rel_paths: set[str],
    legacy_basenames: set[str],
) -> tuple[list[dict[str, Any]], list[dict[str, Any]], list[str]]:
    """Analyze C/C++/Slang file for legacy #includes, legacy type symbols, and intra-subtree includes."""
    stripped = _strip_cpp_comments_preserve_lines(text)
    raw_lines = text.splitlines()
    parent_dir = posixpath.dirname(rel_path)

    couplings: list[dict[str, Any]] = []
    intra_includes: list[dict[str, Any]] = []
    notes: list[str] = []

    seen_symbols: dict[str, int] = {}

    for line_no, clean_line in enumerate(stripped.splitlines(), start=1):
        raw_snippet = raw_lines[line_no - 1].strip()[:160] if line_no <= len(raw_lines) else clean_line.strip()[:160]
        inc_match = _CPP_INCLUDE_RE.match(clean_line)
        if inc_match:
            delim, raw_target = inc_match.group(1), inc_match.group(2).strip()
            target = raw_target.replace("\\", "/")

            # 1. Explicit engine/runtime_2d/... or runtime_2d/... include
            exp_match = _EXPLICIT_R2D_INCLUDE_RE.match(target)
            if exp_match:
                sub = exp_match.group(1)
                resolved = posixpath.normpath(f"engine/runtime_2d/{sub}")
                if _is_inside_relocatable_subtree(resolved):
                    intra_includes.append({
                        "line": line_no,
                        "target": target,
                        "resolvedPath": resolved,
                        "targetSubmodule": _submodule_id_for_relocatable_path(resolved),
                    })
                else:
                    couplings.append({
                        "kind": "cpp_include",
                        "line": line_no,
                        "target": target,
                        "resolvedTarget": resolved,
                        "snippet": raw_snippet,
                    })
                continue

            # 2. System angle-bracket includes (ignore unless explicitly matching legacy header)
            if delim == "<" and posixpath.basename(target) not in legacy_basenames:
                continue

            # 3. Relative includes starting with ./ or ../
            if target.startswith("./") or target.startswith("../"):
                resolved = posixpath.normpath(f"{parent_dir}/{target}")
                base = posixpath.basename(target)
                if _is_inside_relocatable_subtree(resolved):
                    if (
                        resolved not in relocatable_files_set
                        and (base in legacy_basenames or _LEGACY_HEADER_NAME_RE.match(base))
                    ):
                        couplings.append({
                            "kind": "cpp_include",
                            "line": line_no,
                            "target": target,
                            "resolvedTarget": f"engine/runtime_2d/{base}",
                            "snippet": raw_snippet,
                        })
                    else:
                        intra_includes.append({
                            "line": line_no,
                            "target": target,
                            "resolvedPath": resolved,
                            "targetSubmodule": _submodule_id_for_relocatable_path(resolved),
                        })
                elif _is_legacy_runtime2d_outside_subtrees(resolved):
                    couplings.append({
                        "kind": "cpp_include",
                        "line": line_no,
                        "target": target,
                        "resolvedTarget": resolved,
                        "snippet": raw_snippet,
                    })
                continue

            # 4. Bare / search-path includes: check intra-subtree first
            candidate_local = posixpath.normpath(f"{parent_dir}/{target}")
            candidate_under_r2d = posixpath.normpath(f"engine/runtime_2d/{target}")
            candidate_under_pres = posixpath.normpath(f"{PRESENTATION_SOURCE_PREFIX}{target}")
            candidate_under_shaders = posixpath.normpath(f"{SHADERS_SOURCE_PREFIX}{target}")

            matched_intra: str | None = None
            for cand in (
                candidate_local,
                candidate_under_r2d,
                candidate_under_pres,
                candidate_under_shaders,
            ):
                if cand in relocatable_files_set:
                    matched_intra = cand
                    break
            if matched_intra is not None:
                intra_includes.append({
                    "line": line_no,
                    "target": target,
                    "resolvedPath": matched_intra,
                    "targetSubmodule": _submodule_id_for_relocatable_path(matched_intra),
                })
                continue

            # Also check submodule search-path (e.g. "sprite_extractor.hpp" from presentation/sprites/)
            if "/" not in target:
                reloc_by_name = [
                    p for p in relocatable_files_set if posixpath.basename(p) == target
                ]
                if len(reloc_by_name) == 1:
                    matched_intra = reloc_by_name[0]
                    intra_includes.append({
                        "line": line_no,
                        "target": target,
                        "resolvedPath": matched_intra,
                        "targetSubmodule": _submodule_id_for_relocatable_path(matched_intra),
                    })
                    continue

            # 5. Check against legacy engine/runtime_2d/ files & known legacy core headers
            if target in legacy_rel_paths:
                couplings.append({
                    "kind": "cpp_include",
                    "line": line_no,
                    "target": target,
                    "resolvedTarget": f"engine/runtime_2d/{target}",
                    "snippet": raw_snippet,
                })
                continue
            base = posixpath.basename(target)
            if base in legacy_basenames or _LEGACY_HEADER_NAME_RE.match(base):
                couplings.append({
                    "kind": "cpp_include",
                    "line": line_no,
                    "target": target,
                    "resolvedTarget": f"engine/runtime_2d/{target if target in legacy_rel_paths else base}",
                    "snippet": raw_snippet,
                })
                continue

        # Legacy C++ type/symbol coupling check (catches forward-declared Runtime2DApp
        # and .inl fragments directly taking Runtime2DAppImpl/Renderer2D).
        for sym_match in LEGACY_RUNTIME2D_SYMBOL_RE.finditer(clean_line):
            sym = sym_match.group(1)
            if sym not in seen_symbols:
                seen_symbols[sym] = line_no
                couplings.append({
                    "kind": "cpp_legacy_symbol",
                    "line": line_no,
                    "target": sym,
                    "resolvedTarget": f"engine/runtime_2d::{sym}",
                    "snippet": raw_snippet,
                })

    return couplings, intra_includes, notes


def _analyze_cmake_file(
    rel_path: str,
    text: str,
) -> tuple[list[dict[str, Any]], list[dict[str, Any]], list[str]]:
    """Analyze a CMakeLists.txt / .cmake file for legacy engine/runtime_2d path/target references."""
    stripped = _strip_cmake_comments_preserve_lines(text)
    raw_lines = text.splitlines()
    parent_dir = posixpath.dirname(rel_path)

    couplings: list[dict[str, Any]] = []
    intra_includes: list[dict[str, Any]] = []
    notes: list[str] = []

    for line_no, clean_line in enumerate(stripped.splitlines(), start=1):
        raw_snippet = raw_lines[line_no - 1].strip()[:160] if line_no <= len(raw_lines) else clean_line.strip()[:160]
        matched_this_line: set[tuple[str, str]] = set()

        for tok_match in _CMAKE_PATH_TOKEN_RE.finditer(clean_line):
            token = (tok_match.group(1) or tok_match.group(2) or "").strip()
            if not token:
                continue
            norm_tok = token.replace("\\", "/")

            # Case 1: Explicit engine/runtime_2d reference
            r2d_match = _ENGINE_R2D_PATH_RE.search(norm_tok)
            if r2d_match:
                sub = (r2d_match.group(1) or "").strip("/")
                resolved = f"engine/runtime_2d/{sub}" if sub else "engine/runtime_2d"
                if _is_inside_relocatable_subtree(resolved):
                    intra_includes.append({
                        "line": line_no,
                        "target": norm_tok,
                        "resolvedPath": resolved,
                        "targetSubmodule": _submodule_id_for_relocatable_path(resolved),
                    })
                else:
                    key = ("cmake_path_ref", resolved)
                    if key not in matched_this_line:
                        matched_this_line.add(key)
                        couplings.append({
                            "kind": "cmake_path_ref",
                            "line": line_no,
                            "target": norm_tok,
                            "resolvedTarget": resolved,
                            "snippet": raw_snippet,
                        })
                continue

            # Case 2: Relative ${CMAKE_CURRENT_LIST_DIR}/... or ${CMAKE_CURRENT_SOURCE_DIR}/...
            rel_cmake = re.match(
                r"^\$\{CMAKE_CURRENT_(?:LIST|SOURCE)_DIR\}/(.+)$", norm_tok
            )
            if rel_cmake:
                rel_part = rel_cmake.group(1)
                resolved = posixpath.normpath(f"{parent_dir}/{rel_part}")
                if _is_legacy_runtime2d_outside_subtrees(resolved):
                    key = ("cmake_path_ref", resolved)
                    if key not in matched_this_line:
                        matched_this_line.add(key)
                        couplings.append({
                            "kind": "cmake_path_ref",
                            "line": line_no,
                            "target": norm_tok,
                            "resolvedTarget": resolved,
                            "snippet": raw_snippet,
                        })
                elif _is_inside_relocatable_subtree(resolved):
                    sub_id = _submodule_id_for_relocatable_path(resolved)
                    if sub_id and sub_id != _submodule_id_for_relocatable_path(rel_path):
                        intra_includes.append({
                            "line": line_no,
                            "target": norm_tok,
                            "resolvedPath": resolved,
                            "targetSubmodule": sub_id,
                        })

        # Case 3: Legacy CMake target or option tokens
        for t_match in _CMAKE_LEGACY_TARGET_RE.finditer(clean_line):
            tok = t_match.group(1)
            key = ("cmake_target_ref", tok)
            if key not in matched_this_line:
                matched_this_line.add(key)
                couplings.append({
                    "kind": "cmake_path_ref",
                    "line": line_no,
                    "target": tok,
                    "resolvedTarget": f"engine/runtime_2d::{tok}",
                    "snippet": raw_snippet,
                })

    return couplings, intra_includes, notes


def _collect_python_docstring_lines(text: str) -> set[int]:
    """Return 1-based start line numbers of Python module/class/function docstrings."""
    doc_lines: set[int] = set()
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return doc_lines
    for node in ast.walk(tree):
        if isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)):
            if (
                node.body
                and isinstance(node.body[0], ast.Expr)
                and isinstance(node.body[0].value, ast.Constant)
                and isinstance(node.body[0].value.value, str)
            ):
                doc_lines.add(node.body[0].lineno)
    return doc_lines


def _analyze_python_file(
    rel_path: str,
    text: str,
    *,
    legacy_basenames: set[str],
) -> tuple[list[dict[str, Any]], list[dict[str, Any]], list[str]]:
    """Analyze Python files using tokenize so comments/docstrings are ignored."""
    raw_lines = text.splitlines()
    doc_lines = _collect_python_docstring_lines(text)
    couplings: list[dict[str, Any]] = []
    intra_includes: list[dict[str, Any]] = []
    notes: list[str] = []

    seen_hits: set[tuple[int, str]] = set()

    try:
        tokens = list(tokenize.generate_tokens(io.StringIO(text).readline))
    except tokenize.TokenError:
        tokens = []

    for tok in tokens:
        if tok.type != tokenize.STRING:
            continue
        line_no = tok.start[0]
        if line_no in doc_lines:
            continue
        try:
            val = ast.literal_eval(tok.string)
        except Exception:
            val = tok.string.strip("\"'")
        if not isinstance(val, str):
            continue
        norm_val = val.replace("\\", "/")
        raw_snippet = raw_lines[line_no - 1].strip()[:160] if line_no <= len(raw_lines) else tok.string[:160]

        for m in _ENGINE_R2D_PATH_RE.finditer(norm_val):
            sub = (m.group(1) or "").strip("/")
            # Distinguish prose message ("engine/runtime_2d Slang shaders") from actual path ref
            if not sub:
                # Only treat bare engine/runtime_2d as a path ref if the string itself is a path
                # (ends with engine/runtime_2d or engine/runtime_2d/) rather than prose text.
                stripped_val = norm_val.strip()
                if stripped_val.endswith("engine/runtime_2d") or stripped_val.endswith("engine/runtime_2d/"):
                    resolved = "engine/runtime_2d"
                    if (line_no, resolved) not in seen_hits:
                        seen_hits.add((line_no, resolved))
                        couplings.append({
                            "kind": "script_or_json_path_ref",
                            "line": line_no,
                            "target": stripped_val,
                            "resolvedTarget": resolved,
                            "snippet": raw_snippet,
                        })
                continue

            resolved = f"engine/runtime_2d/{sub}"
            if _is_inside_relocatable_subtree(resolved):
                note_msg = f"L{line_no}: update self/relocatable path string '{resolved}' during relocation"
                if note_msg not in notes:
                    notes.append(note_msg)
            else:
                if (line_no, resolved) not in seen_hits:
                    seen_hits.add((line_no, resolved))
                    couplings.append({
                        "kind": "script_or_json_path_ref",
                        "line": line_no,
                        "target": m.group(0),
                        "resolvedTarget": resolved,
                        "snippet": raw_snippet,
                    })

        # Direct legacy header filename literal (e.g. "runtime_app.hpp")
        if norm_val in legacy_basenames or posixpath.basename(norm_val) in legacy_basenames:
            if "/" in norm_val or norm_val in legacy_basenames:
                resolved = f"engine/runtime_2d/{posixpath.basename(norm_val)}"
                if (line_no, resolved) not in seen_hits:
                    seen_hits.add((line_no, resolved))
                    couplings.append({
                        "kind": "script_or_json_path_ref",
                        "line": line_no,
                        "target": norm_val,
                        "resolvedTarget": resolved,
                        "snippet": raw_snippet,
                    })

    # Also check Path join expressions like "engine" / "runtime_2d" without presentation/shaders
    for line_no, raw_line in enumerate(raw_lines, start=1):
        code_part = raw_line.split("#", 1)[0]
        if _PY_JOIN_LEGACY_R2D_RE.search(code_part):
            resolved = "engine/runtime_2d"
            if (line_no, resolved) not in seen_hits:
                seen_hits.add((line_no, resolved))
                couplings.append({
                    "kind": "script_or_json_path_ref",
                    "line": line_no,
                    "target": "engine/runtime_2d",
                    "resolvedTarget": resolved,
                    "snippet": raw_line.strip()[:160],
                })

    # Check depth change note for shaders/compile_shaders.py moving depth 3 -> depth 4
    if rel_path.startswith(SHADERS_SOURCE_PREFIX):
        for line_no, raw_line in enumerate(raw_lines, start=1):
            if "HERE.parents[2]" in raw_line:
                notes.append(
                    f"L{line_no}: update REPO_ROOT depth from HERE.parents[2] to HERE.parents[3] after moving to {SHADERS_TARGET_PREFIX}"
                )

    return couplings, intra_includes, notes


def _analyze_json_file(
    rel_path: str,
    text: str,
    *,
    legacy_basenames: set[str],
) -> tuple[list[dict[str, Any]], list[dict[str, Any]], list[str]]:
    """Analyze JSON manifest files for path references pointing into legacy engine/runtime_2d/."""
    raw_lines = text.splitlines()
    parent_dir = posixpath.dirname(rel_path)
    couplings: list[dict[str, Any]] = []
    intra_includes: list[dict[str, Any]] = []
    notes: list[str] = []

    # Validate JSON structure cleanly (non-fatal to analysis; malformed JSON raises InvalidPathError?
    # Keep read-only resilience by scanning parsed strings if valid).
    strings_found: list[str] = []
    try:
        parsed = json.loads(
            text,
            object_pairs_hook=_strict_json_pairs,
            parse_constant=_reject_non_finite,
        )
        stack: list[Any] = [parsed]
        while stack:
            item = stack.pop()
            if isinstance(item, str):
                strings_found.append(item)
            elif isinstance(item, dict):
                stack.extend(item.values())
            elif isinstance(item, list):
                stack.extend(item)
    except (ValueError, json.JSONDecodeError):
        pass

    suspicious: set[str] = set()
    for val in strings_found:
        norm = val.replace("\\", "/")
        m = _ENGINE_R2D_PATH_RE.search(norm)
        if m:
            sub = (m.group(1) or "").strip("/")
            resolved = f"engine/runtime_2d/{sub}" if sub else "engine/runtime_2d"
            if not _is_inside_relocatable_subtree(resolved):
                suspicious.add(val)
        elif norm.startswith("../"):
            resolved = posixpath.normpath(f"{parent_dir}/{norm}")
            if _is_legacy_runtime2d_outside_subtrees(resolved):
                suspicious.add(val)
        elif norm in legacy_basenames:
            suspicious.add(val)

    if suspicious:
        for line_no, raw_line in enumerate(raw_lines, start=1):
            for val in sorted(suspicious):
                if f'"{val}"' in raw_line or val in raw_line:
                    norm = val.replace("\\", "/")
                    if norm.startswith("../"):
                        resolved = posixpath.normpath(f"{parent_dir}/{norm}")
                    elif "runtime_2d" in norm:
                        m = _ENGINE_R2D_PATH_RE.search(norm)
                        sub = (m.group(1) or "").strip("/") if m else ""
                        resolved = f"engine/runtime_2d/{sub}" if sub else "engine/runtime_2d"
                    else:
                        resolved = f"engine/runtime_2d/{norm}"
                    couplings.append({
                        "kind": "script_or_json_path_ref",
                        "line": line_no,
                        "target": val,
                        "resolvedTarget": resolved,
                        "snippet": raw_line.strip()[:160],
                    })

    return couplings, intra_includes, notes


def _analyze_relocatable_file(
    rel_path: str,
    file_path: Path,
    *,
    relocatable_files_set: set[str],
    legacy_rel_paths: set[str],
    legacy_basenames: set[str],
) -> dict[str, Any]:
    text = file_path.read_text(encoding="utf-8", errors="replace")
    suffix = file_path.suffix.lower()
    name = file_path.name

    if suffix in _CPP_EXTENSIONS:
        couplings, intra_includes, notes = _analyze_cpp_file(
            rel_path,
            text,
            relocatable_files_set=relocatable_files_set,
            legacy_rel_paths=legacy_rel_paths,
            legacy_basenames=legacy_basenames,
        )
    elif name == "CMakeLists.txt" or suffix == ".cmake":
        couplings, intra_includes, notes = _analyze_cmake_file(rel_path, text)
    elif suffix == ".py":
        couplings, intra_includes, notes = _analyze_python_file(
            rel_path,
            text,
            legacy_basenames=legacy_basenames,
        )
    elif suffix == ".json":
        couplings, intra_includes, notes = _analyze_json_file(
            rel_path,
            text,
            legacy_basenames=legacy_basenames,
        )
    else:
        couplings, intra_includes, notes = [], [], []

    couplings.sort(key=lambda c: (c["line"], c["kind"], c["target"], c["resolvedTarget"]))
    intra_includes.sort(key=lambda inc: (inc["line"], inc["target"]))
    notes.sort()

    subtree = "presentation" if rel_path.startswith(PRESENTATION_SOURCE_PREFIX) else "shaders"
    submodule = _submodule_id_for_relocatable_path(rel_path) or subtree
    classification = (
        "requires_adapter_decoupling" if couplings else "self_contained_relocatable"
    )

    return {
        "sourcePath": rel_path,
        "proposedTargetPath": _proposed_target_path(rel_path),
        "subtree": subtree,
        "submodule": submodule,
        "classification": classification,
        "legacyCouplings": couplings,
        "intraSubtreeIncludes": intra_includes,
        "relocationNotes": notes,
    }


# ---------------------------------------------------------------------------
# Caller cross-check & wave grouping
# ---------------------------------------------------------------------------


def _caller_group_for_path(rel_path: str) -> str:
    if rel_path == "CMakeLists.txt":
        return "CMakeLists.txt"
    for prefix in (
        "tests/presentation/",
        "tools/shader_compiler/",
        "tools/binding_generator/",
        "tools/project_builder/",
    ):
        if rel_path.startswith(prefix):
            return prefix
    return "other"


def _inspect_caller_subpaths(
    repo_root: Path,
    caller: dict[str, Any],
    known_presentation_submodules: set[str],
) -> tuple[list[str], list[dict[str, str]], list[str], list[str]]:
    """Inspect a relocation caller file for referenced submodules, rewrites, unmapped subpaths, and co-existing legacy core refs."""
    rel_path = caller["path"]
    target_file = repo_root / rel_path
    text = ""
    if target_file.exists() and not _is_symlink_or_reparse(target_file) and target_file.is_file():
        text = target_file.read_text(encoding="utf-8", errors="replace")

    referenced_submodules: set[str] = set()
    unmapped_subpaths: set[str] = set()
    legacy_core_refs: set[str] = set()
    rewrites: dict[str, str] = {}

    for m in _ENGINE_R2D_PATH_RE.finditer(text):
        raw_sub = (m.group(1) or "").strip("/")
        raw_sub = raw_sub.rstrip(".,;:)]}\"'")
        if not raw_sub:
            continue
        norm_full = f"engine/runtime_2d/{raw_sub}"
        if raw_sub == "presentation" or raw_sub.startswith("presentation/"):
            rest = raw_sub[len("presentation/") :] if raw_sub.startswith("presentation/") else ""
            if rest:
                sub_name = rest.split("/", 1)[0]
                if known_presentation_submodules and sub_name not in known_presentation_submodules:
                    unmapped_subpaths.add(f"{PRESENTATION_SOURCE_PREFIX}{sub_name}")
                else:
                    referenced_submodules.add(f"presentation/{sub_name}")
                    rewrites[f"{PRESENTATION_SOURCE_PREFIX}{sub_name}"] = (
                        f"{PRESENTATION_TARGET_PREFIX}{sub_name}"
                    )
            else:
                rewrites[PRESENTATION_SOURCE_PREFIX.rstrip("/")] = (
                    PRESENTATION_TARGET_PREFIX.rstrip("/")
                )
        elif raw_sub == "shaders" or raw_sub.startswith("shaders/"):
            referenced_submodules.add("shaders")
            rewrites[SHADERS_SOURCE_PREFIX.rstrip("/")] = SHADERS_TARGET_PREFIX.rstrip("/")
        else:
            legacy_core_refs.add(norm_full)

    # Also ensure sub_targets from inventory are represented even when referenced via path joins
    for st in caller.get("sub_targets", []):
        if st == SHADERS_SOURCE_PREFIX:
            referenced_submodules.add("shaders")
            rewrites.setdefault(
                SHADERS_SOURCE_PREFIX.rstrip("/"), SHADERS_TARGET_PREFIX.rstrip("/")
            )
        elif st == PRESENTATION_SOURCE_PREFIX and not any(
            s.startswith("presentation/") for s in referenced_submodules
        ):
            rewrites.setdefault(
                PRESENTATION_SOURCE_PREFIX.rstrip("/"),
                PRESENTATION_TARGET_PREFIX.rstrip("/"),
            )

    rewrite_list = [{"from": src, "to": dst} for src, dst in sorted(rewrites.items())]
    return (
        sorted(referenced_submodules),
        rewrite_list,
        sorted(unmapped_subpaths),
        sorted(legacy_core_refs),
    )


def _topological_order_submodules(
    submodules: list[dict[str, Any]],
) -> list[str]:
    """Deterministic leaf-first ordering for Wave 1 submodules based on intra-subtree includes."""
    ids = {s["id"] for s in submodules}
    deps: dict[str, set[str]] = {
        s["id"]: {d for d in s["intraSubtreeDependencies"] if d in ids and d != s["id"]}
        for s in submodules
    }
    ordered: list[str] = []
    remaining = set(ids)
    while remaining:
        ready = sorted(mid for mid in remaining if not (deps[mid] & remaining))
        if not ready:
            # Mutual cycle (e.g. material_override <-> property): break deterministically by name.
            ready = [sorted(remaining)[0]]
        for mid in ready:
            ordered.append(mid)
            remaining.remove(mid)
    return ordered


def analyze_subpath_relocation(
    repo_root: Path,
    *,
    inventory_data: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Run the read-only LBAUDIT-02 subpath relocation pre-audit on repo_root."""
    root = _validate_repo_root(repo_root)
    findings: list[IntegrityFinding] = []

    # 1. Cross-check against inventory_legacy_callers.scan_repository(..., include_self_internal=True)
    if inventory_data is None:
        inventory = inventory_mod.scan_repository(root, include_self_internal=True)
    else:
        inventory = inventory_data

    # Reject any skipped symlink reported inside our two relocatable subtrees
    for skipped_rel in inventory.get("summary", {}).get("skipped_symlinks", []):
        if _is_inside_relocatable_subtree(skipped_rel) or skipped_rel == "engine/runtime_2d":
            raise InvalidPathError(
                f"symlink or reparse point rejected in relocatable subtree: {skipped_rel}"
            )

    # 2. Discover all files in engine/runtime_2d/presentation/ and engine/runtime_2d/shaders/
    pres_files = _discover_tree_files(root, PRESENTATION_SOURCE_PREFIX)
    shader_files = _discover_tree_files(root, SHADERS_SOURCE_PREFIX)

    if not pres_files:
        findings.append(
            IntegrityFinding(
                rule="missing_relocatable_subtree",
                severity="error",
                file=PRESENTATION_SOURCE_PREFIX,
                message="relocatable subtree engine/runtime_2d/presentation/ is missing or empty",
                evidence=PRESENTATION_SOURCE_PREFIX,
            )
        )
    if not shader_files:
        findings.append(
            IntegrityFinding(
                rule="missing_relocatable_subtree",
                severity="error",
                file=SHADERS_SOURCE_PREFIX,
                message="relocatable subtree engine/runtime_2d/shaders/ is missing or empty",
                evidence=SHADERS_SOURCE_PREFIX,
            )
        )

    all_relocatable_entries = pres_files + shader_files
    relocatable_files_set = {rel for rel, _ in all_relocatable_entries}
    legacy_rel_paths, legacy_basenames = _discover_legacy_runtime2d_catalog(root)

    # 3. Analyze every file under both subtrees
    analyzed_files: list[dict[str, Any]] = [
        _analyze_relocatable_file(
            rel_path,
            fpath,
            relocatable_files_set=relocatable_files_set,
            legacy_rel_paths=legacy_rel_paths,
            legacy_basenames=legacy_basenames,
        )
        for rel_path, fpath in all_relocatable_entries
    ]
    analyzed_files.sort(key=lambda item: item["sourcePath"])

    # 4. Aggregate by submodule
    files_by_submodule: dict[str, list[dict[str, Any]]] = {}
    for frow in analyzed_files:
        files_by_submodule.setdefault(frow["submodule"], []).append(frow)

    submodules: list[dict[str, Any]] = []
    known_presentation_submodules: set[str] = set()
    for sub_id in sorted(files_by_submodule):
        sub_files = files_by_submodule[sub_id]
        subtree = sub_files[0]["subtree"]
        if subtree == "presentation":
            name = sub_id.split("/", 1)[1] if "/" in sub_id else sub_id
            if name != "_root":
                known_presentation_submodules.add(name)
            source_dir = (
                PRESENTATION_SOURCE_PREFIX
                if name == "_root"
                else f"{PRESENTATION_SOURCE_PREFIX}{name}/"
            )
            target_dir = (
                PRESENTATION_TARGET_PREFIX
                if name == "_root"
                else f"{PRESENTATION_TARGET_PREFIX}{name}/"
            )
        else:
            name = "shaders"
            source_dir = SHADERS_SOURCE_PREFIX
            target_dir = SHADERS_TARGET_PREFIX

        coupled_file_rows = [
            {
                "sourcePath": f["sourcePath"],
                "proposedTargetPath": f["proposedTargetPath"],
                "legacyCouplings": f["legacyCouplings"],
            }
            for f in sub_files
            if f["classification"] == "requires_adapter_decoupling"
        ]
        coupled_targets = sorted({
            c["resolvedTarget"]
            for f in sub_files
            for c in f["legacyCouplings"]
        })
        intra_deps = sorted({
            inc["targetSubmodule"]
            for f in sub_files
            for inc in f["intraSubtreeIncludes"]
            if inc.get("targetSubmodule") and inc["targetSubmodule"] != sub_id
        })
        sub_classification = (
            "requires_adapter_decoupling"
            if coupled_file_rows
            else "self_contained_relocatable"
        )
        wave = 2 if sub_classification == "requires_adapter_decoupling" else 1

        submodules.append({
            "id": sub_id,
            "subtree": subtree,
            "name": name,
            "sourceDir": source_dir,
            "proposedTargetDir": target_dir,
            "classification": sub_classification,
            "wave": wave,
            "fileCount": len(sub_files),
            "selfContainedFileCount": len(sub_files) - len(coupled_file_rows),
            "adapterCoupledFileCount": len(coupled_file_rows),
            "intraSubtreeDependencies": intra_deps,
            "coupledLegacyTargets": coupled_targets,
            "coupledFiles": coupled_file_rows,
        })

    submodule_by_id = {s["id"]: s for s in submodules}

    # 5. Cross-check all callers from inventory_legacy_callers.py
    all_inv_callers: list[dict[str, Any]] = inventory.get("callers", [])

    # Check LIB surface leaks fail-closed
    for caller in all_inv_callers:
        if caller.get("replacement_status") == "violation_lib_leak":
            findings.append(
                IntegrityFinding(
                    rule="lib_surface_legacy_leak",
                    severity="error",
                    file=caller.get("path", "<unknown>"),
                    message="SPEC-010 LIB protected directory references a legacy production entry point",
                    evidence=caller.get("path", ""),
                )
            )

    relocation_rows_all = [c for c in all_inv_callers if c.get("needs_subpath_relocation")]
    external_reloc_raw = [
        c for c in relocation_rows_all if c.get("caller_scope") == "external_caller"
    ]
    internal_reloc_raw = [
        c for c in relocation_rows_all if c.get("caller_scope") != "external_caller"
    ]

    # Verify non-external relocation rows reside inside the two relocatable subtrees
    for ic in internal_reloc_raw:
        ipath = ic.get("path", "")
        if not _is_inside_relocatable_subtree(ipath):
            sub_targets = ic.get("sub_targets", [])
            if not sub_targets or any(st not in VALID_RELOCATABLE_SUBTARGETS for st in sub_targets):
                findings.append(
                    IntegrityFinding(
                        rule="unmapped_relocation_subpath",
                        severity="error",
                        file=ipath,
                        message=(
                            "non-external needs_subpath_relocation row does not map exclusively "
                            "to engine/runtime_2d/presentation/ or engine/runtime_2d/shaders/"
                        ),
                        evidence=", ".join(sub_targets) or "(empty sub_targets)",
                    )
                )

    relocation_callers: list[dict[str, Any]] = []
    unmapped_caller_count = 0

    for caller in sorted(external_reloc_raw, key=lambda c: c.get("path", "")):
        cpath = caller["path"]
        sub_targets = sorted(set(caller.get("sub_targets", [])))
        invalid_targets = [st for st in sub_targets if st not in VALID_RELOCATABLE_SUBTARGETS]
        ref_submods, rewrites, unmapped_subpaths, legacy_core_refs = _inspect_caller_subpaths(
            root, caller, known_presentation_submodules
        )

        mapped_ok = (
            len(sub_targets) > 0
            and not invalid_targets
            and not unmapped_subpaths
        )
        if not mapped_ok:
            unmapped_caller_count += 1
            reasons: list[str] = []
            if not sub_targets:
                reasons.append("empty sub_targets (references unmapped legacy engine/runtime_2d/ subpath)")
            if invalid_targets:
                reasons.append("unsupported sub_targets: " + ", ".join(invalid_targets))
            if unmapped_subpaths:
                reasons.append("unknown presentation subpath(s): " + ", ".join(unmapped_subpaths))
            findings.append(
                IntegrityFinding(
                    rule="unmapped_relocation_subpath",
                    severity="error",
                    file=cpath,
                    message="needs_subpath_relocation caller does not map exclusively to presentation/ or shaders/: "
                    + "; ".join(reasons),
                    evidence=", ".join(invalid_targets + unmapped_subpaths) or cpath,
                )
            )

        requires_wave2 = any(
            submodule_by_id.get(sm, {}).get("wave") == 2 for sm in ref_submods
        )
        group = _caller_group_for_path(cpath)

        relocation_callers.append({
            "path": cpath,
            "callerGroup": group,
            "callerDomain": caller.get("caller_domain", ""),
            "subTargets": sub_targets,
            "mappedExclusivelyToRelocatableSubtrees": mapped_ok,
            "referencedSubmodules": ref_submods,
            "requiresWave2AdapterSplit": requires_wave2,
            "proposedPathRewrites": rewrites,
            "alsoReferencesLegacyCore": legacy_core_refs,
            "legacyEntries": list(caller.get("legacy_entries", [])),
            "matchedLineCount": int(caller.get("matched_line_count", 0)),
        })

    # 6. Build Wave 1 / Wave 2 / Wave 3 execution plan
    wave1_submodules = [s for s in submodules if s["wave"] == 1]
    wave2_submodules = [s for s in submodules if s["wave"] == 2]
    wave1_order = _topological_order_submodules(wave1_submodules)
    wave2_order = sorted(s["id"] for s in wave2_submodules)

    wave3_by_group: dict[str, list[dict[str, Any]]] = {}
    for crow in relocation_callers:
        wave3_by_group.setdefault(crow["callerGroup"], []).append(crow)

    wave3_groups: list[dict[str, Any]] = []
    for grp in WAVE3_CALLER_GROUP_ORDER:
        members = wave3_by_group.get(grp, [])
        if not members and grp == "other":
            continue
        wave3_groups.append({
            "group": grp,
            "callerCount": len(members),
            "wave1OnlyCallerCount": sum(1 for m in members if not m["requiresWave2AdapterSplit"]),
            "wave2DependentCallerCount": sum(1 for m in members if m["requiresWave2AdapterSplit"]),
            "callers": [m["path"] for m in members],
        })

    # 7. Subtree summary
    subtrees_summary: dict[str, dict[str, Any]] = {}
    for key, meta in RELOCATABLE_SUBTREES.items():
        st_files = [f for f in analyzed_files if f["subtree"] == key]
        st_subs = [s for s in submodules if s["subtree"] == key]
        st_coupled_files = sum(
            1 for f in st_files if f["classification"] == "requires_adapter_decoupling"
        )
        st_coupled_subs = sum(
            1 for s in st_subs if s["classification"] == "requires_adapter_decoupling"
        )
        subtrees_summary[key] = {
            "subtree": key,
            "sourcePrefix": meta["sourcePrefix"],
            "proposedTargetPrefix": meta["proposedTargetPrefix"],
            "fileCount": len(st_files),
            "selfContainedFileCount": len(st_files) - st_coupled_files,
            "adapterCoupledFileCount": st_coupled_files,
            "submoduleCount": len(st_subs),
            "selfContainedSubmoduleCount": len(st_subs) - st_coupled_subs,
            "adapterCoupledSubmoduleCount": st_coupled_subs,
            "classification": (
                "requires_adapter_decoupling"
                if st_coupled_files > 0
                else "self_contained_relocatable"
            ),
        }

    findings.sort(key=lambda f: (f.severity, f.rule, f.file, f.evidence, f.message))
    audit_passed = len(findings) == 0 and unmapped_caller_count == 0
    verdict = "AUDIT_PASSED" if audit_passed else "AUDIT_FAILED"

    self_contained_file_count = sum(
        1 for f in analyzed_files if f["classification"] == "self_contained_relocatable"
    )
    adapter_coupled_file_count = len(analyzed_files) - self_contained_file_count

    report: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "inventorySchema": inventory.get("schema"),
        "inventoryChecklistSha256": inventory.get("checklist_sha256"),
        "auditPassed": audit_passed,
        "verdict": verdict,
        "relocationMappings": [
            {
                "subtree": "presentation",
                "sourcePrefix": PRESENTATION_SOURCE_PREFIX,
                "proposedTargetPrefix": PRESENTATION_TARGET_PREFIX,
            },
            {
                "subtree": "shaders",
                "sourcePrefix": SHADERS_SOURCE_PREFIX,
                "proposedTargetPrefix": SHADERS_TARGET_PREFIX,
            },
        ],
        "summary": {
            "totalRelocatableSubmodules": len(submodules),
            "selfContainedSubmoduleCount": len(wave1_submodules),
            "adapterCoupledSubmoduleCount": len(wave2_submodules),
            "totalRelocatableFiles": len(analyzed_files),
            "presentationFileCount": len(pres_files),
            "shadersFileCount": len(shader_files),
            "selfContainedFileCount": self_contained_file_count,
            "adapterCoupledFileCount": adapter_coupled_file_count,
            "externalRelocationCallerCount": len(relocation_callers),
            "mappedExternalRelocationCallerCount": len(relocation_callers) - unmapped_caller_count,
            "unmappedRelocationCallerCount": unmapped_caller_count,
            "internalRelocationFileCount": len(internal_reloc_raw),
            "totalInventoryRelocationRows": len(relocation_rows_all),
            "wave1SubmoduleCount": len(wave1_submodules),
            "wave2SubmoduleCount": len(wave2_submodules),
            "wave3CallerCount": len(relocation_callers),
            "integrityFindingCount": len(findings),
        },
        "subtrees": subtrees_summary,
        "submodules": submodules,
        "files": analyzed_files,
        "relocationCallers": relocation_callers,
        "waves": {
            "wave1": {
                "title": "Wave 1: Leaf Self-Contained Submodules & Shaders",
                "description": (
                    "Move zero-coupling submodules directly to engine/presentation/runtime/<submodule>/ "
                    "and engine/rendering/shaders/2d/ with path/include updates only."
                ),
                "recommendedOrder": wave1_order,
                "submoduleCount": len(wave1_submodules),
                "fileCount": sum(s["fileCount"] for s in wave1_submodules),
                "wave1OnlyCallerPaths": sorted(
                    c["path"] for c in relocation_callers if not c["requiresWave2AdapterSplit"]
                ),
            },
            "wave2": {
                "title": "Wave 2: Coupled Submodules Requiring Adapter Decoupling",
                "description": (
                    "Decouple legacy engine/runtime_2d/ header includes, CMake include paths, "
                    "and direct Runtime2DApp/Runtime2DAppImpl/Renderer2D bindings behind neutral "
                    "adapters before moving to engine/presentation/runtime/<submodule>/."
                ),
                "recommendedOrder": wave2_order,
                "submoduleCount": len(wave2_submodules),
                "fileCount": sum(s["fileCount"] for s in wave2_submodules),
                "adapterCoupledFileCount": sum(
                    s["adapterCoupledFileCount"] for s in wave2_submodules
                ),
                "wave2DependentCallerPaths": sorted(
                    c["path"] for c in relocation_callers if c["requiresWave2AdapterSplit"]
                ),
            },
            "wave3": {
                "title": "Wave 3: External Caller Path & Build Wiring Updates",
                "description": (
                    "Update all external needs_subpath_relocation callers across CMakeLists.txt, "
                    "tools/shader_compiler/, tools/binding_generator/, tools/project_builder/, "
                    "and tests/presentation/ to reference relocated targets."
                ),
                "totalCallerCount": len(relocation_callers),
                "groups": wave3_groups,
            },
        },
        "integrityFindings": [f.to_dict() for f in findings],
    }

    canonical = json.dumps(
        report, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    report["planSha256"] = hashlib.sha256(canonical).hexdigest()
    return report


# ---------------------------------------------------------------------------
# Formatters (JSON, Markdown, Human Text)
# ---------------------------------------------------------------------------


def format_json(report: dict[str, Any]) -> str:
    return json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


def _md_escape(text: str) -> str:
    return text.replace("|", "\\|").replace("\n", " ")


def format_markdown(report: dict[str, Any]) -> str:
    s = report["summary"]
    w1 = report["waves"]["wave1"]
    w2 = report["waves"]["wave2"]
    w3 = report["waves"]["wave3"]

    lines: list[str] = [
        "# SPEC-010 LBAUDIT-02 Subpath Relocation Pre-Audit Blueprint",
        "",
        f"- **Schema**: `{report['schema']}`",
        f"- **Verdict**: `{report['verdict']}` (`auditPassed={report['auditPassed']}`)",
        f"- **Plan SHA-256**: `{report['planSha256']}`",
        f"- **Inventory Checklist SHA-256**: `{report['inventoryChecklistSha256']}`",
        f"- **Relocatable Subtrees**: `{PRESENTATION_SOURCE_PREFIX}` -> `{PRESENTATION_TARGET_PREFIX}` "
        f"({s['presentationFileCount']} files); `{SHADERS_SOURCE_PREFIX}` -> `{SHADERS_TARGET_PREFIX}` "
        f"({s['shadersFileCount']} files)",
        f"- **Submodules**: {s['totalRelocatableSubmodules']} total "
        f"({s['selfContainedSubmoduleCount']} `self_contained_relocatable`, "
        f"{s['adapterCoupledSubmoduleCount']} `requires_adapter_decoupling`)",
        f"- **Files**: {s['totalRelocatableFiles']} total "
        f"({s['selfContainedFileCount']} `self_contained_relocatable`, "
        f"{s['adapterCoupledFileCount']} `requires_adapter_decoupling`)",
        f"- **External Relocation Callers**: {s['mappedExternalRelocationCallerCount']}/"
        f"{s['externalRelocationCallerCount']} mapped exclusively to relocatable subtrees "
        f"(unmapped: {s['unmappedRelocationCallerCount']}; internal rows: {s['internalRelocationFileCount']})",
        f"- **Integrity Findings**: {s['integrityFindingCount']}",
        "",
        "## 1. Submodule Classification & Destination Matrix",
        "",
        "| Wave | Submodule | Source Directory | Proposed Target | Classification | Files (Self / Coupled) | Legacy Coupling Targets |",
        "| ---: | --- | --- | --- | --- | --- | --- |",
    ]

    for sub in report["submodules"]:
        targets_str = (
            ", ".join(f"`{t}`" for t in sub["coupledLegacyTargets"])
            if sub["coupledLegacyTargets"]
            else "-"
        )
        lines.append(
            f"| {sub['wave']} | `{sub['id']}` | `{sub['sourceDir']}` | `{sub['proposedTargetDir']}` | "
            f"`{sub['classification']}` | {sub['fileCount']} ({sub['selfContainedFileCount']}/{sub['adapterCoupledFileCount']}) | "
            f"{_md_escape(targets_str)} |"
        )

    lines.extend([
        "",
        "## 2. Wave 1 — Leaf Self-Contained Submodules & Shaders",
        "",
        w1["description"],
        "",
        f"- **Recommended Order ({w1['submoduleCount']} submodules, {w1['fileCount']} files)**: "
        + (", ".join(f"`{m}`" for m in w1["recommendedOrder"]) or "(none)"),
        f"- **Callers Unblocked Immediately After Wave 1**: {len(w1['wave1OnlyCallerPaths'])}",
        "",
        "## 3. Wave 2 — Adapter-Coupled Submodules & Exact Legacy Coupling Sites",
        "",
        w2["description"],
        "",
    ])

    coupled_subs = [s for s in report["submodules"] if s["wave"] == 2]
    if not coupled_subs:
        lines.append("_None._")
    else:
        for sub in coupled_subs:
            lines.extend([
                f"### `{sub['id']}` (`{sub['sourceDir']}` -> `{sub['proposedTargetDir']}`)",
                "",
                "| File | Line | Kind | Offending Target | Resolved Legacy Target |",
                "| --- | ---: | --- | --- | --- |",
            ])
            for cf in sub["coupledFiles"]:
                for c in cf["legacyCouplings"]:
                    lines.append(
                        f"| `{cf['sourcePath']}` | {c['line']} | `{c['kind']}` | "
                        f"`{_md_escape(c['target'])}` | `{_md_escape(c['resolvedTarget'])}` |"
                    )
            lines.append("")

    lines.extend([
        f"## 4. Wave 3 — External Caller Path Updates ({w3['totalCallerCount']} callers)",
        "",
        w3["description"],
        "",
        "| Caller Group | Callers | Wave-1-Only | Needs Wave 2 |",
        "| --- | ---: | ---: | ---: |",
    ])
    for grp in w3["groups"]:
        lines.append(
            f"| `{grp['group']}` | {grp['callerCount']} | "
            f"{grp['wave1OnlyCallerCount']} | {grp['wave2DependentCallerCount']} |"
        )

    lines.extend([
        "",
        "### Per-Caller Relocation Mapping",
        "",
        "| Caller | Group | Sub-Targets | Referenced Submodules | Needs Wave 2 | Also Refs Legacy Core |",
        "| --- | --- | --- | --- | --- | --- |",
    ])
    for crow in report["relocationCallers"]:
        st_str = ", ".join(f"`{t}`" for t in crow["subTargets"]) or "(none)"
        sm_str = ", ".join(f"`{m}`" for m in crow["referencedSubmodules"]) or "-"
        lc_str = (
            ", ".join(f"`{p}`" for p in crow["alsoReferencesLegacyCore"][:4])
            + (
                f" (+{len(crow['alsoReferencesLegacyCore']) - 4} more)"
                if len(crow["alsoReferencesLegacyCore"]) > 4
                else ""
            )
            if crow["alsoReferencesLegacyCore"]
            else "-"
        )
        lines.append(
            f"| `{crow['path']}` | `{crow['callerGroup']}` | {_md_escape(st_str)} | "
            f"{_md_escape(sm_str)} | {'yes' if crow['requiresWave2AdapterSplit'] else 'no'} | "
            f"{_md_escape(lc_str)} |"
        )

    lines.extend([
        "",
        f"## 5. Complete File Destination Plan ({len(report['files'])} files)",
        "",
        "| Source Path | Proposed Target Path | Classification | Legacy Couplings |",
        "| --- | --- | --- | ---: |",
    ])
    for frow in report["files"]:
        lines.append(
            f"| `{frow['sourcePath']}` | `{frow['proposedTargetPath']}` | "
            f"`{frow['classification']}` | {len(frow['legacyCouplings'])} |"
        )

    lines.extend([
        "",
        f"## 6. Integrity Findings ({len(report['integrityFindings'])})",
        "",
    ])
    if not report["integrityFindings"]:
        lines.append("- None. All relocation callers and subtrees passed integrity verification.")
    else:
        for fnd in report["integrityFindings"]:
            ev = f" (`{fnd['evidence']}`)" if fnd.get("evidence") else ""
            lines.append(
                f"- **[{fnd['severity'].upper()}/{fnd['rule']}]** `{fnd['file']}`: "
                f"{fnd['message']}{ev}"
            )

    lines.append("")
    return "\n".join(lines)


def format_text(report: dict[str, Any], *, verbose: bool = False) -> str:
    s = report["summary"]
    lines: list[str] = [
        f"SPEC-010 LBAUDIT-02 Subpath Relocation Pre-Audit: {report['verdict']}",
        f"  auditPassed={report['auditPassed']} | planSha256={report['planSha256'][:16]}",
        f"  submodules: {s['totalRelocatableSubmodules']} total "
        f"({s['selfContainedSubmoduleCount']} self_contained_relocatable, "
        f"{s['adapterCoupledSubmoduleCount']} requires_adapter_decoupling)",
        f"  files: {s['totalRelocatableFiles']} total "
        f"({s['presentationFileCount']} presentation + {s['shadersFileCount']} shaders; "
        f"{s['selfContainedFileCount']} self_contained_relocatable, "
        f"{s['adapterCoupledFileCount']} requires_adapter_decoupling)",
        f"  external relocation callers: {s['mappedExternalRelocationCallerCount']}/"
        f"{s['externalRelocationCallerCount']} mapped (unmapped={s['unmappedRelocationCallerCount']}, "
        f"internal_rows={s['internalRelocationFileCount']})",
        f"  integrity findings: {s['integrityFindingCount']}",
    ]

    if verbose:
        lines.append("Submodules:")
        for sub in report["submodules"]:
            lines.append(
                f"  - [Wave {sub['wave']}] {sub['id']}: {sub['classification']} "
                f"({sub['selfContainedFileCount']}/{sub['fileCount']} self-contained) "
                f"-> {sub['proposedTargetDir']}"
            )
            for cf in sub["coupledFiles"]:
                for c in cf["legacyCouplings"]:
                    lines.append(
                        f"      * {cf['sourcePath']}:L{c['line']} [{c['kind']}] "
                        f"{c['target']} -> {c['resolvedTarget']}"
                    )
        lines.append("Wave 3 Caller Groups:")
        for grp in report["waves"]["wave3"]["groups"]:
            lines.append(
                f"  - {grp['group']}: {grp['callerCount']} callers "
                f"(wave1Only={grp['wave1OnlyCallerCount']}, wave2Dep={grp['wave2DependentCallerCount']})"
            )

    for fnd in report["integrityFindings"]:
        ev = f" ({fnd['evidence']})" if fnd.get("evidence") else ""
        lines.append(
            f"  [{fnd['severity'].upper()}/{fnd['rule']}] {fnd['file']}: {fnd['message']}{ev}"
        )

    return "\n".join(lines) + "\n"


def _write_output_safe(out_path: Path, content: str) -> None:
    validated = _validate_out_path(out_path)
    validated.parent.mkdir(parents=True, exist_ok=True)
    # Re-check parent and target right before write to prevent symlink/reparse races.
    _reject_symlink_ancestors_and_self(validated, "--out")
    if validated.exists() and not validated.is_file():
        raise InvalidPathError(f"--out target exists and is not a regular file: {validated}")
    validated.write_text(content, encoding="utf-8", newline="\n")


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Read-only SPEC-010 LBAUDIT-02 subpath relocation pre-audit tool for "
            "engine/runtime_2d/presentation/ and engine/runtime_2d/shaders/."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory to scan (default: auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--inventory-json",
        type=Path,
        default=None,
        help="Optional pre-computed inventory_legacy_callers.py JSON file (verified via SHA-256).",
    )
    fmt = parser.add_mutually_exclusive_group()
    fmt.add_argument(
        "--json",
        action="store_true",
        dest="as_json",
        help="Emit canonical deterministic JSON blueprint.",
    )
    fmt.add_argument(
        "--markdown",
        action="store_true",
        dest="as_markdown",
        help="Emit deterministic Markdown relocation blueprint.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Optional output file path (refuses symlink/reparse targets or ancestors).",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Include per-submodule, coupling-site, and Wave 3 details in human text output.",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    parser = build_arg_parser()
    args = parser.parse_args(argv)

    try:
        if args.out is not None:
            _validate_out_path(args.out)

        inv_data: dict[str, Any] | None = None
        if args.inventory_json is not None:
            inv_data = load_inventory_json(args.inventory_json)

        report = analyze_subpath_relocation(args.repo_root, inventory_data=inv_data)

        if args.as_json:
            rendered = format_json(report)
        elif args.as_markdown:
            rendered = format_markdown(report)
        else:
            rendered = format_text(report, verbose=args.verbose)

        if args.out is not None:
            _write_output_safe(args.out, rendered)
    except (InvalidPathError, inventory_mod.InventoryError, OSError) as exc:
        print(f"check_subpath_relocation: error: {exc}", file=sys.stderr)
        return 2

    sys.stdout.write(rendered)
    return 0 if report["auditPassed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
