"""C25 Developer Experience: External NovaEngine 2D project scaffolding (`nova_build.py init`).

Strictly enforces ADR-0022: generated game projects MUST reside outside the
NovaEngine core repository.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile
from typing import Any
import zlib

from .path_safety import (
    PathTraversalError,
    assert_no_case_collisions,
    is_symlink_or_junction,
    is_windows_reserved_name,
    safe_join,
    validate_identifier,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
TEMPLATES = ("minimal", "starter-2d")
# Matches compiled Runtime2D & native build constraints ([A-Za-z0-9_-]{1,47})
# and path_safety.validate_identifier (leading alphanumeric, no Windows reserved names).
GAME_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,46}$")


class ScaffoldError(Exception):
    """Raised when `nova_build.py init` rejects unsafe inputs or target directories."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def validate_game_id(game_id: Any) -> str:
    """Validate a safe cross-platform Runtime2D gameId ([A-Za-z0-9][A-Za-z0-9_-]{0,46})."""
    if not isinstance(game_id, str) or not game_id:
        raise ScaffoldError(
            "invalid_game_id",
            "gameId must be a non-empty string matching ^[A-Za-z0-9][A-Za-z0-9_-]{0,46}$",
            {"gameId": game_id},
        )
    if not GAME_ID_RE.fullmatch(game_id):
        raise ScaffoldError(
            "invalid_game_id",
            f"Invalid gameId {game_id!r}: must start with an ASCII letter or digit and contain only "
            "ASCII letters, digits, '_' or '-' (1..47 chars; dots, spaces, and path separators are forbidden)",
            {"gameId": game_id, "pattern": GAME_ID_RE.pattern},
        )
    try:
        validate_identifier(game_id, label="gameId")
    except PathTraversalError as exc:
        raise ScaffoldError("invalid_game_id", str(exc), {"gameId": game_id}) from exc
    return game_id


def derive_project_name(game_id: str) -> str:
    """Derive a clean PascalCase projectName from a validated gameId."""
    parts = [seg for seg in re.split(r"[_-]+", game_id) if seg]
    candidate = "".join(p[:1].upper() + p[1:] for p in parts)
    if not candidate or not candidate[0].isalnum():
        candidate = "NovaGame"
    candidate = candidate[:63]
    try:
        return validate_identifier(candidate, label="projectName")
    except PathTraversalError:
        return validate_identifier(f"Nova{candidate}"[:63], label="projectName")


def _validate_out_dir_path(out_dir: Path) -> None:
    raw_str = str(out_dir)
    if not raw_str or not raw_str.strip():
        raise ScaffoldError("invalid_target_dir", "Target directory path must not be empty")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in raw_str):
        raise ScaffoldError(
            "invalid_target_dir",
            f"Control character rejected in target directory path: {raw_str!r}",
            {"outDir": raw_str},
        )
    leaf = out_dir.name
    if leaf and (leaf.endswith((" ", ".")) or is_windows_reserved_name(leaf)):
        raise ScaffoldError(
            "invalid_target_dir",
            f"Unsafe or reserved target directory name rejected: {leaf!r}",
            {"outDir": raw_str},
        )


def _assert_outside_engine_repo(out_dir: Path, repo_root: Path) -> None:
    """Enforce ADR-0022: generated game projects must stay strictly outside the engine repo."""
    _validate_out_dir_path(out_dir)
    if is_symlink_or_junction(out_dir):
        raise ScaffoldError(
            "target_symlink_rejected",
            f"Target directory '{out_dir}' must not be a symlink or junction",
            {"outDir": str(out_dir)},
        )
    # Check ancestor symlinks/junctions too via realpath + normcase (handles Windows case-insensitivity).
    norm_out = Path(os.path.normcase(os.path.realpath(out_dir)))
    norm_repo = Path(os.path.normcase(os.path.realpath(repo_root)))
    if norm_out == norm_repo or norm_out.is_relative_to(norm_repo):
        raise ScaffoldError(
            "inside_engine_repo",
            f"Refusing to scaffold game project inside NovaEngine repository '{repo_root}' (ADR-0022). "
            "Choose an external output directory outside the engine repo.",
            {"outDir": str(out_dir), "repoRoot": str(repo_root), "adr": "ADR-0022"},
        )


def _check_target_dir(out_dir: Path, *, force: bool) -> None:
    _validate_out_dir_path(out_dir)
    if is_symlink_or_junction(out_dir):
        raise ScaffoldError(
            "target_symlink_rejected",
            f"Target directory '{out_dir}' must not be a symlink or junction",
            {"outDir": str(out_dir)},
        )
    if out_dir.exists() and not out_dir.is_dir():
        raise ScaffoldError(
            "target_not_directory",
            f"Target path '{out_dir}' exists and is not a directory",
            {"outDir": str(out_dir)},
        )
    if out_dir.is_dir() and any(out_dir.iterdir()) and not force:
        raise ScaffoldError(
            "non_empty_target_dir",
            f"Target directory '{out_dir}' is not empty. Pass --force to overwrite or choose an empty directory.",
            {"outDir": str(out_dir)},
        )


def _write_staged_files(
    staging_dir: Path,
    text_files: dict[str, str],
    binary_files: dict[str, bytes],
) -> list[str]:
    assert_no_case_collisions(list(text_files.keys()) + list(binary_files.keys()), label="scaffold output file")
    created: list[str] = []
    for rel, content in sorted(text_files.items()):
        dst = safe_join(staging_dir, rel, label="scaffold output file")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
        created.append(rel)
    for rel, payload in sorted(binary_files.items()):
        dst = safe_join(staging_dir, rel, label="scaffold binary file")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(payload)
        created.append(rel)
    return sorted(created)


