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


VALID_FIELD_TYPES: frozenset[str] = frozenset({"u8", "i32", "u32", "i64", "u64", "f32", "f64", "utf8"})
IDENTIFIER_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def validate_protocol_table(
    ops: tuple[dict[str, Any], ...] | list[dict[str, Any]] = UNIFIED_OPS,
    capacities: dict[str, int] = BATCH_CAPACITIES,
    families: tuple[tuple[str, int], ...] | list[tuple[str, int]] = OP_FAMILIES,
    budget_domains: tuple[tuple[str, int], ...] | list[tuple[str, int]] = BUDGET_DOMAINS,
    error_mapping: tuple[tuple[str, int], ...] | list[tuple[str, int]] = ERROR_MAPPING,
) -> list[str]:
    """Fail-closed validation of presentation protocol tables (opcodes, IDs, names, types, capacities)."""
    errors: list[str] = []

    if not capacities:
        errors.append("capacities table is empty")
    else:
        for cap_name, cap_value in capacities.items():
            if not isinstance(cap_name, str) or not cap_name:
                errors.append("empty capacity key")
            if isinstance(cap_value, bool) or not isinstance(cap_value, int) or cap_value <= 0:
                errors.append(f"capacity '{cap_name}' must be a positive integer, got {cap_value!r}")

    family_names: set[str] = set()
    family_ids: set[int] = set()
    for fname, fid in families:
        if not isinstance(fname, str) or not IDENTIFIER_RE.match(fname):
            errors.append(f"invalid family name {fname!r}")
        elif fname in family_names:
            errors.append(f"duplicate family name '{fname}'")
        else:
            family_names.add(fname)
        if isinstance(fid, bool) or not isinstance(fid, int) or fid < 0:
            errors.append(f"invalid family id {fid!r} for '{fname}'")
        elif fid in family_ids:
            errors.append(f"duplicate family id {fid}")
        else:
            family_ids.add(fid)

    domain_names: set[str] = set()
    domain_ids: set[int] = set()
    for dname, did in budget_domains:
        if not isinstance(dname, str) or not IDENTIFIER_RE.match(dname):
            errors.append(f"invalid budgetDomain name {dname!r}")
        elif dname in domain_names:
            errors.append(f"duplicate budgetDomain name '{dname}'")
        else:
            domain_names.add(dname)
        if isinstance(did, bool) or not isinstance(did, int) or did < 0:
            errors.append(f"invalid budgetDomain id {did!r} for '{dname}'")
        elif did in domain_ids:
            errors.append(f"duplicate budgetDomain id {did}")
        else:
            domain_ids.add(did)

    err_names: set[str] = set()
    err_codes: list[int] = []
    seen_err_codes: set[int] = set()
    for ename, ecode in error_mapping:
        if not isinstance(ename, str) or not IDENTIFIER_RE.match(ename):
            errors.append(f"invalid errorMapping name {ename!r}")
        elif ename in err_names:
            errors.append(f"duplicate errorMapping name '{ename}'")
        else:
            err_names.add(ename)
        if isinstance(ecode, bool) or not isinstance(ecode, int) or ecode < 0:
            errors.append(f"invalid errorMapping code {ecode!r} for '{ename}'")
        elif ecode in seen_err_codes:
            errors.append(f"duplicate errorMapping code {ecode}")
        else:
            seen_err_codes.add(ecode)
            err_codes.append(ecode)
    if err_codes and sorted(err_codes) != list(range(len(err_codes))):
        errors.append(f"errorMapping codes must be contiguous 0..{len(err_codes) - 1}, got {sorted(err_codes)}")

    if not ops:
        errors.append("operations table is empty")
        return errors

    seen_codes: set[int] = set()
    seen_enums: set[str] = set()
    seen_das_fns: set[str] = set()
    opcodes_list: list[int] = []
    for idx, entry in enumerate(ops):
        raw_code = entry.get("opcode")
        if isinstance(raw_code, bool) or not isinstance(raw_code, int) or raw_code <= 0:
            errors.append(f"op[{idx}]: invalid opcode {raw_code!r}")
            code = -1
        else:
            code = raw_code
            if code in seen_codes:
                errors.append(f"duplicate opcode {code}")
            else:
                seen_codes.add(code)
                opcodes_list.append(code)

        enum_name = entry.get("cppEnum")
        if not isinstance(enum_name, str) or not IDENTIFIER_RE.match(enum_name):
            errors.append(f"op[{idx}] (opcode={code}): invalid cppEnum {enum_name!r}")
        elif enum_name in seen_enums:
            errors.append(f"duplicate cppEnum '{enum_name}'")
        else:
            seen_enums.add(enum_name)

        das_fn = entry.get("dasFn")
        if not isinstance(das_fn, str) or not IDENTIFIER_RE.match(das_fn):
            errors.append(f"op[{idx}] (opcode={code}): invalid dasFn {das_fn!r}")
        elif das_fn in seen_das_fns:
            errors.append(f"duplicate dasFn '{das_fn}'")
        else:
            seen_das_fns.add(das_fn)

        family = entry.get("family")
        if family not in family_names:
            errors.append(f"op {code} ({enum_name}): unknown family {family!r}")

        domain = entry.get("budgetDomain")
        if domain not in domain_names:
            errors.append(f"op {code} ({enum_name}): unknown budgetDomain {domain!r}")

        cap = entry.get("capability")
        if not isinstance(cap, str) or not cap.strip():
            errors.append(f"op {code} ({enum_name}): missing capability")

        field_names: set[str] = set()
        for f_idx, field in enumerate(entry.get("fields", ())):
            if not isinstance(field, (tuple, list)) or len(field) != 3:
                errors.append(f"op {code} ({enum_name}) field[{f_idx}]: expected (name, type, unit)")
                continue
            fname, ftype, funit = field
            if not isinstance(fname, str) or not IDENTIFIER_RE.match(fname):
                errors.append(f"op {code} ({enum_name}) field[{f_idx}]: invalid field name {fname!r}")
            elif fname in field_names:
                errors.append(f"op {code} ({enum_name}): duplicate field name '{fname}'")
            else:
                field_names.add(fname)
            if ftype not in VALID_FIELD_TYPES:
                errors.append(f"op {code} ({enum_name}) field '{fname}': unknown type {ftype!r}")
            if not isinstance(funit, str) or not funit.strip():
                errors.append(f"op {code} ({enum_name}) field '{fname}': empty unit")

    if opcodes_list and sorted(opcodes_list) != list(range(1, len(opcodes_list) + 1)):
        expected_set = set(range(1, max(opcodes_list) + 1))
        missing_ops = sorted(expected_set - seen_codes)
        errors.append(
            f"non-contiguous opcodes: expected 1..{len(opcodes_list)}, missing={missing_ops}"
        )

    return errors


