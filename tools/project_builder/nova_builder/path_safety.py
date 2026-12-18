"""Normalized path containment and identifier validation helpers for project_builder."""
from __future__ import annotations

from pathlib import Path, PureWindowsPath
import re

_IDENTIFIER_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_WIN_RESERVED_NAMES = frozenset({
    "con", "prn", "aux", "nul",
    *(f"com{i}" for i in range(1, 10)),
    *(f"lpt{i}" for i in range(1, 10)),
})


class PathTraversalError(ValueError):
    """Raised when a relative path or identifier attempts to escape its target root."""


def validate_identifier(name: str, *, label: str = "identifier") -> str:
    """Validate a single path-safe identifier (e.g. projectName, subpackage name, target, ABI)."""
    if not isinstance(name, str) or not name:
        raise PathTraversalError(f"Empty or invalid {label}")
    if "\x00" in name or "\r" in name or "\n" in name:
        raise PathTraversalError(f"Control character rejected in {label}: {name!r}")
    if "/" in name or "\\" in name or ".." in name or ":" in name:
        raise PathTraversalError(f"Path separator or traversal token rejected in {label}: {name!r}")
    if not _IDENTIFIER_RE.match(name):
        raise PathTraversalError(
            f"Invalid {label} {name!r}: must match {_IDENTIFIER_RE.pattern}"
        )
    stem = name.split(".", 1)[0].lower()
    if stem in _WIN_RESERVED_NAMES:
        raise PathTraversalError(f"Reserved device name rejected in {label}: {name!r}")
    return name


def safe_join(root: Path, rel: str, *, label: str = "path") -> Path:
    """Join a relative path under root and verify the normalized/resolved path stays strictly inside root."""
    if not isinstance(rel, str) or not rel.strip():
        raise PathTraversalError(f"Empty or invalid {label}")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in rel):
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
        if part == ".." or ":" in part:
            raise PathTraversalError(f"Path traversal rejected in {label}: {rel!r}")
        stem = part.split(".", 1)[0].lower()
        if stem in _WIN_RESERVED_NAMES:
            raise PathTraversalError(f"Reserved device name rejected in {label}: {rel!r}")
        cleaned_parts.append(part)

    if not cleaned_parts:
        raise PathTraversalError(f"Path resolves to root directory in {label}: {rel!r}")

    root_resolved = root.resolve()
    candidate = root_resolved.joinpath(*cleaned_parts).resolve()
    if candidate == root_resolved or not candidate.is_relative_to(root_resolved):
        raise PathTraversalError(f"Path escapes target root in {label}: {rel!r}")
    return candidate