def _commit_staged_dir(
    raw_out: Path,
    text_files: dict[str, str],
    binary_files: dict[str, bytes],
    *,
    force: bool,
) -> tuple[Path, list[str]]:
    """Stage scaffold files in a sibling temp directory and commit atomically with rollback."""
    abs_out = Path(os.path.abspath(raw_out))
    existed_before = abs_out.exists()
    was_empty_dir = existed_before and abs_out.is_dir() and not any(abs_out.iterdir())

    # Track any newly created parent directories so rollback can prune them if empty.
    created_parents: list[Path] = []
    parent = abs_out.parent
    if not parent.exists():
        missing_chain: list[Path] = []
        cur = parent
        while not cur.exists() and cur != cur.parent:
            missing_chain.append(cur)
            cur = cur.parent
        parent.mkdir(parents=True, exist_ok=True)
        created_parents = list(missing_chain)

    staging_dir = Path(tempfile.mkdtemp(prefix=f".{abs_out.name}.staging-", dir=str(parent)))
    backup_dir: Path | None = None
    try:
        created = _write_staged_files(staging_dir, text_files, binary_files)

        if not existed_before:
            staging_dir.rename(abs_out)
        elif was_empty_dir:
            backup_dir = Path(tempfile.mkdtemp(prefix=f".{abs_out.name}.backup-", dir=str(parent)))
            backup_dir.rmdir()
            abs_out.rename(backup_dir)
            try:
                staging_dir.rename(abs_out)
            except BaseException:
                if backup_dir.exists() and not abs_out.exists():
                    backup_dir.rename(abs_out)
                raise
            shutil.rmtree(backup_dir, ignore_errors=True)
            backup_dir = None
        else:
            if not force:
                raise ScaffoldError(
                    "non_empty_target_dir",
                    f"Target directory '{abs_out}' is not empty. Pass --force to overwrite or choose an empty directory.",
                    {"outDir": str(abs_out)},
                )
            resolved_out = abs_out.resolve()
            # Pre-validate every target destination (rejecting existing symlinks/junctions).
            target_pairs: list[tuple[str, Path, Path]] = []
            for rel in created:
                src = safe_join(staging_dir, rel, label="staged scaffold file")
                dst = safe_join(resolved_out, rel, label="scaffold target file")
                target_pairs.append((rel, src, dst))

            backup_dir = Path(tempfile.mkdtemp(prefix=f".{abs_out.name}.backup-", dir=str(parent)))
            backed_up: list[tuple[Path, Path]] = []
            newly_placed: list[Path] = []
            created_subdirs: list[Path] = []
            try:
                for rel, src, dst in target_pairs:
                    # Record missing intermediate subdirectories before creating them.
                    sub_chain: list[Path] = []
                    cur_sub = dst.parent
                    while cur_sub != resolved_out and not cur_sub.exists():
                        sub_chain.append(cur_sub)
                        cur_sub = cur_sub.parent
                    if sub_chain:
                        dst.parent.mkdir(parents=True, exist_ok=True)
                        created_subdirs.extend(sub_chain)
                    if dst.exists():
                        if dst.is_dir():
                            raise ScaffoldError(
                                "target_conflict_directory",
                                f"Refusing to overwrite directory '{dst}' with file '{rel}'",
                                {"path": rel},
                            )
                        bak = safe_join(backup_dir, rel, label="scaffold backup file")
                        bak.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(dst, bak)
                        backed_up.append((dst, bak))
                    else:
                        newly_placed.append(dst)
                    os.replace(src, dst)
            except BaseException:
                # Roll back newly placed files, restore overwritten files, and prune empty new dirs.
                for dst in reversed(newly_placed):
                    try:
                        if dst.exists():
                            dst.unlink()
                    except OSError:
                        pass
                for dst, bak in reversed(backed_up):
                    try:
                        if bak.exists():
                            os.replace(bak, dst)
                    except OSError:
                        pass
                for sub in created_subdirs:
                    try:
                        if sub.is_dir() and not any(sub.iterdir()):
                            sub.rmdir()
                    except OSError:
                        pass
                raise
            finally:
                if backup_dir is not None and backup_dir.exists():
                    shutil.rmtree(backup_dir, ignore_errors=True)
                    backup_dir = None

        return abs_out.resolve(), created
    except BaseException:
        if staging_dir.exists():
            shutil.rmtree(staging_dir, ignore_errors=True)
        if backup_dir is not None and backup_dir.exists():
            shutil.rmtree(backup_dir, ignore_errors=True)
        if not existed_before and abs_out.exists():
            shutil.rmtree(abs_out, ignore_errors=True)
        for p in created_parents:
            try:
                if p.is_dir() and not any(p.iterdir()):
                    p.rmdir()
            except OSError:
                pass
        raise


def _make_starter_sprite_png(width: int = 16, height: int = 16) -> bytes:
    """Generate a deterministic, valid 16x16 RGBA sprite PNG (pure Python zlib/struct)."""
    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    rows: list[bytes] = []
    for y in range(height):
        row = bytearray([0])  # PNG filter type 0 (None)
        for x in range(width):
            border = x in (0, width - 1) or y in (0, height - 1)
            core = 4 <= x <= width - 5 and 4 <= y <= height - 5
            if border:
                row.extend((15, 23, 42, 255))       # Slate outline
            elif core:
                row.extend((253, 224, 71, 255))     # Warm accent core
            else:
                row.extend((56, 189, 248, 255))     # Cyan body
        rows.append(bytes(row))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _chunk(b"IHDR", ihdr)
        + _chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
        + _chunk(b"IEND", b"")
    )