def canonical_protocol_document() -> dict[str, Any]:
    """Build the canonical presentation protocol descriptor for deterministic hashing."""
    validation_errors = validate_protocol_table()
    if validation_errors:
        raise ValueError("invalid presentation protocol table: " + "; ".join(validation_errors))
    ops_out: list[dict[str, Any]] = []
    for entry in UNIFIED_OPS:
        code = int(entry["opcode"])
        enum_name = str(entry["cppEnum"])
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


def _parse_cpp_enum_entries(text: str, enum_name: str) -> tuple[list[tuple[str, int]], list[str]]:
    errors: list[str] = []
    m = re.search(rf"enum\s+class\s+{re.escape(enum_name)}\b[^{{]*\{{(.*?)\}};", text, re.S)
    if m is None:
        return [], [f"missing C++ enum '{enum_name}'"]
    body = re.sub(r"//[^\n]*", "", m.group(1))
    entries: list[tuple[str, int]] = []
    seen_names: set[str] = set()
    seen_vals: set[int] = set()
    next_val = 0
    for raw in body.split(","):
        item = raw.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = [part.strip() for part in item.split("=", 1)]
            expr_clean = re.sub(r"[uUlL]+$", "", expr)
            val = int(expr_clean, 0)
            next_val = val + 1
        else:
            name = item
            val = next_val
            next_val += 1
        if name in seen_names:
            errors.append(f"duplicate enumerator '{enum_name}::{name}'")
        if val in seen_vals:
            errors.append(f"duplicate numeric value {val} in enum '{enum_name}'")
        seen_names.add(name)
        seen_vals.add(val)
        entries.append((name, val))
    return entries, errors


def _cpp_type_to_das_type(raw_type: str) -> str:
    cleaned = raw_type.replace("const ", "").replace("&", "").strip()
    if cleaned.endswith("ScriptWorldBridgeCtx") or cleaned.endswith("ScriptStepCtx"):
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
    if cleaned in mapping:
        return mapping[cleaned]
    if "char*" in cleaned or "char *" in cleaned:
        return "string"
    if "das::Context*" in cleaned or "das::LineInfoArg*" in cleaned:
        return "DAS_INTERNAL"
    return cleaned


