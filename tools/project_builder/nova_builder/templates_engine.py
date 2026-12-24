"""Versioned template renderer with whitelist overlay preservation."""
from __future__ import annotations

import json
from pathlib import Path
import re
from typing import Any

from .path_safety import (
    PathTraversalError,
    assert_no_case_collisions,
    safe_join,
    validate_identifier,
)
from .profiles import ResolveError

OVERLAY_BLOCK_RE = re.compile(
    r"(?P<begin>NOVA_OVERLAY_BEGIN:(?P<slot>[A-Za-z0-9_]+)(?:[^\n]*)\n)"
    r"(?P<body>.*?)"
    r"(?P<end>[^\n]*NOVA_OVERLAY_END:(?P=slot))",
    re.S,
)
OVERLAY_MARKER_RE = re.compile(r"NOVA_OVERLAY_(?:BEGIN|END):")
PLACEHOLDER_RE = re.compile(r"\{\{([A-Za-z_][A-Za-z0-9_]*)\}\}")
_SLOT_NAME_RE = re.compile(r"^[A-Za-z0-9_]+$")


def _unique_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"Duplicate JSON key: {k!r}")
        out[k] = v
    return out


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Non-finite JSON constant rejected: {token}")


def _validate_variables(variables: Any, *, target: str) -> dict[str, str]:
    if not isinstance(variables, dict):
        raise ResolveError(
            "invalid_template_variables",
            "Template variables must be a mapping of string keys to string values",
            {"target": target},
        )
    validated: dict[str, str] = {}
    for key, val in variables.items():
        if not isinstance(key, str) or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", key):
            raise ResolveError(
                "invalid_template_variable_name",
                f"Invalid template variable name: {key!r}",
                {"target": target, "variable": str(key)},
            )
        if not isinstance(val, str):
            raise ResolveError(
                "invalid_template_variable_value",
                f"Template variable {key!r} must be a string",
                {"target": target, "variable": key},
            )
        if "\x00" in val:
            raise ResolveError(
                "template_injection_rejected",
                f"NUL byte rejected in template variable {key!r}",
                {"target": target, "variable": key},
            )
        if OVERLAY_MARKER_RE.search(val):
            raise ResolveError(
                "template_injection_rejected",
                f"Overlay marker injection rejected in template variable {key!r}",
                {"target": target, "variable": key},
            )
        validated[key] = val
    return validated


def render_template_string(
    template_text: str,
    variables: dict[str, str],
    *,
    target: str = "",
    src_rel: str = "<string>",
) -> str:
    """Render a template string in a single pass, failing closed on unknown placeholders or injection."""
    clean_vars = _validate_variables(variables, target=target)

    def _subst(match: re.Match[str]) -> str:
        name = match.group(1)
        if name not in clean_vars:
            raise ResolveError(
                "unknown_template_placeholder",
                f"Unknown template placeholder '{{{{{name}}}}}' in {src_rel}",
                {"target": target, "src": src_rel, "placeholder": name},
            )
        return clean_vars[name]

    return PLACEHOLDER_RE.sub(_subst, template_text)


def extract_overlays(text: str) -> dict[str, str]:
    """Extract user overlay bodies keyed by slot name from an existing rendered file."""
    overlays: dict[str, str] = {}
    for match in OVERLAY_BLOCK_RE.finditer(text):
        slot = match.group("slot")
        body = match.group("body")
        if "\x00" in body or OVERLAY_MARKER_RE.search(body):
            raise ResolveError(
                "template_injection_rejected",
                f"Nested overlay marker or NUL byte rejected in overlay slot {slot!r}",
                {"slot": slot},
            )
        overlays[slot] = body
    return overlays


def apply_overlays(rendered: str, overlays: dict[str, str], allowed_slots: set[str]) -> tuple[str, list[str]]:
    """Substitute whitelisted overlay slots without clobbering manual host edits."""
    preserved: list[str] = []

    def _replace(match: re.Match[str]) -> str:
        slot = match.group("slot")
        if slot in allowed_slots and slot in overlays:
            body = overlays[slot]
            if not isinstance(body, str) or "\x00" in body or OVERLAY_MARKER_RE.search(body):
                raise ResolveError(
                    "template_injection_rejected",
                    f"Nested overlay marker or NUL byte rejected in overlay slot {slot!r}",
                    {"slot": slot},
                )
            preserved.append(slot)
            return match.group("begin") + body + match.group("end")
        return match.group(0)

    return OVERLAY_BLOCK_RE.sub(_replace, rendered), preserved