def _render_minimal_das(project_name: str) -> str:
    return f"""options gen2
require nova_runtime2d

// {project_name} - Minimal NovaEngine Runtime2D game rules.
// Compatible with both Web Interpreter and Nano AOT delivery profiles.

[export]
def on_reset(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    write_field_i64(world, typeGuid, 1ul, 0l)    // score
    write_field_bool(world, typeGuid, 2ul, true) // active

    queue_spawn_entity(world, 1ul, 1ul, 0ul, 0ul, 1u, 1u, 320.0f, 192.0f, 0.0f, 1.0f, 1.0f, 28.0f, 28.0f, 100)
    stage_sprite_visual_by_uuid(world, 1ul, 1ul, 0ul, 0u, 0xFF38BDF8u,
                                SCRIPT_SHAPE_SDF_RECT, SCRIPT_BLEND_ALPHA, SCRIPT_SAMPLER_LINEAR,
                                4.0f, 0u, 1.0f, 0, true)
    stage_camera_request(world, 320.0f, 192.0f, 1.0f, 0.0f, true, true, true, true)
    stage_ui_bind_text(world, "hud", "title_text", "{project_name}")
    stage_ui_bind_i32(world, "hud", "score_text", 0)
    stage_ui_bind_text(world, "hud", "status_text", "READY")
}}

[export]
def on_step(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    var score = read_field_i64(world, typeGuid, 1ul, 0l)
    let evCount = ui_action_event_count(world)
    for (i in range(int(evCount))) {{
        let name = ui_action_event_name(world, uint(i))
        if (name == "ui_action") {{
            score += 10l
            stage_vfx_event(world, 0ul, 1ul, 1ul, 320.0f, 192.0f, 0.0f, -1.0f, 6u, 0xFFFDE047u, 1.0f)
        }} elif (name == "ui_locale") {{
            let cur = active_locale_tag(world)
            stage_locale_switch(world, cur == "en" ? "zh-CN" : "en")
        }} elif (name == "ui_restart") {{
            request_restart(world)
        }}
    }}
    write_field_i64(world, typeGuid, 1ul, score)
    stage_ui_bind_i32(world, "hud", "score_text", int(score))
}}
"""


def _render_starter_2d_das(project_name: str) -> str:
    return f"""options gen2
require nova_runtime2d

// {project_name} - Starter 2D game rules (movement, companion badge, score, wave, themes, VFX, i18n).
// Runs identically under Web Interpreter and Nano AOT static delivery profiles.
// @nova.policy strict_backward
// @nova.field id=1 name=score aliases=points
// @nova.field id=2 name=wave aliases=stage
// @nova.field id=3 name=alive
// @nova.field id=4 name=theme_index aliases=theme
// @nova.field id=5 name=burst_count

def theme_name_for_index(idx : int64) : string {{
    let slot = int(idx % 4l)
    if (slot == 1) {{
        return "dark"
    }} elif (slot == 2) {{
        return "high_contrast"
    }} elif (slot == 3) {{
        return "default"
    }}
    return "nova-dark"
}}

[export]
def on_reset(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    write_field_i64(world, typeGuid, 1ul, 0l)    // score
    write_field_i64(world, typeGuid, 2ul, 1l)    // wave
    write_field_bool(world, typeGuid, 3ul, true) // alive
    write_field_i64(world, typeGuid, 4ul, 0l)    // theme_index (0=nova-dark, 1=dark, 2=high_contrast, 3=default)
    write_field_i64(world, typeGuid, 5ul, 0l)    // burst_count

    // Spawn player avatar (UUID 1:1) and orbiting companion beacon (UUID 1:2).
    queue_spawn_entity(world, 1ul, 1ul, 0ul, 0ul, 1u, 1u, 320.0f, 192.0f, 0.0f, 1.0f, 1.0f, 32.0f, 32.0f, 100)
    queue_spawn_entity(world, 1ul, 2ul, 1ul, 1ul, 2u, 2u, 28.0f, 0.0f, 0.0f, 0.75f, 0.75f, 12.0f, 12.0f, 1)

    stage_sprite_visual_by_uuid(world, 1ul, 1ul, 1001ul, 0u, 0xFF38BDF8u,
                                SCRIPT_SHAPE_SPRITE, SCRIPT_BLEND_ALPHA, SCRIPT_SAMPLER_LINEAR,
                                0.0f, 0u, 1.0f, 0, true)
    stage_sprite_visual_by_uuid(world, 1ul, 2ul, 0ul, 0u, 0xFFFDE047u,
                                SCRIPT_SHAPE_SDF_RECT, SCRIPT_BLEND_ADDITIVE, SCRIPT_SAMPLER_NEAREST,
                                4.0f, 0u, 2.0f, 1, true)
    stage_camera_request(world, 320.0f, 192.0f, 1.0f, 0.0f, true, true, true, true)

    stage_ui_bind_text(world, "hud", "title_text", "{project_name}")
    stage_ui_bind_text(world, "hud", "level_text", "1")
    stage_ui_bind_i32(world, "hud", "wave_text", 1)
    stage_ui_bind_i32(world, "hud", "score_text", 0)
    stage_ui_bind_text(world, "hud", "status_text", "READY")
    stage_ui_bind_text(world, "hud", "action_label", "Burst")
    stage_ui_bind_text(world, "hud", "theme_label", "Theme")
    stage_ui_bind_text(world, "hud", "locale_label", "Lang")
    stage_ui_bind_text(world, "hud", "restart_label", "Reset")
    stage_ui_bind_text(world, "hud", "toast_text", "Ready - nova-dark")
}}

[export]
def on_step(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    let dt = float(world_fixed_dt(world))
    let tick = world_sim_tick(world)

    let mx = read_action_x(world, 1ul)
    let my = read_action_y(world, 1ul)
    let rng = next_random_u32(world)

    var heroX = 320.0f
    var heroY = 192.0f
    let heroIdx = find_entity_index_by_uuid(world, 1ul, 1ul)
    if (heroIdx >= 0) {{
        heroX = entity_local_x(world, uint(heroIdx)) + mx * 180.0f * dt
        heroY = entity_local_y(world, uint(heroIdx)) + my * 180.0f * dt
        let rot = entity_local_rotation(world, uint(heroIdx)) + 1.25f * dt
        queue_set_local_transform_by_uuid(world, 1ul, 1ul, heroX, heroY, rot, 1.0f, 1.0f)
        queue_set_entity_props_by_uuid(world, 1ul, 1ul, 1u, 1u, mx * 180.0f, my * 180.0f,
                                       32.0f, 32.0f, entity_hp(world, uint(heroIdx)),
                                       int64(tick), int64(rng & 0xFFFFu), 0l, 0l)
        stage_camera_request(world, heroX, heroY, 1.0f, 0.0f, true, false, false, false)
    }}

    var score = read_field_i64(world, typeGuid, 1ul, 0l)
    var wave = read_field_i64(world, typeGuid, 2ul, 1l)
    var themeIdx = read_field_i64(world, typeGuid, 4ul, 0l)
    var burstCount = read_field_i64(world, typeGuid, 5ul, 0l)
    let evCount = ui_action_event_count(world)
    for (i in range(int(evCount))) {{
        let name = ui_action_event_name(world, uint(i))
        if (name == "ui_action") {{
            score += 10l
            burstCount += 1l
            wave = 1l + (score / 50l)
            stage_vfx_event(world, 0ul, 1ul, 1ul, heroX, heroY, 0.0f, -1.0f, 12u, 0xFFFDE047u, 1.0f)
            stage_ui_bind_text(world, "hud", "toast_text", "Spark burst!")
        }} elif (name == "ui_theme_toggle") {{
            themeIdx = (themeIdx + 1l) % 4l
            let nextTheme = theme_name_for_index(themeIdx)
            stage_ui_bind_text(world, "hud", "theme_label", nextTheme)
            stage_ui_bind_text(world, "hud", "toast_text", "Theme: " + nextTheme)
        }} elif (name == "ui_locale") {{
            let cur = active_locale_tag(world)
            let nextLoc = cur == "en" ? "zh-CN" : "en"
            stage_locale_switch(world, nextLoc)
            stage_ui_bind_text(world, "hud", "toast_text", "Locale: " + nextLoc)
        }} elif (name == "ui_restart") {{
            request_restart(world)
        }}
    }}
    write_field_i64(world, typeGuid, 1ul, score)
    write_field_i64(world, typeGuid, 2ul, wave)
    write_field_i64(world, typeGuid, 4ul, themeIdx)
    write_field_i64(world, typeGuid, 5ul, burstCount)
    stage_ui_bind_i32(world, "hud", "score_text", int(score))
    stage_ui_bind_i32(world, "hud", "wave_text", int(wave))
}}
"""