def _parse_cpp_params(params_raw: str) -> list[str]:
    if not params_raw.strip():
        return []
    out: list[str] = []
    for part in params_raw.split(","):
        part = part.strip().split("=")[0].strip()
        if not part:
            continue
        m = re.match(r"(.+?)[\s*&]+(\w+)$", part)
        type_text = part[: m.start(2)].strip() if m else part
        das_type = _cpp_type_to_das_type(type_text)
        if das_type != "DAS_INTERNAL":
            out.append(das_type)
    return out


def _parse_interp_signatures(bridge_txt: str) -> tuple[dict[str, tuple[list[str], str]], list[str]]:
    errors: list[str] = []
    sigs: dict[str, tuple[list[str], str]] = {}
    for cpp_fn, das_name in re.findall(
        r'das::addExtern<DAS_BIND_FUN\((\w+)\)>\(\*this,\s*lib,\s*"([a-z0-9_]+)"',
        bridge_txt,
    ):
        if das_name in sigs:
            errors.append(f"duplicate Interpreter bridge extern '{das_name}'")
            continue
        m = re.search(rf"([^\n;{{}}]+?)\b{re.escape(cpp_fn)}\s*\(([^)]*)\)\s*\{{", bridge_txt, re.S)
        if m is None:
            errors.append(f"Interpreter bridge extern '{das_name}' missing C++ definition '{cpp_fn}'")
            sigs[das_name] = ([], "unknown")
            continue
        ret_raw = " ".join(m.group(1).strip().split())
        ret_raw = re.sub(r"^(\[\[nodiscard\]\]\s*)?(static\s+|inline\s+)?", "", ret_raw).strip()
        params_raw = " ".join(m.group(2).strip().split())
        sigs[das_name] = (_parse_cpp_params(params_raw), _cpp_type_to_das_type(ret_raw))
    return sigs, errors


def _parse_nano_signatures(nano_das_txt: str) -> tuple[dict[str, tuple[list[str], str]], list[str]]:
    errors: list[str] = []
    sigs: dict[str, tuple[list[str], str]] = {}
    for m in re.finditer(
        r"^\s*def\s+public\s+([a-z0-9_]+)\s*\(([^)]*)\)\s*(?::\s*([^\s{]+))?\s*\{",
        nano_das_txt,
        re.M,
    ):
        das_name = m.group(1)
        if das_name in sigs:
            errors.append(f"duplicate NanoAOT public function '{das_name}'")
            continue
        params_raw = " ".join(m.group(2).strip().split())
        ret_das = (m.group(3) or "void").strip()
        param_types: list[str] = []
        for part in params_raw.split(";"):
            part = part.strip()
            if not part or ":" not in part:
                continue
            _, rhs = part.split(":", 1)
            ty = rhs.strip()
            if "Runtime2DWorldCtx" in ty or "Runtime2DStepCtx" in ty:
                ty = "CTX"
            param_types.append(ty)
        sigs[das_name] = (param_types, ret_das)
    return sigs, errors


