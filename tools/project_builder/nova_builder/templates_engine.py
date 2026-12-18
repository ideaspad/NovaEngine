"""Versioned template renderer with whitelist overlay preservation."""
from __future__ import annotations

import json
from pathlib import Path
import re
from typing import Any

from .path_safety import PathTraversalError, safe_join, validate_identifier
from .profiles import ResolveError

OVERLAY_BLOCK_RE = re.compile(
    r"(?P<begin>NOVA_OVERLAY_BEGIN:(?P<slot>[A-Za-z0-9_]+)(?:[^\n]*)\n)"
    r"(?P<body>.*?)"
    r"(?P<end>[^\n]*NOVA_OVERLAY_END:(?P=slot))",
    re.S,
)


def extract_overlays(text: str) -> dict[str, str]:
    """Extract user overlay bodies keyed by slot name from an existing rendered file."""
    overlays: dict[str, str] = {}
    for match in OVERLAY_BLOCK_RE.finditer(text):
        overlays[match.group("slot")] = match.group("body")
    return overlays


def apply_overlays(rendered: str, overlays: dict[str, str], allowed_slots: set[str]) -> tuple[str, list[str]]:
    """Substitute whitelisted overlay slots without clobbering manual host edits."""
    preserved: list[str] = []

    def _replace(match: re.Match[str]) -> str:
        slot = match.group("slot")
        if slot in allowed_slots and slot in overlays:
            preserved.append(slot)
            return match.group("begin") + overlays[slot] + match.group("end")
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
    try:
        safe_target = validate_identifier(target, label="template target")
        tpl_dir = safe_join(templates_root, safe_target, label="template directory")
    except PathTraversalError as exc:
        raise ResolveError("path_traversal_rejected", str(exc), {"target": target}) from exc
    meta_path = tpl_dir / "template.json"
    if not meta_path.is_file():
        raise ResolveError("missing_template", f"Missing template metadata: {meta_path}", {"target": target})
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    if not isinstance(meta, dict) or meta.get("target") != target:
        raise ResolveError(
            "template_target_mismatch", f"Template metadata does not declare target {target}",
            {"target": target, "actual": meta.get("target") if isinstance(meta, dict) else None},
        )
    allowed_slots = set(meta.get("overlaySlots", []))
    rendered_files: list[str] = []
    preserved_slots: list[dict[str, str]] = []

    for entry in meta.get("files", []):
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
        if not src.is_file():
            raise ResolveError("missing_template_file", f"Missing template source: {src}", {"target": target})
        content = src.read_text(encoding="utf-8")
        content = re.sub(
            r"\{\{([A-Za-z0-9_]+)\}\}",
            lambda m: variables[m.group(1)] if m.group(1) in variables else m.group(0),
            content,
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