def _render_hud_rml(project_name: str, *, include_theme_tokens_link: bool) -> str:
    theme_link = '    <link type="text/rcss" href="theme_tokens.rcss"/>\n' if include_theme_tokens_link else ""
    return f"""<rml>
<head>
    <title>{project_name}</title>
{theme_link}    <link type="text/rcss" href="hud.rcss"/>
</head>
<body class="theme-nova-dark" data-model="hud">
    <div id="hud_bar">
        <div id="hud_title">{{{{ title_text }}}}</div>
        <div id="hud_wave">Wave {{{{ wave_text }}}}</div>
        <div id="hud_score">Score {{{{ score_text }}}}</div>
        <div id="hud_status">{{{{ status_text }}}}</div>
        <button id="action_btn" data-event-click="ui_action(1)">{{{{ action_label }}}}</button>
        <button id="theme_btn" data-event-click="ui_theme_toggle(1)">{{{{ theme_label }}}}</button>
        <button id="locale_btn" data-event-click="ui_locale(1)">{{{{ locale_label }}}}</button>
        <button id="restart_btn" data-event-click="ui_restart(1)">{{{{ restart_label }}}}</button>
    </div>
    <div id="hud_toast" class="toast-banner">{{{{ toast_text }}}}</div>
</body>
</rml>
"""


def _render_theme_tokens_rcss() -> str:
    return """/* NovaEngine RCSS Theme Tokens (default / dark / nova-dark / high_contrast / nova-light) */
body.theme-default {
    --nova-bg: #f8fafc;
    --nova-surface: #e8eef7;
    --nova-border: #94a3b8;
    --nova-text: #0f172a;
    --nova-text-muted: #334155;
    --nova-accent: #1d4ed8;
    --nova-accent-secondary: #0f766e;
    --nova-highlight: #b45309;
    --nova-danger: #b91c1c;
    --nova-toast-bg: #e2e8f0;
    --nova-font-size-md: 16px;
}

body.theme-dark {
    --nova-bg: #0e1116;
    --nova-surface: #181e28;
    --nova-border: #303a4c;
    --nova-text: #f3f6fa;
    --nova-text-muted: #9aa7ba;
    --nova-accent: #3b82f6;
    --nova-accent-secondary: #14b8a6;
    --nova-highlight: #facc15;
    --nova-danger: #ef4444;
    --nova-toast-bg: #1e293b;
    --nova-font-size-md: 16px;
}

body.theme-nova-dark {
    --nova-bg: #0b1220;
    --nova-surface: #101c2e;
    --nova-border: #1e3a5f;
    --nova-text: #f8fafc;
    --nova-text-muted: #a5f3fc;
    --nova-accent: #2563eb;
    --nova-accent-secondary: #0d9488;
    --nova-highlight: #fde047;
    --nova-danger: #dc2626;
    --nova-toast-bg: #172554;
    --nova-font-size-md: 16px;
}

body.theme-high-contrast {
    --nova-bg: #000000;
    --nova-surface: #000000;
    --nova-border: #ffffff;
    --nova-text: #ffffff;
    --nova-text-muted: #ffee00;
    --nova-accent: #00ffff;
    --nova-accent-secondary: #00ff00;
    --nova-highlight: #ffee00;
    --nova-danger: #ff3333;
    --nova-toast-bg: #000000;
    --nova-font-size-md: 18px;
}

body.theme-nova-light {
    --nova-bg: #f8fafc;
    --nova-surface: #e2e8f0;
    --nova-border: #94a3b8;
    --nova-text: #0f172a;
    --nova-text-muted: #334155;
    --nova-accent: #1d4ed8;
    --nova-accent-secondary: #0f766e;
    --nova-highlight: #b45309;
    --nova-danger: #b91c1c;
    --nova-toast-bg: #cbd5e1;
    --nova-font-size-md: 16px;
}
"""