def audit_bridge_width_truncations(repo_root: Path) -> list[str]:
    """Fail-closed audit for parameter/return width truncations across script bridges and C++ contracts."""
    errors: list[str] = []
    api_path = repo_root / "engine/runtime_2d/script_world_api.hpp"
    bridge_path = repo_root / "engine/runtime_2d/script_bridge_das.cpp"
    nano_das_path = repo_root / "templates/web/runtime2d_nano_aot_module.das"
    input_router_path = repo_root / "engine/input/input_router.hpp"

    for p in (api_path, bridge_path, nano_das_path):
        if not p.is_file():
            return [f"missing required bridge file: {p}"]

    api_txt = api_path.read_text(encoding="utf-8")
    bridge_txt = bridge_path.read_text(encoding="utf-8")
    nano_das_txt = nano_das_path.read_text(encoding="utf-8")
    input_router_txt = input_router_path.read_text(encoding="utf-8") if input_router_path.is_file() else ""

    interp_sigs, interp_errs = _parse_interp_signatures(bridge_txt)
    nano_sigs, nano_errs = _parse_nano_signatures(nano_das_txt)
    errors.extend(interp_errs)
    errors.extend(nano_errs)

    if re.search(r"double\s+fixedDt\s*=", api_txt):
        if "world_fixed_dt" in interp_sigs and interp_sigs["world_fixed_dt"][1] != "double":
            errors.append(
                f"width truncation: world_fixed_dt Interpreter return is '{interp_sigs['world_fixed_dt'][1]}', expected 'double'"
            )
        if "world_fixed_dt" in nano_sigs and nano_sigs["world_fixed_dt"][1] != "double":
            errors.append(
                f"width truncation: world_fixed_dt NanoAOT return is '{nano_sigs['world_fixed_dt'][1]}', expected 'double'"
            )

    if re.search(r"using\s+ComboId\s*=\s*uint64_t\s*;", input_router_txt):
        if re.search(r"bool\s+HasComboMatch\s*\(\s*uint32_t\b", api_txt):
            errors.append("width truncation: IScriptWorldContext::HasComboMatch narrows uint64_t ComboId to uint32_t")
        if "input_has_combo_match" in interp_sigs and interp_sigs["input_has_combo_match"][0] == ["CTX", "uint"]:
            errors.append("width truncation: input_has_combo_match Interpreter narrows uint64 ComboId to uint")
        if "input_has_combo_match" in nano_sigs and nano_sigs["input_has_combo_match"][0] == ["CTX", "uint"]:
            errors.append("width truncation: input_has_combo_match NanoAOT narrows uint64 ComboId to uint")

    if re.search(r"ReadAction\s*\(\s*uint64_t\b", api_txt):
        if re.search(r"bool\s+ConsumeBufferedAction\s*\(\s*uint32_t\b", api_txt):
            errors.append("width truncation: IScriptWorldContext::ConsumeBufferedAction narrows uint64_t ActionId to uint32_t")
        if "input_consume_buffered" in interp_sigs and interp_sigs["input_consume_buffered"][0] == ["CTX", "uint"]:
            errors.append("width truncation: input_consume_buffered Interpreter narrows uint64 ActionId to uint")
        if "input_consume_buffered" in nano_sigs and nano_sigs["input_consume_buffered"][0] == ["CTX", "uint"]:
            errors.append("width truncation: input_consume_buffered NanoAOT narrows uint64 ActionId to uint")

    if "world_find_nearest_entity" in interp_sigs and interp_sigs["world_find_nearest_entity"][1] == "uint64":
        errors.append("width truncation: world_find_nearest_entity Interpreter truncates 128-bit EntityUUID to uint64")
    if "world_find_nearest_entity" in nano_sigs and nano_sigs["world_find_nearest_entity"][1] == "uint64":
        errors.append("width truncation: world_find_nearest_entity NanoAOT truncates 128-bit EntityUUID to uint64")

    return errors


