"""C25 Developer Experience: External NovaEngine 2D project scaffolding (`nova_build.py init`).

Strictly enforces ADR-0022: generated game projects MUST reside outside the
NovaEngine core repository.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import struct
from typing import Any
import zlib

from .path_safety import PathTraversalError, safe_join, validate_identifier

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


def _assert_outside_engine_repo(out_dir: Path, repo_root: Path) -> None:
    """Enforce ADR-0022: generated game projects must stay strictly outside the engine repo."""
    if out_dir.is_symlink():
        raise ScaffoldError(
            "target_symlink_rejected",
            f"Target directory '{out_dir}' must not be a symlink",
            {"outDir": str(out_dir)},
        )
    # Check ancestor symlinks too via realpath + normcase (handles Windows case-insensitivity).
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
    if out_dir.is_symlink():
        raise ScaffoldError(
            "target_symlink_rejected",
            f"Target directory '{out_dir}' must not be a symlink",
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

// {project_name} - Starter 2D game rules (movement, companion badge, score, VFX, i18n).
// Runs identically under Web Interpreter and Nano AOT static delivery profiles.

[export]
def on_reset(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    write_field_i64(world, typeGuid, 1ul, 0l)    // score
    write_field_i64(world, typeGuid, 2ul, 1l)    // wave
    write_field_bool(world, typeGuid, 3ul, true) // alive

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
    stage_ui_bind_i32(world, "hud", "score_text", 0)
    stage_ui_bind_text(world, "hud", "status_text", "READY")
    stage_ui_bind_text(world, "hud", "action_label", "Pulse")
    stage_ui_bind_text(world, "hud", "locale_label", "Lang")
    stage_ui_bind_text(world, "hud", "restart_label", "Reset")
}}

[export]
def on_step(var world : Runtime2DWorldCtx) {{
    let typeGuid = script_type_guid(world)
    let dt = world_fixed_dt(world)
    let tick = world_sim_tick(world)

    let mx = read_action_x(world, 1ul)
    let my = read_action_y(world, 1ul)
    let rng = next_random_u32(world)

    let heroIdx = find_entity_index_by_uuid(world, 1ul, 1ul)
    if (heroIdx >= 0) {{
        let nx = entity_local_x(world, uint(heroIdx)) + mx * 180.0f * dt
        let ny = entity_local_y(world, uint(heroIdx)) + my * 180.0f * dt
        let rot = entity_local_rotation(world, uint(heroIdx)) + 1.25f * dt
        queue_set_local_transform_by_uuid(world, 1ul, 1ul, nx, ny, rot, 1.0f, 1.0f)
        queue_set_entity_props_by_uuid(world, 1ul, 1ul, 1u, 1u, mx * 180.0f, my * 180.0f,
                                       32.0f, 32.0f, entity_hp(world, uint(heroIdx)),
                                       int64(tick), int64(rng & 0xFFFFu), 0l, 0l)
        stage_camera_request(world, nx, ny, 1.0f, 0.0f, true, false, false, false)
    }}

    var score = read_field_i64(world, typeGuid, 1ul, 0l)
    let evCount = ui_action_event_count(world)
    for (i in range(int(evCount))) {{
        let name = ui_action_event_name(world, uint(i))
        if (name == "ui_action") {{
            score += 10l
            stage_vfx_event(world, 0ul, 1ul, 1ul, 320.0f, 192.0f, 0.0f, -1.0f, 10u, 0xFFFDE047u, 1.0f)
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
        <div id="hud_level">{{{{ level_text }}}}</div>
        <div id="hud_score">{{{{ score_text }}}}</div>
        <div id="hud_status">{{{{ status_text }}}}</div>
        <button id="action_btn" data-event-click="ui_action(1)">{{{{ action_label }}}}</button>
        <button id="locale_btn" data-event-click="ui_locale(1)">{{{{ locale_label }}}}</button>
        <button id="restart_btn" data-event-click="ui_restart(1)">{{{{ restart_label }}}}</button>
    </div>
</body>
</rml>
"""


def _render_theme_tokens_rcss() -> str:
    return """/* NovaEngine RCSS Theme Tokens (nova-dark / nova-light) */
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
    --nova-font-size-md: 16px;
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
    --nova-font-size-md: 16px;
}
"""