def _render_themes_json() -> dict[str, Any]:
    """Multi-theme token registry matching engine/runtime_2d/runtime_app_ui_assets.cpp."""
    return {
        "schemaVersion": 1,
        "defaultTheme": "nova-dark",
        "themes": [
            {
                "id": "default",
                "verifyCriticalHitTargets": True,
                "tokens": [
                    {"name": "color.panel.bg", "kind": "color", "value": "#E8EEF7FF"},
                    {"name": "color.surface.bg", "kind": "color", "value": "#F8FAFCFF"},
                    {"name": "color.text.primary", "kind": "color", "value": "#0F172AFF"},
                    {"name": "color.text.secondary", "kind": "color", "value": "#334155FF"},
                    {"name": "color.accent", "kind": "color", "value": "#1D4ED8FF"},
                    {"name": "color.border", "kind": "color", "value": "#94A3B8FF"},
                    {"name": "spacing.panel", "kind": "spacing", "value": 12},
                    {"name": "spacing.gap", "kind": "spacing", "value": 8},
                    {"name": "font.scale.body", "kind": "fontScale", "value": 1.0},
                    {"name": "font.scale.title", "kind": "fontScale", "value": 1.15},
                ],
            },
            {
                "id": "dark",
                "verifyCriticalHitTargets": True,
                "tokens": [
                    {"name": "color.panel.bg", "kind": "color", "value": "#181E28FF"},
                    {"name": "color.surface.bg", "kind": "color", "value": "#0E1116FF"},
                    {"name": "color.text.primary", "kind": "color", "value": "#F3F6FAFF"},
                    {"name": "color.text.secondary", "kind": "color", "value": "#9AA7BAFF"},
                    {"name": "color.accent", "kind": "color", "value": "#3B82F6FF"},
                    {"name": "color.border", "kind": "color", "value": "#303A4CFF"},
                    {"name": "spacing.panel", "kind": "spacing", "value": 14},
                    {"name": "spacing.gap", "kind": "spacing", "value": 8},
                    {"name": "font.scale.body", "kind": "fontScale", "value": 1.0},
                    {"name": "font.scale.title", "kind": "fontScale", "value": 1.15},
                ],
            },
            {
                "id": "nova-dark",
                "verifyCriticalHitTargets": True,
                "tokens": [
                    {"name": "color.panel.bg", "kind": "color", "value": "#121826FF"},
                    {"name": "color.surface.bg", "kind": "color", "value": "#0B0F19FF"},
                    {"name": "color.text.primary", "kind": "color", "value": "#F1F5F9FF"},
                    {"name": "color.text.secondary", "kind": "color", "value": "#94A3B8FF"},
                    {"name": "color.accent", "kind": "color", "value": "#60A5FAFF"},
                    {"name": "color.border", "kind": "color", "value": "#293548FF"},
                    {"name": "spacing.panel", "kind": "spacing", "value": 14},
                    {"name": "spacing.gap", "kind": "spacing", "value": 8},
                    {"name": "font.scale.body", "kind": "fontScale", "value": 1.0},
                    {"name": "font.scale.title", "kind": "fontScale", "value": 1.2},
                ],
            },
            {
                "id": "high_contrast",
                "verifyCriticalHitTargets": True,
                "tokens": [
                    {"name": "color.panel.bg", "kind": "color", "value": "#000000FF"},
                    {"name": "color.surface.bg", "kind": "color", "value": "#000000FF"},
                    {"name": "color.text.primary", "kind": "color", "value": "#FFFFFFFF"},
                    {"name": "color.text.secondary", "kind": "color", "value": "#FFEE00FF"},
                    {"name": "color.accent", "kind": "color", "value": "#00FFFFFF"},
                    {"name": "color.border", "kind": "color", "value": "#FFFFFFFF"},
                    {"name": "spacing.panel", "kind": "spacing", "value": 18},
                    {"name": "spacing.gap", "kind": "spacing", "value": 12},
                    {"name": "font.scale.body", "kind": "fontScale", "value": 1.2},
                    {"name": "font.scale.title", "kind": "fontScale", "value": 1.35},
                ],
            },
        ],
    }


def _render_hud_rcss(*, inline_tokens: bool) -> str:
    prefix = _render_theme_tokens_rcss() + "\n" if inline_tokens else ""
    return prefix + """body {
    font-family: "Microsoft YaHei";
    font-size: var(--nova-font-size-md);
    width: 100%;
    height: 100%;
    background-color: transparent;
    color: var(--nova-text);
}

#hud_bar {
    display: block;
    position: absolute;
    left: 8px;
    top: 8px;
    width: 624px;
    height: 80px;
    background-color: var(--nova-surface);
    border-width: 1px;
    border-color: var(--nova-border);
}

#hud_title {
    display: block;
    position: absolute;
    left: 12px;
    top: 8px;
    width: 180px;
    height: 24px;
    color: var(--nova-text);
}

#hud_wave {
    display: block;
    position: absolute;
    left: 196px;
    top: 8px;
    width: 112px;
    height: 24px;
    color: var(--nova-text-muted);
}

#hud_score {
    display: block;
    position: absolute;
    left: 12px;
    top: 42px;
    width: 160px;
    height: 24px;
    color: var(--nova-highlight);
}

#hud_status {
    display: block;
    position: absolute;
    left: 176px;
    top: 42px;
    width: 132px;
    height: 24px;
    color: var(--nova-text-muted);
}

button {
    display: block;
    position: absolute;
    top: 16px;
    width: 70px;
    height: 36px;
    padding-top: 10px;
    padding-left: 6px;
    color: var(--nova-text);
    border-width: 1px;
    border-color: var(--nova-border);
}

#action_btn {
    left: 318px;
    background-color: var(--nova-accent);
}

#theme_btn {
    left: 394px;
    background-color: var(--nova-surface);
}

#locale_btn {
    left: 470px;
    background-color: var(--nova-accent-secondary);
}

#restart_btn {
    left: 546px;
    background-color: var(--nova-danger);
}

#hud_toast {
    display: block;
    position: absolute;
    left: 160px;
    top: 96px;
    width: 320px;
    height: 28px;
    padding-top: 4px;
    padding-left: 10px;
    background-color: var(--nova-toast-bg);
    border-width: 1px;
    border-color: var(--nova-border);
    color: var(--nova-text);
}
"""


