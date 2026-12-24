"""Wave 4 Developer Experience: C99 Native Plugin Scaffolder (`plugin-init`) & VFX Preset Generator (`vfx-init`).

Strictly enforces ADR-0022: generated external native plugins and VFX preset files
MUST reside outside the NovaEngine core repository.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Any

sys.dont_write_bytecode = True

from .baker_bridge import BakerBridgeError, resolve_effect_compiler
from .crypto import sha256_hex
from .path_safety import (
    PathTraversalError,
    assert_no_case_collisions,
    is_symlink_or_junction,
    is_windows_reserved_name,
    safe_join,
    validate_identifier,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
# Matches NOVA_EXT_MAX_PLUGIN_ID (47) and path_safety.validate_identifier.
PLUGIN_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,46}$")
VFX_PRESETS: tuple[str, ...] = ("burst_sparks", "smoke_plume", "hit_flash", "weapon_trail")

# Exact Wave 3 Schema-2 authoring presets (mirroring engine/vfx/data/nef1_compiler.cpp).
_VFX_PRESET_JSON: dict[str, str] = {
    "burst_sparks": """{
  "schema": 2,
  "assetGuid": "c300000000000001",
  "clock": "visual",
  "stepHz": 60,
  "seed": 1001,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 32,
      "bursts": [
        { "time": 0, "count": 24 }
      ],
      "lifetime": 0.4,
      "size": [10, 4],
      "velocity": [0, -140],
      "speedLimit": 240,
      "alpha": [[0, 1], [0.7, 0.85], [1, 0]],
      "stretch": {
        "lengthScale": 1.25,
        "speedScale": 0.02,
        "maxStretch": 4.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 64,
      "onDeath": {
        "source": 10,
        "count": 2,
        "inheritVelocity": 0.35
      },
      "lifetime": 0.3,
      "size": [4, 4],
      "velocity": [18, 40],
      "alpha": [[0, 0.9], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
""",
    "smoke_plume": """{
  "schema": 2,
  "assetGuid": "c300000000000002",
  "clock": "visual",
  "stepHz": 60,
  "seed": 2002,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 48,
      "bursts": [
        { "time": 0, "count": 12 },
        { "time": 0.125, "count": 12 },
        { "time": 0.25, "count": 12 }
      ],
      "lifetime": 1.5,
      "size": [40, 40],
      "velocity": [0, -28],
      "angularVelocity": 0.6,
      "alpha": [[0, 0], [0.2, 0.75], [0.8, 0.45], [1, 0]],
      "flipbook": {
        "cols": 4,
        "rows": 4,
        "frameCount": 16,
        "fps": 12,
        "loop": false
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000102",
          "texture": "c300000000000203"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 16,
      "bursts": [
        { "time": 0.05, "count": 8 }
      ],
      "lifetime": 1.0,
      "size": [24, 24],
      "velocity": [6, -42],
      "alpha": [[0, 0], [0.3, 0.5], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": -1,
          "material": "c300000000000102",
          "texture": "c300000000000204"
        }
      ]
    }
  ]
}
""",
    "hit_flash": """{
  "schema": 2,
  "assetGuid": "c300000000000003",
  "clock": "visual",
  "stepHz": 120,
  "seed": 3003,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "local",
      "maxParticles": 4,
      "bursts": [
        { "time": 0, "count": 1 }
      ],
      "lifetime": 0.15,
      "size": [72, 72],
      "angularVelocity": 3.0,
      "alpha": [[0, 1], [0.35, 0.9], [1, 0]],
      "flipbook": {
        "cols": 2,
        "rows": 2,
        "frameCount": 4,
        "fps": 24,
        "loop": false
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 2,
          "material": "c300000000000101",
          "texture": "c300000000000205"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 16,
      "bursts": [
        { "time": 0, "count": 12 }
      ],
      "lifetime": 0.25,
      "size": [14, 6],
      "velocity": [90, -60],
      "speedLimit": 180,
      "alpha": [[0, 1], [1, 0]],
      "stretch": {
        "lengthScale": 1.5,
        "speedScale": 0.015,
        "maxStretch": 5.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 30,
      "space": "world",
      "maxParticles": 32,
      "onDeath": {
        "source": 20,
        "count": 2,
        "inheritVelocity": 0.25
      },
      "lifetime": 0.2,
      "size": [5, 5],
      "velocity": [0, 30],
      "alpha": [[0, 0.8], [1, 0]],
      "outputs": [
        {
          "kind": "quad",
          "order": 0,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
""",
    "weapon_trail": """{
  "schema": 2,
  "assetGuid": "c300000000000004",
  "clock": "visual",
  "stepHz": 120,
  "seed": 4004,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "world",
      "maxParticles": 8,
      "bursts": [
        { "time": 0, "count": 1 }
      ],
      "lifetime": 0.35,
      "size": [12, 12],
      "velocity": [220, -40],
      "alpha": [[0, 1], [0.8, 0.7], [1, 0]],
      "outputs": [
        {
          "kind": "trail",
          "order": 0,
          "material": "c300000000000103",
          "texture": "c300000000000206",
          "history": {
            "capacity": 24,
            "spacing": 2,
            "lifetime": 0.175,
            "width": 14,
            "keepTail": true
          }
        },
        {
          "kind": "quad",
          "order": 1,
          "material": "c300000000000101",
          "texture": "c300000000000201"
        }
      ]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 24,
      "onDeath": {
        "source": 10,
        "count": 3,
        "inheritVelocity": 0.4
      },
      "lifetime": 0.25,
      "size": [6, 3],
      "velocity": [30, 20],
      "alpha": [[0, 1], [1, 0]],
      "stretch": {
        "lengthScale": 1.1,
        "speedScale": 0.01,
        "maxStretch": 3.0
      },
      "outputs": [
        {
          "kind": "quad",
          "order": 2,
          "material": "c300000000000101",
          "texture": "c300000000000202"
        }
      ]
    }
  ]
}
""",
}


class PluginScaffoldError(Exception):
    """Structured error raised by `plugin-init` and `vfx-init`."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def validate_plugin_id(plugin_id: Any) -> str:
    """Validate a safe cross-platform NovaEngine plugin ID ([A-Za-z0-9][A-Za-z0-9_-]{0,46})."""
    if not isinstance(plugin_id, str) or not plugin_id:
        raise PluginScaffoldError(
            "invalid_plugin_id",
            "pluginId must be a non-empty string matching ^[A-Za-z0-9][A-Za-z0-9_-]{0,46}$",
            {"pluginId": plugin_id},
        )
    if not PLUGIN_ID_RE.fullmatch(plugin_id):
        raise PluginScaffoldError(
            "invalid_plugin_id",
            f"Invalid pluginId {plugin_id!r}: must start with an ASCII letter or digit and contain only "
            "ASCII letters, digits, '_' or '-' (1..47 chars; dots, spaces, and path separators are forbidden)",
            {"pluginId": plugin_id, "pattern": PLUGIN_ID_RE.pattern},
        )
    try:
        validate_identifier(plugin_id, label="pluginId")
    except PathTraversalError as exc:
        raise PluginScaffoldError("invalid_plugin_id", str(exc), {"pluginId": plugin_id}) from exc
    return plugin_id


def _derive_display_name(plugin_id: str) -> str:
    parts = [seg for seg in re.split(r"[_-]+", plugin_id) if seg]
    candidate = "".join(p[:1].upper() + p[1:] for p in parts)
    if not candidate or not candidate[0].isalnum():
        candidate = "NovaPlugin"
    candidate = candidate[:63]
    try:
        return validate_identifier(candidate, label="displayName")
    except PathTraversalError:
        return validate_identifier(f"Nova{candidate}"[:63], label="displayName")


def _derive_cmake_target(plugin_id: str) -> str:
    sanitized = re.sub(r"[^A-Za-z0-9_]", "_", plugin_id).lower()
    if not sanitized or not sanitized[0].isalpha():
        sanitized = f"p_{sanitized}"
    return f"nova_plugin_{sanitized}"


def _derive_file_extension(plugin_id: str) -> str:
    ext = re.sub(r"[^a-z0-9]", "", plugin_id.lower())[:15]
    if not ext or is_windows_reserved_name(ext):
        return "nplug"
    return ext


def _validate_target_path(target_path: Path) -> None:
    raw_str = str(target_path)
    if not raw_str or not raw_str.strip():
        raise PluginScaffoldError("invalid_target_path", "Target path must not be empty")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in raw_str):
        raise PluginScaffoldError(
            "invalid_target_path",
            f"Control character rejected in target path: {raw_str!r}",
            {"target": raw_str},
        )
    leaf = target_path.name
    if leaf and (leaf.endswith((" ", ".")) or is_windows_reserved_name(leaf)):
        raise PluginScaffoldError(
            "invalid_target_path",
            f"Unsafe or reserved target name rejected: {leaf!r}",
            {"target": raw_str},
        )


def _assert_outside_engine_repo(target_path: Path, repo_root: Path, *, subject: str) -> None:
    """Enforce ADR-0022: generated external artifacts must stay strictly outside the engine repo."""
    _validate_target_path(target_path)
    if is_symlink_or_junction(target_path):
        raise PluginScaffoldError(
            "target_symlink_rejected",
            f"Target path '{target_path}' must not be a symlink or junction",
            {"target": str(target_path)},
        )
    norm_out = Path(os.path.normcase(os.path.realpath(target_path)))
    norm_repo = Path(os.path.normcase(os.path.realpath(repo_root)))
    if norm_out == norm_repo or norm_out.is_relative_to(norm_repo):
        raise PluginScaffoldError(
            "inside_engine_repo",
            f"Refusing to scaffold {subject} inside NovaEngine repository '{repo_root}' (ADR-0022). "
            "Choose an external output path outside the engine repo.",
            {"target": str(target_path), "repoRoot": str(repo_root), "adr": "ADR-0022"},
        )


def _check_target_dir(out_dir: Path, *, force: bool) -> None:
    _validate_target_path(out_dir)
    if is_symlink_or_junction(out_dir):
        raise PluginScaffoldError(
            "target_symlink_rejected",
            f"Target directory '{out_dir}' must not be a symlink or junction",
            {"outDir": str(out_dir)},
        )
    if out_dir.exists() and not out_dir.is_dir():
        raise PluginScaffoldError(
            "target_not_directory",
            f"Target path '{out_dir}' exists and is not a directory",
            {"outDir": str(out_dir)},
        )
    if out_dir.is_dir() and any(out_dir.iterdir()) and not force:
        raise PluginScaffoldError(
            "non_empty_target_dir",
            f"Target directory '{out_dir}' is not empty. Pass --force to overwrite or choose an empty directory.",
            {"outDir": str(out_dir)},
        )


def _commit_plugin_staged_dir(
    raw_out: Path,
    files_map: dict[str, str],
    *,
    force: bool,
) -> tuple[Path, list[str]]:
    """Stage plugin scaffold files in a sibling temp dir and commit atomically with rollback."""
    assert_no_case_collisions(files_map.keys(), label="plugin scaffold file")
    abs_out = Path(os.path.abspath(raw_out))
    existed_before = abs_out.exists()
    was_empty_dir = existed_before and abs_out.is_dir() and not any(abs_out.iterdir())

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
        created: list[str] = []
        for rel, content in sorted(files_map.items()):
            dst = safe_join(staging_dir, rel, label="plugin scaffold file")
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(content, encoding="utf-8", newline="\n")
            created.append(rel)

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
                raise PluginScaffoldError(
                    "non_empty_target_dir",
                    f"Target directory '{abs_out}' is not empty. Pass --force to overwrite or choose an empty directory.",
                    {"outDir": str(abs_out)},
                )
            resolved_out = abs_out.resolve()
            target_pairs = [
                (
                    rel,
                    safe_join(staging_dir, rel, label="staged plugin file"),
                    safe_join(resolved_out, rel, label="plugin target file"),
                )
                for rel in created
            ]
            backup_dir = Path(tempfile.mkdtemp(prefix=f".{abs_out.name}.backup-", dir=str(parent)))
            backed_up: list[tuple[Path, Path]] = []
            newly_placed: list[Path] = []
            created_subdirs: list[Path] = []
            try:
                for rel, src, dst in target_pairs:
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
                            raise PluginScaffoldError(
                                "target_conflict_directory",
                                f"Refusing to overwrite directory '{dst}' with file '{rel}'",
                                {"path": rel},
                            )
                        bak = safe_join(backup_dir, rel, label="plugin backup file")
                        bak.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(dst, bak)
                        backed_up.append((dst, bak))
                    else:
                        newly_placed.append(dst)
                    os.replace(src, dst)
            except BaseException:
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

        return abs_out.resolve(), sorted(created)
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


def _render_plugin_manifest(
    plugin_id: str,
    display_name: str,
    cmake_target: str,
    file_ext: str,
) -> dict[str, Any]:
    return {
        "schemaVersion": 1,
        "pluginId": plugin_id,
        "displayName": display_name,
        "version": "1.0.0",
        "language": plugin_id,
        "fileExtension": file_ext,
        "entrySymbol": "nova_extension_get_entry",
        "contractSymbol": "nova_extension_get_contract",
        "abi": {
            "major": 1,
            "minMinor": 0,
            "maxMinor": 0,
        },
        "capabilities": {
            "requiredHost": [
                "language_registry",
                "value_api",
                "domain_alloc",
                "state_migration",
                "hot_reload",
                "transactional_upgrade",
            ],
            "optionalHost": [
                "diagnostic_tags",
            ],
            "pluginProvides": [
                "hot_reload",
                "state_migration",
            ],
        },
        "hotUpgrade": {
            "supported": True,
            "snapshotFormatVersion": 1,
            "stateExportHook": "nova_plugin_export_state",
            "stateImportHook": "nova_plugin_import_state",
        },
        "build": {
            "standard": "c99",
            "stl": "forbidden",
            "cmakeTarget": cmake_target,
            "sources": [
                "src/plugin_main.c",
            ],
        },
        "dependencies": [],
    }


def _render_plugin_cmake(
    plugin_id: str,
    cmake_target: str,
    engine_root: Path,
) -> str:
    engine_posix = engine_root.as_posix()
    return f"""cmake_minimum_required(VERSION 3.20)
project({cmake_target} VERSION 1.0.0 LANGUAGES C)

# External NovaEngine C99 native plugin ({plugin_id}) -- zero STL, ABI-decoupled.
set(NOVA_ENGINE_ROOT "{engine_posix}" CACHE PATH "Path to NovaEngine repository root")
set(NOVA_SDK_ROOT "" CACHE PATH "Optional path to unpacked NovaEngine SDK root")
set(NOVA_EXTENSION_INCLUDE_DIR "" CACHE PATH "Directory containing nova_extension_api.h and nova_extension_loader.h")

if(NOT NOVA_EXTENSION_INCLUDE_DIR)
    if(NOVA_SDK_ROOT AND EXISTS "${{NOVA_SDK_ROOT}}/include/extension/nova_extension_api.h")
        set(NOVA_EXTENSION_INCLUDE_DIR "${{NOVA_SDK_ROOT}}/include/extension")
    elseif(EXISTS "${{NOVA_ENGINE_ROOT}}/engine/extension/nova_extension_api.h")
        set(NOVA_EXTENSION_INCLUDE_DIR "${{NOVA_ENGINE_ROOT}}/engine/extension")
    endif()
endif()

if(NOT EXISTS "${{NOVA_EXTENSION_INCLUDE_DIR}}/nova_extension_api.h" OR
   NOT EXISTS "${{NOVA_EXTENSION_INCLUDE_DIR}}/nova_extension_loader.h")
    message(FATAL_ERROR
        "Cannot locate nova_extension_api.h / nova_extension_loader.h. "
        "Pass -DNOVA_EXTENSION_INCLUDE_DIR=<path> or -DNOVA_ENGINE_ROOT=<path>.")
endif()

add_library({cmake_target} SHARED
    src/plugin_main.c
)
target_include_directories({cmake_target} PRIVATE
    "${{NOVA_EXTENSION_INCLUDE_DIR}}"
)
set_target_properties({cmake_target} PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden
    RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin"
)
if(MSVC)
    target_compile_options({cmake_target} PRIVATE /O2 /W4 /WX /utf-8)
else()
    target_compile_options({cmake_target} PRIVATE -O2 -Wall -Wextra -Werror -pedantic)
endif()
"""


def _render_plugin_main_c(plugin_id: str, file_ext: str) -> str:
    return f"""/* NovaEngine External Native Plugin: {plugin_id}
 * Pure ISO C99, zero STL, ABI-decoupled dynamic plugin.
 *
 * Exports:
 *   - nova_extension_get_entry    : Host entry point with NovaPluginContract ABI negotiation
 *   - nova_extension_get_contract : Declares Wave 1 NovaPluginContract ABI range & capabilities
 *   - nova_plugin_export_state    : Live hot-upgrade state snapshot export hook
 *   - nova_plugin_import_state    : Live hot-upgrade state snapshot import hook
 */
#include "nova_extension_api.h"
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PLUGIN_LANGUAGE_NAME "{plugin_id}"
#define PLUGIN_EXTENSION_NAME "{file_ext}"
#define PLUGIN_OWNER_DOMAIN 41u
#define PLUGIN_STATE_MAGIC UINT64_C(0x4E504C5547535431)
#define PLUGIN_SNAP_MAGIC UINT32_C(0x4E505331)
#define PLUGIN_SNAP_VERSION_V1 1u
#define PLUGIN_SNAP_HEADER_SIZE 28u
#define PLUGIN_LABEL_CAPACITY 64u

#define PLUGIN_REQUIRED_HOST_CAPS \\
    (NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_VALUE_API | NOVA_HOST_CAP_DOMAIN_ALLOC | \\
     NOVA_HOST_CAP_STATE_MIGRATION | NOVA_HOST_CAP_HOT_RELOAD | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE)

#define PLUGIN_OPTIONAL_HOST_FEATURES (NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS)

typedef struct PluginRuntime {{
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn trace_fn;
    uint32_t negotiated_abi_minor;
    uint32_t negotiated_optional_features;
}} PluginRuntime;

typedef struct PluginInstanceState {{
    uint64_t magic;
    int64_t counter;
    int64_t accumulator;
    uint32_t label_length;
    uint32_t reserved;
    char label[PLUGIN_LABEL_CAPACITY];
}} PluginInstanceState;

static PluginRuntime g_plugin_runtime;
static NovaLanguageTableV1 g_plugin_table;

static void plugin_fill_contract(NovaPluginContract* out_contract) {{
    memset(out_contract, 0, sizeof(*out_contract));
    out_contract->struct_size = (uint32_t)sizeof(*out_contract);
    out_contract->min_host_abi.major = NOVA_EXT_ABI_MAJOR;
    out_contract->min_host_abi.minor = 0u;
    out_contract->max_host_abi.major = NOVA_EXT_ABI_MAJOR;
    out_contract->max_host_abi.minor = NOVA_EXT_ABI_MINOR;
    out_contract->required_capabilities = PLUGIN_REQUIRED_HOST_CAPS;
    out_contract->optional_features = PLUGIN_OPTIONAL_HOST_FEATURES;
}}

static void write_u32le(uint8_t* dst, uint32_t v) {{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}}

static void write_u64le(uint8_t* dst, uint64_t v) {{
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {{
        dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }}
}}

static uint32_t read_u32le(const uint8_t* src) {{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}}

static uint64_t read_u64le(const uint8_t* src) {{
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {{
        v |= ((uint64_t)src[i]) << (i * 8u);
    }}
    return v;
}}

static int name_eq(const char* a, uint32_t a_len, const char* b) {{
    size_t b_len = strlen(b);
    return a != NULL && a_len == (uint32_t)b_len && memcmp(a, b, b_len) == 0;
}}

static void* plugin_create(void* user_data) {{
    PluginRuntime* rt = (PluginRuntime*)user_data;
    void* mem = NULL;
    PluginInstanceState* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->library_token == NULL) {{
        return NULL;
    }}
    if (rt->alloc_fn(rt->library_token, PLUGIN_OWNER_DOMAIN, (uint32_t)sizeof(PluginInstanceState), 8u,
                     &mem) != NOVA_EXT_OK ||
        mem == NULL) {{
        return NULL;
    }}
    st = (PluginInstanceState*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = PLUGIN_STATE_MAGIC;
    st->counter = 0;
    st->accumulator = 0;
    st->label_length = 2u;
    memcpy(st->label, "v1", 2u);
    return st;
}}

static void plugin_destroy(void* instance, void* user_data) {{
    PluginRuntime* rt = (PluginRuntime*)user_data;
    PluginInstanceState* st = (PluginInstanceState*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != PLUGIN_STATE_MAGIC) {{
        return;
    }}
    st->magic = 0u;
    (void)rt->free_fn(rt->library_token, PLUGIN_OWNER_DOMAIN, instance);
}}

static int32_t plugin_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                           const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {{
    PluginRuntime* rt = (PluginRuntime*)user_data;
    PluginInstanceState* st = (PluginInstanceState*)instance;
    if (rt == NULL || st == NULL || st->magic != PLUGIN_STATE_MAGIC || method_name == NULL ||
        out_result == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    memset(out_result, 0, sizeof(*out_result));

    if (name_eq(method_name, method_len, "accumulate")) {{
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {{
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }}
        st->accumulator += args[0].int_value;
        st->counter += 1;
        if (rt->trace_fn != NULL) {{
            rt->trace_fn(rt->library_token, PLUGIN_LANGUAGE_NAME ".accumulate",
                         (uint32_t)(sizeof(PLUGIN_LANGUAGE_NAME ".accumulate") - 1u));
        }}
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->accumulator;
        return NOVA_EXT_OK;
    }}

    if (name_eq(method_name, method_len, "plugin_version")) {{
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = 1;
        return NOVA_EXT_OK;
    }}

    return NOVA_EXT_ERR_NOT_FOUND;
}}

static int32_t plugin_get(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                          NovaValue* out_value) {{
    PluginRuntime* rt = (PluginRuntime*)user_data;
    PluginInstanceState* st = (PluginInstanceState*)instance;
    if (rt == NULL || st == NULL || st->magic != PLUGIN_STATE_MAGIC || prop_name == NULL ||
        out_value == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    memset(out_value, 0, sizeof(*out_value));

    if (name_eq(prop_name, prop_len, "counter")) {{
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->counter;
        return NOVA_EXT_OK;
    }}
    if (name_eq(prop_name, prop_len, "accumulator")) {{
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->accumulator;
        return NOVA_EXT_OK;
    }}
    if (name_eq(prop_name, prop_len, "label")) {{
        out_value->kind = NOVA_VALUE_KIND_STRING;
        out_value->string_data = st->label;
        out_value->string_length = st->label_length;
        return NOVA_EXT_OK;
    }}
    if (name_eq(prop_name, prop_len, "abi_minor")) {{
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->negotiated_abi_minor;
        return NOVA_EXT_OK;
    }}
    if (name_eq(prop_name, prop_len, "optional_features")) {{
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->negotiated_optional_features;
        return NOVA_EXT_OK;
    }}
    return NOVA_EXT_ERR_NOT_FOUND;
}}

static int32_t plugin_set(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                          const NovaValue* value) {{
    PluginInstanceState* st = (PluginInstanceState*)instance;
    (void)user_data;
    if (st == NULL || st->magic != PLUGIN_STATE_MAGIC || prop_name == NULL || value == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    if (name_eq(prop_name, prop_len, "accumulator") && value->kind == NOVA_VALUE_KIND_INT64) {{
        st->accumulator = value->int_value;
        return NOVA_EXT_OK;
    }}
    if (name_eq(prop_name, prop_len, "label") && value->kind == NOVA_VALUE_KIND_STRING) {{
        if (value->string_length > PLUGIN_LABEL_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {{
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }}
        memset(st->label, 0, sizeof(st->label));
        if (value->string_length > 0u) {{
            memcpy(st->label, value->string_data, value->string_length);
        }}
        st->label_length = value->string_length;
        return NOVA_EXT_OK;
    }}
    return NOVA_EXT_ERR_NOT_FOUND;
}}

static int32_t plugin_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                               uint32_t* out_written) {{
    PluginInstanceState* st = (PluginInstanceState*)instance;
    uint32_t needed;
    (void)user_data;
    if (st == NULL || st->magic != PLUGIN_STATE_MAGIC || out_written == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    needed = PLUGIN_SNAP_HEADER_SIZE + st->label_length;
    *out_written = needed;
    if (out_bytes == NULL || out_capacity < needed) {{
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }}
    write_u32le(out_bytes + 0u, PLUGIN_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, PLUGIN_SNAP_VERSION_V1);
    write_u64le(out_bytes + 8u, (uint64_t)st->counter);
    write_u64le(out_bytes + 16u, (uint64_t)st->accumulator);
    write_u32le(out_bytes + 24u, st->label_length);
    if (st->label_length > 0u) {{
        memcpy(out_bytes + PLUGIN_SNAP_HEADER_SIZE, st->label, st->label_length);
    }}
    return NOVA_EXT_OK;
}}

static int32_t plugin_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {{
    PluginInstanceState* st = (PluginInstanceState*)instance;
    uint32_t magic;
    uint32_t version;
    uint32_t label_len;
    (void)user_data;
    if (st == NULL || st->magic != PLUGIN_STATE_MAGIC || bytes == NULL ||
        byte_count < PLUGIN_SNAP_HEADER_SIZE) {{
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }}
    magic = read_u32le(bytes + 0u);
    version = read_u32le(bytes + 4u);
    label_len = read_u32le(bytes + 24u);
    if (magic != PLUGIN_SNAP_MAGIC || version != PLUGIN_SNAP_VERSION_V1 ||
        label_len > PLUGIN_LABEL_CAPACITY || byte_count != PLUGIN_SNAP_HEADER_SIZE + label_len) {{
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }}
    st->counter = (int64_t)read_u64le(bytes + 8u);
    st->accumulator = (int64_t)read_u64le(bytes + 16u);
    memset(st->label, 0, sizeof(st->label));
    if (label_len > 0u) {{
        memcpy(st->label, bytes + PLUGIN_SNAP_HEADER_SIZE, label_len);
    }}
    st->label_length = label_len;
    return NOVA_EXT_OK;
}}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_contract(NovaPluginContract* out_contract) {{
    if (out_contract == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    plugin_fill_contract(out_contract);
    return NOVA_EXT_OK;
}}

/* Live hot-upgrade state snapshot export hook (matches NovaUpgradeExportStateFn). */
NOVA_EXTENSION_EXPORT int32_t nova_plugin_export_state(const NovaLanguageTableV1* v1_table,
                                                       void* v1_instance, const char* language_name,
                                                       uint32_t language_len, uint8_t* out_bytes,
                                                       uint32_t out_capacity, uint32_t* out_written,
                                                       void* user_data) {{
    (void)language_name;
    (void)language_len;
    (void)user_data;
    if (v1_table == NULL || v1_table->snapshot == NULL || v1_instance == NULL || out_written == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    return v1_table->snapshot(v1_instance, v1_table->user_data, out_bytes, out_capacity, out_written);
}}

/* Live hot-upgrade state snapshot import hook (matches NovaUpgradeImportStateFn). */
NOVA_EXTENSION_EXPORT int32_t nova_plugin_import_state(const NovaLanguageTableV1* v2_table,
                                                       void* v2_instance, const char* language_name,
                                                       uint32_t language_len, const uint8_t* bytes,
                                                       uint32_t byte_count, void* user_data) {{
    (void)language_name;
    (void)language_len;
    (void)user_data;
    if (v2_table == NULL || v2_table->restore == NULL || v2_instance == NULL || bytes == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    return v2_table->restore(v2_instance, v2_table->user_data, bytes, byte_count);
}}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info) {{
    NovaPluginContract contract;
    NovaLanguageRegisterFn register_fn;
    NovaProcFn raw_proc;

    if (init_info == NULL || init_info->get_proc_address == NULL) {{
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }}
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {{
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }}

    /* Negotiate ABI version range against this plugin's Wave 1 NovaPluginContract. */
    plugin_fill_contract(&contract);
    if (init_info->abi_major < contract.min_host_abi.major ||
        init_info->abi_major > contract.max_host_abi.major) {{
        return NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
    }}
    if (init_info->abi_minor < contract.min_host_abi.minor ||
        init_info->abi_minor > contract.max_host_abi.minor) {{
        return NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED;
    }}

    memset(&g_plugin_runtime, 0, sizeof(g_plugin_runtime));
    g_plugin_runtime.library_token = init_info->library_token;
    g_plugin_runtime.negotiated_abi_minor = init_info->abi_minor;
    if (init_info->struct_size >= (uint32_t)sizeof(NovaExtensionInitInfo)) {{
        g_plugin_runtime.negotiated_optional_features =
            init_info->host_features & contract.optional_features;
    }}

    raw_proc = init_info->get_proc_address("nova_language_register_v1");
    if (raw_proc == NULL) {{
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }}
    memcpy(&register_fn, &raw_proc, sizeof(register_fn));

    raw_proc = init_info->get_proc_address("nova_alloc_v1");
    if (raw_proc == NULL) {{
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }}
    memcpy(&g_plugin_runtime.alloc_fn, &raw_proc, sizeof(g_plugin_runtime.alloc_fn));

    raw_proc = init_info->get_proc_address("nova_free_v1");
    if (raw_proc == NULL) {{
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }}
    memcpy(&g_plugin_runtime.free_fn, &raw_proc, sizeof(g_plugin_runtime.free_fn));

    raw_proc = init_info->get_proc_address("nova_report_error_v1");
    if (raw_proc != NULL) {{
        memcpy(&g_plugin_runtime.report_fn, &raw_proc, sizeof(g_plugin_runtime.report_fn));
    }}
    raw_proc = init_info->get_proc_address("nova_debug_trace_v1");
    if (raw_proc != NULL) {{
        memcpy(&g_plugin_runtime.trace_fn, &raw_proc, sizeof(g_plugin_runtime.trace_fn));
    }}

    memset(&g_plugin_table, 0, sizeof(g_plugin_table));
    g_plugin_table.struct_size = (uint32_t)sizeof(g_plugin_table);
    g_plugin_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_plugin_table.abi_minor = init_info->abi_minor;
    g_plugin_table.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    g_plugin_table.language_name = PLUGIN_LANGUAGE_NAME;
    g_plugin_table.language_name_len = (uint32_t)(sizeof(PLUGIN_LANGUAGE_NAME) - 1u);
    g_plugin_table.extension = PLUGIN_EXTENSION_NAME;
    g_plugin_table.extension_len = (uint32_t)(sizeof(PLUGIN_EXTENSION_NAME) - 1u);
    g_plugin_table.user_data = &g_plugin_runtime;
    g_plugin_table.create = plugin_create;
    g_plugin_table.destroy = plugin_destroy;
    g_plugin_table.call = plugin_call;
    g_plugin_table.get = plugin_get;
    g_plugin_table.set = plugin_set;
    g_plugin_table.snapshot = plugin_snapshot;
    g_plugin_table.restore = plugin_restore;

    return register_fn(init_info->library_token, &g_plugin_table);
}}
"""


def _render_plugin_readme(
    plugin_id: str,
    display_name: str,
    cmake_target: str,
    engine_root: Path,
) -> str:
    engine_posix = engine_root.as_posix()
    return f"""# {display_name} (`{plugin_id}`)

External NovaEngine C99 native dynamic plugin scaffolded outside the engine repository (ADR-0022).

## Layout

- `plugin.manifest.json` - Plugin identity, Wave 1 `NovaPluginContract` ABI range, required host capabilities, and hot-upgrade hook metadata
- `CMakeLists.txt` - Standalone ISO C99 shared library build (zero STL, strict warnings)
- `src/plugin_main.c` - Exports `nova_extension_get_entry`, `nova_extension_get_contract`, `nova_plugin_export_state`, and `nova_plugin_import_state`

## Building

```sh
cmake -S . -B build -DNOVA_ENGINE_ROOT="{engine_posix}"
cmake --build build --config Release
```

Or against an unpacked NovaEngine SDK:

```sh
cmake -S . -B build -DNOVA_SDK_ROOT="/path/to/nova-sdk"
cmake --build build --config Release
```

The built shared library (`{cmake_target}.dll` / `lib{cmake_target}.so` / `lib{cmake_target}.dylib`)
is placed under `build/bin/`.

## Live Hot-Upgrade Contract

1. The host resolves `nova_extension_get_contract` and negotiates `NovaPluginContract` against `NovaExtensionHostProfile`.
2. `NovaDynamicPlugin_LoadIntoSlot` loads the library and invokes `nova_extension_get_entry`.
3. `NovaDynamicPlugin_UpgradeInHost` exports live state via `nova_plugin_export_state` (`NovaLanguageTableV1.snapshot`),
   stages the candidate library, imports state via `nova_plugin_import_state` (`NovaLanguageTableV1.restore`), and
   atomically commits or rolls back with zero leaked OS handles.
"""


def scaffold_plugin(
    out_dir: Path,
    *,
    plugin_id: str,
    force: bool = False,
    repo_root: Path | None = None,
) -> dict[str, Any]:
    """Scaffold a buildable external C99 native NovaEngine plugin project."""
    valid_id = validate_plugin_id(plugin_id)
    display_name = _derive_display_name(valid_id)
    cmake_target = _derive_cmake_target(valid_id)
    file_ext = _derive_file_extension(valid_id)
    engine_root = (repo_root or REPO_ROOT).resolve()

    raw_out = Path(out_dir)
    _assert_outside_engine_repo(raw_out, engine_root, subject="native plugin project")
    _check_target_dir(raw_out, force=force)

    manifest_obj = _render_plugin_manifest(valid_id, display_name, cmake_target, file_ext)
    files_map: dict[str, str] = {
        "plugin.manifest.json": json.dumps(manifest_obj, indent=2, ensure_ascii=False) + "\n",
        "CMakeLists.txt": _render_plugin_cmake(valid_id, cmake_target, engine_root),
        "src/plugin_main.c": _render_plugin_main_c(valid_id, file_ext),
        "README.md": _render_plugin_readme(valid_id, display_name, cmake_target, engine_root),
    }

    try:
        resolved_out, created = _commit_plugin_staged_dir(raw_out, files_map, force=force)
    except PathTraversalError as exc:
        raise PluginScaffoldError("path_traversal_rejected", str(exc), {"outDir": str(raw_out)}) from exc

    return {
        "ok": True,
        "pluginId": valid_id,
        "displayName": display_name,
        "cmakeTarget": cmake_target,
        "entrySymbol": "nova_extension_get_entry",
        "contractSymbol": "nova_extension_get_contract",
        "abi": {"major": 1, "minMinor": 0, "maxMinor": 0},
        "outDir": str(resolved_out),
        "files": sorted(created),
        "nextSteps": [
            f'cmake -S "{resolved_out}" -B "{resolved_out / "build"}" -DNOVA_ENGINE_ROOT="{engine_root.as_posix()}"',
            f'cmake --build "{resolved_out / "build"}" --config Release',
        ],
    }


def format_plugin_scaffold_report(result: dict[str, Any]) -> str:
    """Format a concise human-readable summary of a scaffolded C99 native plugin."""
    lines = [
        f"Scaffolded NovaEngine C99 native plugin '{result['displayName']}' "
        f"(pluginId={result['pluginId']}, target={result['cmakeTarget']})",
        f"Location: {result['outDir']}",
        f"Entry symbol: {result['entrySymbol']} (ABI v{result['abi']['major']}.{result['abi']['minMinor']}..{result['abi']['maxMinor']})",
        f"Files created ({len(result['files'])}):",
    ]
    for rel in result["files"]:
        lines.append(f"  - {rel}")
    lines.append("Next steps:")
    for cmd in result["nextSteps"]:
        lines.append(f"  {cmd}")
    return "\n".join(lines)


def _resolve_optional_vfx_cli(explicit: Path | None, env: dict[str, str]) -> Path | None:
    """Resolve explicit or environment-configured nova_vfx_cook_cli without failing if absent."""
    if explicit is not None:
        return resolve_effect_compiler(explicit, env)
    if env.get("NOVA_VFX_COOK_CLI", "").strip():
        return resolve_effect_compiler(None, env)
    discovered = shutil.which("nova_vfx_cook_cli", path=env.get("PATH", ""))
    if discovered:
        cand = Path(discovered)
        if cand.is_file() and not cand.is_symlink():
            return cand.resolve()
    return None


def get_vfx_preset_json(preset: str) -> str:
    """Return the deterministic pure-Python Schema-2 JSON text for a Wave 3 VFX preset."""
    if not isinstance(preset, str) or preset not in _VFX_PRESET_JSON:
        raise PluginScaffoldError(
            "invalid_vfx_preset",
            f"Unknown VFX preset {preset!r} (expected one of {', '.join(VFX_PRESETS)})",
            {"preset": preset, "supportedPresets": list(VFX_PRESETS)},
        )
    return _VFX_PRESET_JSON[preset]


def init_vfx_preset(
    out_file: Path,
    *,
    preset: str,
    force: bool = False,
    effect_compiler: Path | None = None,
    repo_root: Path | None = None,
    env: dict[str, str] | None = None,
) -> dict[str, Any]:
    """Generate a Wave 3 Schema-2 VFX preset file outside the NovaEngine repository."""
    if not isinstance(preset, str) or preset not in _VFX_PRESET_JSON:
        raise PluginScaffoldError(
            "invalid_vfx_preset",
            f"Unknown VFX preset {preset!r} (expected one of {', '.join(VFX_PRESETS)})",
            {"preset": preset, "supportedPresets": list(VFX_PRESETS)},
        )

    engine_root = (repo_root or REPO_ROOT).resolve()
    raw_out = Path(out_file)
    _assert_outside_engine_repo(raw_out, engine_root, subject="VFX preset file")

    if raw_out.exists():
        if raw_out.is_dir():
            raise PluginScaffoldError(
                "target_is_directory",
                f"Target output path '{raw_out}' is an existing directory; pass a file path (e.g. effect.effect.json)",
                {"outFile": str(raw_out)},
            )
        if not force:
            raise PluginScaffoldError(
                "target_file_exists",
                f"Target file '{raw_out}' already exists. Pass --force to overwrite.",
                {"outFile": str(raw_out)},
            )

    active_env = dict(os.environ if env is None else env)
    try:
        resolved_cli = _resolve_optional_vfx_cli(effect_compiler, active_env)
    except BakerBridgeError as exc:
        raise PluginScaffoldError(exc.code, exc.message, exc.details) from exc

    raw_out.parent.mkdir(parents=True, exist_ok=True)
    resolved_out = raw_out.resolve()

    fd, tmp_name = tempfile.mkstemp(prefix=f".{resolved_out.name}.tmp-", dir=str(resolved_out.parent))
    os.close(fd)
    tmp_path = Path(tmp_name)
    generator = "python_fallback"
    try:
        if resolved_cli is not None:
            try:
                proc = subprocess.run(
                    [str(resolved_cli), "init-preset", preset, "--out", str(tmp_path)],
                    env=active_env,
                    shell=False,
                    stdin=subprocess.DEVNULL,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=30,
                    check=False,
                )
            except (OSError, subprocess.TimeoutExpired) as exc:
                if effect_compiler is not None:
                    raise PluginScaffoldError(
                        "vfx_cli_failed",
                        f"nova_vfx_cook_cli init-preset failed: {exc}",
                        {"effectCompiler": str(resolved_cli), "preset": preset},
                    ) from exc
                proc = None

            if proc is not None:
                if proc.returncode == 0 and tmp_path.is_file() and tmp_path.stat().st_size > 0:
                    generator = "nef1_cook_cli"
                elif effect_compiler is not None:
                    err_msg = proc.stderr.decode("utf-8", errors="replace").strip()
                    raise PluginScaffoldError(
                        "vfx_cli_failed",
                        f"nova_vfx_cook_cli init-preset exited with code {proc.returncode}: {err_msg}",
                        {"effectCompiler": str(resolved_cli), "preset": preset, "returncode": proc.returncode},
                    )

        if generator == "python_fallback":
            tmp_path.write_text(_VFX_PRESET_JSON[preset], encoding="utf-8", newline="\n")

        written_bytes = tmp_path.read_bytes()
        doc = json.loads(written_bytes.decode("utf-8"))
        os.replace(tmp_path, resolved_out)
    except BaseException:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise
    cli_rel = (engine_root / "tools" / "project_builder" / "nova_build.py").as_posix()

    return {
        "ok": True,
        "preset": preset,
        "schema": doc.get("schema", 2),
        "assetGuid": doc.get("assetGuid", ""),
        "emitterCount": len(doc.get("emitters", [])),
        "generator": generator,
        "effectCompiler": str(resolved_cli) if resolved_cli is not None and generator == "nef1_cook_cli" else None,
        "outFile": str(resolved_out),
        "bytes": len(written_bytes),
        "sha256": sha256_hex(written_bytes),
        "nextSteps": [
            f'python -B "{cli_rel}" vfx-preflight --effect "{resolved_out}" --json',
        ],
    }


def format_vfx_init_report(result: dict[str, Any]) -> str:
    """Format a concise human-readable summary of a generated VFX preset."""
    lines = [
        f"Generated NovaEngine Schema-{result['schema']} VFX preset '{result['preset']}' "
        f"(generator={result['generator']}, emitters={result['emitterCount']})",
        f"Output: {result['outFile']} ({result['bytes']} bytes, assetGuid={result['assetGuid']})",
        "Next steps:",
    ]
    for cmd in result["nextSteps"]:
        lines.append(f"  {cmd}")
    return "\n".join(lines)