def _render_hud_rcss(*, inline_tokens: bool) -> str:
    prefix = _render_theme_tokens_rcss() + "\n" if inline_tokens else ""
    return prefix + """body {
    font-family: "Microsoft YaHei";
    font-size: 16px;
    width: 100%;
    height: 100%;
    background-color: transparent;
    color: #f8fafc;
}

#hud_bar {
    display: block;
    position: absolute;
    left: 8px;
    top: 8px;
    width: 624px;
    height: 80px;
    background-color: #101c2e;
    border-width: 1px;
    border-color: #1e3a5f;
}

#hud_title {
    display: block;
    position: absolute;
    left: 12px;
    top: 8px;
    width: 240px;
    height: 24px;
    color: #f8fafc;
}

#hud_level {
    display: block;
    position: absolute;
    left: 256px;
    top: 8px;
    width: 120px;
    height: 24px;
    color: #a5f3fc;
}

#hud_score {
    display: block;
    position: absolute;
    left: 12px;
    top: 42px;
    width: 160px;
    height: 24px;
    color: #fde047;
}

#hud_status {
    display: block;
    position: absolute;
    left: 176px;
    top: 42px;
    width: 196px;
    height: 24px;
    color: #38bdf8;
}

button {
    display: block;
    position: absolute;
    top: 16px;
    width: 76px;
    height: 36px;
    padding-top: 10px;
    padding-left: 6px;
    color: #ffffff;
}

#action_btn {
    left: 382px;
    background-color: #2563eb;
}

#locale_btn {
    left: 464px;
    background-color: #0d9488;
}

#restart_btn {
    left: 546px;
    background-color: #dc2626;
}
"""


def _render_en_csv(project_name: str) -> str:
    return (
        "key,text,args,note\n"
        f"hud.title,{project_name},,HUD title\n"
        'hud.level,"Stage {level}",level:number,Current stage\n'
        'hud.score,"Score: {score}",score:number,Current score\n'
        "hud.status.ready,READY,,Ready state\n"
        "hud.btn.action,Pulse,,Primary action button\n"
        "hud.btn.locale,中文,,Switch to Chinese\n"
        "hud.btn.restart,Reset,,Restart game\n"
    )


def _render_zh_cn_csv(project_name: str) -> str:
    return (
        "key,text,args,note\n"
        f"hud.title,{project_name},,HUD 标题\n"
        'hud.level,"关卡 {level}",level:number,当前关卡\n'
        'hud.score,"得分: {score}",score:number,当前分数\n'
        "hud.status.ready,就绪,,就绪状态\n"
        "hud.btn.action,脉冲,,主动作按钮\n"
        "hud.btn.locale,EN,,切换到英文\n"
        "hud.btn.restart,重置,,重新开始\n"
    )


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


def _render_schema2_vfx_effect() -> dict[str, Any]:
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


def _render_readme(game_id: str, project_name: str, template: str, engine_root: Path) -> str:
    cli_path = (engine_root / "tools" / "project_builder" / "nova_build.py").as_posix()
    return f"""# {project_name} (`{game_id}`)

External NovaEngine 2D game project scaffolded with template `{template}` (outside the engine repo per ADR-0022).

## Project Layout

- `nova.project.json` - Project manifest (`runtime.workerThreads`, `ui.defaultTheme`, `locales`, `runtime2d`)
- `scripts/main.das` - Starter daScript gameplay rules (`on_reset`, `on_step`)
- `ui/hud.rml` / `ui/hud.rcss` - Starter RmlUi HUD layout and theme-tokenized stylesheet
- `locales/en.csv` / `locales/zh-CN.csv` / `locales/locale_graph.json` - Multi-language string tables and fallback graph
- `vfx/spark_burst.effect.json` - Starter Schema-2 VFX effect definition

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

    raw_out.mkdir(parents=True, exist_ok=True)
    resolved_out = raw_out.resolve()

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
            "assets/player.png",
            "assets/atlas.json",
            "data/stage_01.json",
        ])
        runtime2d_cfg["atlasManifestJson"] = "assets/atlas.json"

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
        "vfx/spark_burst.effect.json": json.dumps(_render_schema2_vfx_effect(), indent=2) + "\n",
        "README.md": _render_readme(valid_game_id, project_name, template, engine_root),
    }
    binary_files: dict[str, bytes] = {}
    if is_starter:
        text_files["ui/theme_tokens.rcss"] = _render_theme_tokens_rcss()
        binary_files["assets/player.png"] = _make_starter_sprite_png(16, 16)
        atlas_obj = {
            "schemaVersion": 1,
            "textures": [
                {
                    "textureAssetId": 1001,
                    "path": "assets/player.png",
                    "width": 16,
                    "height": 16,
                    "premultiplied": False,
                    "tiles": [
                        {"index": 0, "x": 0, "y": 0, "w": 16, "h": 16},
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

    created: list[str] = []
    for rel, content in sorted(text_files.items()):
        dst = safe_join(resolved_out, rel, label="scaffold output file")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
        created.append(rel)
    for rel, payload in sorted(binary_files.items()):
        dst = safe_join(resolved_out, rel, label="scaffold binary file")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(payload)
        created.append(rel)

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