def _render_en_csv(project_name: str) -> str:
    return (
        "key,text,args,note\n"
        f"hud.title,{project_name},,HUD title\n"
        'hud.level,"Stage {level}",level:number,Current stage\n'
        'hud.wave,"Wave {wave}",wave:number,Current wave\n'
        'hud.score,"Score: {score}",score:number,Current score\n'
        "hud.status.ready,READY,,Ready state\n"
        "hud.btn.action,Burst,,Trigger spark burst\n"
        "hud.btn.theme,Theme,,Cycle active UI theme\n"
        "hud.btn.locale,中文,,Switch to Chinese\n"
        "hud.btn.restart,Reset,,Restart game\n"
        "hud.toast.welcome,Ready,,Initial toast notification\n"
        "hud.toast.burst,Spark burst!,,Burst triggered toast\n"
        'hud.toast.theme_switched,"Theme: {theme}",theme:string,Theme switched toast\n'
        'hud.toast.locale_switched,"Locale: {locale}",locale:string,Locale switched toast\n'
        'hud.toast.burst_summary,"Wave {wave} - Score {score} ({count, plural, one {# burst} other {# bursts}})",wave:number;score:number;count:number,Burst summary toast\n'
    )


def _render_zh_cn_csv(project_name: str) -> str:
    return (
        "key,text,args,note\n"
        f"hud.title,{project_name},,HUD 标题\n"
        'hud.level,"关卡 {level}",level:number,当前关卡\n'
        'hud.wave,"波次 {wave}",wave:number,当前波次\n'
        'hud.score,"得分: {score}",score:number,当前分数\n'
        "hud.status.ready,就绪,,就绪状态\n"
        "hud.btn.action,爆发,,触发火花爆发\n"
        "hud.btn.theme,主题,,切换界面主题\n"
        "hud.btn.locale,EN,,切换到英文\n"
        "hud.btn.restart,重置,,重新开始\n"
        "hud.toast.welcome,就绪,,初始提示条\n"
        "hud.toast.burst,火花爆发!,,触发特效提示\n"
        'hud.toast.theme_switched,"主题: {theme}",theme:string,主题切换提示\n'
        'hud.toast.locale_switched,"语言: {locale}",locale:string,语言切换提示\n'
        'hud.toast.burst_summary,"波次 {wave} - 得分 {score} ({count, plural, other {# 次爆发}})",wave:number;score:number;count:number,爆发摘要提示\n'
    )


def _render_actions_json() -> dict[str, Any]:
    """Schema-1 project input action map with Wave 9/10 profiles, analogCalibration, and combos."""
    return {
        "schemaVersion": 1,
        "contexts": [
            {
                "name": "gameplay",
                "actions": [
                    {
                        "actionId": 1,
                        "name": "move",
                        "valueType": "Axis2D",
                        "keys": {
                            "posX": ["KeyD", "ArrowRight"],
                            "negX": ["KeyA", "ArrowLeft"],
                            "negY": ["KeyW", "ArrowUp"],
                            "posY": ["KeyS", "ArrowDown"],
                        },
                        "gamepadSticks": ["LeftStick"],
                        "analogCalibration": {
                            "innerDeadzone": 0.12,
                            "outerThreshold": 0.94,
                            "responseGamma": 1.5,
                            "axialSnap": False,
                        },
                    },
                    {
                        "actionId": 2,
                        "name": "dash",
                        "valueType": "Button",
                        "keys": ["ShiftLeft", "Space"],
                        "bufferTicks": 4,
                    },
                    {
                        "actionId": 3,
                        "name": "strike",
                        "valueType": "Button",
                        "keys": ["KeyJ"],
                        "mouseButtons": ["MouseLeft"],
                        "bufferTicks": 4,
                    },
                    {
                        "actionId": 4,
                        "name": "aim",
                        "valueType": "Pointer",
                        "mouse": "HoverAndButtons",
                    },
                ],
            },
            {
                "name": "ui_modal",
                "actions": [
                    {
                        "actionId": 101,
                        "name": "confirm",
                        "valueType": "Button",
                        "keys": ["Space", "Enter"],
                        "bufferTicks": 2,
                    },
                    {
                        "actionId": 102,
                        "name": "cancel",
                        "valueType": "Button",
                        "keys": ["Escape"],
                        "bufferTicks": 2,
                    },
                ],
            },
        ],
        "analogCalibration": {
            "innerDeadzone": 0.15,
            "outerThreshold": 0.95,
            "axialDeadzone": 0.08,
            "responseGamma": 1.6,
            "axialSnap": True,
            "clampToUnitCircle": True,
        },
        "profiles": [
            {
                "name": "default",
                "overrides": [
                    {
                        "actionId": 2,
                        "keys": ["ShiftLeft", "Space"],
                    },
                    {
                        "actionId": 3,
                        "keys": ["KeyJ"],
                        "mouseButtons": ["MouseLeft"],
                    },
                ],
            },
            {
                "name": "gamepad",
                "overrides": [
                    {
                        "actionId": 2,
                        "keys": ["KeyK", "ShiftRight"],
                        "gamepadButtons": ["East", "RightShoulder"],
                    },
                    {
                        "actionId": 3,
                        "keys": ["KeyL", "Numpad0"],
                        "mouseButtons": ["MouseRight"],
                        "gamepadButtons": ["South", "West"],
                    },
                    {
                        "actionId": 101,
                        "keys": ["Enter", "NumpadEnter"],
                        "gamepadButtons": ["South"],
                    },
                    {
                        "actionId": 102,
                        "keys": ["Escape"],
                        "gamepadButtons": ["East"],
                    },
                ],
            },
        ],
        "combos": [
            {
                "name": "dash_strike",
                "kind": "chord",
                "steps": [2, 3],
                "maxStepGapMs": 120,
                "maxTotalWindowMs": 180,
                "consumeOnTrigger": True,
                "priority": 10,
            },
        ],
    }


def _render_locale_graph() -> dict[str, Any]:
    return {
        "schemaVersion": 1,
        "defaultLocale": "en",
        "locales": {
            "en": "locales/en.csv",
            "zh-CN": "locales/zh-CN.csv",
        },
        "fallbackEdges": [
            {"from": "zh-CN", "to": "en"},
        ],
    }


