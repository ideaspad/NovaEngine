#!/usr/bin/env python3
"""Single-source-of-truth Presentation Operation Table & Protocol Digest generator (P21).

Defines the unified ordered operation table shared by:
  - engine/runtime_2d/script_world_api.hpp
  - engine/runtime_2d/script_bridge_das.cpp (daScript Interpreter bridge)
  - templates/web/runtime2d_nano_aot_module.das (NanoAOT script module)
  - templates/web/runtime2d_nano_aot_host.cpp.tmpl (NanoAOT C++ host replay)
  - cmake/NovaDasNano.cmake (contract version & digest verification)

Covers:
  - TD-017 inbound UI action capacity (32 per step)
  - V17 exact batch limits (scene 1024, UI 256, VFX 64, total 2048, fields 16)
  - Core world/scene/UI/field/lifecycle operations (1..15)
  - Unified Presentation Operation Families (16..64):
      1. Create & Assemble (16..25)
      2. Character & Skill (26..35)
      3. Property & Draw (36..49)
      4. Camera, RT & UI (50..58)
      5. Stop & Recycle (59..64)
  - First-error mapping & protocol SHA-256 digest covering opcodes, families,
    budget domains, field order, types, units, capacities, and error codes.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any

PRESENTATION_PROTOCOL_MAJOR = 1
PRESENTATION_PROTOCOL_MINOR = 0

BATCH_CAPACITIES: dict[str, int] = {
    "uiInboundActionsPerStep": 32,
    "sceneOpsPerStep": 1024,
    "uiOpsPerStep": 256,
    "vfxOpsPerStep": 64,
    "totalOpsPerStep": 2048,
    "persistentFields": 16,
    "presentationOpsPerStep": 256,
    "batchPayloadBytes": 262144,
    "geometryPointsPerOp": 64,
}

# Aligned 1:1 with nova::ErrorCode and nova::presentation::contract::ContractError.
ERROR_MAPPING: tuple[tuple[str, int], ...] = (
    ("Ok", 0),
    ("InvalidArgument", 1),
    ("NotFound", 2),
    ("AlreadyExists", 3),
    ("OutOfCapacity", 4),
    ("CyclicDependency", 5),
    ("MissingDependency", 6),
    ("InvalidHandle", 7),
    ("InvalidState", 8),
    ("VersionMismatch", 9),
    ("CompileFailed", 10),
    ("IOError", 11),
    ("UnsupportedPlatform", 12),
    ("DeviceLost", 13),
    ("SurfaceLost", 14),
    ("InternalError", 15),
    ("Canceled", 16),
    ("QuotaExceeded", 17),
    ("IncompatibleContent", 18),
    ("OutOfMemory", 19),
    ("SizeOverflow", 20),
    ("InvalidAlignment", 21),
    ("CrossContext", 22),
    ("DuplicateKey", 23),
    ("InvalidEncoding", 24),
    ("Overflow", 25),
    ("SingularMatrix", 26),
    ("StaleLease", 27),
    ("BufferTooSmall", 28),
)

OP_FAMILIES: tuple[tuple[str, int], ...] = (
    ("CoreWorld", 0),
    ("CreateAssemble", 1),
    ("CharacterSkill", 2),
    ("PropertyDraw", 3),
    ("CameraRtUi", 4),
    ("StopRecycle", 5),
)

BUDGET_DOMAINS: tuple[tuple[str, int], ...] = (
    ("Other", 0),
    ("Scene", 1),
    ("Ui", 2),
    ("Vfx", 3),
)

# Each op tuple:
# (opcode, cpp_enum, das_fn_name, family, budget_domain, capability, creates_local_ref, fields)
# fields: tuple of (name, type, unit)
UNIFIED_OPS: tuple[dict[str, Any], ...] = (
    # --- Core World / Scene / UI / Field / Lifecycle (1..15) ---
    {
        "opcode": 1,
        "cppEnum": "SpawnEntity",
        "dasFn": "queue_spawn_entity",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("uuidHigh", "u64", "uuid"),
            ("uuidLow", "u64", "uuid"),
            ("parentHigh", "u64", "uuid"),
            ("parentLow", "u64", "uuid"),
            ("kind", "u32", "id"),
            ("flags", "u32", "bits"),
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("rotation", "f32", "rad"),
            ("scaleX", "f32", "scale"),
            ("scaleY", "f32", "scale"),
            ("width", "f32", "world_px"),
            ("height", "f32", "world_px"),
            ("hp", "i32", "count"),
        ),
    },
    {
        "opcode": 2,
        "cppEnum": "DestroyEntity",
        "dasFn": "queue_destroy_entity_by_uuid",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (("uuidHigh", "u64", "uuid"), ("uuidLow", "u64", "uuid")),
    },
    {
        "opcode": 3,
        "cppEnum": "SetParent",
        "dasFn": "queue_set_parent_by_uuid",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("childHigh", "u64", "uuid"),
            ("childLow", "u64", "uuid"),
            ("parentHigh", "u64", "uuid"),
            ("parentLow", "u64", "uuid"),
        ),
    },
    {
        "opcode": 4,
        "cppEnum": "SetLocalTransform",
        "dasFn": "queue_set_local_transform_by_uuid",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("uuidHigh", "u64", "uuid"),
            ("uuidLow", "u64", "uuid"),
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("rotation", "f32", "rad"),
            ("scaleX", "f32", "scale"),
            ("scaleY", "f32", "scale"),
        ),
    },
    {
        "opcode": 5,
        "cppEnum": "SetEntityProps",
        "dasFn": "queue_set_entity_props_by_uuid",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("uuidHigh", "u64", "uuid"),
            ("uuidLow", "u64", "uuid"),
            ("kind", "u32", "id"),
            ("flags", "u32", "bits"),
            ("vx", "f32", "world_px_per_s"),
            ("vy", "f32", "world_px_per_s"),
            ("width", "f32", "world_px"),
            ("height", "f32", "world_px"),
            ("hp", "i32", "count"),
            ("custom0", "i64", "raw"),
            ("custom1", "i64", "raw"),
            ("custom2", "i64", "raw"),
            ("custom3", "i64", "raw"),
        ),
    },
    {
        "opcode": 6,
        "cppEnum": "StageSpriteVisual",
        "dasFn": "stage_sprite_visual_by_uuid",
        "family": "CoreWorld",
        "budgetDomain": "Scene",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("uuidHigh", "u64", "uuid"),
            ("uuidLow", "u64", "uuid"),
            ("textureAssetId", "u64", "asset_guid"),
            ("atlasTileIndex", "u32", "index"),
            ("colorRgba", "u32", "rgba8"),
            ("shape", "i32", "enum"),
            ("blend", "i32", "enum"),
            ("sampler", "i32", "enum"),
            ("cornerRadius", "f32", "logical_px"),
            ("materialSlotId", "u32", "id"),
            ("zOrder", "f32", "order"),
            ("sortLayer", "i32", "layer"),
            ("visible", "u8", "bool"),
        ),
    },
    {
        "opcode": 7,
        "cppEnum": "StageCameraRequest",
        "dasFn": "stage_camera_request",
        "family": "CoreWorld",
        "budgetDomain": "Other",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("zoom", "f32", "scale"),
            ("rotation", "f32", "rad"),
            ("setPosition", "u8", "bool"),
            ("setZoom", "u8", "bool"),
            ("setRotation", "u8", "bool"),
            ("snapImmediate", "u8", "bool"),
        ),
    },
    {
        "opcode": 8,
        "cppEnum": "StageVfxEvent",
        "dasFn": "stage_vfx_event",
        "family": "CoreWorld",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": False,
        "fields": (
            ("effectAssetId", "u64", "asset_guid"),
            ("attachHigh", "u64", "uuid"),
            ("attachLow", "u64", "uuid"),
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("dirX", "f32", "dir"),
            ("dirY", "f32", "dir"),
            ("burstCount", "u32", "count"),
            ("tintRgba", "u32", "rgba8"),
            ("scale", "f32", "scale"),
        ),
    },
    {
        "opcode": 9,
        "cppEnum": "WriteField",
        "dasFn": "write_field_i64",
        "family": "CoreWorld",
        "budgetDomain": "Other",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (
            ("typeGuid", "u64", "guid"),
            ("stableFieldId", "u64", "field_id"),
            ("kind", "u32", "enum"),
            ("valueBits", "u64", "bits"),
        ),
    },
    {
        "opcode": 10,
        "cppEnum": "StageUiBind",
        "dasFn": "stage_ui_bind_i32",
        "family": "CoreWorld",
        "budgetDomain": "Ui",
        "capability": "Ui",
        "createsLocalRef": False,
        "fields": (
            ("kind", "u32", "enum"),
            ("modelName", "utf8", "id"),
            ("fieldName", "utf8", "id"),
            ("payload", "utf8", "value"),
        ),
    },
    {
        "opcode": 11,
        "cppEnum": "StageUiWindow",
        "dasFn": "stage_ui_push_window",
        "family": "CoreWorld",
        "budgetDomain": "Ui",
        "capability": "Ui",
        "createsLocalRef": False,
        "fields": (
            ("kind", "i32", "enum"),
            ("layerMode", "i32", "enum"),
            ("windowId", "utf8", "id"),
            ("rmlAsset", "utf8", "path"),
            ("styleAsset", "utf8", "path"),
        ),
    },
    {
        "opcode": 12,
        "cppEnum": "StageLocaleSwitch",
        "dasFn": "stage_locale_switch",
        "family": "CoreWorld",
        "budgetDomain": "Ui",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (("localeTag", "utf8", "bcp47"),),
    },
    {
        "opcode": 13,
        "cppEnum": "RequestLevelSwitch",
        "dasFn": "request_level_switch",
        "family": "CoreWorld",
        "budgetDomain": "Other",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (("targetLevelId", "u32", "id"), ("targetSceneName", "utf8", "id")),
    },
    {
        "opcode": 14,
        "cppEnum": "RequestRestart",
        "dasFn": "request_restart",
        "family": "CoreWorld",
        "budgetDomain": "Other",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (),
    },
    {
        "opcode": 15,
        "cppEnum": "RequestSetPaused",
        "dasFn": "request_set_paused",
        "family": "CoreWorld",
        "budgetDomain": "Other",
        "capability": "Core",
        "createsLocalRef": False,
        "fields": (("paused", "u8", "bool"),),
    },
    # --- Family 1: Create & Assemble (16..25) ---
    {
        "opcode": 16,
        "cppEnum": "PresPrefabPrewarm",
        "dasFn": "pres_prefab_prewarm",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("assetGuid", "u64", "asset_guid"), ("scopeId", "u64", "scope_id")),
    },
    {
        "opcode": 17,
        "cppEnum": "PresPrefabInstantiate",
        "dasFn": "pres_prefab_instantiate",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": True,
        "fields": (
            ("assetGuid", "u64", "asset_guid"),
            ("entityUuidHigh", "u64", "uuid"),
            ("entityUuidLow", "u64", "uuid"),
            ("parentLocalOrUuid", "u32", "local_ref"),
            ("scopeId", "u64", "scope_id"),
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("scaleX", "f32", "scale"),
            ("scaleY", "f32", "scale"),
        ),
    },
    {
        "opcode": 18,
        "cppEnum": "PresPrefabPatch",
        "dasFn": "pres_prefab_patch",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("fieldStableId", "u64", "field_id"),
            ("valueBits", "u64", "bits"),
        ),
    },
    {
        "opcode": 19,
        "cppEnum": "PresComponentAdd",
        "dasFn": "pres_component_add",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentTypeGuid", "u64", "guid"),
            ("componentLocalKey", "u64", "stable_key"),
        ),
    },
    {
        "opcode": 20,
        "cppEnum": "PresComponentEnable",
        "dasFn": "pres_component_enable",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("enabled", "u8", "bool"),
        ),
    },
    {
        "opcode": 21,
        "cppEnum": "PresComponentSetParent",
        "dasFn": "pres_component_set_parent",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("childLocalRef", "u32", "local_ref"),
            ("parentLocalRef", "u32", "local_ref"),
            ("keepWorldTransform", "u8", "bool"),
        ),
    },
    {
        "opcode": 22,
        "cppEnum": "PresComponentRemove",
        "dasFn": "pres_component_remove",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
        ),
    },
    {
        "opcode": 23,
        "cppEnum": "PresSpriteBind",
        "dasFn": "pres_sprite_bind",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("spriteGuid", "u64", "asset_guid"),
            ("flipX", "u8", "bool"),
            ("flipY", "u8", "bool"),
        ),
    },
    {
        "opcode": 24,
        "cppEnum": "PresOrderSetGroup",
        "dasFn": "pres_order_set_group",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("groupId", "u32", "id"),
            ("axisMode", "u32", "enum"),
            ("order", "i32", "order"),
        ),
    },
    {
        "opcode": 25,
        "cppEnum": "PresOrderInsertAtSlot",
        "dasFn": "pres_order_insert_at_slot",
        "family": "CreateAssemble",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("hostLocalRef", "u32", "local_ref"),
            ("slotKey", "u64", "stable_key"),
        ),
    },
    # --- Family 2: Character & Skill (26..35) ---
    {
        "opcode": 26,
        "cppEnum": "PresEffectPlay",
        "dasFn": "pres_effect_play",
        "family": "CharacterSkill",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": True,
        "fields": (
            ("effectAssetGuid", "u64", "asset_guid"),
            ("attachLocalRef", "u32", "local_ref"),
            ("socketKey", "u64", "stable_key"),
            ("timeDomain", "u32", "enum"),
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("scale", "f32", "scale"),
            ("burstCount", "u32", "count"),
        ),
    },
    {
        "opcode": 27,
        "cppEnum": "PresEffectBurst",
        "dasFn": "pres_effect_burst",
        "family": "CharacterSkill",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": False,
        "fields": (
            ("instanceLocalRef", "u32", "local_ref"),
            ("playGeneration", "u32", "gen"),
            ("burstCount", "u32", "count"),
            ("scale", "f32", "scale"),
        ),
    },
    {
        "opcode": 28,
        "cppEnum": "PresSpinePlayTrack",
        "dasFn": "pres_spine_play_track",
        "family": "CharacterSkill",
        "budgetDomain": "Scene",
        "capability": "Spine",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("trackIndex", "u32", "index"),
            ("animKey", "u64", "stable_key"),
            ("loop", "u8", "bool"),
            ("mixDurationSec", "f32", "sec"),
        ),
    },
    {
        "opcode": 29,
        "cppEnum": "PresSpineSetSkin",
        "dasFn": "pres_spine_set_skin",
        "family": "CharacterSkill",
        "budgetDomain": "Scene",
        "capability": "Spine",
        "createsLocalRef": False,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("skinKey", "u64", "stable_key")),
    },
    {
        "opcode": 30,
        "cppEnum": "PresSpineBindSocket",
        "dasFn": "pres_spine_bind_socket",
        "family": "CharacterSkill",
        "budgetDomain": "Scene",
        "capability": "Spine",
        "createsLocalRef": True,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("socketKey", "u64", "stable_key")),
    },
    {
        "opcode": 31,
        "cppEnum": "PresSpineSplitSlot",
        "dasFn": "pres_spine_split_slot",
        "family": "CharacterSkill",
        "budgetDomain": "Scene",
        "capability": "Spine",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("slotKey", "u64", "stable_key"),
            ("splitOrder", "i32", "order"),
        ),
    },
    {
        "opcode": 32,
        "cppEnum": "PresTimeSetRate",
        "dasFn": "pres_time_set_rate",
        "family": "CharacterSkill",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("timeDomain", "u32", "enum"),
            ("rate", "f32", "multiplier"),
        ),
    },
    {
        "opcode": 33,
        "cppEnum": "PresTimePause",
        "dasFn": "pres_time_pause",
        "family": "CharacterSkill",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("timeDomain", "u32", "enum"),
            ("paused", "u8", "bool"),
        ),
    },
    {
        "opcode": 34,
        "cppEnum": "PresTimeRestart",
        "dasFn": "pres_time_restart",
        "family": "CharacterSkill",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("timeDomain", "u32", "enum")),
    },
    {
        "opcode": 35,
        "cppEnum": "PresTimeSubscribe",
        "dasFn": "pres_time_subscribe",
        "family": "CharacterSkill",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("eventKey", "u64", "stable_key"),
            ("subscriptionKey", "u64", "stable_key"),
            ("playGeneration", "u32", "gen"),
        ),
    },
    # --- Family 3: Property & Draw (36..49) ---
    {
        "opcode": 36,
        "cppEnum": "PresMaterialSetParam",
        "dasFn": "pres_material_set_param",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("materialSlotId", "u32", "id"),
            ("paramStableId", "u64", "field_id"),
            ("valueType", "u32", "enum"),
            ("v0", "f32", "scalar"),
            ("v1", "f32", "scalar"),
            ("v2", "f32", "scalar"),
            ("v3", "f32", "scalar"),
        ),
    },
    {
        "opcode": 37,
        "cppEnum": "PresMaterialClearParam",
        "dasFn": "pres_material_clear_param",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("materialSlotId", "u32", "id"),
            ("paramStableId", "u64", "field_id"),
        ),
    },
    {
        "opcode": 38,
        "cppEnum": "PresTweenSequence",
        "dasFn": "pres_tween_sequence",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": True,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("propertyStableId", "u64", "field_id"),
            ("fromValue", "f32", "scalar"),
            ("toValue", "f32", "scalar"),
            ("durationSec", "f32", "sec"),
            ("easeKind", "u32", "enum"),
            ("timeDomain", "u32", "enum"),
        ),
    },
    {
        "opcode": 39,
        "cppEnum": "PresTweenControl",
        "dasFn": "pres_tween_control",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("tweenLocalRef", "u32", "local_ref"),
            ("playGeneration", "u32", "gen"),
            ("action", "u32", "enum"),
            ("seekTimeSec", "f32", "sec"),
        ),
    },
    {
        "opcode": 40,
        "cppEnum": "PresGeometrySetPoints",
        "dasFn": "pres_geometry_set_points",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("pointCount", "u32", "count"),
            ("width", "f32", "world_px"),
        ),
    },
    {
        "opcode": 41,
        "cppEnum": "PresGeometryAttachEndpoints",
        "dasFn": "pres_geometry_attach_endpoints",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("startLocalRef", "u32", "local_ref"),
            ("endLocalRef", "u32", "local_ref"),
        ),
    },
    {
        "opcode": 42,
        "cppEnum": "PresDrawBegin",
        "dasFn": "pres_draw_begin",
        "family": "PropertyDraw",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("cameraId", "u32", "id"), ("layerOrder", "i32", "order")),
    },
    {
        "opcode": 43,
        "cppEnum": "PresDrawSector",
        "dasFn": "pres_draw_sector",
        "family": "PropertyDraw",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("x", "f32", "world_px"),
            ("y", "f32", "world_px"),
            ("radius", "f32", "world_px"),
            ("facingRad", "f32", "rad"),
            ("angleRad", "f32", "rad"),
            ("colorRgba", "u32", "rgba8"),
            ("segments", "u32", "count"),
        ),
    },
    {
        "opcode": 44,
        "cppEnum": "PresDrawPolyline",
        "dasFn": "pres_draw_polyline",
        "family": "PropertyDraw",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("x0", "f32", "world_px"),
            ("y0", "f32", "world_px"),
            ("x1", "f32", "world_px"),
            ("y1", "f32", "world_px"),
            ("width", "f32", "world_px"),
            ("colorRgba", "u32", "rgba8"),
        ),
    },
    {
        "opcode": 45,
        "cppEnum": "PresDrawEnd",
        "dasFn": "pres_draw_end",
        "family": "PropertyDraw",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (),
    },
    {
        "opcode": 46,
        "cppEnum": "PresMaskPush",
        "dasFn": "pres_mask_push",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("canvasId", "u32", "id"),
            ("maskLocalRef", "u32", "local_ref"),
            ("softEdge", "f32", "logical_px"),
            ("inverted", "u8", "bool"),
        ),
    },
    {
        "opcode": 47,
        "cppEnum": "PresMaskBind",
        "dasFn": "pres_mask_bind",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("maskAssetGuid", "u64", "asset_guid")),
    },
    {
        "opcode": 48,
        "cppEnum": "PresMaskPop",
        "dasFn": "pres_mask_pop",
        "family": "PropertyDraw",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("canvasId", "u32", "id"),),
    },
    {
        "opcode": 49,
        "cppEnum": "PresQualityRequestTier",
        "dasFn": "pres_quality_request_tier",
        "family": "PropertyDraw",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("tierId", "u32", "enum"),),
    },
    # --- Family 4: Camera, RT & UI (50..58) ---
    {
        "opcode": 50,
        "cppEnum": "PresCameraFollow",
        "dasFn": "pres_camera_follow",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("cameraId", "u32", "id"),
            ("targetLocalRef", "u32", "local_ref"),
            ("damping", "f32", "sec"),
        ),
    },
    {
        "opcode": 51,
        "cppEnum": "PresCameraShake",
        "dasFn": "pres_camera_shake",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("cameraId", "u32", "id"),
            ("amplitude", "f32", "world_px"),
            ("durationSec", "f32", "sec"),
        ),
    },
    {
        "opcode": 52,
        "cppEnum": "PresCameraParallax",
        "dasFn": "pres_camera_parallax",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("layerId", "u32", "id"),
            ("cameraId", "u32", "id"),
            ("factorX", "f32", "scale"),
            ("factorY", "f32", "scale"),
        ),
    },
    {
        "opcode": 53,
        "cppEnum": "PresTargetCreate",
        "dasFn": "pres_target_create",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "OffscreenTarget",
        "createsLocalRef": True,
        "fields": (
            ("width", "u32", "px"),
            ("height", "u32", "px"),
            ("format", "u32", "enum"),
            ("scopeId", "u64", "scope_id"),
        ),
    },
    {
        "opcode": 54,
        "cppEnum": "PresTargetRoute",
        "dasFn": "pres_target_route",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "OffscreenTarget",
        "createsLocalRef": False,
        "fields": (
            ("cameraId", "u32", "id"),
            ("rootLocalRef", "u32", "local_ref"),
            ("targetLocalRef", "u32", "local_ref"),
        ),
    },
    {
        "opcode": 55,
        "cppEnum": "PresTargetReadAsync",
        "dasFn": "pres_target_read_async",
        "family": "CameraRtUi",
        "budgetDomain": "Other",
        "capability": "OffscreenTarget",
        "createsLocalRef": False,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("requestTag", "u64", "tag")),
    },
    {
        "opcode": 56,
        "cppEnum": "PresUiBindImage",
        "dasFn": "pres_ui_bind_image",
        "family": "CameraRtUi",
        "budgetDomain": "Ui",
        "capability": "Ui",
        "createsLocalRef": False,
        "fields": (
            ("windowLeaseId", "u64", "lease_id"),
            ("slotKey", "u64", "stable_key"),
            ("targetLocalRef", "u32", "local_ref"),
            ("bindingGeneration", "u32", "gen"),
        ),
    },
    {
        "opcode": 57,
        "cppEnum": "PresUiBindVisual",
        "dasFn": "pres_ui_bind_visual",
        "family": "CameraRtUi",
        "budgetDomain": "Ui",
        "capability": "Ui",
        "createsLocalRef": False,
        "fields": (
            ("windowLeaseId", "u64", "lease_id"),
            ("slotKey", "u64", "stable_key"),
            ("visualLocalRef", "u32", "local_ref"),
            ("bindingGeneration", "u32", "gen"),
        ),
    },
    {
        "opcode": 58,
        "cppEnum": "PresUiUnbind",
        "dasFn": "pres_ui_unbind",
        "family": "CameraRtUi",
        "budgetDomain": "Ui",
        "capability": "Ui",
        "createsLocalRef": False,
        "fields": (
            ("windowLeaseId", "u64", "lease_id"),
            ("slotKey", "u64", "stable_key"),
            ("bindingGeneration", "u32", "gen"),
        ),
    },
    # --- Family 5: Stop & Recycle (59..64) ---
    {
        "opcode": 59,
        "cppEnum": "PresEffectDetach",
        "dasFn": "pres_effect_detach",
        "family": "StopRecycle",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": False,
        "fields": (
            ("instanceLocalRef", "u32", "local_ref"),
            ("playGeneration", "u32", "gen"),
            ("keepWorld", "u8", "bool"),
        ),
    },
    {
        "opcode": 60,
        "cppEnum": "PresEffectStopEmission",
        "dasFn": "pres_effect_stop_emission",
        "family": "StopRecycle",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": False,
        "fields": (
            ("instanceLocalRef", "u32", "local_ref"),
            ("playGeneration", "u32", "gen"),
            ("keepTail", "u8", "bool"),
        ),
    },
    {
        "opcode": 61,
        "cppEnum": "PresEffectRelease",
        "dasFn": "pres_effect_release",
        "family": "StopRecycle",
        "budgetDomain": "Vfx",
        "capability": "Vfx",
        "createsLocalRef": False,
        "fields": (("instanceLocalRef", "u32", "local_ref"), ("playGeneration", "u32", "gen")),
    },
    {
        "opcode": 62,
        "cppEnum": "PresGeometryStopSampling",
        "dasFn": "pres_geometry_stop_sampling",
        "family": "StopRecycle",
        "budgetDomain": "Scene",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (
            ("targetLocalRef", "u32", "local_ref"),
            ("componentLocalKey", "u64", "stable_key"),
            ("keepTail", "u8", "bool"),
        ),
    },
    {
        "opcode": 63,
        "cppEnum": "PresTargetRelease",
        "dasFn": "pres_target_release",
        "family": "StopRecycle",
        "budgetDomain": "Other",
        "capability": "OffscreenTarget",
        "createsLocalRef": False,
        "fields": (("targetLocalRef", "u32", "local_ref"), ("deviceGeneration", "u32", "gen")),
    },
    {
        "opcode": 64,
        "cppEnum": "PresScopeRetire",
        "dasFn": "pres_scope_retire",
        "family": "StopRecycle",
        "budgetDomain": "Other",
        "capability": "Presentation",
        "createsLocalRef": False,
        "fields": (("scopeId", "u64", "scope_id"), ("scopeGeneration", "u32", "gen")),
    },
)


def canonical_protocol_document() -> dict[str, Any]:
    """Build the canonical presentation protocol descriptor for deterministic hashing."""
    seen_codes: set[int] = set()
    seen_enums: set[str] = set()
    ops_out: list[dict[str, Any]] = []
    for entry in UNIFIED_OPS:
        code = int(entry["opcode"])
        if code <= 0 or code in seen_codes:
            raise ValueError(f"invalid or duplicate opcode {code}")
        enum_name = str(entry["cppEnum"])
        if enum_name in seen_enums:
            raise ValueError(f"duplicate cppEnum {enum_name}")
        seen_codes.add(code)
        seen_enums.add(enum_name)
        ops_out.append(
            {
                "opcode": code,
                "cppEnum": enum_name,
                "dasFn": str(entry["dasFn"]),
                "family": str(entry["family"]),
                "budgetDomain": str(entry["budgetDomain"]),
                "capability": str(entry["capability"]),
                "createsLocalRef": bool(entry["createsLocalRef"]),
                "fields": [
                    {"name": name, "type": ftype, "unit": unit}
                    for name, ftype, unit in entry["fields"]
                ],
            }
        )
    ops_out.sort(key=lambda item: item["opcode"])
    return {
        "protocolMajor": PRESENTATION_PROTOCOL_MAJOR,
        "protocolMinor": PRESENTATION_PROTOCOL_MINOR,
        "capacities": dict(sorted(BATCH_CAPACITIES.items())),
        "families": [{"name": n, "id": i} for n, i in OP_FAMILIES],
        "budgetDomains": [{"name": n, "id": i} for n, i in BUDGET_DOMAINS],
        "errorMapping": [{"name": n, "code": c} for n, c in ERROR_MAPPING],
        "operations": ops_out,
    }


def presentation_protocol_digest(doc: dict[str, Any] | None = None) -> str:
    payload = canonical_protocol_document() if doc is None else doc
    raw = json.dumps(payload, separators=(",", ":"), sort_keys=True, ensure_ascii=True)
    return hashlib.sha256(raw.encode("utf-8")).hexdigest()


def render_presentation_ops_cpp() -> str:
    doc = canonical_protocol_document()
    digest = presentation_protocol_digest(doc)
    lines: list[str] = [
        "// Generated by tools/binding_generator/presentation_ops.py. Do not edit.",
        "#pragma once",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "namespace nova::generated::presentation_ops {",
        "",
        f"inline constexpr uint16_t kProtocolMajor = {PRESENTATION_PROTOCOL_MAJOR}u;",
        f"inline constexpr uint16_t kProtocolMinor = {PRESENTATION_PROTOCOL_MINOR}u;",
        f'inline constexpr const char* kProtocolDigestSha256 = "{digest}";',
        f"inline constexpr uint32_t kMaxUiInboundActions = {BATCH_CAPACITIES['uiInboundActionsPerStep']}u;",
        f"inline constexpr uint32_t kMaxSceneOps = {BATCH_CAPACITIES['sceneOpsPerStep']}u;",
        f"inline constexpr uint32_t kMaxUiOps = {BATCH_CAPACITIES['uiOpsPerStep']}u;",
        f"inline constexpr uint32_t kMaxVfxOps = {BATCH_CAPACITIES['vfxOpsPerStep']}u;",
        f"inline constexpr uint32_t kMaxTotalOps = {BATCH_CAPACITIES['totalOpsPerStep']}u;",
        f"inline constexpr uint32_t kMaxPersistentFields = {BATCH_CAPACITIES['persistentFields']}u;",
        f"inline constexpr uint32_t kMaxPresentationOps = {BATCH_CAPACITIES['presentationOpsPerStep']}u;",
        f"inline constexpr uint32_t kMaxBatchPayloadBytes = {BATCH_CAPACITIES['batchPayloadBytes']}u;",
        "",
        "enum class OpFamily : uint8_t {",
    ]
    for name, value in OP_FAMILIES:
        lines.append(f"    {name} = {value}u,")
    lines.extend([
        "};",
        "",
        "enum class BudgetDomain : uint8_t {",
    ])
    for name, value in BUDGET_DOMAINS:
        lines.append(f"    {name} = {value}u,")
    lines.extend([
        "};",
        "",
        "enum class OpCode : uint16_t {",
        "    None = 0u,",
    ])
    for op in doc["operations"]:
        lines.append(f"    {op['cppEnum']} = {op['opcode']}u,")
    lines.extend([
        "};",
        "",
        "struct OpDescriptor {",
        "    OpCode opcode;",
        "    OpFamily family;",
        "    BudgetDomain domain;",
        "    bool createsLocalRef;",
        "    uint16_t fieldCount;",
        "    const char* dasName;",
        "};",
        "",
        "inline constexpr OpDescriptor kOpTable[] = {",
    ])
    for op in doc["operations"]:
        creates = "true" if op["createsLocalRef"] else "false"
        lines.append(
            f'    {{OpCode::{op["cppEnum"]}, OpFamily::{op["family"]}, BudgetDomain::{op["budgetDomain"]}, '
            f'{creates}, {len(op["fields"])}u, "{op["dasFn"]}"}},'
        )
    lines.extend([
        "};",
        f"inline constexpr uint32_t kOpCount = {len(doc['operations'])}u;",
        "",
        "} // namespace nova::generated::presentation_ops",
        "",
    ])
    return "\n".join(lines)


def verify_repo_parity(repo_root: Path) -> list[str]:
    """Verify 1:1 parity across script_world_api.hpp, script_bridge_das.cpp, and NanoAOT templates."""
    errors: list[str] = []
    doc = canonical_protocol_document()
    expected_digest = presentation_protocol_digest(doc)

    api_path = repo_root / "engine/runtime_2d/script_world_api.hpp"
    bridge_path = repo_root / "engine/runtime_2d/script_bridge_das.cpp"
    nano_das_path = repo_root / "templates/web/runtime2d_nano_aot_module.das"
    nano_host_path = repo_root / "templates/web/runtime2d_nano_aot_host.cpp.tmpl"

    for p in (api_path, bridge_path, nano_das_path, nano_host_path):
        if not p.is_file():
            errors.append(f"missing required bridge file: {p}")
            return errors

    api_txt = api_path.read_text(encoding="utf-8")
    bridge_txt = bridge_path.read_text(encoding="utf-8")
    nano_das_txt = nano_das_path.read_text(encoding="utf-8")
    nano_host_txt = nano_host_path.read_text(encoding="utf-8")

    if expected_digest not in api_txt:
        errors.append(f"script_world_api.hpp missing presentation protocol digest {expected_digest}")
    if expected_digest not in nano_das_txt:
        errors.append(f"runtime2d_nano_aot_module.das missing presentation protocol digest {expected_digest}")

    interp_fns = set(re.findall(r'das::addExtern<[^>]+>\(\*this,\s*lib,\s*"([a-z0-9_]+)"', bridge_txt))
    nano_fns = set(re.findall(r"^\s*def\s+public\s+([a-z0-9_]+)\s*\(", nano_das_txt, re.M))

    missing_in_nano = sorted(interp_fns - nano_fns)
    missing_in_interp = sorted(nano_fns - interp_fns)
    if missing_in_nano:
        errors.append(f"Interpreter functions missing in NanoAOT module: {missing_in_nano}")
    if missing_in_interp:
        errors.append(f"NanoAOT functions missing in Interpreter bridge: {missing_in_interp}")

    for op in doc["operations"]:
        das_fn = op["dasFn"]
        if das_fn not in interp_fns:
            errors.append(f"unified op {op['opcode']} ({op['cppEnum']}): '{das_fn}' missing in script_bridge_das.cpp")
        if das_fn not in nano_fns:
            errors.append(f"unified op {op['opcode']} ({op['cppEnum']}): '{das_fn}' missing in runtime2d_nano_aot_module.das")

    interp_consts = dict(re.findall(r'das::addConstant<int32_t>\(\*this,\s*"(SCRIPT_[A-Z0-9_]+)",\s*(\d+)\)', bridge_txt))
    nano_consts = dict(re.findall(r"^\s*let\s+public\s+(SCRIPT_[A-Z0-9_]+)\s*=\s*(\d+)\s*$", nano_das_txt, re.M))
    if interp_consts != nano_consts:
        errors.append(f"SCRIPT_* constant mismatch: interp={len(interp_consts)} nano={len(nano_consts)}")

    if "kScriptMaxUiEventsPerStep" not in nano_host_txt:
        errors.append("runtime2d_nano_aot_host.cpp.tmpl missing kScriptMaxUiEventsPerStep (TD-017)")
    if "WorldUiActionEvent[32]" not in nano_das_txt:
        errors.append("runtime2d_nano_aot_module.das missing WorldUiActionEvent[32] (TD-017)")

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=None, help="Emit generated header and manifest here")
    parser.add_argument("--print-digest", action="store_true", help="Print the SHA-256 presentation protocol digest")
    parser.add_argument("--verify-repo", type=Path, default=None, help="Verify 1:1 bridge parity against repo root")
    args = parser.parse_args(argv)

    doc = canonical_protocol_document()
    digest = presentation_protocol_digest(doc)

    if args.print_digest:
        print(digest)

    if args.out_dir is not None:
        args.out_dir.mkdir(parents=True, exist_ok=True)
        hdr = render_presentation_ops_cpp()
        (args.out_dir / "presentation_ops_generated.hpp").write_text(hdr, encoding="utf-8", newline="\n")
        manifest = {
            "protocolDigestSha256": digest,
            "protocol": doc,
            "generatedHeaderSha256": hashlib.sha256(hdr.encode("utf-8")).hexdigest(),
        }
        (args.out_dir / "presentation_protocol_manifest.json").write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n"
        )
        print(f"presentation_protocol_digest={digest} ops={len(doc['operations'])}")

    if args.verify_repo is not None:
        errs = verify_repo_parity(args.verify_repo)
        if errs:
            for err in errs:
                print(f"FAIL: {err}", file=sys.stderr)
            return 1
        print(f"PASS presentation_ops_parity ops={len(doc['operations'])} digest={digest}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