def verify_repo_parity(repo_root: Path, *, strict_widths: bool = False) -> list[str]:
    """Verify 1:1 parity across script_world_api.hpp, script_bridge_das.cpp, and NanoAOT templates.

    Validates protocol table invariants, ScriptUnifiedOpCode opcode/name match,
    ErrorCode/ContractError numeric alignment, duplicate symbols, exact
    Interpreter vs NanoAOT parameter and return type signatures, SCRIPT_*
    constants, and TD-017 capacities. Pass strict_widths=True to additionally
    fail-closed on C++/bridge scalar width truncations.
    """
    errors: list[str] = list(validate_protocol_table())
    if errors:
        return errors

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

    # Verify ScriptUnifiedOpCode enum matches UNIFIED_OPS 1:1 (catching missing/mismatched/duplicate opcodes).
    cpp_ops, cpp_op_errs = _parse_cpp_enum_entries(api_txt, "ScriptUnifiedOpCode")
    errors.extend(cpp_op_errs)
    if cpp_ops:
        expected_cpp_ops = [("None", 0)] + [(op["cppEnum"], op["opcode"]) for op in doc["operations"]]
        if cpp_ops != expected_cpp_ops:
            cpp_map = dict(cpp_ops)
            exp_map = dict(expected_cpp_ops)
            for name, code in expected_cpp_ops:
                if name not in cpp_map:
                    errors.append(f"ScriptUnifiedOpCode missing '{name}' = {code}")
                elif cpp_map[name] != code:
                    errors.append(f"ScriptUnifiedOpCode mismatch for '{name}': expected {code}, got {cpp_map[name]}")
            for name, code in cpp_ops:
                if name not in exp_map:
                    errors.append(f"ScriptUnifiedOpCode unexpected extra opcode '{name}' = {code}")

    # Verify ErrorCode and ContractError 1:1 alignment with ERROR_MAPPING when headers are present.
    err_path = repo_root / "engine/foundation/sequence/error.hpp"
    tickets_path = repo_root / "engine/runtime_2d/presentation/contract/tickets.hpp"
    expected_errors = list(ERROR_MAPPING)
    if err_path.is_file():
        err_entries, err_parse_errs = _parse_cpp_enum_entries(err_path.read_text(encoding="utf-8"), "ErrorCode")
        errors.extend(err_parse_errs)
        if err_entries != expected_errors:
            errors.append(f"ErrorCode enum mismatch against ERROR_MAPPING: got {len(err_entries)} entries")
    if tickets_path.is_file():
        ticket_entries, ticket_parse_errs = _parse_cpp_enum_entries(
            tickets_path.read_text(encoding="utf-8"), "ContractError"
        )
        errors.extend(ticket_parse_errs)
        if ticket_entries != expected_errors:
            errors.append(f"ContractError enum mismatch against ERROR_MAPPING: got {len(ticket_entries)} entries")

    interp_sigs, interp_sig_errs = _parse_interp_signatures(bridge_txt)
    nano_sigs, nano_sig_errs = _parse_nano_signatures(nano_das_txt)
    errors.extend(interp_sig_errs)
    errors.extend(nano_sig_errs)

    interp_fns = set(interp_sigs)
    nano_fns = set(nano_sigs)

    missing_in_nano = sorted(interp_fns - nano_fns)
    missing_in_interp = sorted(nano_fns - interp_fns)
    if missing_in_nano:
        errors.append(f"Interpreter functions missing in NanoAOT module: {missing_in_nano}")
    if missing_in_interp:
        errors.append(f"NanoAOT functions missing in Interpreter bridge: {missing_in_interp}")

    # Verify exact parameter types and return types match across Interpreter and NanoAOT.
    for fn_name in sorted(interp_fns & nano_fns):
        interp_params, interp_ret = interp_sigs[fn_name]
        nano_params, nano_ret = nano_sigs[fn_name]
        if interp_params != nano_params or interp_ret != nano_ret:
            errors.append(
                f"signature mismatch for '{fn_name}': "
                f"interp({', '.join(interp_params)}) -> {interp_ret} vs "
                f"nano({', '.join(nano_params)}) -> {nano_ret}"
            )

    for op in doc["operations"]:
        das_fn = op["dasFn"]
        if das_fn not in interp_fns:
            errors.append(f"unified op {op['opcode']} ({op['cppEnum']}): '{das_fn}' missing in script_bridge_das.cpp")
        if das_fn not in nano_fns:
            errors.append(f"unified op {op['opcode']} ({op['cppEnum']}): '{das_fn}' missing in runtime2d_nano_aot_module.das")

    interp_const_list = re.findall(r'das::addConstant<int32_t>\(\*this,\s*"(SCRIPT_[A-Z0-9_]+)",\s*(-?\d+)\)', bridge_txt)
    nano_const_list = re.findall(r"^\s*let\s+public\s+(SCRIPT_[A-Z0-9_]+)\s*=\s*(-?\d+)\s*$", nano_das_txt, re.M)
    interp_consts: dict[str, str] = {}
    for cname, cval in interp_const_list:
        if cname in interp_consts:
            errors.append(f"duplicate Interpreter constant '{cname}'")
        interp_consts[cname] = cval
    nano_consts: dict[str, str] = {}
    for cname, cval in nano_const_list:
        if cname in nano_consts:
            errors.append(f"duplicate NanoAOT constant '{cname}'")
        nano_consts[cname] = cval
    if interp_consts != nano_consts:
        errors.append(f"SCRIPT_* constant mismatch: interp={len(interp_consts)} nano={len(nano_consts)}")

    if "kScriptMaxUiEventsPerStep" not in nano_host_txt:
        errors.append("runtime2d_nano_aot_host.cpp.tmpl missing kScriptMaxUiEventsPerStep (TD-017)")
    if "WorldUiActionEvent[32]" not in nano_das_txt:
        errors.append("runtime2d_nano_aot_module.das missing WorldUiActionEvent[32] (TD-017)")

    # CORE-08 dual-bridge Spine stage-time >UINT32_MAX, composite skin, cross-step UUID, mix & event parity.
    val_m = re.search(r"ValidatePresentationCommand\b[\s\S]*", api_txt)
    val_txt = val_m.group(0) if val_m else ""
    if re.search(r"case\s+ScriptUnifiedOpCode::PresSpineSetSkin:\s*case\s+ScriptUnifiedOpCode::PresSpineBindSocket:", val_txt):
        errors.append("CORE-08: ValidatePresentationCommand must separate PresSpineSetSkin and PresSpineBindSocket")
    for spine_op in (
        "PresOrderInsertAtSlot",
        "PresSpinePlayTrack",
        "PresSpineSetSkin",
        "PresSpineBindSocket",
        "PresSpineSplitSlot",
    ):
        if not re.search(rf"case\s+ScriptUnifiedOpCode::{spine_op}:[\s\S]{{0,700}}UINT32_MAX", val_txt):
            errors.append(f"CORE-08: ValidatePresentationCommand missing >UINT32_MAX preflight for {spine_op}")
    core08_spine_fns = (
        "pres_spine_play_track_by_uuid",
        "pres_spine_play_track_with_mix_table",
        "pres_spine_play_track_with_mix_table_by_uuid",
        "pres_spine_set_skin_by_uuid",
        "pres_spine_set_composite_skin",
        "pres_spine_set_composite_skin_by_uuid",
        "pres_spine_bind_socket_by_uuid",
        "pres_spine_split_slot_by_uuid",
        "pres_spine_set_mix_rule",
        "pres_spine_set_mix_rule_by_uuid",
        "pres_spine_bind_event_vfx",
        "pres_spine_bind_event_vfx_by_uuid",
        "spine_anim_event_count",
        "spine_anim_event_actor_uuid_hi",
        "spine_anim_event_actor_uuid_lo",
        "spine_anim_event_key",
        "spine_anim_event_track",
        "spine_anim_event_int_value",
        "spine_anim_event_float_value",
        "spine_anim_event_time_sec",
    )
    for fn_name in core08_spine_fns:
        if fn_name not in interp_fns:
            errors.append(f"CORE-08: '{fn_name}' missing in script_bridge_das.cpp")
        if fn_name not in nano_fns:
            errors.append(f"CORE-08: '{fn_name}' missing in runtime2d_nano_aot_module.das")

    # CORE-28 U1-U4 dual-VM behavioral parity checks (entity_custom fault latch, active/layerMask/AABB snapshot).
    ec_m = re.search(r"EntityCustomFn\s*\([^)]*\)\s*\{([\s\S]*?)\n\}", bridge_txt)
    if ec_m is None or "LatchBridgeFirstError" not in ec_m.group(1):
        errors.append("CORE-28 U1: EntityCustomFn in script_bridge_das.cpp must latch InvalidArgument on slot >= 4")
    for field_tok in ("active", "layerMask", "hasWorldAabb", "aabbMinX", "aabbMinY", "aabbMaxX", "aabbMaxY"):
        if not re.search(rf"struct\s+ScriptEntitySnapshot\s*\{{[\s\S]*?\b{field_tok}\b[\s\S]*?\}};", api_txt):
            errors.append(f"CORE-28 U2-U4: ScriptEntitySnapshot missing field '{field_tok}'")
        if not re.search(rf"struct\s+WorldEntitySnapshot\s*\{{[\s\S]*?\b{field_tok}\b[\s\S]*?\}}", nano_das_txt):
            errors.append(f"CORE-28 U2-U4: WorldEntitySnapshot missing field '{field_tok}'")
    core28_spatial_fns = (
        "entity_active",
        "entity_layer_mask",
        "world_query_count_in_rect_filtered",
        "world_query_count_in_radius_filtered",
        "world_find_nearest_entity_filtered",
    )
    for fn_name in core28_spatial_fns:
        if fn_name not in interp_fns:
            errors.append(f"CORE-28: '{fn_name}' missing in script_bridge_das.cpp")
        if fn_name not in nano_fns:
            errors.append(f"CORE-28: '{fn_name}' missing in runtime2d_nano_aot_module.das")

    if strict_widths:
        errors.extend(audit_bridge_width_truncations(repo_root))

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=None, help="Emit generated header and manifest here")
    parser.add_argument("--print-digest", action="store_true", help="Print the SHA-256 presentation protocol digest")
    parser.add_argument("--verify-repo", type=Path, default=None, help="Verify 1:1 bridge parity against repo root")
    parser.add_argument(
        "--strict-widths",
        action="store_true",
        help="With --verify-repo, also fail-closed on C++/bridge scalar width truncations",
    )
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
        errs = verify_repo_parity(args.verify_repo, strict_widths=args.strict_widths)
        if errs:
            for err in errs:
                print(f"FAIL: {err}", file=sys.stderr)
            return 1
        print(f"PASS presentation_ops_parity ops={len(doc['operations'])} digest={digest}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