def _render_schema2_vfx_effect(*, multi_node: bool = False) -> dict[str, Any]:
    if not multi_node:
        return {
            "schema": 2,
            "assetGuid": "ab00000000000010",
            "clock": "visual",
            "stepHz": 120,
            "seed": 424242,
            "mode": "auto",
            "recovery": "continuous",
            "emitters": [
                {
                    "emitterId": 10,
                    "space": "local",
                    "maxParticles": 16,
                    "bursts": [
                        {"time": 0, "count": 8},
                    ],
                    "lifetime": 0.6,
                    "size": [12, 12],
                    "angularVelocity": 2.0,
                    "alpha": [
                        [0, 0],
                        [0.25, 1],
                        [1, 0],
                    ],
                    "outputs": [
                        {
                            "kind": "quad",
                            "order": 0,
                            "material": "ab00000000000101",
                            "texture": "ab00000000000201",
                        }
                    ],
                }
            ],
        }
    return {
        "schema": 2,
        "assetGuid": "ab00000000000010",
        "clock": "visual",
        "stepHz": 120,
        "seed": 424242,
        "mode": "auto",
        "recovery": "continuous",
        "emitters": [
            {
                "emitterId": 10,
                "space": "world",
                "maxParticles": 24,
                "bursts": [
                    {"time": 0, "count": 12},
                ],
                "lifetime": 0.55,
                "size": [12, 12],
                "velocity": [0, -64],
                "angularVelocity": 2.5,
                "alpha": [
                    [0, 0],
                    [0.2, 1],
                    [1, 0],
                ],
                "outputs": [
                    {
                        "kind": "quad",
                        "order": 0,
                        "material": "ab00000000000101",
                        "texture": "ab00000000000201",
                    }
                ],
            },
            {
                "emitterId": 20,
                "space": "world",
                "maxParticles": 32,
                "onDeath": {
                    "source": 10,
                    "count": 2,
                },
                "lifetime": 0.75,
                "size": [18, 18],
                "velocity": [0, -24],
                "alpha": [
                    [0, 0],
                    [0.25, 0.7],
                    [1, 0],
                ],
                "outputs": [
                    {
                        "kind": "quad",
                        "order": 1,
                        "material": "ab00000000000102",
                        "texture": "ab00000000000202",
                    }
                ],
            },
        ],
    }


def _render_readme(game_id: str, project_name: str, template: str, engine_root: Path) -> str:
    cli_path = (engine_root / "tools" / "project_builder" / "nova_build.py").as_posix()
    return f"""# {project_name} (`{game_id}`)

External NovaEngine 2D game project scaffolded with template `{template}` (outside the engine repo per ADR-0022).

## Project Layout

- `nova.project.json` - Project manifest (`runtime.workerThreads`, `ui.defaultTheme`, `locales`, `runtime2d`)
- `scripts/main.das` - Starter daScript gameplay rules (`@nova.field` directives, `on_reset`, `on_step`, theme toggle, burst trigger)
- `ui/hud.rml` / `ui/hud.rcss` / `ui/theme_tokens.rcss` / `ui/themes.json` - Starter RmlUi HUD layout, CSS variables, and multi-theme token registry (`default`, `dark`, `nova-dark`, `high_contrast`)
- `locales/en.csv` / `locales/zh-CN.csv` / `locales/locale_graph.json` - Multi-language string tables and fallback graph
- `input/actions.json` - Multi-profile input action map (`default`, `gamepad`), `analogCalibration`, and `dash_strike` chord combo (`starter-2d`)
- `assets/atlas.json` / `assets/player.png` - Sprite atlas with animated `flipbook` and 9-slice HUD panel (`nineSlice`) tile metadata (`starter-2d`)
- `vfx/spark_burst.effect.json` - Starter Schema-2 VFX effect definition (multi-node burst + smoke sub-emitter in `starter-2d`)

## Developer Workflow Commands

Set `NOVA_BUILD` to your NovaEngine checkout's `nova_build.py`:

```sh
# 1. Inspect local toolchain readiness
python -B "{cli_path}" doctor

# 2. Fast preflight check (manifest, paths, script syntax/entry, locales, VFX)
python -B "{cli_path}" check --project .

# 3. Export Web development template (interpreter mode)
python -B "{cli_path}" export --project . --target web --profile release-2d-web-source --out ./dist/web-dev

# 4. Compile runnable Web WASM package (requires Emscripten + Node + RmlUi/daScript deps)
python -B "{cli_path}" export --project . --target web --profile release-2d-web-source --out ./dist/web-play --compile-native

# 5. Export Web static Nano AOT release package
python -B "{cli_path}" export --project . --target web --profile release-2d-web-static --web-script-profile nano-aot --out ./dist/web-release --compile-native

# 6. Validate exported build manifest
python -B "{cli_path}" validate --manifest ./dist/web-dev/build-manifest.json

# 7. Preview exported Web directory locally (loopback only)
python -m http.server 8080 --bind 127.0.0.1 --directory ./dist/web-play
```

## Exporting Native Targets

```sh
# Windows (D3D12 static candidate)
python -B "{cli_path}" export --project . --target windows --backend D3D12 --profile release-2d-windows-static --out ./dist/win

# Android (GLES3 or Vulkan)
python -B "{cli_path}" export --project . --target android --backend GLES3 --profile release-2d-mobile --out ./dist/android-gles3

# iOS (Metal, macOS + Xcode required for archive)
python -B "{cli_path}" export --project . --target ios --backend Metal --profile release-2d-mobile --out ./dist/ios
```

## Schema-2 VFX Cooking Note

`vfx/spark_burst.effect.json` is validated automatically by `nova_build.py check`. To bake it into an NPAC v1
presentation catalog (`NEF1`), wire it under `presentationCatalog.assets` with `kind: "Effect"` and pass
`--effect-compiler <path-to-nova_vfx_cook_cli>` (or set `NOVA_VFX_COOK_CLI`) during `export`.
"""