def render_template_dir(
    *,
    templates_root: Path,
    target: str,
    staging_dir: Path,
    variables: dict[str, str],
    overlay_dir: Path | None = None,
) -> dict[str, Any]:
    """Render templates/<target>/ into staging_dir, preserving overlay slots from overlay_dir."""
    clean_vars = _validate_variables(variables, target=target)
    try:
        safe_target = validate_identifier(target, label="template target")
        tpl_dir = safe_join(templates_root, safe_target, label="template directory")
        meta_path = safe_join(tpl_dir, "template.json", label="template metadata")
    except PathTraversalError as exc:
        raise ResolveError("path_traversal_rejected", str(exc), {"target": target}) from exc
    if not meta_path.is_file():
        raise ResolveError("missing_template", f"Missing template metadata: {meta_path}", {"target": target})
    try:
        meta = json.loads(
            meta_path.read_text(encoding="utf-8"),
            object_pairs_hook=_unique_json_pairs,
            parse_constant=_reject_json_constant,
        )
    except (OSError, ValueError) as exc:
        raise ResolveError(
            "malformed_template_metadata",
            f"Invalid template metadata {meta_path}: {exc}",
            {"target": target},
        ) from exc
    if not isinstance(meta, dict) or meta.get("target") != target:
        raise ResolveError(
            "template_target_mismatch", f"Template metadata does not declare target {target}",
            {"target": target, "actual": meta.get("target") if isinstance(meta, dict) else None},
        )

    raw_slots = meta.get("overlaySlots", [])
    if not isinstance(raw_slots, list) or any(
        not isinstance(s, str) or not _SLOT_NAME_RE.fullmatch(s) for s in raw_slots
    ):
        raise ResolveError(
            "malformed_template_metadata",
            "Template metadata 'overlaySlots' must be a list of alphanumeric/underscore slot names",
            {"target": target},
        )
    allowed_slots = set(raw_slots)

    raw_files = meta.get("files", [])
    if not isinstance(raw_files, list):
        raise ResolveError(
            "malformed_template_metadata",
            "Template metadata 'files' must be a list",
            {"target": target},
        )

    planned: list[tuple[str, str, Path, Path]] = []
    seen_dst: set[str] = set()
    dst_rels: list[str] = []
    for entry in raw_files:
        if not isinstance(entry, dict):
            raise ResolveError(
                "malformed_template_metadata",
                "Template metadata 'files' entries must be JSON objects",
                {"target": target},
            )
        src_rel = entry.get("src", "")
        dst_rel = entry.get("dst", "")
        try:
            src = safe_join(tpl_dir, src_rel, label="template src")
            dst = safe_join(staging_dir, dst_rel, label="template dst")
        except PathTraversalError as exc:
            raise ResolveError(
                "path_traversal_rejected",
                str(exc),
                {"target": target, "src": src_rel, "dst": dst_rel},
            ) from exc
        norm_dst = dst_rel.replace("\\", "/").strip("/")
        if norm_dst in seen_dst:
            raise ResolveError(
                "duplicate_template_destination",
                f"Duplicate template destination path: {dst_rel!r}",
                {"target": target, "dst": dst_rel},
            )
        seen_dst.add(norm_dst)
        dst_rels.append(norm_dst)
        planned.append((src_rel, dst_rel, src, dst))

    try:
        assert_no_case_collisions(dst_rels, label="template dst")
    except PathTraversalError as exc:
        raise ResolveError("path_collision_rejected", str(exc), {"target": target}) from exc

    rendered_files: list[str] = []
    preserved_slots: list[dict[str, str]] = []
    rendered_outputs: list[tuple[str, Path, str]] = []

    for src_rel, dst_rel, src, dst in planned:
        if not src.is_file():
            raise ResolveError("missing_template_file", f"Missing template source: {src}", {"target": target})
        content = render_template_string(
            src.read_text(encoding="utf-8"),
            clean_vars,
            target=target,
            src_rel=src_rel,
        )
        # Preserve whitelisted overlay blocks if overlay_dir already has customized files.
        if overlay_dir is not None:
            try:
                existing = safe_join(overlay_dir, dst_rel, label="overlay dst")
            except PathTraversalError as exc:
                raise ResolveError(
                    "path_traversal_rejected",
                    str(exc),
                    {"target": target, "dst": dst_rel},
                ) from exc
            if existing.is_file():
                user_overlays = extract_overlays(existing.read_text(encoding="utf-8"))
                content, applied = apply_overlays(content, user_overlays, allowed_slots)
                for slot in applied:
                    preserved_slots.append({"file": dst_rel, "slot": slot})
        rendered_outputs.append((dst_rel, dst, content))

    for dst_rel, dst, content in rendered_outputs:
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
        rendered_files.append(dst_rel)

    return {
        "templateVersion": meta.get("templateVersion", "1.0.0"),
        "target": target,
        "renderedFiles": rendered_files,
        "preservedOverlays": preserved_slots,
        "requiredToolchain": list(meta.get("requiredToolchain", [])),
    }
