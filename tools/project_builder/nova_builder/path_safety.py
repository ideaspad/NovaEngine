"""Normalized path containment and identifier validation helpers for project_builder."""
from __future__ import annotations

from collections.abc import Iterable
import os
from pathlib import Path, PureWindowsPath
import re
import stat

_IDENTIFIER_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_WIN_RESERVED_NAMES = frozenset({
    "con", "prn", "aux", "nul",
    "conin$", "conout$", "clock$",
    *(f"com{i}" for i in range(0, 10)),
    *(f"lpt{i}" for i in range(0, 10)),
    "com¹", "com²", "com³",
    "lpt¹", "lpt²", "lpt³",
})


class PathTraversalError(ValueError):
    """Raised when a relative path or identifier attempts to escape its target root."""


def _has_control_chars(text: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text)


def is_windows_reserved_name(segment: str) -> bool:
    """Return True if a path segment resolves to a Windows reserved device name."""
    cleaned = segment.rstrip(" .")
    if not cleaned:
        return False
    stem = cleaned.split(".", 1)[0].rstrip(" ").lower()
    return stem in _WIN_RESERVED_NAMES


def is_symlink_or_junction(path: Path) -> bool:
    """Return True if path is a symlink or a Windows NTFS junction/reparse point."""
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    isjunction_fn = getattr(os.path, "isjunction", None)
    if callable(isjunction_fn):
        try:
            if isjunction_fn(path):
                return True
        except OSError:
            return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if reparse_flag:
        try:
            st = os.lstat(path)
            if getattr(st, "st_file_attributes", 0) & reparse_flag:
                return True
        except FileNotFoundError:
            return False
        except OSError:
            return True
    return False


def validate_identifier(name: str, *, label: str = "identifier") -> str:
    """Validate a single path-safe identifier (e.g. projectName, subpackage name, target, ABI)."""
    if not isinstance(name, str) or not name:
        raise PathTraversalError(f"Empty or invalid {label}")
    if _has_control_chars(name):
        raise PathTraversalError(f"Control character rejected in {label}: {name!r}")
    if "/" in name or "\\" in name or ".." in name or ":" in name:
        raise PathTraversalError(f"Path separator or traversal token rejected in {label}: {name!r}")
    if name.endswith((".", " ")):
        raise PathTraversalError(f"Trailing dot or space rejected in {label}: {name!r}")
    if not _IDENTIFIER_RE.fullmatch(name):
        raise PathTraversalError(
            f"Invalid {label} {name!r}: must match {_IDENTIFIER_RE.pattern}"
        )
    if is_windows_reserved_name(name):
        raise PathTraversalError(f"Reserved device name rejected in {label}: {name!r}")
    return name


def safe_join(root: Path, rel: str, *, label: str = "path") -> Path:
    """Join a relative path under root and verify the normalized/resolved path stays strictly inside root."""
    if not isinstance(rel, str) or not rel.strip():
        raise PathTraversalError(f"Empty or invalid {label}")
    if _has_control_chars(rel):
        raise PathTraversalError(f"Control character rejected in {label}: {rel!r}")
    if rel.startswith(("/", "\\")) or rel.startswith(("//", "\\\\")):
        raise PathTraversalError(f"Absolute or UNC path rejected in {label}: {rel!r}")
    if PureWindowsPath(rel).drive or Path(rel).is_absolute():
        raise PathTraversalError(f"Absolute or drive-qualified path rejected in {label}: {rel!r}")

    raw_parts = re.split(r"[\\/]+", rel)
    cleaned_parts: list[str] = []
    for part in raw_parts:
        if not part or part == ".":
            continue
        if part == ".." or part.strip() == ".." or ":" in part:
            raise PathTraversalError(f"Path traversal rejected in {label}: {rel!r}")
        if part.endswith((" ", ".")):
            raise PathTraversalError(f"Trailing dot or space rejected in {label}: {rel!r}")
        if is_windows_reserved_name(part):
            raise PathTraversalError(f"Reserved device name rejected in {label}: {rel!r}")
        cleaned_parts.append(part)

    if not cleaned_parts:
        raise PathTraversalError(f"Path resolves to root directory in {label}: {rel!r}")

    root_resolved = root.resolve()
    # Reject symlinks and Windows junctions at every component beneath root_resolved,
    # even when the symlink/junction target happens to stay inside root_resolved.
    cur = root_resolved
    for part in cleaned_parts:
        cur = cur / part
        if is_symlink_or_junction(cur):
            raise PathTraversalError(f"Symlink or junction rejected in {label}: {rel!r}")

    candidate = cur.resolve()
    norm_root = Path(os.path.normcase(str(root_resolved)))
    norm_candidate = Path(os.path.normcase(str(candidate)))
    if (
        candidate == root_resolved
        or not candidate.is_relative_to(root_resolved)
        or norm_candidate == norm_root
        or not norm_candidate.is_relative_to(norm_root)
    ):
        raise PathTraversalError(f"Path escapes target root in {label}: {rel!r}")
    return candidate


def detect_case_collisions(paths: Iterable[str]) -> list[tuple[str, str]]:
    """Detect case-insensitive path and file/directory prefix collisions (e.g. Windows NTFS/FAT)."""
    seen_exact: dict[str, str] = {}
    dir_owners: dict[str, str] = {}
    collisions: list[tuple[str, str]] = []
    seen_pairs: set[tuple[str, str]] = set()

    normalized: list[str] = []
    for raw in paths:
        norm = raw.replace("\\", "/").strip("/")
        if not norm:
            continue
        normalized.append(norm)

    for norm in normalized:
        folded = norm.casefold()
        existing = seen_exact.get(folded)
        if existing is not None and existing != norm:
            pair = (existing, norm) if existing <= norm else (norm, existing)
            if pair not in seen_pairs:
                seen_pairs.add(pair)
                collisions.append(pair)
        elif existing is None:
            seen_exact[folded] = norm

        parts = norm.split("/")
        for depth in range(1, len(parts)):
            prefix_folded = "/".join(parts[:depth]).casefold()
            dir_owners.setdefault(prefix_folded, norm)

    for norm in normalized:
        folded = norm.casefold()
        child_owner = dir_owners.get(folded)
        if child_owner is not None and child_owner != norm:
            pair = (norm, child_owner) if norm <= child_owner else (child_owner, norm)
            if pair not in seen_pairs:
                seen_pairs.add(pair)
                collisions.append(pair)

    return sorted(collisions)


def assert_no_case_collisions(paths: Iterable[str], *, label: str = "path") -> None:
    """Raise PathTraversalError if any paths collide case-insensitively on Windows."""
    collisions = detect_case_collisions(paths)
    if collisions:
        first_a, first_b = collisions[0]
        raise PathTraversalError(
            f"Case-insensitive collision rejected in {label}: {first_a!r} vs {first_b!r}"
        )