def scaffold_project(
    out_dir: Path,
    *,
    game_id: str,
    template: str = "starter-2d",
    force: bool = False,
    repo_root: Path | None = None,
) -> dict[str, Any]:
    """Scaffold a self-contained external NovaEngine 2D game project."""
    if template not in TEMPLATES:
        raise ScaffoldError(
            "unknown_template",
            f"Unknown project template {template!r} (expected one of {', '.join(TEMPLATES)})",
            {"template": template, "supportedTemplates": list(TEMPLATES)},
        )
    valid_game_id = validate_game_id(game_id)
    project_name = derive_project_name(valid_game_id)
    engine_root = (repo_root or REPO_ROOT).resolve()
    raw_out = Path(out_dir)
    _assert_outside_engine_repo(raw_out, engine_root)
    _check_target_dir(raw_out, force=force)

    is_starter = template == "starter-2d"
    required_files = [
        "scripts/main.das",
        "ui/hud.rml",
        "ui/hud.rcss",
        "locales/en.csv",
        "locales/zh-CN.csv",
        "locales/locale_graph.json",
        "vfx/spark_burst.effect.json",
    ]
    runtime2d_cfg: dict[str, Any] = {
        "initialLevelId": 1,
        "initialSceneName": "stage_01",
        "initialLocale": "en",
        "localeFallbackGraphJson": "locales/locale_graph.json",
        "width": 640,
        "height": 384,
    }
    if is_starter:
        required_files.extend([
            "ui/theme_tokens.rcss",
            "ui/themes.json",
            "input/actions.json",
            "assets/player.png",
            "assets/atlas.json",
            "data/stage_01.json",
        ])
        runtime2d_cfg["atlasManifestJson"] = "assets/atlas.json"
        runtime2d_cfg["actionMapJson"] = "input/actions.json"

    project_manifest: dict[str, Any] = {
        "projectName": project_name,
        "gameId": valid_game_id,
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "channel": "local-dev",
        "entryScript": "scripts/main.das",
        "uiRml": "ui/hud.rml",
        "uiRcss": "ui/hud.rcss",
        "runtime": {
            "workerThreads": "auto",
        },
        "ui": {
            "defaultTheme": "nova-dark",
        },
        "locales": {
            "en": "locales/en.csv",
            "zh-CN": "locales/zh-CN.csv",
        },
        "runtime2d": runtime2d_cfg,
        "requiredProjectFiles": required_files,
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)"},
        ],
        "fontLicenses": [
            {"name": "SystemDefault", "license": "OS-Provided"},
        ],
    }

    text_files: dict[str, str] = {
        "nova.project.json": json.dumps(project_manifest, indent=2, ensure_ascii=False) + "\n",
        "scripts/main.das": (
            _render_starter_2d_das(project_name) if is_starter else _render_minimal_das(project_name)
        ),
        "ui/hud.rml": _render_hud_rml(project_name, include_theme_tokens_link=is_starter),
        "ui/hud.rcss": _render_hud_rcss(inline_tokens=not is_starter),
        "locales/en.csv": _render_en_csv(project_name),
        "locales/zh-CN.csv": _render_zh_cn_csv(project_name),
        "locales/locale_graph.json": json.dumps(_render_locale_graph(), indent=2, ensure_ascii=False) + "\n",
        "vfx/spark_burst.effect.json": json.dumps(_render_schema2_vfx_effect(multi_node=is_starter), indent=2) + "\n",
        "README.md": _render_readme(valid_game_id, project_name, template, engine_root),
    }
    binary_files: dict[str, bytes] = {}
    if is_starter:
        text_files["ui/theme_tokens.rcss"] = _render_theme_tokens_rcss()
        text_files["ui/themes.json"] = json.dumps(_render_themes_json(), indent=2, ensure_ascii=False) + "\n"
        text_files["input/actions.json"] = json.dumps(_render_actions_json(), indent=2) + "\n"
        binary_files["assets/player.png"] = _make_starter_sprite_png(32, 16)
        atlas_obj = {
            "schemaVersion": 1,
            "textures": [
                {
                    "textureAssetId": 1001,
                    "path": "assets/player.png",
                    "width": 32,
                    "height": 16,
                    "premultiplied": False,
                    "tiles": [
                        {
                            "index": 0,
                            "x": 0,
                            "y": 0,
                            "w": 16,
                            "h": 16,
                            "flipbook": {
                                "cols": 2,
                                "rows": 2,
                                "frameCount": 4,
                                "fps": 8,
                                "loop": True,
                            },
                        },
                        {
                            "index": 1,
                            "x": 16,
                            "y": 0,
                            "w": 16,
                            "h": 16,
                            "nineSlice": [4, 4, 4, 4],
                        },
                    ],
                }
            ],
        }
        text_files["assets/atlas.json"] = json.dumps(atlas_obj, indent=2) + "\n"
        stage_obj = {
            "schemaVersion": 1,
            "levelId": 1,
            "sceneName": "stage_01",
            "spawn": {"x": 320, "y": 192},
            "bounds": {"width": 640, "height": 384},
        }
        text_files["data/stage_01.json"] = json.dumps(stage_obj, indent=2) + "\n"

    try:
        resolved_out, created = _commit_staged_dir(raw_out, text_files, binary_files, force=force)
    except PathTraversalError as exc:
        raise ScaffoldError("path_traversal_rejected", str(exc), {"outDir": str(raw_out)}) from exc

    cli_rel = (engine_root / "tools" / "project_builder" / "nova_build.py").as_posix()
    return {
        "ok": True,
        "gameId": valid_game_id,
        "projectName": project_name,
        "template": template,
        "outDir": str(resolved_out),
        "files": sorted(created),
        "nextSteps": [
            f'python -B "{cli_rel}" doctor',
            f'python -B "{cli_rel}" check --project "{resolved_out}"',
            f'python -B "{cli_rel}" export --project "{resolved_out}" --target web --profile release-2d-web-source --out "{resolved_out / "dist" / "web-dev"}"',
        ],
    }


def format_scaffold_report(result: dict[str, Any]) -> str:
    """Format a concise human-readable summary of the scaffolded project."""
    lines = [
        f"Scaffolded NovaEngine 2D project '{result['projectName']}' (gameId={result['gameId']}, template={result['template']})",
        f"Location: {result['outDir']}",
        f"Files created ({len(result['files'])}):",
    ]
    for rel in result["files"]:
        lines.append(f"  - {rel}")
    lines.append("Next steps:")
    for cmd in result["nextSteps"]:
        lines.append(f"  {cmd}")
    return "\n".join(lines)
