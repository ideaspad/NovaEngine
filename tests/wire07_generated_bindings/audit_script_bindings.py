#!/usr/bin/env python3
"""CORE-27 Scriptable API Coverage, Type-Width, Layout, Optional & Error-Code Auditor.

Audits the formal scriptable C++ contract (`engine/runtime_2d/script_world_api.hpp`)
against:
  * Interpreter daScript bridge (`engine/runtime_2d/script_bridge_das.cpp`)
  * Web/Native NanoAOT module & host (`templates/web/runtime2d_nano_aot_module.das`,
    `templates/web/runtime2d_nano_aot_host.cpp.tmpl`)
  * Runtime script world & presentation commit implementations
    (`engine/runtime_2d/runtime_script_world.cpp`,
     `engine/runtime_2d/runtime_presentation_commands.cpp`)
  * Error-code enums (`engine/foundation/sequence/error.hpp`,
    `engine/runtime_2d/presentation/contract/tickets.hpp`)
  * Input / project builder ID contracts (`engine/input/input_router.hpp`,
    `tools/project_builder/nova_builder/action_map.py`)
  * Binding generator & schema gate (`tools/binding_generator/generate.py`,
    `tools/binding_generator/export_schema.py`,
    `tools/binding_generator/presentation_ops.py`)

Exits 0 in report mode (default) or non-zero under `--strict` whenever any
width truncation, layout mismatch, optional ambiguity, error-code gap, or
missing formal API is detected. Use `--self-test` to verify negative controls
(wrong layout, width truncation, missing API, error/optional drift) and the
patched positive control cleanly in an isolated temp directory.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import re
import tempfile
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
DEFAULT_REPO = HERE.parents[1]


@dataclass(frozen=True)
class Finding:
    findingId: str
    category: str  # WIDTH_TRUNCATION | LAYOUT_MISMATCH | OPTIONAL_AMBIGUITY | ERROR_CODE_GAP | MISSING_API | BRIDGE_PARITY_DRIFT | GENERATOR_GAP
    severity: str  # P0 | P1 | P2
    routedCore: str
    symbol: str
    expected: str
    actual: str
    locations: list[str]
    detail: str


@dataclass(frozen=True)
class CoverageRow:
    group: str
    cppMethod: str
    cppReturn: str
    cppParams: str
    interpExposed: bool
    nanoExposed: bool
    bridgeSymbols: list[str]
    status: str  # BOUND_OK | BOUND_DEFECT | MISSING | CPP_HANDLE_COUNTERPART | HOST_PLUMBING
    routedCore: str
    notes: str


def _line_of_offset(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _find_line(text: str, pattern: str, flags: int = 0) -> int | None:
    m = re.search(pattern, text, flags)
    return _line_of_offset(text, m.start()) if m is not None else None


def _read_text(repo: Path, rel: str) -> str:
    p = repo / rel
    if not p.is_file():
        return ""
    return p.read_text(encoding="utf-8", errors="replace")


def parse_cpp_enum_values(text: str, enum_name: str) -> list[tuple[str, int]]:
    m = re.search(rf"enum\s+class\s+{re.escape(enum_name)}\b[^{{]*\{{(.*?)\}};", text, re.S)
    if m is None:
        return []
    body = re.sub(r"//[^\n]*", "", m.group(1))
    out: list[tuple[str, int]] = []
    next_val = 0
    for raw in body.split(","):
        item = raw.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = [x.strip() for x in item.split("=", 1)]
            expr_clean = re.sub(r"[uUlL]+$", "", expr)
            val = int(expr_clean, 0)
            next_val = val + 1
            out.append((name, val))
        else:
            out.append((item, next_val))
            next_val += 1
    return out


def parse_interp_bridge(bridge_txt: str) -> tuple[dict[str, dict[str, Any]], dict[str, int]]:
    externs = re.findall(
        r'das::addExtern<DAS_BIND_FUN\((\w+)\)>\(\*this,\s*lib,\s*"([a-z0-9_]+)"',
        bridge_txt,
    )
    funcs: dict[str, dict[str, Any]] = {}
    for cpp_fn, das_name in externs:
        m = re.search(rf"([^\n;{{}}]+?)\b{re.escape(cpp_fn)}\s*\(([^)]*)\)\s*\{{", bridge_txt, re.S)
        if m is None:
            funcs[das_name] = {
                "cppFn": cpp_fn,
                "returnRaw": "NOT_FOUND",
                "paramsRaw": "",
                "returnDas": "unknown",
                "paramDas": [],
                "line": 0,
                "body": "",
            }
            continue
        ret_raw = " ".join(m.group(1).strip().split())
        ret_raw = re.sub(r"^(\[\[nodiscard\]\]\s*)?(static\s+|inline\s+)?", "", ret_raw).strip()
        params_raw = " ".join(m.group(2).strip().split())
        line = _line_of_offset(bridge_txt, m.start())
        body = _extract_brace_block(bridge_txt, m.end() - 1)
        funcs[das_name] = {
            "cppFn": cpp_fn,
            "returnRaw": ret_raw,
            "paramsRaw": params_raw,
            "returnDas": _cpp_type_to_das(ret_raw),
            "paramDas": _parse_cpp_params_to_das(params_raw),
            "line": line,
            "body": body,
        }
    consts = {
        k: int(v)
        for k, v in re.findall(
            r'das::addConstant<int32_t>\(\*this,\s*"([A-Z0-9_]+)",\s*(-?\d+)\)',
            bridge_txt,
        )
    }
    return funcs, consts


def _extract_brace_block(text: str, open_brace_idx: int) -> str:
    depth = 0
    for idx in range(open_brace_idx, len(text)):
        ch = text[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace_idx : idx + 1]
    return ""


def _cpp_type_to_das(t: str) -> str:
    t = t.replace("const ", "").replace("&", "").strip()
    if t.endswith("ScriptWorldBridgeCtx") or t.endswith("ScriptStepCtx"):
        return "CTX"
    mapping = {
        "void": "void",
        "bool": "bool",
        "int32_t": "int",
        "int": "int",
        "uint32_t": "uint",
        "int64_t": "int64",
        "uint64_t": "uint64",
        "float": "float",
        "double": "double",
    }
    if t in mapping:
        return mapping[t]
    if "char*" in t or "char *" in t:
        return "string"
    if "das::Context*" in t or "das::LineInfoArg*" in t:
        return "DAS_INTERNAL"
    return t


def _parse_cpp_params_to_das(pstr: str) -> list[str]:
    if not pstr.strip():
        return []
    out: list[str] = []
    for part in pstr.split(","):
        part = part.strip().split("=")[0].strip()
        if not part:
            continue
        m = re.match(r"(.+?)[\s*&]+(\w+)$", part)
        ty = part[: m.start(2)].strip() if m else part
        dt = _cpp_type_to_das(ty)
        if dt != "DAS_INTERNAL":
            out.append(dt)
    return out


def parse_nano_module(nano_txt: str) -> tuple[dict[str, dict[str, Any]], dict[str, int]]:
    funcs: dict[str, dict[str, Any]] = {}
    for m in re.finditer(
        r"^def\s+public\s+([a-z0-9_]+)\s*\(([^)]*)\)\s*(?::\s*([^\s{]+))?\s*\{",
        nano_txt,
        re.M,
    ):
        name = m.group(1)
        params_raw = " ".join(m.group(2).strip().split())
        ret_das = (m.group(3) or "void").strip()
        line = _line_of_offset(nano_txt, m.start())
        body = _extract_brace_block(nano_txt, m.end() - 1)
        param_das: list[str] = []
        for part in params_raw.split(";"):
            part = part.strip()
            if not part or ":" not in part:
                continue
            _, rhs = part.split(":", 1)
            ty = rhs.strip()
            if "Runtime2DWorldCtx" in ty or "Runtime2DStepCtx" in ty:
                ty = "CTX"
            param_das.append(ty)
        funcs[name] = {
            "returnDas": ret_das,
            "paramDas": param_das,
            "paramsRaw": params_raw,
            "line": line,
            "body": body,
        }
    consts = {
        k: int(v)
        for k, v in re.findall(r"^\s*let\s+public\s+([A-Z0-9_]+)\s*=\s*(-?\d+)\s*$", nano_txt, re.M)
    }
    return funcs, consts


def parse_iscript_world_methods(api_txt: str) -> list[dict[str, Any]]:
    m = re.search(r"class\s+IScriptWorldContext\s*\{(.*?)protected:", api_txt, re.S)
    if m is None:
        return []
    cls_start = m.start(1)
    cls_body = m.group(1)
    # Strip line comments while preserving line count
    cls_nocomment = re.sub(r"//[^\n]*", "", cls_body)
    # Remove nested struct bodies while preserving newlines
    def _blank_struct(match: re.Match[str]) -> str:
        return "\n" * match.group(0).count("\n")

    cls_clean = re.sub(r"struct\s+\w+\s*\{[^}]*\};", _blank_struct, cls_nocomment, flags=re.S)
    methods: list[dict[str, Any]] = []
    # Match declarations ending in `= 0;` or `{`
    pat = re.compile(
        r"(?:\[\[nodiscard\]\]\s*)?(virtual\s+)?([A-Za-z0-9_:<>,\s*&]+?)\s+(\w+)\s*\(([^)]*)\)\s*(const\s*)?(noexcept\s*)?(=\s*0\s*;|\{)"
    )
    skip = {"IScriptWorldContext", "if", "return", "switch", "for", "while", "Make", "Failure", "Success", "static_assert"}
    for mm in pat.finditer(cls_clean):
        name = mm.group(3)
        if name in skip:
            continue
        ret = " ".join(mm.group(2).strip().split())
        if ret.startswith("return") or ret.startswith("else") or ret == "":
            continue
        params = " ".join(mm.group(4).strip().split())
        line = _line_of_offset(api_txt, cls_start + mm.start())
        methods.append(
            {
                "name": name,
                "virtual": bool(mm.group(1)),
                "return": ret,
                "params": params,
                "line": line,
            }
        )
    return methods


def check_layout_compatibility(baseline_schema: dict[str, Any], candidate_schema: dict[str, Any]) -> list[str]:
    """Pinpoint size, alignment, and triviallyRelocatable layout drift between two schemas."""
    errors: list[str] = []
    cand_by_guid = {str(t.get("guid")): t for t in candidate_schema.get("types", [])}
    for bt in baseline_schema.get("types", []):
        guid = str(bt.get("guid"))
        name = str(bt.get("name", "<unknown>"))
        ct = cand_by_guid.get(guid)
        if ct is None:
            continue
        b_size = int(bt.get("size", 0))
        c_size = int(ct.get("size", 0))
        b_align = int(bt.get("alignment", 0))
        c_align = int(ct.get("alignment", 0))
        b_reloc = bool(bt.get("triviallyRelocatable", False))
        c_reloc = bool(ct.get("triviallyRelocatable", False))
        if c_size != b_size or c_align != b_align or c_reloc != b_reloc:
            errors.append(
                f"LAYOUT_MISMATCH type '{name}' (guid={guid}): "
                f"expected size={b_size} alignment={b_align} triviallyRelocatable={b_reloc}, "
                f"got size={c_size} alignment={c_align} triviallyRelocatable={c_reloc}"
            )
    return errors


# Explicit classification of IScriptWorldContext methods into functional groups and expected dual-bridge mappings.
_METHOD_META: dict[str, tuple[str, list[str], str]] = {
    # Group 1: Step, Input, Pointer, UI Events, RNG
    "StepInfo": ("Group 1: Step/Input/RNG", ["world_key", "world_sim_tick", "world_fixed_dt", "world_level_id", "world_script_version", "world_is_reset_phase", "world_is_paused", "world_viewport_width", "world_viewport_height", "world_dpr"], "BOUND"),
    "ReadAction": ("Group 1: Step/Input/RNG", ["read_action_x", "read_action_y", "read_action_held", "read_action_just_pressed", "read_action_just_released", "read_action_buffered"], "BOUND"),
    "DeclaredActionCount": ("Group 1: Step/Input/RNG", [], "MISSING"),
    "ReadActionAt": ("Group 1: Step/Input/RNG", [], "MISSING"),
    "IsKeyHeld": ("Group 1: Step/Input/RNG", ["is_key_held"], "BOUND"),
    "ActivePointerCount": ("Group 1: Step/Input/RNG", ["active_pointer_count"], "BOUND"),
    "ReadPointer": ("Group 1: Step/Input/RNG", ["pointer_id", "pointer_logical_x", "pointer_logical_y", "pointer_world_x", "pointer_world_y", "pointer_wheel_x", "pointer_wheel_y", "pointer_primary_down", "pointer_primary_just_pressed", "pointer_secondary_down", "pointer_secondary_just_pressed", "pointer_middle_down", "pointer_hovered", "pointer_is_touch", "pointer_active"], "BOUND"),
    "UiActionEventCount": ("Group 1: Step/Input/RNG", ["ui_action_event_count"], "BOUND"),
    "ReadUiActionEvent": ("Group 1: Step/Input/RNG", ["ui_action_event_sequence", "ui_action_event_id", "ui_action_event_window", "ui_action_event_name", "ui_action_event_source", "ui_action_event_arg"], "BOUND"),
    "NextRandomU32": ("Group 1: Step/Input/RNG", ["next_random_u32"], "BOUND"),
    "NextRandomFloat01": ("Group 1: Step/Input/RNG", ["next_random_float01"], "BOUND"),
    "CurrentRngState": ("Group 1: Step/Input/RNG", ["current_rng_state"], "BOUND"),
    "CurrentRngIncrement": ("Group 1: Step/Input/RNG", [], "HOST_PLUMBING"),
    # Group 2: Scene & Entities
    "EntityCount": ("Group 2: Scene/Entities", ["entity_count"], "BOUND"),
    "EntityCapacity": ("Group 2: Scene/Entities", ["entity_capacity"], "BOUND"),
    "FindEntityByUuid": ("Group 2: Scene/Entities", ["find_entity_index_by_uuid"], "BOUND"),
    "ReadEntity": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "ReadEntityAt": ("Group 2: Scene/Entities", ["entity_uuid_hi", "entity_uuid_lo", "entity_parent_uuid_hi", "entity_parent_uuid_lo", "entity_kind", "entity_flags", "entity_local_x", "entity_local_y", "entity_local_rotation", "entity_local_scale_x", "entity_local_scale_y", "entity_world_x", "entity_world_y", "entity_world_rotation", "entity_vx", "entity_vy", "entity_width", "entity_height", "entity_hp", "entity_custom", "entity_alive"], "BOUND"),
    "QueueSpawnEntity": ("Group 2: Scene/Entities", ["queue_spawn_entity"], "BOUND"),
    "QueueDestroyEntity": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueDestroyEntityByUuid": ("Group 2: Scene/Entities", ["queue_destroy_entity_by_uuid"], "BOUND"),
    "QueueSetParent": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetParentByUuid": ("Group 2: Scene/Entities", ["queue_set_parent_by_uuid"], "BOUND"),
    "QueueSetLocalTransform": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetLocalTransformByUuid": ("Group 2: Scene/Entities", ["queue_set_local_transform_by_uuid"], "BOUND"),
    "QueueSetEntityProps": ("Group 2: Scene/Entities", [], "CPP_HANDLE_COUNTERPART"),
    "QueueSetEntityPropsByUuid": ("Group 2: Scene/Entities", ["queue_set_entity_props_by_uuid"], "BOUND"),
    # Group 3: Presentation & Feedback
    "StageSpriteVisual": ("Group 3: Presentation/Legacy", [], "CPP_HANDLE_COUNTERPART"),
    "StageSpriteVisualByUuid": ("Group 3: Presentation/Legacy", ["stage_sprite_visual_by_uuid", "stage_sprite_uv_visual_by_uuid"], "BOUND"),
    "StageCameraRequest": ("Group 3: Presentation/Legacy", ["stage_camera_request"], "BOUND"),
    "StageVfxEvent": ("Group 3: Presentation/Legacy", ["stage_vfx_event"], "BOUND"),
    # Group 4: Persistent Fields, UI & Locale
    "ScriptTypeGuid": ("Group 4: Fields/UI/Locale", ["script_type_guid"], "BOUND"),
    "ReadFieldI64": ("Group 4: Fields/UI/Locale", ["read_field_i64"], "BOUND"),
    "WriteFieldI64": ("Group 4: Fields/UI/Locale", ["write_field_i64"], "BOUND"),
    "ReadFieldF64": ("Group 4: Fields/UI/Locale", ["read_field_f64"], "BOUND"),
    "WriteFieldF64": ("Group 4: Fields/UI/Locale", ["write_field_f64"], "BOUND"),
    "ReadFieldBool": ("Group 4: Fields/UI/Locale", ["read_field_bool"], "BOUND"),
    "WriteFieldBool": ("Group 4: Fields/UI/Locale", ["write_field_bool"], "BOUND"),
    "StageUiBindInt32": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_i32"], "BOUND"),
    "StageUiBindFloat32": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_f32"], "BOUND"),
    "StageUiBindBool": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_bool"], "BOUND"),
    "StageUiBindText": ("Group 4: Fields/UI/Locale", ["stage_ui_bind_text"], "BOUND"),
    "StageUiWindowCommand": ("Group 4: Fields/UI/Locale", ["stage_ui_push_window", "stage_ui_pop_window", "stage_ui_close_window", "stage_ui_pop_to_window"], "BOUND"),
    "StageLocaleSwitch": ("Group 4: Fields/UI/Locale", ["stage_locale_switch"], "BOUND"),
    "ActiveLocaleTag": ("Group 4: Fields/UI/Locale", ["active_locale_tag"], "BOUND"),
    "ResolveLocalizedText": ("Group 4: Fields/UI/Locale", ["resolve_localized_text"], "BOUND"),
    # Group 5: Lifecycle & Error Latch
    "RequestLevelSwitch": ("Group 5: Lifecycle/Latch", ["request_level_switch"], "BOUND"),
    "RequestRestart": ("Group 5: Lifecycle/Latch", ["request_restart"], "BOUND"),
    "RequestSetPaused": ("Group 5: Lifecycle/Latch", ["request_set_paused"], "BOUND"),
    "HasPendingLifecycleRequest": ("Group 5: Lifecycle/Latch", ["has_pending_lifecycle_request"], "BOUND"),
    "ErrorLatch": ("Group 5: Lifecycle/Latch", ["has_error_latch"], "BOUND"),
    "LatchScriptFault": ("Group 5: Lifecycle/Latch", [], "HOST_PLUMBING"),
    # Group 6: Unified Presentation Ops & Receipts (P21)
    "StagePresentationCommand": ("Group 6: Presentation/P21", ["pres_prefab_prewarm", "pres_prefab_instantiate", "pres_spine_play_track", "pres_spine_set_skin", "pres_spine_bind_socket", "pres_spine_split_slot", "pres_effect_play", "pres_effect_burst", "pres_time_subscribe"], "BOUND"),
    "ActivePresentationReceiptCount": ("Group 6: Presentation/P21", [], "MISSING"),
    "ReadActivePresentationReceiptAt": ("Group 6: Presentation/P21", ["pres_receipt_id_at"], "BOUND"),
    "QueryPresentationReceipt": ("Group 6: Presentation/P21", ["pres_receipt_status", "pres_receipt_error", "pres_receipt_handle", "pres_receipt_play_gen"], "BOUND"),
    "AcknowledgePresentationReceipt": ("Group 6: Presentation/P21", ["pres_receipt_ack"], "BOUND"),
    "FirstErrorRecord": ("Group 6: Presentation/P21", ["first_error_code", "first_error_op_index"], "BOUND"),
    "LatchFirstError": ("Group 6: Presentation/P21", [], "HOST_PLUMBING"),
    "PresentationProtocolDigest": ("Group 6: Presentation/P21", ["presentation_protocol_digest"], "BOUND"),
    "ActiveProgramGeneration": ("Group 6: Presentation/P21", ["world_program_generation"], "BOUND"),
    "ValidateTicketGeneration": ("Group 6: Presentation/P21", [], "MISSING"),
    # Group 7: UI Component Read-Only Feedback (Non-virtual)
    "QueryUiStateFeedback": ("Group 7: UI Feedback", [], "MISSING"),
    "ActiveUiToastCount": ("Group 7: UI Feedback", [], "MISSING"),
    "LastUiConfirmResult": ("Group 7: UI Feedback", [], "MISSING"),
    "QueryUiVirtualListRange": ("Group 7: UI Feedback", [], "MISSING"),
    # Group 8: Wave 10 Spatial Queries & Camera2D Feel (Non-virtual)
    "QueryEntitiesInRect": ("Group 8: Spatial/Camera2D", ["world_query_count_in_rect"], "BOUND"),
    "QueryEntitiesInRadius": ("Group 8: Spatial/Camera2D", ["world_query_count_in_radius"], "BOUND"),
    "FindNearestEntity": ("Group 8: Spatial/Camera2D", ["world_find_nearest_entity"], "BOUND"),
    "AddCameraTrauma": ("Group 8: Spatial/Camera2D", ["camera_add_trauma"], "BOUND"),
    "ConfigureCameraShake": ("Group 8: Spatial/Camera2D", [], "MISSING"),
    "ConfigureCameraFollowDeadzone": ("Group 8: Spatial/Camera2D", [], "MISSING"),
    "SetCameraWorldBounds": ("Group 8: Spatial/Camera2D", ["camera_set_world_bounds"], "BOUND"),
    "SetCameraPixelSnap": ("Group 8: Spatial/Camera2D", ["camera_set_pixel_snap"], "BOUND"),
    "ResetCameraShake": ("Group 8: Spatial/Camera2D", ["camera_reset_shake"], "BOUND"),
    "QueryCameraSnapshot": ("Group 8: Spatial/Camera2D", [], "MISSING"),
    # Group 9: Wave 12 Hitstop, TimeScale, Haptics & Input Buffer/Combo (Non-virtual)
    "TriggerHitstop": ("Group 9: Wave 12 Feel/Input", ["gameplay_trigger_hitstop"], "BOUND"),
    "SetTimeScale": ("Group 9: Wave 12 Feel/Input", ["gameplay_set_time_scale"], "BOUND"),
    "TriggerHapticsPulse": ("Group 9: Wave 12 Feel/Input", ["haptics_pulse"], "BOUND"),
    "ConsumeBufferedAction": ("Group 9: Wave 12 Feel/Input", ["input_consume_buffered"], "BOUND"),
    "HasComboMatch": ("Group 9: Wave 12 Feel/Input", ["input_has_combo_match"], "BOUND"),
    "BufferedActionCount": ("Group 9: Wave 12 Feel/Input", [], "MISSING"),
    "BufferedActionIdAt": ("Group 9: Wave 12 Feel/Input", [], "MISSING"),
    "ActiveComboMatchCount": ("Group 9: Wave 12 Feel/Input", [], "MISSING"),
    "ActiveComboMatchIdAt": ("Group 9: Wave 12 Feel/Input", [], "MISSING"),
}


def audit_repository(repo_root: Path) -> dict[str, Any]:
    api_rel = "engine/runtime_2d/script_world_api.hpp"
    bridge_rel = "engine/runtime_2d/script_bridge_das.cpp"
    nano_das_rel = "templates/web/runtime2d_nano_aot_module.das"
    nano_host_rel = "templates/web/runtime2d_nano_aot_host.cpp.tmpl"
    rsw_rel = "engine/runtime_2d/runtime_script_world.cpp"
    pres_cmd_rel = "engine/runtime_2d/runtime_presentation_commands.cpp"
    err_rel = "engine/foundation/sequence/error.hpp"
    tickets_rel = "engine/runtime_2d/presentation/contract/tickets.hpp"
    input_router_rel = "engine/input/input_router.hpp"
    action_map_rel = "tools/project_builder/nova_builder/action_map.py"
    gen_rel = "tools/binding_generator/generate.py"
    exp_rel = "tools/binding_generator/export_schema.py"
    pops_rel = "tools/binding_generator/presentation_ops.py"

    api_txt = _read_text(repo_root, api_rel)
    bridge_txt = _read_text(repo_root, bridge_rel)
    nano_das_txt = _read_text(repo_root, nano_das_rel)
    nano_host_txt = _read_text(repo_root, nano_host_rel)
    rsw_txt = _read_text(repo_root, rsw_rel)
    pres_cmd_txt = _read_text(repo_root, pres_cmd_rel)
    err_txt = _read_text(repo_root, err_rel)
    tickets_txt = _read_text(repo_root, tickets_rel)
    input_router_txt = _read_text(repo_root, input_router_rel)
    action_map_txt = _read_text(repo_root, action_map_rel)
    gen_txt = _read_text(repo_root, gen_rel)
    exp_txt = _read_text(repo_root, exp_rel)
    pops_txt = _read_text(repo_root, pops_rel)

    interp_fns, interp_consts = parse_interp_bridge(bridge_txt)
    nano_fns, nano_consts = parse_nano_module(nano_das_txt)
    api_methods = parse_iscript_world_methods(api_txt)

    findings: list[Finding] = []
    f_seq = {"W": 0, "L": 0, "O": 0, "E": 0, "M": 0, "P": 0, "G": 0}

    def add_finding(
        prefix: str,
        category: str,
        severity: str,
        routed_core: str,
        symbol: str,
        expected: str,
        actual: str,
        locations: list[str],
        detail: str,
    ) -> None:
        f_seq[prefix] += 1
        findings.append(
            Finding(
                findingId=f"CORE27-{prefix}{f_seq[prefix]:02d}",
                category=category,
                severity=severity,
                routedCore=routed_core,
                symbol=symbol,
                expected=expected,
                actual=actual,
                locations=locations,
                detail=detail,
            )
        )

    # ------------------------------------------------------------------
    # 1. Dual-bridge exact signature & constant parity check (all 190 fns)
    # ------------------------------------------------------------------
    all_bridge_names = sorted(set(interp_fns) | set(nano_fns))
    for name in all_bridge_names:
        if name not in interp_fns:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                "present in both Interpreter and NanoAOT",
                "missing in script_bridge_das.cpp",
                [f"{nano_das_rel}:{nano_fns[name]['line']}"],
                f"NanoAOT exports '{name}' without Interpreter counterpart.",
            )
            continue
        if name not in nano_fns:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                "present in both Interpreter and NanoAOT",
                "missing in runtime2d_nano_aot_module.das",
                [f"{bridge_rel}:{interp_fns[name]['line']}"],
                f"Interpreter exports '{name}' without NanoAOT counterpart.",
            )
            continue
        ci = interp_fns[name]
        ni = nano_fns[name]
        if ci["returnDas"] != ni["returnDas"] or ci["paramDas"] != ni["paramDas"]:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P0",
                "CORE-27/CORE-28",
                name,
                f"interp({', '.join(ci['paramDas'])}) -> {ci['returnDas']}",
                f"nano({', '.join(ni['paramDas'])}) -> {ni['returnDas']}",
                [f"{bridge_rel}:{ci['line']}", f"{nano_das_rel}:{ni['line']}"],
                f"Dual-bridge signature mismatch for '{name}'.",
            )

    if interp_consts != nano_consts:
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-27/CORE-28",
            "SCRIPT_* constants",
            f"interp({len(interp_consts)}) == nano({len(nano_consts)})",
            f"diff={sorted(set(interp_consts.items()) ^ set(nano_consts.items()))}",
            [bridge_rel, nano_das_rel],
            "Dual-bridge exported constant table diverged.",
        )

    # ------------------------------------------------------------------
    # 2. Width truncation & narrowing checks
    # ------------------------------------------------------------------
    # W01: ComboId 64 -> 32 truncation
    combo_u64_core = bool(re.search(r"using\s+ComboId\s*=\s*uint64_t\s*;", input_router_txt))
    has_combo_api_u32 = bool(re.search(r"bool\s+HasComboMatch\s*\(\s*uint32_t\b", api_txt))
    has_combo_interp = interp_fns.get("input_has_combo_match", {})
    has_combo_nano = nano_fns.get("input_has_combo_match", {})
    rsw_combo_filter = _find_line(rsw_txt, r"m\.comboId\s*<=\s*UINT32_MAX")
    nano_combo_arr = _find_line(nano_das_txt, r"comboMatchIds\s*:\s*uint\s*\[")
    if combo_u64_core and (
        has_combo_api_u32
        or has_combo_interp.get("paramDas") == ["CTX", "uint"]
        or has_combo_nano.get("paramDas") == ["CTX", "uint"]
        or rsw_combo_filter is not None
        or nano_combo_arr is not None
    ):
        locs = []
        ln = _find_line(input_router_txt, r"using\s+ComboId\s*=\s*uint64_t")
        if ln:
            locs.append(f"{input_router_rel}:{ln}")
        ln = _find_line(api_txt, r"bool\s+HasComboMatch\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if rsw_combo_filter:
            locs.append(f"{rsw_rel}:{rsw_combo_filter}")
        if has_combo_interp.get("line"):
            locs.append(f"{bridge_rel}:{has_combo_interp['line']}")
        if has_combo_nano.get("line"):
            locs.append(f"{nano_das_rel}:{has_combo_nano['line']}")
        if nano_combo_arr:
            locs.append(f"{nano_das_rel}:{nano_combo_arr}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-01",
            "HasComboMatch / ActiveComboMatchIdAt / input_has_combo_match",
            "uint64_t (64-bit ComboId; matches nova::input::ComboId and action_map.py SHA-256 IDs)",
            "uint32_t / daScript uint (32-bit); runtime_script_world.cpp silently drops m.comboId > UINT32_MAX",
            locs,
            "64->32 bit ComboId narrowing drops starter-2d 'dash_strike' (9337575035492887576 = 0x8195bb05ae1bec18) in both bridges.",
        )

    # W02: ActionId 64 -> 32 truncation in buffered input APIs
    action_u64_api = bool(re.search(r"ReadAction\s*\(\s*uint64_t\b", api_txt))
    buf_api_u32 = bool(re.search(r"bool\s+ConsumeBufferedAction\s*\(\s*uint32_t\b", api_txt))
    buf_interp = interp_fns.get("input_consume_buffered", {})
    buf_nano = nano_fns.get("input_consume_buffered", {})
    rsw_buf_filter = _find_line(rsw_txt, r"snap\.action\s*>\s*UINT32_MAX")
    nano_buf_arr = _find_line(nano_das_txt, r"bufferedActionIds\s*:\s*uint\s*\[")
    if action_u64_api and (
        buf_api_u32
        or buf_interp.get("paramDas") == ["CTX", "uint"]
        or buf_nano.get("paramDas") == ["CTX", "uint"]
        or rsw_buf_filter is not None
        or nano_buf_arr is not None
    ):
        locs = []
        ln = _find_line(api_txt, r"bool\s+ConsumeBufferedAction\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if rsw_buf_filter:
            locs.append(f"{rsw_rel}:{rsw_buf_filter}")
        if buf_interp.get("line"):
            locs.append(f"{bridge_rel}:{buf_interp['line']}")
        if buf_nano.get("line"):
            locs.append(f"{nano_das_rel}:{buf_nano['line']}")
        if nano_buf_arr:
            locs.append(f"{nano_das_rel}:{nano_buf_arr}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-01",
            "ConsumeBufferedAction / BufferedActionIdAt / input_consume_buffered",
            "uint64_t (64-bit ActionId; matches ReadAction(uint64_t) and nova::input::ActionId)",
            "uint32_t / daScript uint (32-bit); runtime_script_world.cpp silently skips snap.action > UINT32_MAX",
            locs,
            "64->32 bit ActionId narrowing silently hides any buffered action with ID > UINT32_MAX.",
        )

    # W03 + O01: EntityUUID 128 -> 64 truncation & Optional<ScriptNearestEntityMatch> collapse
    near_interp = interp_fns.get("world_find_nearest_entity", {})
    near_nano = nano_fns.get("world_find_nearest_entity", {})
    if near_interp.get("returnDas") == "uint64" or near_nano.get("returnDas") == "uint64":
        locs = []
        ln = _find_line(api_txt, r"FindNearestEntity\s*\(")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if near_interp.get("line"):
            locs.append(f"{bridge_rel}:{near_interp['line']}")
        if near_nano.get("line"):
            locs.append(f"{nano_das_rel}:{near_nano['line']}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-05",
            "world_find_nearest_entity",
            "128-bit EntityUUID (uuidHigh: uint64, uuidLow: uint64) + worldKey: uint64 + explicit hit: bool",
            "single uint64 (uuid.low only; high 64 bits dropped)",
            locs,
            "128->64 truncation collides entities (1, 7) and (2, 7) on low=7, causing scripts to mutate the wrong target.",
        )
        add_finding(
            "O",
            "OPTIONAL_AMBIGUITY",
            "P0",
            "CORE-05",
            "world_find_nearest_entity",
            "Result<Optional<ScriptNearestEntityMatch>> (3-way distinct: hit / miss / error)",
            "uint64 sentinel 0ul conflates valid hit EntityUUID(1, 0), normal miss, and error latch",
            locs,
            "Optional<T> absence collapses into valid entity UUID low-word 0 ((high=1, low=0) satisfies IsValid()).",
        )

    # W04: ScriptStepInfo::fixedDt double (f64) -> float (f32) truncation
    fixed_dt_f64 = bool(re.search(r"double\s+fixedDt\s*=", api_txt))
    fdt_interp = interp_fns.get("world_fixed_dt", {})
    fdt_nano = nano_fns.get("world_fixed_dt", {})
    if fixed_dt_f64 and (fdt_interp.get("returnDas") == "float" or fdt_nano.get("returnDas") == "float"):
        locs = []
        ln = _find_line(api_txt, r"double\s+fixedDt\s*=")
        if ln:
            locs.append(f"{api_rel}:{ln}")
        if fdt_interp.get("line"):
            locs.append(f"{bridge_rel}:{fdt_interp['line']}")
        if fdt_nano.get("line"):
            locs.append(f"{nano_das_rel}:{fdt_nano['line']}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P1",
            "CORE-27/CORE-28",
            "world_fixed_dt",
            "double (64-bit IEEE-754; matches ScriptStepInfo::fixedDt and Runtime2DWorldCtx::fixedDt)",
            "float (32-bit IEEE-754; static_cast<float> / float(world.fixedDt))",
            locs,
            "64->32 float narrowing loses sub-microsecond step precision (1/60s: 0.016666666666666666 -> 0.01666666753590107f).",
        )

    # W05: PresSpine* 64-bit keys passed without > UINT32_MAX preflight check
    val_fn_m = re.search(r"ValidatePresentationCommand\b[\s\S]*", api_txt)
    val_fn_txt = val_fn_m.group(0) if val_fn_m else ""
    val_fn_off = val_fn_m.start() if val_fn_m else 0
    m_spine_merged = re.search(
        r"case\s+ScriptUnifiedOpCode::PresSpineSetSkin:\s*case\s+ScriptUnifiedOpCode::PresSpineBindSocket:",
        val_fn_txt,
    )
    val_spine_merged = _line_of_offset(api_txt, val_fn_off + m_spine_merged.start()) if m_spine_merged else None
    spine_u32_checked = bool(
        re.search(r"PresSpineSetSkin[\s\S]{0,220}UINT32_MAX", val_fn_txt)
    )
    if val_spine_merged is not None and not spine_u32_checked:
        locs = [f"{api_rel}:{val_spine_merged}"]
        if interp_fns.get("pres_spine_set_skin", {}).get("line"):
            locs.append(f"{bridge_rel}:{interp_fns['pres_spine_set_skin']['line']}")
        if nano_fns.get("pres_spine_set_skin", {}).get("line"):
            locs.append(f"{nano_das_rel}:{nano_fns['pres_spine_set_skin']['line']}")
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P0",
            "CORE-08",
            "PresSpineSetSkin / PresSpinePlayTrack / PresSpineBindSocket / PresSpineSplitSlot",
            "Preflight rejects key > UINT32_MAX (and separates keyA vs keyB) before RuntimeSpine 32-bit key narrowing",
            "script_world_api.hpp merges PresSpineSetSkin+PresSpineBindSocket (only checks keyA==0 && keyB==0); bridges pass unchecked uint64",
            locs,
            "Out-of-range 64-bit Spine keys (> UINT32_MAX) bypass ValidatePresentationCommand and dual-bridge preflight instead of rolling back the fixed step.",
        )

    # W06: PresReceiptHandle returns only 32-bit slot of 32-byte PresentationHandle
    rcpt_handle_interp = interp_fns.get("pres_receipt_handle", {})
    if rcpt_handle_interp and "resultHandle.slot" in rcpt_handle_interp.get("body", ""):
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P2",
            "CORE-27",
            "pres_receipt_handle",
            "Full PresentationHandle identity (worldKey, kind, slot, generation, playGeneration) or explicit uint32 slot return",
            "Returns uint64 containing only 32-bit resultHandle.slot (generation & kind dropped; playGen queried separately)",
            [f"{bridge_rel}:{rcpt_handle_interp['line']}", f"{nano_das_rel}:{nano_fns.get('pres_receipt_handle', {}).get('line', 0)}"],
            "Widened uint64 return hides that only 32-bit slot is returned; consumers expecting full 64-bit handle or generation must also query pres_receipt_play_gen.",
        )

    # W07: Legacy Runtime2DStepCtx signed/unsigned narrowing (P2)
    sim_tick_interp = interp_fns.get("sim_tick", {})
    if sim_tick_interp.get("returnDas") == "int64" and _find_line(nano_das_txt, r"simTick\s*:\s*uint64"):
        add_finding(
            "W",
            "WIDTH_TRUNCATION",
            "P2",
            "CORE-27",
            "Legacy Runtime2DStepCtx: sim_tick / level_id / get_field / set_field",
            "Unsigned uint64 simTick, uint32 levelId, uint64 fieldId (matching struct fields)",
            "Signed int64 sim_tick/fieldId and signed int32 level_id",
            [f"{bridge_rel}:{sim_tick_interp['line']}", f"{nano_das_rel}:{nano_fns.get('sim_tick', {}).get('line', 0)}"],
            "Legacy transition API narrows unsigned tick/level/field IDs to signed types; WorldCtx APIs use uint64/uint.",
        )

    # ------------------------------------------------------------------
    # 3. Optional ambiguity & dual-bridge behavioral drift checks
    # ------------------------------------------------------------------
    # O02: QueryPresentationReceipt NotFound collapsed to 0
    rcpt_status_interp = interp_fns.get("pres_receipt_status", {})
    if rcpt_status_interp and "res.IsErr()" in rcpt_status_interp.get("body", "") and "return 0;" in rcpt_status_interp.get("body", ""):
        add_finding(
            "O",
            "OPTIONAL_AMBIGUITY",
            "P2",
            "CORE-27",
            "pres_receipt_status / pres_receipt_error / pres_receipt_handle / pres_receipt_play_gen",
            "Distinguishable NotFound vs zero-valued receipt field (e.g. pres_receipt_exists or status != 0)",
            "Returns 0 on both NotFound and SCRIPT_RECEIPT_NONE(0) / ErrorCode::Ok(0)",
            [f"{bridge_rel}:{rcpt_status_interp['line']}", f"{nano_das_rel}:{nano_fns.get('pres_receipt_status', {}).get('line', 0)}"],
            "Scripts cannot distinguish a missing/acknowledged receipt from a zero error code via pres_receipt_error alone.",
        )

    # P01: entity_custom out-of-range slot error-latch parity drift between Interpreter and NanoAOT!
    ec_interp = interp_fns.get("entity_custom", {})
    ec_nano = nano_fns.get("entity_custom", {})
    if ec_interp and ec_nano:
        interp_latches = "Latch" in ec_interp.get("body", "")
        nano_latches = "latch_world_fault" in ec_nano.get("body", "") or "latch_first_error" in ec_nano.get("body", "")
        if interp_latches != nano_latches:
            add_finding(
                "P",
                "BRIDGE_PARITY_DRIFT",
                "P1",
                "CORE-28",
                "entity_custom(world, index, slot >= 4)",
                "Identical error-latch behavior across Interpreter and NanoAOT",
                f"Interpreter latches={interp_latches} (silently returns 0) vs NanoAOT latches={nano_latches} (aborts step with faultCode=2)",
                [f"{bridge_rel}:{ec_interp['line']}", f"{nano_das_rel}:{ec_nano['line']}"],
                "Out-of-range custom slot (>= 4) silently returns 0 in Interpreter but latches an aborting fault in NanoAOT.",
            )

    # P02: NanoAOT spatial query missing active/layerMask filter (routed to CORE-06)
    wq_nano = nano_fns.get("world_query_count_in_rect", {})
    if wq_nano and "layerMask" not in nano_das_txt and "entities[i].alive == 0" in wq_nano.get("body", ""):
        add_finding(
            "P",
            "BRIDGE_PARITY_DRIFT",
            "P0",
            "CORE-06",
            "world_query_count_in_rect / world_query_count_in_radius / world_find_nearest_entity",
            "Matches SceneWorld activeOnly=true & layerMask filtering",
            "NanoAOT WorldEntitySnapshot carries only `alive`, omitting `active` and `layerMask`",
            [f"{nano_das_rel}:{wq_nano['line']}", f"{nano_host_rel}:{_find_line(nano_host_txt, r'wctx\.entities\[eOut\]\.alive') or 0}"],
            "Inactive entities in SceneWorld are skipped by Interpreter but counted by NanoAOT.",
        )

    # ------------------------------------------------------------------
    # 4. Error-code alignment, visibility & runtime commit gaps
    # ------------------------------------------------------------------
    err_enum = parse_cpp_enum_values(err_txt, "ErrorCode")
    contract_err_enum = parse_cpp_enum_values(tickets_txt, "ContractError")
    # Filter pops_err_enum strictly from ERROR_MAPPING block (supports nested tuple parens)
    m_em = re.search(r"ERROR_MAPPING\b[^=]*=\s*\((.*?)\n\)", pops_txt, re.S)
    pops_err_enum = (
        [(k, int(v)) for k, v in re.findall(r'\("([A-Za-z0-9_]+)",\s*(\d+)\)', m_em.group(1))]
        if m_em
        else []
    )
    error_enum_aligned = (err_enum == contract_err_enum == pops_err_enum) and len(err_enum) == 29
    if not error_enum_aligned:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P0",
            "CORE-27",
            "ErrorCode / ContractError / presentation_ops.ERROR_MAPPING",
            "Exact 1:1 29-entry numeric alignment (0..28)",
            f"ErrorCode={len(err_enum)}, ContractError={len(contract_err_enum)}, presentation_ops={len(pops_err_enum)}",
            [err_rel, tickets_rel, pops_rel],
            "Core error-code enums drifted out of numeric alignment.",
        )

    # E01: Zero SCRIPT_ERR_* constants exported to daScript/NanoAOT
    interp_err_consts = [k for k in interp_consts if k.startswith("SCRIPT_ERR_")]
    nano_err_consts = [k for k in nano_consts if k.startswith("SCRIPT_ERR_")]
    if not interp_err_consts or not nano_err_consts:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P1",
            "CORE-27",
            "SCRIPT_ERR_* constants (first_error_code / pres_receipt_error)",
            "Named SCRIPT_ERR_* constants covering ContractError 0..28 in both bridges",
            f"interp SCRIPT_ERR_*={len(interp_err_consts)}, nano SCRIPT_ERR_*={len(nano_err_consts)} (scripts must use raw magic integers)",
            [bridge_rel, nano_das_rel],
            "first_error_code() and pres_receipt_error() return ContractError 0..28, but neither bridge exports named error constants.",
        )

    # E02: NanoAOT lossy 7-value legacy faultCode mirror
    fault_fn_ln = _find_line(nano_das_txt, r"def\s+private\s+contract_err_to_legacy_fault")
    if fault_fn_ln is not None:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P2",
            "CORE-28",
            "Runtime2DWorldCtx::faultCode / contract_err_to_legacy_fault",
            "Direct 29-code ContractError (0..28) propagation without lossy legacy funnel",
            "Legacy faultCode collapses 29 ContractError codes into 7 buckets (0..6; unknown codes -> 4=InvalidState)",
            [f"{nano_das_rel}:{fault_fn_ln}", f"{nano_host_rel}:{_find_line(nano_host_txt, r'switch\s*\(wctx\.faultCode\)') or 0}"],
            "If firstErrorCode is ever omitted, legacy faultCode fallback loses distinct codes such as StaleLease(27) or CrossContext(22).",
        )

    # E03: PresEffectBurst / PresTimeSubscribe routed to UnsupportedPlatform (12) in commit (CORE-08)
    pres_commit_switch = re.search(r"CommitStagedPresentationCommands\b[\s\S]*", pres_cmd_txt)
    if pres_commit_switch:
        commit_body = pres_commit_switch.group(0)
        unhandled_ops = [
            op
            for op in ("PresEffectBurst", "PresTimeSubscribe")
            if f"ScriptUnifiedOpCode::{op}" not in commit_body
        ]
        if unhandled_ops:
            add_finding(
                "E",
                "ERROR_CODE_GAP",
                "P0",
                "CORE-08",
                ", ".join(unhandled_ops),
                "Committed execution handler in runtime_presentation_commands.cpp",
                f"Bound in both bridges & accepted by ValidatePresentationCommand, but missing in CommitStagedPresentationCommands (returns UnsupportedPlatform=12)",
                [pres_cmd_rel, api_rel],
                "Scripts can stage these bound ops cleanly only to receive Failed/UnsupportedPlatform(12) receipts at commit.",
            )

    # E04: haptics_pulse stages into unread counter, never calls TriggerGamepadHaptics (CORE-09)
    haptics_commit_ln = _find_line(rsw_txt, r"StagedWave12FeelOpKind::TriggerHapticsPulse")
    if haptics_commit_ln is not None and "TriggerGamepadHaptics" not in rsw_txt:
        add_finding(
            "E",
            "ERROR_CODE_GAP",
            "P0",
            "CORE-09",
            "TriggerHapticsPulse / haptics_pulse",
            "Committed step forwards staged pulse to Runtime2DApp::TriggerGamepadHaptics / PalHapticsController",
            "runtime_script_world.cpp only increments unread committedHapticsCount without invoking TriggerGamepadHaptics",
            [f"{rsw_rel}:{haptics_commit_ln}", f"{bridge_rel}:{interp_fns.get('haptics_pulse', {}).get('line', 0)}"],
            "haptics_pulse returns true and commits cleanly, but zero pulses ever reach PAL/platform haptics.",
        )

    # ------------------------------------------------------------------
    # 5. Binding generator & struct layout gate gaps
    # ------------------------------------------------------------------
    # L01: generate.py value struct StringView missing static_assert (12B wasm32 vs 16B x64)
    sv_def_ln = _find_line(gen_txt, r"struct\s+StringView\s*\{")
    sv_assert_ln = _find_line(gen_txt, r"static_assert\s*\(\s*sizeof\s*\(\s*StringView\s*\)")
    if sv_def_ln is not None and sv_assert_ln is None:
        add_finding(
            "L",
            "LAYOUT_MISMATCH",
            "P1",
            "CORE-27",
            "nova::generated::das_bindings::StringView / NovaStringView",
            "Platform-verified layout assertion or fixed cross-ABI representation (all other 11 value structs have static_assert)",
            "No static_assert on StringView; pointer+uint32+uint32 is 12 bytes on wasm32 vs 16 bytes on x64",
            [f"{gen_rel}:{sv_def_ln}"],
            "generate.py emits static_assert(sizeof(...)) for 11 value structs but omits StringView because its size varies across 32-bit/64-bit targets.",
        )

    # L02: export_schema.py check_schema_compatibility ignores size/alignment/triviallyRelocatable drift
    chk_compat_m = re.search(r"def\s+check_schema_compatibility\b(.*?)(?=\ndef\s|\Z)", exp_txt, re.S)
    if chk_compat_m:
        body = chk_compat_m.group(1)
        if '"size"' not in body and '"alignment"' not in body:
            add_finding(
                "L",
                "LAYOUT_MISMATCH",
                "P1",
                "CORE-27",
                "export_schema.check_schema_compatibility",
                "Rejects incompatible type layout (size / alignment / triviallyRelocatable) changes against baseline",
                "Does not inspect cur_type['size'], cur_type['alignment'], or cur_type['triviallyRelocatable']",
                [f"{exp_rel}:{_line_of_offset(exp_txt, chk_compat_m.start())}"],
                "A baseline->candidate layout mutation (e.g. size 64->72, align 8->16) passes export_schema.py compatibility gate silently unless caught by binding_gate.py / ClassDB audit.",
            )

    # G01: generate.py lacks NOVA_ERR_* error enum, EntityUUID(128-bit), Optional<T>, and distinct scalar C widths
    gen_has_err = "NOVA_ERR_" in gen_txt or "NovaErrorCode" in gen_txt
    gen_has_uuid = "EntityUuid" in gen_txt or "EntityUUID" in gen_txt
    if not gen_has_err or not gen_has_uuid:
        add_finding(
            "G",
            "GENERATOR_GAP",
            "P1",
            "CORE-27",
            "tools/binding_generator/generate.py (TYPE_MAP & engine_c_api.h)",
            "Generates ErrorCode enum (NOVA_ERR_*), 128-bit EntityUUID, Optional<T>, and covers script_world_api.hpp",
            "Only maps 14 ClassDB Variant types (no EntityUUID/Optional/ErrorCode enum; C getters/setters return raw int32_t); script_bridge_das.cpp & NanoAOT are hand-written",
            [f"{gen_rel}:{_find_line(gen_txt, r'TYPE_MAP\s*=') or 1}"],
            "Generated bindings currently cover synthetic ClassDB types (WIRE-07 PlayerHudState), while all 190 Runtime2D script APIs are maintained manually across two bridges.",
        )

    # G02: presentation_ops.py --verify-repo only compares function names, not arg/return types
    vrp_m = re.search(r"def\s+verify_repo_parity\b(.*?)(?=\ndef\s|\Z)", pops_txt, re.S)
    if vrp_m and "param" not in vrp_m.group(1) and "return" not in vrp_m.group(1).replace("return errors", ""):
        add_finding(
            "G",
            "GENERATOR_GAP",
            "P1",
            "CORE-27",
            "tools/binding_generator/presentation_ops.py::verify_repo_parity",
            "Verifies parameter/return type widths, IScriptWorldContext coverage, and error-code parity",
            "Checks only function name set equality (190==190), protocol digest substring, and 32 SCRIPT_* constants",
            [f"{pops_rel}:{_line_of_offset(pops_txt, vrp_m.start())}"],
            "presentation_ops.py passes even when argument/return widths are truncated (comboId 64->32, EntityUUID 128->64, fixedDt f64->f32) or IScriptWorldContext methods are unbound.",
        )

    # ------------------------------------------------------------------
    # 6. Full formal scriptable API coverage matrix (IScriptWorldContext)
    # ------------------------------------------------------------------
    coverage_rows: list[CoverageRow] = []
    missing_api_names: list[str] = []
    # Deduplicate overloaded FindNearestEntity in method listing by keeping overload signature distinct
    for idx, m in enumerate(api_methods):
        name = m["name"]
        group, expected_syms, kind = _METHOD_META.get(name, ("Unclassified", [], "MISSING"))
        present_interp = [s for s in expected_syms if s in interp_fns]
        present_nano = [s for s in expected_syms if s in nano_fns]
        interp_ok = bool(present_interp) and len(present_interp) == len(expected_syms)
        nano_ok = bool(present_nano) and len(present_nano) == len(expected_syms)

        # Special handling for overloaded FindNearestEntity(origin, filter) (unbounded) vs (origin, maxRadius, filter)
        is_unbounded_nearest = name == "FindNearestEntity" and "maxRadius" not in m["params"]

        if kind == "CPP_HANDLE_COUNTERPART":
            status = "CPP_HANDLE_COUNTERPART"
            routed = "—"
            notes = "C++ ScriptEntityRef overload; scripts use UUID/index counterpart by design."
        elif kind == "HOST_PLUMBING":
            status = "HOST_PLUMBING"
            routed = "—"
            notes = "Host-internal transaction/RNG synchronization primitive."
        elif is_unbounded_nearest:
            status = "MISSING"
            routed = "CORE-05/CORE-06"
            notes = "Unbounded FindNearestEntity(origin, filter) overload is not exposed; only maxRadius form exists (with 128->64 truncation)."
            missing_api_names.append(f"{name}(origin, filter)")
        elif kind == "MISSING" or not expected_syms:
            status = "MISSING"
            if "Ui" in name:
                routed = "CORE-27/CORE-47"
            elif "Camera" in name:
                routed = "CORE-27/CORE-36"
            elif "Combo" in name or "Buffered" in name or "Action" in name:
                routed = "CORE-01/CORE-27"
            else:
                routed = "CORE-27"
            notes = "Formal public method on IScriptWorldContext has no script-callable binding in either bridge."
            missing_api_names.append(name)
        elif not interp_ok or not nano_ok:
            status = "MISSING"
            routed = "CORE-27/CORE-28"
            notes = f"Partially missing bridge symbol(s): interp={present_interp} nano={present_nano}."
            missing_api_names.append(name)
        else:
            # Check whether this method is tied to an active defect
            defect_routed = "—"
            defect_note = "Bound 1:1 across Interpreter and NanoAOT."
            if name == "StepInfo":
                defect_routed = "CORE-27/CORE-28"
                defect_note = "world_fixed_dt truncates double -> float (f64->f32)."
            elif name == "ReadEntityAt":
                defect_routed = "CORE-06/CORE-28"
                defect_note = "Omits world.scaleX/world.scaleY; entity_custom slot>=4 parity drift."
            elif name in ("QueryEntitiesInRect", "QueryEntitiesInRadius"):
                defect_routed = "CORE-06"
                defect_note = "Count-only with hardcoded filter; drops outRefs, truncated flag, and ScriptSpatialQueryFilter; NanoAOT omits active/layerMask."
            elif name == "FindNearestEntity":
                defect_routed = "CORE-05"
                defect_note = "128->64 EntityUUID truncation & Optional collapse to 0ul; drops filter/worldKey/distSq."
            elif name in ("AddCameraTrauma", "ResetCameraShake", "SetCameraWorldBounds"):
                defect_routed = "CORE-27"
                defect_note = "Omits optional seed (AddCameraTrauma/ResetCameraShake) or enabled=false (SetCameraWorldBounds)."
            elif name in ("TriggerHitstop", "SetTimeScale"):
                defect_routed = "CORE-07"
                defect_note = "Bound 1:1, but PostUpdate rollback leaks kernel timeScale/hitstop (CORE-07)."
            elif name == "TriggerHapticsPulse":
                defect_routed = "CORE-09"
                defect_note = "Bound 1:1, but commit increments unread counter instead of forwarding to PAL haptics (CORE-09)."
            elif name in ("ConsumeBufferedAction", "HasComboMatch"):
                defect_routed = "CORE-01"
                defect_note = "64->32 bit ID truncation (uint32_t vs uint64_t ActionId/ComboId)."
            elif name == "StagePresentationCommand":
                defect_routed = "CORE-08"
                defect_note = "PresSpine* lacks >UINT32_MAX preflight; PresEffectBurst & PresTimeSubscribe return UnsupportedPlatform(12)."
            elif name == "QueryPresentationReceipt":
                defect_routed = "CORE-27"
                defect_note = "NotFound collapses to 0; pres_receipt_handle returns 32-bit slot only."
            elif name == "FirstErrorRecord":
                defect_routed = "CORE-27"
                defect_note = "Exposes only code & opIndex (drops stage/fieldId/assetGuid/requiredCap/availCap); no SCRIPT_ERR_* constants."

            status = "BOUND_DEFECT" if defect_routed != "—" else "BOUND_OK"
            routed = defect_routed
            notes = defect_note

        coverage_rows.append(
            CoverageRow(
                group=group,
                cppMethod=name,
                cppReturn=m["return"],
                cppParams=m["params"],
                interpExposed=interp_ok,
                nanoExposed=nano_ok,
                bridgeSymbols=expected_syms,
                status=status,
                routedCore=routed,
                notes=notes,
            )
        )

    # Check sub-field omission: ScriptEntitySnapshot::world.scaleX / scaleY
    if "entity_world_scale_x" not in interp_fns and "entity_world_scale_x" not in nano_fns:
        if "ScriptTransform2D world" in api_txt:
            missing_api_names.append("ScriptEntitySnapshot::world.scaleX/scaleY")

    # Emit consolidated missing-API findings grouped by domain so each gap is crisply pinpointable
    ui_fb_missing = [n for n in missing_api_names if "Ui" in n]
    if ui_fb_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-47",
            ", ".join(ui_fb_missing),
            "Script-callable read-only UI feedback bindings matching IScriptWorldContext",
            "0/4 UI feedback methods bound in script_bridge_das.cpp or runtime2d_nano_aot_module.das",
            [f"{api_rel}:{_find_line(api_txt, r'QueryUiStateFeedback\s*\(') or 0}"],
            "Scripts can stage UI commands via '__nova_ui' but cannot read back active theme, toast count, confirm outcome, or virtual list range.",
        )

    cam_missing = [n for n in missing_api_names if "Camera" in n]
    if cam_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-36",
            ", ".join(cam_missing),
            "Script-callable Camera2D shake config, follow deadzone config, and snapshot readback",
            "0/3 Camera2D config/snapshot methods bound in either bridge",
            [f"{api_rel}:{_find_line(api_txt, r'ConfigureCameraShake\s*\(') or 0}"],
            "Scripts cannot configure shake curve/reduced-motion, deadzone/lookahead, or read published Camera2D snapshot.",
        )

    input_enum_missing = [
        n for n in missing_api_names if any(k in n for k in ("DeclaredAction", "ReadActionAt", "BufferedAction", "ActiveComboMatch"))
    ]
    if input_enum_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-01/CORE-27",
            ", ".join(input_enum_missing),
            "Script-callable enumeration of declared actions, buffered action IDs, and active combo match IDs",
            "Used only by NanoAOT PopulateWorldCtx (not exported as script functions in either bridge)",
            [f"{api_rel}:{_find_line(api_txt, r'BufferedActionCount\s*\(') or 0}"],
            "Scripts must hardcode action/combo IDs and cannot enumerate active buffered actions or combo matches.",
        )

    other_missing = [
        n
        for n in missing_api_names
        if n not in ui_fb_missing and n not in cam_missing and n not in input_enum_missing
    ]
    if other_missing:
        add_finding(
            "M",
            "MISSING_API",
            "P1",
            "CORE-27/CORE-06",
            ", ".join(other_missing),
            "Full formal IScriptWorldContext scriptable surface",
            "Not exposed in script_bridge_das.cpp or runtime2d_nano_aot_module.das",
            [api_rel, bridge_rel, nano_das_rel],
            "Missing receipt count query, async ticket generation validation, unbounded FindNearestEntity, and world scale snapshot accessors.",
        )

    # Summary counts
    counts = {
        "iscriptWorldPublicMethods": len(api_methods),
        "interpAddExternCount": len(interp_fns),
        "nanoDefPublicCount": len(nano_fns),
        "interpConstantCount": len(interp_consts),
        "nanoConstantCount": len(nano_consts),
        "errorCodeEnumCount": len(err_enum),
        "contractErrorEnumCount": len(contract_err_enum),
        "presentationOpsErrorCount": len(pops_err_enum),
        "errorEnumsAligned": error_enum_aligned,
        "coverageBoundOk": sum(1 for r in coverage_rows if r.status == "BOUND_OK"),
        "coverageBoundDefect": sum(1 for r in coverage_rows if r.status == "BOUND_DEFECT"),
        "coverageMissing": sum(1 for r in coverage_rows if r.status == "MISSING"),
        "coverageCppHandleCounterpart": sum(1 for r in coverage_rows if r.status == "CPP_HANDLE_COUNTERPART"),
        "coverageHostPlumbing": sum(1 for r in coverage_rows if r.status == "HOST_PLUMBING"),
        "totalFindings": len(findings),
        "p0Findings": sum(1 for f in findings if f.severity == "P0"),
        "p1Findings": sum(1 for f in findings if f.severity == "P1"),
        "p2Findings": sum(1 for f in findings if f.severity == "P2"),
    }

    return {
        "suite": "CORE-27",
        "repoRoot": str(repo_root),
        "counts": counts,
        "findings": [asdict(f) for f in findings],
        "coverage": [asdict(r) for r in coverage_rows],
    }


def _write_clean_synthetic_repo(root: Path) -> None:
    """Create a minimal synthetic repo where all CORE-27 invariants pass (0 findings)."""
    files: dict[str, str] = {
        "engine/foundation/sequence/error.hpp": (
            "enum class ErrorCode : uint16_t {\n"
            "  Ok = 0, InvalidArgument, NotFound, AlreadyExists, OutOfCapacity, CyclicDependency,\n"
            "  MissingDependency, InvalidHandle, InvalidState, VersionMismatch, CompileFailed,\n"
            "  IOError, UnsupportedPlatform, DeviceLost, SurfaceLost, InternalError, Canceled,\n"
            "  QuotaExceeded, IncompatibleContent, OutOfMemory, SizeOverflow, InvalidAlignment,\n"
            "  CrossContext, DuplicateKey, InvalidEncoding, Overflow, SingularMatrix, StaleLease, BufferTooSmall,\n"
            "};\n"
        ),
        "engine/runtime_2d/presentation/contract/tickets.hpp": (
            "enum class ContractError : uint16_t {\n"
            "  Ok = 0u, InvalidArgument = 1u, NotFound = 2u, AlreadyExists = 3u, OutOfCapacity = 4u,\n"
            "  CyclicDependency = 5u, MissingDependency = 6u, InvalidHandle = 7u, InvalidState = 8u,\n"
            "  VersionMismatch = 9u, CompileFailed = 10u, IOError = 11u, UnsupportedPlatform = 12u,\n"
            "  DeviceLost = 13u, SurfaceLost = 14u, InternalError = 15u, Canceled = 16u,\n"
            "  QuotaExceeded = 17u, IncompatibleContent = 18u, OutOfMemory = 19u, SizeOverflow = 20u,\n"
            "  InvalidAlignment = 21u, CrossContext = 22u, DuplicateKey = 23u, InvalidEncoding = 24u,\n"
            "  Overflow = 25u, SingularMatrix = 26u, StaleLease = 27u, BufferTooSmall = 28u,\n"
            "};\n"
        ),
        "tools/binding_generator/presentation_ops.py": (
            'ERROR_MAPPING = (\n'
            '  ("Ok", 0), ("InvalidArgument", 1), ("NotFound", 2), ("AlreadyExists", 3), ("OutOfCapacity", 4),\n'
            '  ("CyclicDependency", 5), ("MissingDependency", 6), ("InvalidHandle", 7), ("InvalidState", 8),\n'
            '  ("VersionMismatch", 9), ("CompileFailed", 10), ("IOError", 11), ("UnsupportedPlatform", 12),\n'
            '  ("DeviceLost", 13), ("SurfaceLost", 14), ("InternalError", 15), ("Canceled", 16),\n'
            '  ("QuotaExceeded", 17), ("IncompatibleContent", 18), ("OutOfMemory", 19), ("SizeOverflow", 20),\n'
            '  ("InvalidAlignment", 21), ("CrossContext", 22), ("DuplicateKey", 23), ("InvalidEncoding", 24),\n'
            '  ("Overflow", 25), ("SingularMatrix", 26), ("StaleLease", 27), ("BufferTooSmall", 28),\n'
            ')\n'
            'def verify_repo_parity(repo_root):\n'
            '    # checks param types and return widths\n'
            '    return []\n'
        ),
        "engine/input/input_router.hpp": "using ComboId = uint64_t;\n",
        "engine/runtime_2d/script_world_api.hpp": (
            "struct ScriptStepInfo { double fixedDt = 0.0; };\n"
            "class IScriptWorldContext {\n"
            "public:\n"
            "  virtual Result<ScriptActionState> ReadAction(uint64_t actionId) noexcept = 0;\n"
            "  bool ConsumeBufferedAction(uint64_t actionId) noexcept { return false; }\n"
            "  bool HasComboMatch(uint64_t comboId) const noexcept { return false; }\n"
            "protected:\n"
            "};\n"
        ),
        "engine/runtime_2d/script_bridge_das.cpp": (
            "double WorldFixedDtFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.fixedDt; }\n"
            "bool WorldFindNearestEntityFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius) { return false; }\n"
            "bool InputConsumeBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint64_t comboId) { return false; }\n"
            "float ReadActionXFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return 0.0f; }\n"
            "float ReadActionYFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return 0.0f; }\n"
            "bool ReadActionHeldFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionJustPressedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionJustReleasedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "bool ReadActionBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) { return false; }\n"
            "void Reg() {\n"
            '  das::addConstant<int32_t>(*this, "SCRIPT_ERR_OK", 0);\n'
            '  das::addExtern<DAS_BIND_FUN(WorldFixedDtFn)>(*this, lib, "world_fixed_dt", rd, "WorldFixedDtFn");\n'
            '  das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityFn)>(*this, lib, "world_find_nearest_entity", mod, "WorldFindNearestEntityFn");\n'
            '  das::addExtern<DAS_BIND_FUN(InputConsumeBufferedFn)>(*this, lib, "input_consume_buffered", mod, "InputConsumeBufferedFn");\n'
            '  das::addExtern<DAS_BIND_FUN(InputHasComboMatchFn)>(*this, lib, "input_has_combo_match", rd, "InputHasComboMatchFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionXFn)>(*this, lib, "read_action_x", rd, "ReadActionXFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionYFn)>(*this, lib, "read_action_y", rd, "ReadActionYFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionHeldFn)>(*this, lib, "read_action_held", rd, "ReadActionHeldFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionJustPressedFn)>(*this, lib, "read_action_just_pressed", rd, "ReadActionJustPressedFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionJustReleasedFn)>(*this, lib, "read_action_just_released", rd, "ReadActionJustReleasedFn");\n'
            '  das::addExtern<DAS_BIND_FUN(ReadActionBufferedFn)>(*this, lib, "read_action_buffered", rd, "ReadActionBufferedFn");\n'
            "}\n"
        ),
        "templates/web/runtime2d_nano_aot_module.das": (
            "let public SCRIPT_ERR_OK = 0\n"
            "struct Runtime2DWorldCtx { fixedDt : double\n bufferedActionIds : uint64[64]\n comboMatchIds : uint64[16] }\n"
            "def public world_fixed_dt(world : Runtime2DWorldCtx) : double { return world.fixedDt }\n"
            "def public world_find_nearest_entity(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float) : bool { return false }\n"
            "def public input_consume_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            "def public input_has_combo_match(world : Runtime2DWorldCtx; comboId : uint64) : bool { return false }\n"
            "def public read_action_x(var world : Runtime2DWorldCtx; actionId : uint64) : float { return 0.0f }\n"
            "def public read_action_y(var world : Runtime2DWorldCtx; actionId : uint64) : float { return 0.0f }\n"
            "def public read_action_held(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            "def public read_action_just_pressed(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            "def public read_action_just_released(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
            "def public read_action_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool { return false }\n"
        ),
        "templates/web/runtime2d_nano_aot_host.cpp.tmpl": "// clean host\n",
        "engine/runtime_2d/runtime_script_world.cpp": "// clean\n",
        "engine/runtime_2d/runtime_presentation_commands.cpp": "// clean\n",
        "tools/project_builder/nova_builder/action_map.py": "# clean\n",
        "tools/binding_generator/generate.py": (
            'TYPE_MAP = {"EntityUUID": {}}\n'
            'NOVA_ERR_OK = 0\n'
            'struct StringView { uint64_t data_addr; uint32_t length; uint32_t reserved; };\n'
            'static_assert(sizeof(StringView) == 16, "StringView layout");\n'
        ),
        "tools/binding_generator/export_schema.py": (
            'def check_schema_compatibility(b, c):\n'
            '    if c["size"] != b["size"] or c["alignment"] != b["alignment"]: return ["layout"]\n'
            '    return []\n'
        ),
    }
    for rel, content in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")


def run_self_test() -> int:
    failures: list[str] = []

    def expect(cond: bool, msg: str) -> None:
        if not cond:
            failures.append(msg)

    with tempfile.TemporaryDirectory(prefix="core27_audit_selftest_") as tmp:
        base = Path(tmp)

        # Positive control: clean patched repo -> 0 findings!
        clean_dir = base / "clean"
        _write_clean_synthetic_repo(clean_dir)
        res_clean = audit_repository(clean_dir)
        expect(
            res_clean["counts"]["totalFindings"] == 0,
            f"positive clean repo should have 0 findings, got {res_clean['findings']}",
        )

        # Negative 1: Wrong layout (size/alignment drift) detected cleanly!
        base_schema = {
            "types": [{"guid": "1001", "name": "PlayerHudState", "size": 64, "alignment": 8, "triviallyRelocatable": True}]
        }
        bad_layout_schema = {
            "types": [{"guid": "1001", "name": "PlayerHudState", "size": 72, "alignment": 16, "triviallyRelocatable": True}]
        }
        layout_errs = check_layout_compatibility(base_schema, bad_layout_schema)
        expect(
            len(layout_errs) == 1 and "LAYOUT_MISMATCH" in layout_errs[0] and "size=64" in layout_errs[0] and "size=72" in layout_errs[0],
            f"wrong layout was not pinpointed: {layout_errs}",
        )

        # Negative 2: Width truncation (comboId 64->32 + fixedDt f64->f32 + EntityUUID 128->64)
        trunc_dir = base / "trunc"
        _write_clean_synthetic_repo(trunc_dir)
        p_bridge = trunc_dir / "engine/runtime_2d/script_bridge_das.cpp"
        p_bridge.write_text(
            p_bridge.read_text(encoding="utf-8")
            .replace("double WorldFixedDtFn", "float WorldFixedDtFn")
            .replace("bool WorldFindNearestEntityFn", "uint64_t WorldFindNearestEntityFn")
            .replace("InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint64_t comboId)", "InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint32_t comboId)"),
            encoding="utf-8",
        )
        res_trunc = audit_repository(trunc_dir)
        trunc_syms = {f["symbol"] for f in res_trunc["findings"] if f["category"] == "WIDTH_TRUNCATION"}
        opt_syms = {f["symbol"] for f in res_trunc["findings"] if f["category"] == "OPTIONAL_AMBIGUITY"}
        expect("world_fixed_dt" in trunc_syms, f"failed to pinpoint f64->f32 truncation: {trunc_syms}")
        expect("world_find_nearest_entity" in trunc_syms, f"failed to pinpoint 128->64 UUID truncation: {trunc_syms}")
        expect("world_find_nearest_entity" in opt_syms, f"failed to pinpoint Optional collapse: {opt_syms}")
        expect(any("HasComboMatch" in s for s in trunc_syms), f"failed to pinpoint 64->32 comboId truncation: {trunc_syms}")

        # Negative 3: Missing formal API (add QueryUiStateFeedback to IScriptWorldContext without bindings)
        miss_dir = base / "missing"
        _write_clean_synthetic_repo(miss_dir)
        p_api = miss_dir / "engine/runtime_2d/script_world_api.hpp"
        p_api.write_text(
            p_api.read_text(encoding="utf-8").replace(
                "protected:",
                "  ScriptUiStateFeedback QueryUiStateFeedback() const noexcept { return {}; }\nprotected:",
            ),
            encoding="utf-8",
        )
        res_miss = audit_repository(miss_dir)
        miss_findings = [f for f in res_miss["findings"] if f["category"] == "MISSING_API"]
        expect(
            any("QueryUiStateFeedback" in f["symbol"] for f in miss_findings),
            f"failed to pinpoint missing formal API: {miss_findings}",
        )

        # Negative 4: Error-code drift (ContractError missing BufferTooSmall) + missing SCRIPT_ERR_*
        err_dir = base / "errdrift"
        _write_clean_synthetic_repo(err_dir)
        p_tickets = err_dir / "engine/runtime_2d/presentation/contract/tickets.hpp"
        p_tickets.write_text(
            p_tickets.read_text(encoding="utf-8").replace("BufferTooSmall = 28u,", ""),
            encoding="utf-8",
        )
        p_nano = err_dir / "templates/web/runtime2d_nano_aot_module.das"
        p_nano.write_text(
            p_nano.read_text(encoding="utf-8").replace("let public SCRIPT_ERR_OK = 0\n", ""),
            encoding="utf-8",
        )
        res_err = audit_repository(err_dir)
        err_cats = [f for f in res_err["findings"] if f["category"] == "ERROR_CODE_GAP"]
        expect(len(err_cats) >= 2, f"failed to pinpoint error-code drift and missing SCRIPT_ERR_*: {err_cats}")

    if failures:
        for msg in failures:
            print(f"FAIL: {msg}", file=sys.stderr)
        return 1
    print("PASS audit_script_bindings --self-test (positive=1 negative_layout=1 negative_trunc=3 negative_missing=1 negative_err=2)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=DEFAULT_REPO, help="Repository root to audit")
    parser.add_argument("--json-out", type=Path, default=None, help="Optional JSON report output path")
    parser.add_argument("--strict", action="store_true", help="Exit non-zero if any finding is detected")
    parser.add_argument("--self-test", action="store_true", help="Run isolated negative and positive self-tests")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    report = audit_repository(args.repo.resolve())
    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")

    c = report["counts"]
    print(
        f"CORE-27 AUDIT | IScriptWorldContext={c['iscriptWorldPublicMethods']} methods | "
        f"interp={c['interpAddExternCount']} nano={c['nanoDefPublicCount']} | "
        f"consts={c['interpConstantCount']}/{c['nanoConstantCount']} | "
        f"errorEnumsAligned={c['errorEnumsAligned']} ({c['errorCodeEnumCount']}) | "
        f"coverage(ok={c['coverageBoundOk']}, defect={c['coverageBoundDefect']}, missing={c['coverageMissing']}, "
        f"cppHandle={c['coverageCppHandleCounterpart']}, plumbing={c['coverageHostPlumbing']}) | "
        f"findings={c['totalFindings']} (P0={c['p0Findings']}, P1={c['p1Findings']}, P2={c['p2Findings']})"
    )
    for f in report["findings"]:
        locs = ", ".join(f["locations"])
        print(f"  [{f['findingId']}][{f['severity']}][{f['category']}][{f['routedCore']}] {f['symbol']} @ {locs}")
        print(f"      expected: {f['expected']}")
        print(f"      actual:   {f['actual']}")

    if args.strict and c["totalFindings"] > 0:
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
