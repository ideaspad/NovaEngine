"""Unified SHADER_PACKAGE v3 container emitter, validator, and extensible compute hook.

Matches the frozen P02/P08/P18 contract:
- Binary bundle: NVSH v1 (88B header, 176B entries, stage=1/2/4, Vulkan/WebGL2/D3D12)
  and NVSH v2 (Metal, stage=1/2/4, surfaceKind=Direct for FS & CS).
- Manifest schemaVersion=3 (exact 15 root keys):
  {schemaVersion, target, backendType, buildId, diskCacheHeader,
   stages, programs, pipelines, uses, computePipelines, computeUses,
   tiers, builtinPipelines, requiredVariants, totalVariants}
- Domain-separated keys: ["stage",3,...], ["program",3,...], ["graphics",3,...], ["compute",3,...].
- WebGL2 and Android GLES3 MUST have computePipelines=[] and computeUses=[] and zero storage resources.
- Preserves schemaVersion=2 (package_v2.py) 100% intact for existing tests.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

from .metal_bundle import metal_bindings, parse_nvsh_v2, serialize_nvsh_v2
from .nvsh import (
    build_nvsh_entry_from_stage,
    parse_nvsh_v1,
    resolve_target_spec,
    serialize_nvsh_v1,
)
from .package_v2 import (
    MAX_PREWARM_BYTES,
    MAX_TABLE_ENTRIES,
    VALID_ORIENTATIONS,
    VALID_SCALARS_INPUT,
    VALID_SLOT_COUNTS,
    VALID_SOURCES,
    VALID_TIERS,
    PackageError,
    _check_bool,
    _check_build_id,
    _check_exact_keys,
    _check_strictly_sorted,
    _DISK_CACHE_KEYS,
    _LAYOUT_KEYS,
    _MAPPING_KEYS,
    _PIPELINE_KEYS,
    _PROGRAM_KEYS,
    _REFLECTION_KEYS,
    _STAGE_KEYS,
    _STATE_KEYS,
    _TIERS_KEYS,
    _use_sort_key,
    _utf8_key,
    _validate_ubo_members,
    _publish_pair,
    merge_program_reflection,
    validate_fixed_state,
    validate_stage_request,
)
from .reflection import (
    MAX_WORKGROUP_AXIS,
    MAX_WORKGROUP_INVOCATIONS,
    UNIFIED_RESOURCE_KINDS,
    UNIFIED_STORAGE_KINDS,
    UNIFIED_WRITABLE_KINDS,
)
from .request import (
    canonical_v2,
    digest,
    hash_v2,
    parse_strict_json,
    validate_hex64,
    validate_rel_path,
    validate_u32,
    validate_utf8_name,
)

UNIFIED_SCHEMA_VERSION = 3
MAX_SHARED_MEMORY_BYTES = 65536

VALID_COMPUTE_CAPABILITIES = frozenset({
    "Compute",
    "IndirectIndexed",
    "StorageBuffer",
    "StorageTexture",
    "Subgroup",
})

VALID_COMPUTE_DRAW_MODES = frozenset({
    "DirectInstanced",
    "IndirectIndexed",
})

_V3_ROOT_KEYS = frozenset({
    "schemaVersion", "target", "backendType", "buildId", "diskCacheHeader",
    "stages", "programs", "pipelines", "uses",
    "computePipelines", "computeUses",
    "tiers", "builtinPipelines", "requiredVariants", "totalVariants",
})

_COMPUTE_PIPELINE_KEYS = frozenset({
    "computePipelineKey",
    "cs",
    "layout",
    "mapping",
    "mappingSha256",
    "outputLayoutSha256",
    "requiredCapabilities",
    "sharedMemoryBytes",
    "workgroupSize",
})

_METAL_KIND_BY_RESOURCE = {
    "buffer": "buffer",
    "storage_buffer_ro": "buffer",
    "storage_buffer_rw": "buffer",
    "texture": "texture",
    "storage_texture_ro": "texture",
    "storage_texture_rw": "texture",
    "sampler": "sampler",
}


# ---------------------------------------------------------------------------
# Reflection Validation (v3 Graphics + Compute)
# ---------------------------------------------------------------------------

def validate_reflection_v3(
    refl: Any,
    *,
    stage: str,
    target: str,
    backend_type: str,
    field: str = "reflection",
) -> dict[str, Any]:
    """Validate unified v3 stage reflection supporting graphics and optional compute stages."""
    spec = resolve_target_spec(target, backend_type)
    if stage not in ("vertex", "fragment", "compute"):
        raise PackageError("shader_stage", f"invalid v3 stage {stage!r}", field=field)
    if stage == "compute" and not spec.supports_compute:
        raise PackageError(
            "shader_target",
            f"compute stage is forbidden on ({target}, {backend_type})",
            field=field,
            target=target,
            backend_type=backend_type,
        )

    _check_exact_keys(refl, _REFLECTION_KEYS, field, code="shader_schema")
    layout = _check_exact_keys(refl["layout"], _LAYOUT_KEYS, f"{field}.layout", code="shader_schema")

    # 1. inputs
    inputs = layout["inputs"]
    if not isinstance(inputs, list):
        raise PackageError("shader_schema", f"{field}.layout.inputs must be an array", field=f"{field}.layout.inputs")
    if stage != "vertex" and len(inputs) != 0:
        raise PackageError("shader_stage", f"{stage} reflection.layout.inputs must be empty", field=f"{field}.layout.inputs")
    for idx, inp in enumerate(inputs):
        if not isinstance(inp, list) or len(inp) != 3:
            raise PackageError("shader_schema", f"invalid input tuple at {field}.layout.inputs[{idx}]", field=f"{field}.layout.inputs[{idx}]")
        loc = validate_u32(inp[0], f"{field}.layout.inputs[{idx}][0]", error_code="shader_schema")
        scalar = inp[1]
        comps = validate_u32(inp[2], f"{field}.layout.inputs[{idx}][2]", error_code="shader_schema")
        if loc > 15 or scalar not in VALID_SCALARS_INPUT or not (1 <= comps <= 4):
            raise PackageError("shader_stage", f"invalid input spec {inp!r}", field=f"{field}.layout.inputs[{idx}]")
    _check_strictly_sorted(inputs, lambda x: x[0], f"{field}.layout.inputs", code="shader_schema")

    # 2. resources
    resources = layout["resources"]
    if not isinstance(resources, list):
        raise PackageError("shader_schema", f"{field}.layout.resources must be an array", field=f"{field}.layout.resources")
    res_by_slot: dict[tuple[int, int], tuple[str, int, list]] = {}
    for idx, res in enumerate(resources):
        if not isinstance(res, list) or len(res) != 5:
            raise PackageError("shader_schema", f"invalid resource tuple at {field}.layout.resources[{idx}]", field=f"{field}.layout.resources[{idx}]")
        grp = validate_u32(res[0], f"{field}.layout.resources[{idx}][0]", error_code="shader_schema")
        bnd = validate_u32(res[1], f"{field}.layout.resources[{idx}][1]", error_code="shader_schema")
        kind = res[2]
        byte_size = validate_u32(res[3], f"{field}.layout.resources[{idx}][3]", error_code="shader_schema")
        members = res[4]
        if grp > 3 or bnd > 15:
            raise PackageError("shader_stage", f"resource slot ({grp},{bnd}) exceeds Nova limits", field=f"{field}.layout.resources[{idx}]")
        if kind not in UNIFIED_RESOURCE_KINDS:
            raise PackageError("shader_stage", f"unsupported v3 resource kind {kind!r}", field=f"{field}.layout.resources[{idx}]")
        if kind in UNIFIED_STORAGE_KINDS and spec.is_essl:
            raise PackageError(
                "shader_target",
                f"storage resource kind {kind!r} is forbidden on ESSL target ({target}, {backend_type})",
                field=f"{field}.layout.resources[{idx}]",
                target=target,
                backend_type=backend_type,
            )
        if kind in UNIFIED_WRITABLE_KINDS and stage != "compute":
            raise PackageError(
                "shader_stage",
                f"writable storage resource {kind!r} at ({grp},{bnd}) is only allowed in compute stage (got {stage!r})",
                field=f"{field}.layout.resources[{idx}]",
            )
        if not isinstance(members, list):
            raise PackageError("shader_schema", "resource members must be an array", field=f"{field}.layout.resources[{idx}][4]")
        if kind in ("texture", "sampler", "storage_texture_ro", "storage_texture_rw"):
            if byte_size != 0 or members:
                raise PackageError("shader_stage", f"{kind} resource must have byteSize=0 and members=[]", field=f"{field}.layout.resources[{idx}]")
        else:
            if byte_size == 0:
                raise PackageError("shader_stage", f"{kind} resource must have byteSize > 0", field=f"{field}.layout.resources[{idx}]")
            _validate_ubo_members(members, byte_size, f"{field}.layout.resources[{idx}][4]")
        res_by_slot[(grp, bnd)] = (kind, byte_size, members)
    _check_strictly_sorted(resources, lambda r: (r[0], r[1]), f"{field}.layout.resources", code="shader_schema")

    # 3. blocks (1:1 with UBO "buffer" resources)
    blocks = refl["blocks"]
    if not isinstance(blocks, list):
        raise PackageError("shader_schema", f"{field}.blocks must be an array", field=f"{field}.blocks")
    for idx, blk in enumerate(blocks):
        if not isinstance(blk, list) or len(blk) != 4:
            raise PackageError("shader_schema", f"invalid block entry at {field}.blocks[{idx}]", field=f"{field}.blocks[{idx}]")
        grp = validate_u32(blk[0], f"{field}.blocks[{idx}][0]", error_code="shader_schema")
        bnd = validate_u32(blk[1], f"{field}.blocks[{idx}][1]", error_code="shader_schema")
        validate_utf8_name(blk[2], f"{field}.blocks[{idx}][2]", error_code="shader_stage")
        _check_bool(blk[3], f"{field}.blocks[{idx}][3]", code="shader_schema")
        if res_by_slot.get((grp, bnd), (None,))[0] != "buffer":
            raise PackageError("shader_stage", f"block ({grp},{bnd}) does not reference a buffer (UBO) resource", field=f"{field}.blocks[{idx}]")
    _check_strictly_sorted(blocks, lambda b: (b[0], b[1]), f"{field}.blocks", code="shader_schema")
    buffer_slots = {slot for slot, info in res_by_slot.items() if info[0] == "buffer"}
    if {(b[0], b[1]) for b in blocks} != buffer_slots:
        raise PackageError("shader_stage", "blocks set does not match UBO buffer resources", field=f"{field}.blocks")

    # 4. pairs
    pairs = refl["pairs"]
    if not isinstance(pairs, list):
        raise PackageError("shader_schema", f"{field}.pairs must be an array", field=f"{field}.pairs")
    for idx, pair in enumerate(pairs):
        if not isinstance(pair, list) or len(pair) != 6:
            raise PackageError("shader_schema", f"invalid pair entry at {field}.pairs[{idx}]", field=f"{field}.pairs[{idx}]")
        ig = validate_u32(pair[0], f"{field}.pairs[{idx}][0]", error_code="shader_schema")
        ib = validate_u32(pair[1], f"{field}.pairs[{idx}][1]", error_code="shader_schema")
        sg = validate_u32(pair[2], f"{field}.pairs[{idx}][2]", error_code="shader_schema")
        sb = validate_u32(pair[3], f"{field}.pairs[{idx}][3]", error_code="shader_schema")
        name = validate_utf8_name(pair[4], f"{field}.pairs[{idx}][4]", allow_empty=(not spec.is_essl), error_code="shader_stage")
        may_opt = _check_bool(pair[5], f"{field}.pairs[{idx}][5]", code="shader_schema")
        if res_by_slot.get((ig, ib), (None,))[0] != "texture":
            raise PackageError("shader_stage", f"pair image ({ig},{ib}) is not a texture resource", field=f"{field}.pairs[{idx}]")
        if res_by_slot.get((sg, sb), (None,))[0] != "sampler":
            raise PackageError("shader_stage", f"pair sampler ({sg},{sb}) is not a sampler resource", field=f"{field}.pairs[{idx}]")
        if not spec.is_essl and (name != "" or may_opt is not False):
            raise PackageError("shader_stage", "non-ESSL pair must have name='' and mayOptimize=false", field=f"{field}.pairs[{idx}]")
    _check_strictly_sorted(pairs, lambda p: (p[0], p[1], p[2], p[3]), f"{field}.pairs", code="shader_schema")

    # 5. metalBindings
    metal = refl["metalBindings"]
    if not isinstance(metal, list):
        raise PackageError("shader_schema", f"{field}.metalBindings must be an array", field=f"{field}.metalBindings")
    if spec.nvsh_backend != "Metal":
        if metal:
            raise PackageError("shader_stage", "non-Metal reflection must have empty metalBindings", field=f"{field}.metalBindings")
    else:
        for idx, mb in enumerate(metal):
            if not isinstance(mb, list) or len(mb) != 5:
                raise PackageError("shader_schema", f"invalid metalBinding at {field}.metalBindings[{idx}]", field=f"{field}.metalBindings[{idx}]")
            grp = validate_u32(mb[0], f"{field}.metalBindings[{idx}][0]", error_code="shader_schema")
            bnd = validate_u32(mb[1], f"{field}.metalBindings[{idx}][1]", error_code="shader_schema")
            elem = validate_u32(mb[2], f"{field}.metalBindings[{idx}][2]", error_code="shader_schema")
            kind = mb[3]
            validate_u32(mb[4], f"{field}.metalBindings[{idx}][4]", error_code="shader_schema")
            res_kind = res_by_slot.get((grp, bnd), (None,))[0]
            if elem != 0 or _METAL_KIND_BY_RESOURCE.get(res_kind) != kind:
                raise PackageError("shader_stage", f"invalid metalBinding {mb!r}", field=f"{field}.metalBindings[{idx}]")
        _check_strictly_sorted(metal, lambda m: (m[0], m[1], m[2]), f"{field}.metalBindings", code="shader_schema")
        if metal != metal_bindings(resources, stage):
            raise PackageError("shader_stage", "missing or mismatched Metal resource indices", field=f"{field}.metalBindings")

    return refl


# ---------------------------------------------------------------------------
# Domain-Separated v3 Keys & Record Builders (Graphics + Compute)
# ---------------------------------------------------------------------------

def compute_stage_variant_key_v3(
    *,
    target: str,
    backend_type: str,
    nvsh_version: int,
    stage: str,
    entry_point: str,
    output_orientation: str,
    request: dict[str, Any],
    layout_sha256: str,
) -> str:
    """Domain-separated v3 stage key: H(['stage', 3, ...])."""
    return hash_v2([
        "stage", UNIFIED_SCHEMA_VERSION, target, backend_type, nvsh_version, stage,
        entry_point, output_orientation, request, layout_sha256,
    ])


def build_stage_record_v3(
    *,
    target: str,
    backend_type: str,
    stage: str,
    entry_point: str,
    output_orientation: str,
    bundle_path: str,
    payload: bytes,
    request: dict[str, Any],
    reflection: dict[str, Any],
) -> dict[str, Any]:
    """Construct and validate a unified v3 stage record (vertex, fragment, or compute)."""
    spec = resolve_target_spec(target, backend_type)
    if stage not in ("vertex", "fragment", "compute"):
        raise PackageError("shader_stage", f"invalid stage {stage!r}")
    if stage == "compute" and not spec.supports_compute:
        raise PackageError(
            "shader_target",
            f"compute stage is forbidden on ({target}, {backend_type})",
            target=target,
            backend_type=backend_type,
        )
    if output_orientation not in VALID_ORIENTATIONS:
        raise PackageError("shader_target", f"invalid outputOrientation {output_orientation!r}")
    if stage != "vertex" and output_orientation != "Direct":
        raise PackageError("shader_stage", f"{stage} stage outputOrientation must be 'Direct'")
    validate_utf8_name(entry_point, "entryPoint", error_code="shader_stage")
    if len(entry_point.encode("utf-8")) > 127:
        raise PackageError("shader_stage", f"entryPoint exceeds 127 UTF-8 bytes: {entry_point!r}")
    if spec.is_essl and entry_point != "main":
        raise PackageError("shader_stage", f"ESSL entryPoint must be 'main', got {entry_point!r}")
    if not isinstance(payload, (bytes, bytearray)):
        raise PackageError("shader_stage", "payload must be bytes")
    payload = bytes(payload)
    validate_rel_path(bundle_path, "bundlePath", error_code="shader_artifact")
    validate_stage_request(request)
    validate_reflection_v3(reflection, stage=stage, target=target, backend_type=backend_type)

    payload_sha = digest(payload)
    layout_sha = hash_v2(reflection["layout"])
    refl_sha = hash_v2(reflection)
    vkey = compute_stage_variant_key_v3(
        target=target,
        backend_type=backend_type,
        nvsh_version=spec.nvsh_version,
        stage=stage,
        entry_point=entry_point,
        output_orientation=output_orientation,
        request=request,
        layout_sha256=layout_sha,
    )
    return {
        "variantKey": vkey,
        "stage": stage,
        "entryPoint": entry_point,
        "outputOrientation": output_orientation,
        "bundlePath": bundle_path,
        "nvshVersion": spec.nvsh_version,
        "payloadSha256": payload_sha,
        "layoutSha256": layout_sha,
        "reflectionSha256": refl_sha,
        "request": request,
        "reflection": reflection,
    }


def build_program_record_v3(
    vs_stage: dict[str, Any],
    fs_stage: dict[str, Any],
    *,
    target: str,
    backend_type: str,
    link_options: list[str] | tuple[str, ...] = (),
) -> dict[str, Any]:
    """Merge VS and FS stage records into a unified v3 program record."""
    if vs_stage["stage"] != "vertex" or fs_stage["stage"] != "fragment":
        raise PackageError("shader_program", "graphics program requires one vertex stage and one fragment stage")
    link_opts = list(link_options)
    if link_opts:
        raise PackageError("shader_program", "v3 graphics program requires linkOptions=[]", actual=link_opts)
    inputs, material_layout, mapping, mapping_sha = merge_program_reflection(
        vs_stage["reflection"],
        fs_stage["reflection"],
        target=target,
        backend_type=backend_type,
    )
    prog_key = hash_v2([
        "program", UNIFIED_SCHEMA_VERSION, target, backend_type,
        vs_stage["variantKey"], fs_stage["variantKey"],
        vs_stage["payloadSha256"], fs_stage["payloadSha256"],
        vs_stage["reflectionSha256"], fs_stage["reflectionSha256"],
        inputs, material_layout, mapping_sha, link_opts,
    ])
    return {
        "programKey": prog_key,
        "vs": vs_stage["variantKey"],
        "fs": fs_stage["variantKey"],
        "inputs": inputs,
        "materialLayout": material_layout,
        "mapping": mapping,
        "mappingSha256": mapping_sha,
        "linkOptions": link_opts,
    }


def build_pipeline_record_v3(program: dict[str, Any], state: dict[str, Any]) -> dict[str, Any]:
    """Validate graphics fixed state against VS inputs and compute v3 pipelineKey."""
    _check_exact_keys(state, _STATE_KEYS, "state", code="shader_schema")
    validate_fixed_state(state, vs_inputs=program["inputs"], field="pipeline")
    pkey = hash_v2([
        "graphics", UNIFIED_SCHEMA_VERSION, program["programKey"],
        state["vertexLayout"], state["primitive"], state["depthStencil"],
        state["colorTargets"], state["sampleCount"],
    ])
    return {
        "pipelineKey": pkey,
        "programKey": program["programKey"],
        "vertexLayout": state["vertexLayout"],
        "primitive": state["primitive"],
        "depthStencil": state["depthStencil"],
        "colorTargets": state["colorTargets"],
        "sampleCount": state["sampleCount"],
    }


def merge_compute_reflection(
    cs_refl: dict[str, Any],
    *,
    target: str,
    backend_type: str,
) -> tuple[list, dict[str, Any], str, str]:
    """Derive compute layout (stageVisibility=4), mapping (stageBit=4), mappingSha256, outputLayoutSha256."""
    spec = resolve_target_spec(target, backend_type)
    if not spec.supports_compute:
        raise PackageError("shader_target", f"compute reflection forbidden on ({target}, {backend_type})")

    layout = [
        [res[0], res[1], res[2], res[3], res[4], 4]
        for res in cs_refl["layout"]["resources"]
    ]
    out_blocks = [
        [blk[0], blk[1], point, [[4, blk[2], blk[3]]]]
        for point, blk in enumerate(cs_refl["blocks"])
    ]
    out_pairs = [
        [p[0], p[1], p[2], p[3], unit, [[4, p[4], p[5]]]]
        for unit, p in enumerate(cs_refl["pairs"])
    ]
    out_metal = [[4, *mb] for mb in cs_refl["metalBindings"]]
    mapping = {
        "blocks": out_blocks,
        "pairs": out_pairs,
        "metalBindings": out_metal,
    }
    rw_resources = [
        [res[0], res[1], res[2], res[3], res[4]]
        for res in cs_refl["layout"]["resources"]
        if res[2] in UNIFIED_WRITABLE_KINDS
    ]
    return layout, mapping, hash_v2(mapping), hash_v2(rw_resources)


def _validate_compute_params(
    *,
    workgroup_size: Any,
    shared_memory_bytes: Any,
    required_capabilities: Any,
    cs_resources: list,
    field: str = "computePipeline",
) -> tuple[list[int], int, list[str]]:
    if not isinstance(workgroup_size, list) or len(workgroup_size) != 3:
        raise PackageError("shader_schema", f"{field}.workgroupSize must be [x,y,z]", field=f"{field}.workgroupSize")
    wg = [validate_u32(v, f"{field}.workgroupSize[{i}]", error_code="shader_schema") for i, v in enumerate(workgroup_size)]
    if any(v == 0 or v > MAX_WORKGROUP_AXIS for v in wg):
        raise PackageError("shader_pipeline", f"invalid workgroupSize {wg!r} (each dim must be 1..{MAX_WORKGROUP_AXIS})", field=f"{field}.workgroupSize")
    if wg[0] * wg[1] * wg[2] > MAX_WORKGROUP_INVOCATIONS:
        raise PackageError("shader_pipeline", f"workgroup invocations exceed {MAX_WORKGROUP_INVOCATIONS}", field=f"{field}.workgroupSize")

    shmem = validate_u32(shared_memory_bytes, f"{field}.sharedMemoryBytes", error_code="shader_schema")
    if shmem > MAX_SHARED_MEMORY_BYTES:
        raise PackageError("shader_pipeline", f"sharedMemoryBytes {shmem} exceeds {MAX_SHARED_MEMORY_BYTES}", field=f"{field}.sharedMemoryBytes")

    if not isinstance(required_capabilities, list) or not required_capabilities:
        raise PackageError("shader_schema", f"{field}.requiredCapabilities must be a non-empty array", field=f"{field}.requiredCapabilities")
    for idx, cap in enumerate(required_capabilities):
        validate_utf8_name(cap, f"{field}.requiredCapabilities[{idx}]", error_code="shader_schema")
        if cap not in VALID_COMPUTE_CAPABILITIES:
            raise PackageError("shader_pipeline", f"unknown compute capability {cap!r}", field=f"{field}.requiredCapabilities[{idx}]")
    _check_strictly_sorted(required_capabilities, _utf8_key, f"{field}.requiredCapabilities", code="shader_schema")

    caps_set = set(required_capabilities)
    if "Compute" not in caps_set:
        raise PackageError("shader_pipeline", "computePipeline requiredCapabilities must include 'Compute'", field=f"{field}.requiredCapabilities")
    uses_ssbo = any(r[2] in ("storage_buffer_ro", "storage_buffer_rw") for r in cs_resources)
    uses_stex = any(r[2] in ("storage_texture_ro", "storage_texture_rw") for r in cs_resources)
    if uses_ssbo and "StorageBuffer" not in caps_set:
        raise PackageError("shader_pipeline", "computePipeline uses storage buffer without 'StorageBuffer' capability", field=f"{field}.requiredCapabilities")
    if uses_stex and "StorageTexture" not in caps_set:
        raise PackageError("shader_pipeline", "computePipeline uses storage texture without 'StorageTexture' capability", field=f"{field}.requiredCapabilities")
    return wg, shmem, list(required_capabilities)


def build_compute_pipeline_record_v3(
    cs_stage: dict[str, Any],
    *,
    target: str,
    backend_type: str,
    workgroup_size: list[int],
    shared_memory_bytes: int = 0,
    required_capabilities: list[str] | tuple[str, ...] = ("Compute",),
) -> dict[str, Any]:
    """Construct and validate a v3 computePipelines entry matching P02/P18 contract."""
    spec = resolve_target_spec(target, backend_type)
    if not spec.supports_compute:
        raise PackageError("shader_target", f"computePipeline is forbidden on ({target}, {backend_type})")
    if cs_stage["stage"] != "compute":
        raise PackageError("shader_program", f"computePipeline requires stage='compute', got {cs_stage['stage']!r}")

    cs_refl = cs_stage["reflection"]
    caps_sorted = sorted(set(required_capabilities), key=_utf8_key)
    wg, shmem, caps = _validate_compute_params(
        workgroup_size=list(workgroup_size),
        shared_memory_bytes=shared_memory_bytes,
        required_capabilities=caps_sorted,
        cs_resources=cs_refl["layout"]["resources"],
    )
    layout, mapping, mapping_sha, output_layout_sha = merge_compute_reflection(
        cs_refl, target=target, backend_type=backend_type,
    )
    cpk = hash_v2([
        "compute", UNIFIED_SCHEMA_VERSION, target, backend_type,
        cs_stage["variantKey"],
        cs_stage["payloadSha256"], cs_stage["reflectionSha256"],
        wg, shmem, caps, layout, mapping_sha, output_layout_sha,
    ])
    return {
        "computePipelineKey": cpk,
        "cs": cs_stage["variantKey"],
        "layout": layout,
        "mapping": mapping,
        "mappingSha256": mapping_sha,
        "outputLayoutSha256": output_layout_sha,
        "requiredCapabilities": caps,
        "sharedMemoryBytes": shmem,
        "workgroupSize": wg,
    }


def _compute_use_sort_key(use: list) -> tuple:
    return tuple(_utf8_key(item) for item in use)


def _cross_check_compute_graphics_pairing(
    *,
    compute_pipe: dict[str, Any],
    compute_stage: dict[str, Any],
    graphics_pipe: dict[str, Any],
    graphics_vs_stage: dict[str, Any],
    field: str,
) -> None:
    """Verify every VS storage_buffer_ro binding matches a compute storage_buffer_rw (exact byteSize & members)."""
    vs_ro = [
        res for res in graphics_vs_stage["reflection"]["layout"]["resources"]
        if res[2] == "storage_buffer_ro"
    ]
    cs_rw = [
        res for res in compute_stage["reflection"]["layout"]["resources"]
        if res[2] == "storage_buffer_rw"
    ]
    if not vs_ro:
        return
    if not cs_rw:
        raise PackageError(
            "shader_program",
            "paired graphics pipeline reads storage_buffer_ro, but compute pipeline declares no storage_buffer_rw output",
            field=field,
            key=compute_pipe["computePipelineKey"],
        )
    cs_rw_by_slot = {(r[0], r[1]): (r[3], r[4]) for r in cs_rw}
    cs_rw_layouts = {(r[3], canonical_v2(r[4])) for r in cs_rw}
    for res in vs_ro:
        slot = (res[0], res[1])
        vs_sig = (res[3], canonical_v2(res[4]))
        if slot in cs_rw_by_slot:
            cs_size, cs_members = cs_rw_by_slot[slot]
            if (cs_size, canonical_v2(cs_members)) != vs_sig:
                raise PackageError(
                    "shader_program",
                    f"paired compute/graphics storage layout mismatch at slot {slot}: "
                    f"compute byteSize={cs_size} vs VS byteSize={res[3]} or differing members",
                    field=field,
                    key=compute_pipe["computePipelineKey"],
                )
        elif vs_sig not in cs_rw_layouts:
            raise PackageError(
                "shader_program",
                f"VS storage_buffer_ro at slot {slot} (byteSize={res[3]}) has no matching compute storage_buffer_rw layout",
                field=field,
                key=compute_pipe["computePipelineKey"],
            )


def _derive_indices_v3(
    *,
    stages_by_key: dict[str, dict[str, Any]],
    programs_by_key: dict[str, dict[str, Any]],
    pipelines_by_key: dict[str, dict[str, Any]],
    uses: list[list],
    compute_pipelines_by_key: dict[str, dict[str, Any]],
    compute_uses: list[list],
) -> tuple[dict[str, list[str]], list[str], list[str], int]:
    """Derive tiers, builtinPipelines, requiredVariants, totalVariants across graphics + compute."""
    tier_rank = {"bootstrap": 0, "scene": 1, "optional": 2}
    earliest_tier: dict[str, str] = {}
    builtin_set: set[str] = set()
    used_pipelines: set[str] = set()
    conflict_guard: dict[tuple, str] = {}
    slot_counts: dict[str, str | None] = {}

    for idx, use in enumerate(uses):
        source, mat_id, pass_id, scene_id, tier, k, pkey = use
        if pkey not in pipelines_by_key:
            raise PackageError("shader_coverage", f"use[{idx}] references unknown pipelineKey {pkey!r}", key=pkey)
        used_pipelines.add(pkey)
        if source == "builtin":
            builtin_set.add(pkey)
        prev_tier = earliest_tier.get(pkey)
        if prev_tier is None or tier_rank[tier] < tier_rank[prev_tier]:
            earliest_tier[pkey] = tier

        pipe = pipelines_by_key[pkey]
        prog = programs_by_key[pipe["programKey"]]
        vs_stage = stages_by_key[prog["vs"]]
        fs_key = prog["fs"]
        if fs_key not in slot_counts:
            fs = stages_by_key[fs_key]
            declared = dict(fs["request"]["defines"]).get("NOVA_TEXTURE_SLOTS")
            images = {(p[0], p[1]) for p in fs["reflection"]["pairs"]}
            if declared in ("1", "2", "4", "8") and len(images) < int(declared):
                raise PackageError(
                    "shader_coverage",
                    "not enough distinct sampled images for slot variant",
                    field=f"uses[{idx}][5]",
                    key=fs_key,
                    expected=int(declared),
                    actual=len(images),
                )
            slot_counts[fs_key] = declared
        if slot_counts[fs_key] != (str(k) if k else None):
            raise PackageError(
                "shader_coverage",
                "slot count disagrees with fragment NOVA_TEXTURE_SLOTS",
                field=f"uses[{idx}][5]",
                key=fs_key,
                expected=slot_counts[fs_key],
                actual=k,
            )
        attachments_sig = (
            pipe["depthStencil"][0],
            pipe["depthStencil"][3],
            tuple(ct[0] for ct in pipe["colorTargets"]),
            pipe["sampleCount"],
        )
        sel_key = (source, mat_id, pass_id, vs_stage["outputOrientation"], attachments_sig, k)
        prev_pk = conflict_guard.get(sel_key)
        if prev_pk is not None and prev_pk != pkey:
            raise PackageError(
                "shader_coverage",
                f"ambiguous pipeline selection for {sel_key!r}: {prev_pk} vs {pkey}",
                key=pkey,
            )
        conflict_guard[sel_key] = pkey

    used_compute_pipelines: set[str] = set()
    compute_conflict_guard: dict[tuple, str] = {}
    req_stage_set: set[str] = set()

    for idx, cu in enumerate(compute_uses):
        source, mat_id, pass_id, scene_id, tier, draw_mode, paired_gfx_key, cpk = cu
        if cpk not in compute_pipelines_by_key:
            raise PackageError("shader_coverage", f"computeUses[{idx}] references unknown computePipelineKey {cpk!r}", key=cpk)
        cpipe = compute_pipelines_by_key[cpk]
        used_compute_pipelines.add(cpk)
        if draw_mode == "IndirectIndexed" and "IndirectIndexed" not in cpipe["requiredCapabilities"]:
            raise PackageError(
                "shader_pipeline",
                f"computeUses[{idx}] uses IndirectIndexed without 'IndirectIndexed' capability on {cpk!r}",
                field=f"computeUses[{idx}][5]",
                key=cpk,
            )
        if paired_gfx_key != "":
            if paired_gfx_key not in pipelines_by_key:
                raise PackageError(
                    "shader_coverage",
                    f"computeUses[{idx}] references unknown pairedGraphicsPipelineKey {paired_gfx_key!r}",
                    field=f"computeUses[{idx}][6]",
                    key=paired_gfx_key,
                )
            gpipe = pipelines_by_key[paired_gfx_key]
            gprog = programs_by_key[gpipe["programKey"]]
            _cross_check_compute_graphics_pairing(
                compute_pipe=cpipe,
                compute_stage=stages_by_key[cpipe["cs"]],
                graphics_pipe=gpipe,
                graphics_vs_stage=stages_by_key[gprog["vs"]],
                field=f"computeUses[{idx}]",
            )
        csel_key = (source, mat_id, pass_id, draw_mode, paired_gfx_key)
        prev_cpk = compute_conflict_guard.get(csel_key)
        if prev_cpk is not None and prev_cpk != cpk:
            raise PackageError(
                "shader_coverage",
                f"ambiguous compute pipeline selection for {csel_key!r}: {prev_cpk} vs {cpk}",
                key=cpk,
            )
        compute_conflict_guard[csel_key] = cpk
        if tier in ("bootstrap", "scene"):
            req_stage_set.add(cpipe["cs"])

    # Reachability closure: uses -> pipelines -> programs -> stages AND computeUses -> computePipelines -> stages
    if used_pipelines != set(pipelines_by_key):
        orphan = sorted(set(pipelines_by_key) - used_pipelines)[0]
        raise PackageError("shader_coverage", f"unreachable graphics pipeline {orphan!r}", key=orphan)
    used_programs = {pipelines_by_key[pk]["programKey"] for pk in used_pipelines}
    if used_programs != set(programs_by_key):
        orphan = sorted(set(programs_by_key) - used_programs)[0]
        raise PackageError("shader_coverage", f"unreachable program {orphan!r}", key=orphan)
    if used_compute_pipelines != set(compute_pipelines_by_key):
        orphan = sorted(set(compute_pipelines_by_key) - used_compute_pipelines)[0]
        raise PackageError("shader_coverage", f"unreachable compute pipeline {orphan!r}", key=orphan)

    used_stages: set[str] = set()
    for prog_key in used_programs:
        prog = programs_by_key[prog_key]
        used_stages.add(prog["vs"])
        used_stages.add(prog["fs"])
    for cpk in used_compute_pipelines:
        used_stages.add(compute_pipelines_by_key[cpk]["cs"])
    if used_stages != set(stages_by_key):
        orphan = sorted(set(stages_by_key) - used_stages)[0]
        raise PackageError("shader_coverage", f"unreachable stage {orphan!r}", key=orphan)

    tiers: dict[str, list[str]] = {"bootstrap": [], "optional": [], "scene": []}
    for pkey, tier in earliest_tier.items():
        tiers[tier].append(pkey)
    for tier in tiers:
        tiers[tier].sort(key=_utf8_key)

    builtin_pipelines = sorted(builtin_set, key=_utf8_key)

    for pkey in tiers["bootstrap"] + tiers["scene"]:
        prog = programs_by_key[pipelines_by_key[pkey]["programKey"]]
        req_stage_set.add(prog["vs"])
        req_stage_set.add(prog["fs"])
    required_variants = sorted(req_stage_set, key=_utf8_key)
    return tiers, builtin_pipelines, required_variants, len(stages_by_key)


# ---------------------------------------------------------------------------
# Unified v3 Manifest Assembly & Strict Verifying Validator
# ---------------------------------------------------------------------------

def assemble_unified_v3(
    *,
    target: str,
    backend_type: str,
    build_id: str,
    stages: list[dict[str, Any]],
    programs: list[dict[str, Any]],
    pipelines: list[dict[str, Any]],
    uses: list[list],
    compute_pipelines: list[dict[str, Any]] = (),
    compute_uses: list[list] = (),
    disk_cache_header: dict[str, Any] | None = None,
    require_builtin: bool = True,
) -> tuple[dict[str, Any], bytes]:
    """Deduplicate, sort, verify closure, and emit canonical C(root) bytes for unified schemaVersion=3."""
    spec = resolve_target_spec(target, backend_type)
    _check_build_id(build_id)

    if not spec.supports_compute and (compute_pipelines or compute_uses):
        raise PackageError(
            "shader_target",
            f"computePipelines/computeUses must be empty on ({target}, {backend_type})",
            target=target,
            backend_type=backend_type,
        )

    stages_map: dict[str, dict[str, Any]] = {}
    for st in stages:
        if not isinstance(st, dict) or not isinstance(st.get("variantKey"), str):
            raise PackageError("shader_schema", "stage entry must be an object with string variantKey", field="stages")
        vk = st["variantKey"]
        if vk in stages_map and canonical_v2(stages_map[vk]) != canonical_v2(st):
            raise PackageError("shader_stage", f"conflicting duplicate stage {vk!r}", key=vk)
        stages_map[vk] = st

    programs_map: dict[str, dict[str, Any]] = {}
    for pr in programs:
        if not isinstance(pr, dict) or not isinstance(pr.get("programKey"), str):
            raise PackageError("shader_schema", "program entry must be an object with string programKey", field="programs")
        pk = pr["programKey"]
        if pk in programs_map and canonical_v2(programs_map[pk]) != canonical_v2(pr):
            raise PackageError("shader_program", f"conflicting duplicate program {pk!r}", key=pk)
        programs_map[pk] = pr

    pipelines_map: dict[str, dict[str, Any]] = {}
    for pl in pipelines:
        if not isinstance(pl, dict) or not isinstance(pl.get("pipelineKey"), str):
            raise PackageError("shader_schema", "pipeline entry must be an object with string pipelineKey", field="pipelines")
        pk = pl["pipelineKey"]
        if pk in pipelines_map and canonical_v2(pipelines_map[pk]) != canonical_v2(pl):
            raise PackageError("shader_pipeline", f"conflicting duplicate pipeline {pk!r}", key=pk)
        pipelines_map[pk] = pl

    compute_pipes_map: dict[str, dict[str, Any]] = {}
    for cp in compute_pipelines:
        if not isinstance(cp, dict) or not isinstance(cp.get("computePipelineKey"), str):
            raise PackageError("shader_schema", "computePipeline entry must be an object with string computePipelineKey", field="computePipelines")
        cpk = cp["computePipelineKey"]
        if cpk in compute_pipes_map and canonical_v2(compute_pipes_map[cpk]) != canonical_v2(cp):
            raise PackageError("shader_pipeline", f"conflicting duplicate computePipeline {cpk!r}", key=cpk)
        compute_pipes_map[cpk] = cp

    for name, tbl in (
        ("stages", stages_map),
        ("programs", programs_map),
        ("pipelines", pipelines_map),
        ("computePipelines", compute_pipes_map),
    ):
        if len(tbl) > MAX_TABLE_ENTRIES:
            raise PackageError("shader_schema", f"{name} exceeds {MAX_TABLE_ENTRIES} entry limit", field=name)

    dedup_uses_map: dict[tuple, list] = {}
    for idx, u in enumerate(uses):
        if not isinstance(u, (list, tuple)) or len(u) != 7:
            raise PackageError("shader_schema", f"uses[{idx}] must be a 7-tuple", field=f"uses[{idx}]")
        if any(not isinstance(u[i], str) for i in (0, 1, 2, 3, 4, 6)) or type(u[5]) is not int:
            raise PackageError("shader_schema", f"uses[{idx}] has invalid element type", field=f"uses[{idx}]")
        dedup_uses_map[tuple(u)] = list(u)
    sorted_uses = sorted(dedup_uses_map.values(), key=_use_sort_key)

    dedup_cuses_map: dict[tuple, list] = {}
    for idx, cu in enumerate(compute_uses):
        if not isinstance(cu, (list, tuple)) or len(cu) != 8:
            raise PackageError("shader_schema", f"computeUses[{idx}] must be an 8-tuple", field=f"computeUses[{idx}]")
        if any(not isinstance(item, str) for item in cu):
            raise PackageError("shader_schema", f"computeUses[{idx}] elements must be strings", field=f"computeUses[{idx}]")
        dedup_cuses_map[tuple(cu)] = list(cu)
    sorted_cuses = sorted(dedup_cuses_map.values(), key=_compute_use_sort_key)

    if require_builtin and not any(u[0] == "builtin" for u in sorted_uses):
        raise PackageError("shader_coverage", "formal graphics package requires at least one builtin use")

    tiers, builtin_pipelines, required_variants, total_variants = _derive_indices_v3(
        stages_by_key=stages_map,
        programs_by_key=programs_map,
        pipelines_by_key=pipelines_map,
        uses=sorted_uses,
        compute_pipelines_by_key=compute_pipes_map,
        compute_uses=sorted_cuses,
    )

    header = disk_cache_header if disk_cache_header is not None else {
        "backendType": backend_type,
        "buildId": build_id,
        "engineCacheVersion": 1,
        "gpuVendorId": None,
        "deviceId": None,
        "driverVersion": None,
    }

    root = {
        "schemaVersion": UNIFIED_SCHEMA_VERSION,
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "diskCacheHeader": header,
        "stages": [stages_map[k] for k in sorted(stages_map, key=_utf8_key)],
        "programs": [programs_map[k] for k in sorted(programs_map, key=_utf8_key)],
        "pipelines": [pipelines_map[k] for k in sorted(pipelines_map, key=_utf8_key)],
        "uses": sorted_uses,
        "computePipelines": [compute_pipes_map[k] for k in sorted(compute_pipes_map, key=_utf8_key)],
        "computeUses": sorted_cuses,
        "tiers": tiers,
        "builtinPipelines": builtin_pipelines,
        "requiredVariants": required_variants,
        "totalVariants": total_variants,
    }
    raw = canonical_v2(root)
    if len(raw) > MAX_PREWARM_BYTES:
        raise PackageError("shader_artifact", f"unified manifest exceeds 4 MiB limit ({len(raw)} bytes)")
    validate_unified_v3(
        raw,
        expected_target=target,
        expected_backend=backend_type,
        expected_build_id=build_id,
        require_builtin=require_builtin,
    )
    return root, raw


def validate_unified_v3(
    raw_bytes: bytes,
    *,
    expected_target: str | None = None,
    expected_backend: str | None = None,
    expected_build_id: str | None = None,
    bundle_bytes_by_path: dict[str, bytes] | None = None,
    require_builtin: bool = True,
    release_package: bool = True,
    metal_versions: tuple[int, int] | None = None,
) -> dict[str, Any]:
    """Strictly verify canonical v3 unified container bytes (+ optional NVSH bundles) in §5 precedence."""
    if not isinstance(raw_bytes, (bytes, bytearray)):
        raise PackageError("shader_artifact", "manifest input must be bytes")
    data = bytes(raw_bytes)
    if not data or len(data) > MAX_PREWARM_BYTES:
        raise PackageError("shader_artifact", f"manifest size {len(data)} invalid (must be 1..{MAX_PREWARM_BYTES})")

    root = parse_strict_json(data, require_canonical=True, error_code="shader_schema")
    if not isinstance(root, dict):
        raise PackageError("shader_schema", "manifest root must be a JSON object")
    if root.get("schemaVersion") != UNIFIED_SCHEMA_VERSION or type(root.get("schemaVersion")) is not int:
        raise PackageError(
            "shader_schema",
            f"unsupported unified manifest schemaVersion {root.get('schemaVersion')!r} (expected {UNIFIED_SCHEMA_VERSION})",
            field="schemaVersion",
            expected=UNIFIED_SCHEMA_VERSION,
            actual=root.get("schemaVersion"),
        )
    _check_exact_keys(root, _V3_ROOT_KEYS, "root", code="shader_schema")

    target = validate_utf8_name(root["target"], "target", error_code="shader_schema")
    backend_type = validate_utf8_name(root["backendType"], "backendType", error_code="shader_schema")
    build_id = _check_build_id(root["buildId"], "buildId", code="shader_schema")

    header = _check_exact_keys(root["diskCacheHeader"], _DISK_CACHE_KEYS, "diskCacheHeader", code="shader_schema")
    if validate_u32(header["engineCacheVersion"], "diskCacheHeader.engineCacheVersion", error_code="shader_schema") != 1:
        raise PackageError("shader_schema", "diskCacheHeader.engineCacheVersion must be 1", field="diskCacheHeader.engineCacheVersion")
    if release_package:
        for null_field in ("gpuVendorId", "deviceId", "driverVersion"):
            if header[null_field] is not None:
                raise PackageError("shader_schema", f"release diskCacheHeader.{null_field} must be null", field=f"diskCacheHeader.{null_field}")
    else:
        if header["gpuVendorId"] is not None:
            validate_u32(header["gpuVendorId"], "diskCacheHeader.gpuVendorId", error_code="shader_schema")
        if header["deviceId"] is not None:
            validate_u32(header["deviceId"], "diskCacheHeader.deviceId", error_code="shader_schema")
        if header["driverVersion"] is not None:
            validate_utf8_name(header["driverVersion"], "diskCacheHeader.driverVersion", error_code="shader_schema")

    for table_name in (
        "stages", "programs", "pipelines", "uses",
        "computePipelines", "computeUses",
        "builtinPipelines", "requiredVariants",
    ):
        if not isinstance(root[table_name], list):
            raise PackageError("shader_schema", f"{table_name} must be an array", field=table_name)
    for capped in ("stages", "programs", "pipelines", "computePipelines"):
        if len(root[capped]) > MAX_TABLE_ENTRIES:
            raise PackageError("shader_schema", f"{capped} exceeds {MAX_TABLE_ENTRIES} entries", field=capped)
    _check_exact_keys(root["tiers"], _TIERS_KEYS, "tiers", code="shader_schema")
    for tname in VALID_TIERS:
        if not isinstance(root["tiers"][tname], list):
            raise PackageError("shader_schema", f"tiers.{tname} must be an array", field=f"tiers.{tname}")
    total_variants = validate_u32(root["totalVariants"], "totalVariants", error_code="shader_schema")

    # shader_target
    spec = resolve_target_spec(target, backend_type)
    if header["backendType"] != backend_type or header["buildId"] != build_id:
        raise PackageError("shader_target", "diskCacheHeader backendType/buildId disagrees with root",
                           target=target, backend_type=backend_type, build_id=build_id)
    if expected_target is not None and target != expected_target:
        raise PackageError("shader_target", f"target mismatch: expected {expected_target!r}, got {target!r}",
                           target=target, backend_type=backend_type, build_id=build_id,
                           expected=expected_target, actual=target)
    if expected_backend is not None and backend_type != expected_backend:
        raise PackageError("shader_target", f"backendType mismatch: expected {expected_backend!r}, got {backend_type!r}",
                           target=target, backend_type=backend_type, build_id=build_id,
                           expected=expected_backend, actual=backend_type)
    if expected_build_id is not None and build_id != expected_build_id:
        raise PackageError("shader_target", f"buildId mismatch: expected {expected_build_id!r}, got {build_id!r}",
                           target=target, backend_type=backend_type, build_id=build_id,
                           expected=expected_build_id, actual=build_id)
    if not spec.supports_compute and (root["computePipelines"] or root["computeUses"]):
        raise PackageError("shader_target", f"compute sections must be empty on ({target}, {backend_type})",
                           target=target, backend_type=backend_type, build_id=build_id)

    parsed_bundles: dict[str, Any] = {}
    if bundle_bytes_by_path is not None:
        if not isinstance(bundle_bytes_by_path, dict):
            raise PackageError("shader_artifact", "bundle_bytes_by_path must be a dict")
        for bpath, bdata in bundle_bytes_by_path.items():
            validate_rel_path(bpath, "bundlePath", error_code="shader_artifact")
            if spec.nvsh_version == 1:
                parsed_bundles[bpath] = parse_nvsh_v1(bdata, verify_checksums=True, validate_payloads=True, reject_uncompiled=True)
            else:
                if metal_versions is None:
                    from .metal import read_versions
                    metal_versions = read_versions()
                parsed_bundles[bpath] = parse_nvsh_v2(bdata, min_ios=metal_versions[0], msl_version=metal_versions[1])

    # shader_stage
    expected_prefix = f"shaders/{target}/{backend_type}/"
    stages_by_key: dict[str, dict[str, Any]] = {}
    for idx, st in enumerate(root["stages"]):
        f = f"stages[{idx}]"
        _check_exact_keys(st, _STAGE_KEYS, f, code="shader_schema")
        vkey = validate_hex64(st["variantKey"], f"{f}.variantKey", error_code="shader_schema")
        stage = st["stage"]
        if stage not in ("vertex", "fragment", "compute"):
            raise PackageError("shader_stage", f"invalid stage {stage!r}", field=f"{f}.stage", key=vkey)
        if stage == "compute" and not spec.supports_compute:
            raise PackageError("shader_target", f"compute stage forbidden on ({target}, {backend_type})", field=f"{f}.stage", key=vkey)
        ep = validate_utf8_name(st["entryPoint"], f"{f}.entryPoint", error_code="shader_stage")
        if len(ep.encode("utf-8")) > 127:
            raise PackageError("shader_stage", f"entryPoint exceeds 127 UTF-8 bytes: {ep!r}", field=f"{f}.entryPoint", key=vkey)
        orient = st["outputOrientation"]
        if orient not in VALID_ORIENTATIONS:
            raise PackageError("shader_target", f"invalid outputOrientation {orient!r}", field=f"{f}.outputOrientation", key=vkey)
        if stage != "vertex" and orient != "Direct":
            raise PackageError("shader_stage", f"{stage} stage must use Direct outputOrientation", field=f"{f}.outputOrientation", key=vkey)
        if spec.is_essl and ep != "main":
            raise PackageError("shader_stage", f"ESSL entryPoint must be 'main', got {ep!r}", field=f"{f}.entryPoint", key=vkey)

        bpath = validate_rel_path(st["bundlePath"], f"{f}.bundlePath", error_code="shader_artifact")
        if not bpath.startswith(expected_prefix) or not bpath.endswith(".nvsh"):
            raise PackageError("shader_target", f"bundlePath {bpath!r} must reside under {expected_prefix!r} with .nvsh suffix",
                               field=f"{f}.bundlePath", path=bpath, key=vkey)
        nvsh_ver = validate_u32(st["nvshVersion"], f"{f}.nvshVersion", error_code="shader_schema")
        if nvsh_ver != spec.nvsh_version:
            raise PackageError("shader_target", f"nvshVersion {nvsh_ver} disagrees with target ({target},{backend_type})",
                               field=f"{f}.nvshVersion", key=vkey, expected=spec.nvsh_version, actual=nvsh_ver)

        payload_sha = validate_hex64(st["payloadSha256"], f"{f}.payloadSha256", error_code="shader_stage")
        layout_sha = validate_hex64(st["layoutSha256"], f"{f}.layoutSha256", error_code="shader_stage")
        refl_sha = validate_hex64(st["reflectionSha256"], f"{f}.reflectionSha256", error_code="shader_stage")
        validate_stage_request(st["request"], field=f"{f}.request")
        validate_reflection_v3(st["reflection"], stage=stage, target=target, backend_type=backend_type, field=f"{f}.reflection")

        calc_layout = hash_v2(st["reflection"]["layout"])
        if calc_layout != layout_sha:
            raise PackageError("shader_stage", "layoutSha256 mismatch", field=f"{f}.layoutSha256", key=vkey, expected=calc_layout, actual=layout_sha)
        calc_refl = hash_v2(st["reflection"])
        if calc_refl != refl_sha:
            raise PackageError("shader_stage", "reflectionSha256 mismatch", field=f"{f}.reflectionSha256", key=vkey, expected=calc_refl, actual=refl_sha)
        calc_vkey = compute_stage_variant_key_v3(
            target=target,
            backend_type=backend_type,
            nvsh_version=nvsh_ver,
            stage=stage,
            entry_point=ep,
            output_orientation=orient,
            request=st["request"],
            layout_sha256=layout_sha,
        )
        if calc_vkey != vkey:
            raise PackageError("shader_stage", "stage variantKey mismatch", field=f"{f}.variantKey", key=vkey, expected=calc_vkey, actual=vkey)

        if bundle_bytes_by_path is not None:
            if bpath not in parsed_bundles:
                raise PackageError("shader_artifact", f"missing NVSH bundle {bpath!r}", path=bpath, key=vkey)
            bundle = parsed_bundles[bpath]
            if spec.nvsh_version == 2:
                record = bundle.get(vkey)
                if not record or any(record[k] != st[k] for k in (
                        "stage", "entryPoint", "outputOrientation", "payloadSha256",
                        "layoutSha256", "reflectionSha256")) or record["metalBindings"] != st["reflection"]["metalBindings"]:
                    raise PackageError("shader_stage", "Metal library stage disagrees with manifest", path=bpath, key=vkey)
                stages_by_key[vkey] = st
                continue
            if bundle.bundle_backend != spec.nvsh_backend:
                raise PackageError("shader_target", f"NVSH bundle backend {bundle.bundle_backend!r} disagrees with {spec.nvsh_backend!r}", path=bpath, key=vkey)
            nv_entry = bundle.find_variant(vkey)
            if nv_entry is None:
                raise PackageError("shader_stage", f"variantKey {vkey!r} missing from NVSH bundle {bpath!r}", path=bpath, key=vkey)
            if (
                nv_entry.shader_id != st["request"]["shaderId"]
                or nv_entry.stage != stage
                or nv_entry.entry_point != ep
                or nv_entry.surface_kind != orient
                or nv_entry.payload_sha256 != payload_sha
                or nv_entry.layout_sha256 != layout_sha
                or nv_entry.reflection_sha256 != refl_sha
                or nv_entry.vertex_attribute_count != len(st["reflection"]["layout"]["inputs"])
                or nv_entry.uniform_block_count != len(st["reflection"]["blocks"])
                or nv_entry.sampler_slot_count != len(st["reflection"]["pairs"])
                or nv_entry.fixup_clipspace != bool(spec.is_essl and stage == "vertex")
                or nv_entry.flip_vert_y != bool(spec.is_essl and stage == "vertex" and orient == "OffscreenFbo")
            ):
                raise PackageError("shader_stage", f"NVSH entry metadata disagrees with stage record {vkey!r}", path=bpath, key=vkey)
            if spec.is_essl:
                exp_u = tuple((b[0], b[1], i, b[2]) for i, b in enumerate(st["reflection"]["blocks"]))
                act_u = tuple((u.group, u.binding, u.uniform_block_index, u.block_name) for u in nv_entry.uniform_blocks)
                exp_s = tuple((p[0], p[1], p[2], p[3], i, p[4]) for i, p in enumerate(st["reflection"]["pairs"]))
                act_s = tuple((s.image_group, s.image_binding, s.sampler_group, s.sampler_binding, s.texture_unit, s.uniform_name) for s in nv_entry.combined_samplers)
                if exp_u != act_u or exp_s != act_s:
                    raise PackageError("shader_stage", f"NVSH ESSL remap tables disagree with reflection for {vkey!r}", path=bpath, key=vkey)
            else:
                if nv_entry.uniform_blocks or nv_entry.combined_samplers:
                    raise PackageError("shader_stage", f"non-ESSL NVSH entry must have empty remap tables for {vkey!r}", path=bpath, key=vkey)
        stages_by_key[vkey] = st
    _check_strictly_sorted(root["stages"], lambda s: _utf8_key(s["variantKey"]), "stages", code="shader_schema")

    # shader_program (graphics)
    programs_by_key: dict[str, dict[str, Any]] = {}
    for idx, pr in enumerate(root["programs"]):
        f = f"programs[{idx}]"
        _check_exact_keys(pr, _PROGRAM_KEYS, f, code="shader_schema")
        pk = validate_hex64(pr["programKey"], f"{f}.programKey", error_code="shader_schema")
        vs_key = validate_hex64(pr["vs"], f"{f}.vs", error_code="shader_program")
        fs_key = validate_hex64(pr["fs"], f"{f}.fs", error_code="shader_program")
        if vs_key not in stages_by_key or fs_key not in stages_by_key:
            raise PackageError("shader_program", f"program {pk!r} references missing stage", field=f, key=pk)
        vs_st = stages_by_key[vs_key]
        fs_st = stages_by_key[fs_key]
        if vs_st["stage"] != "vertex" or fs_st["stage"] != "fragment":
            raise PackageError("shader_program", f"program {pk!r} stage pairing invalid", field=f, key=pk)
        if not isinstance(pr["linkOptions"], list) or pr["linkOptions"]:
            raise PackageError("shader_program", f"program {pk!r} requires linkOptions=[]", field=f"{f}.linkOptions", key=pk)
        _check_exact_keys(pr["mapping"], _MAPPING_KEYS, f"{f}.mapping", code="shader_schema")
        msha = validate_hex64(pr["mappingSha256"], f"{f}.mappingSha256", error_code="shader_program")

        exp_inputs, exp_mat, exp_mapping, exp_msha = merge_program_reflection(
            vs_st["reflection"], fs_st["reflection"], target=target, backend_type=backend_type,
        )
        if canonical_v2(pr["inputs"]) != canonical_v2(exp_inputs):
            raise PackageError("shader_program", f"program {pk!r} inputs disagree with VS reflection", field=f"{f}.inputs", key=pk)
        if canonical_v2(pr["materialLayout"]) != canonical_v2(exp_mat):
            raise PackageError("shader_program", f"program {pk!r} materialLayout disagrees with merged stages", field=f"{f}.materialLayout", key=pk)
        if canonical_v2(pr["mapping"]) != canonical_v2(exp_mapping) or msha != exp_msha:
            raise PackageError("shader_program", f"program {pk!r} mapping/mappingSha256 disagrees with merged stages",
                               field=f"{f}.mapping", key=pk, expected=exp_msha, actual=msha)
        calc_pk = hash_v2([
            "program", UNIFIED_SCHEMA_VERSION, target, backend_type, vs_key, fs_key,
            vs_st["payloadSha256"], fs_st["payloadSha256"],
            vs_st["reflectionSha256"], fs_st["reflectionSha256"],
            exp_inputs, exp_mat, exp_msha, pr["linkOptions"],
        ])
        if calc_pk != pk:
            raise PackageError("shader_program", "programKey mismatch", field=f"{f}.programKey", key=pk, expected=calc_pk, actual=pk)
        programs_by_key[pk] = pr
    _check_strictly_sorted(root["programs"], lambda p: _utf8_key(p["programKey"]), "programs", code="shader_schema")

    # shader_pipeline (graphics)
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    for idx, pl in enumerate(root["pipelines"]):
        f = f"pipelines[{idx}]"
        _check_exact_keys(pl, _PIPELINE_KEYS, f, code="shader_schema")
        plk = validate_hex64(pl["pipelineKey"], f"{f}.pipelineKey", error_code="shader_schema")
        prog_key = validate_hex64(pl["programKey"], f"{f}.programKey", error_code="shader_pipeline")
        if prog_key not in programs_by_key:
            raise PackageError("shader_pipeline", f"pipeline {plk!r} references missing programKey {prog_key!r}", field=f, key=plk)
        validate_fixed_state(pl, vs_inputs=programs_by_key[prog_key]["inputs"], field=f)
        calc_plk = hash_v2([
            "graphics", UNIFIED_SCHEMA_VERSION, prog_key,
            pl["vertexLayout"], pl["primitive"], pl["depthStencil"],
            pl["colorTargets"], pl["sampleCount"],
        ])
        if calc_plk != plk:
            raise PackageError("shader_pipeline", "pipelineKey mismatch", field=f"{f}.pipelineKey", key=plk, expected=calc_plk, actual=plk)
        pipelines_by_key[plk] = pl
    _check_strictly_sorted(root["pipelines"], lambda p: _utf8_key(p["pipelineKey"]), "pipelines", code="shader_schema")

    # shader_pipeline (compute)
    compute_pipelines_by_key: dict[str, dict[str, Any]] = {}
    for idx, cp in enumerate(root["computePipelines"]):
        f = f"computePipelines[{idx}]"
        _check_exact_keys(cp, _COMPUTE_PIPELINE_KEYS, f, code="shader_schema")
        cpk = validate_hex64(cp["computePipelineKey"], f"{f}.computePipelineKey", error_code="shader_schema")
        cs_key = validate_hex64(cp["cs"], f"{f}.cs", error_code="shader_program")
        if cs_key not in stages_by_key:
            raise PackageError("shader_program", f"computePipeline {cpk!r} references missing stage {cs_key!r}", field=f, key=cpk)
        cs_st = stages_by_key[cs_key]
        if cs_st["stage"] != "compute":
            raise PackageError("shader_program", f"computePipeline {cpk!r} stage is not compute", field=f"{f}.cs", key=cpk)
        wg, shmem, caps = _validate_compute_params(
            workgroup_size=cp["workgroupSize"],
            shared_memory_bytes=cp["sharedMemoryBytes"],
            required_capabilities=cp["requiredCapabilities"],
            cs_resources=cs_st["reflection"]["layout"]["resources"],
            field=f,
        )
        _check_exact_keys(cp["mapping"], _MAPPING_KEYS, f"{f}.mapping", code="shader_schema")
        msha = validate_hex64(cp["mappingSha256"], f"{f}.mappingSha256", error_code="shader_program")
        osha = validate_hex64(cp["outputLayoutSha256"], f"{f}.outputLayoutSha256", error_code="shader_program")

        exp_layout, exp_mapping, exp_msha, exp_osha = merge_compute_reflection(
            cs_st["reflection"], target=target, backend_type=backend_type,
        )
        if canonical_v2(cp["layout"]) != canonical_v2(exp_layout):
            raise PackageError("shader_program", f"computePipeline {cpk!r} layout disagrees with CS reflection", field=f"{f}.layout", key=cpk)
        if canonical_v2(cp["mapping"]) != canonical_v2(exp_mapping) or msha != exp_msha:
            raise PackageError("shader_program", f"computePipeline {cpk!r} mapping/mappingSha256 disagrees with CS reflection",
                               field=f"{f}.mapping", key=cpk, expected=exp_msha, actual=msha)
        if osha != exp_osha:
            raise PackageError("shader_program", f"computePipeline {cpk!r} outputLayoutSha256 mismatch",
                               field=f"{f}.outputLayoutSha256", key=cpk, expected=exp_osha, actual=osha)
        calc_cpk = hash_v2([
            "compute", UNIFIED_SCHEMA_VERSION, target, backend_type, cs_key,
            cs_st["payloadSha256"], cs_st["reflectionSha256"],
            wg, shmem, caps, exp_layout, exp_msha, exp_osha,
        ])
        if calc_cpk != cpk:
            raise PackageError("shader_pipeline", "computePipelineKey mismatch", field=f"{f}.computePipelineKey",
                               key=cpk, expected=calc_cpk, actual=cpk)
        compute_pipelines_by_key[cpk] = cp
    _check_strictly_sorted(root["computePipelines"], lambda c: _utf8_key(c["computePipelineKey"]), "computePipelines", code="shader_schema")

    # shader_coverage (uses + computeUses)
    for idx, u in enumerate(root["uses"]):
        if not isinstance(u, list) or len(u) != 7:
            raise PackageError("shader_schema", f"uses[{idx}] must be a 7-tuple", field=f"uses[{idx}]")
        src, mat_id, pass_id, scene_id, tier, k, pkey = u
        if src not in VALID_SOURCES:
            raise PackageError("shader_schema", f"invalid use source {src!r}", field=f"uses[{idx}][0]")
        validate_utf8_name(mat_id, f"uses[{idx}][1]", error_code="shader_schema")
        validate_utf8_name(pass_id, f"uses[{idx}][2]", error_code="shader_schema")
        if src == "project" and mat_id.startswith("Runtime2D."):
            raise PackageError("shader_schema", "project use cannot use Runtime2D. prefix", field=f"uses[{idx}][1]")
        if tier not in VALID_TIERS:
            raise PackageError("shader_schema", f"invalid tier {tier!r}", field=f"uses[{idx}][4]")
        validate_utf8_name(scene_id, f"uses[{idx}][3]", allow_empty=(tier != "scene"), error_code="shader_schema")
        if tier != "scene" and scene_id != "":
            raise PackageError("shader_schema", "non-scene use must have empty sceneId", field=f"uses[{idx}][3]")
        validate_u32(k, f"uses[{idx}][5]", error_code="shader_schema")
        if k not in VALID_SLOT_COUNTS:
            raise PackageError("shader_schema", f"invalid slot count k={k}", field=f"uses[{idx}][5]")
        validate_hex64(pkey, f"uses[{idx}][6]", error_code="shader_coverage")
    _check_strictly_sorted(root["uses"], _use_sort_key, "uses", code="shader_schema")

    for idx, cu in enumerate(root["computeUses"]):
        if not isinstance(cu, list) or len(cu) != 8:
            raise PackageError("shader_schema", f"computeUses[{idx}] must be an 8-tuple", field=f"computeUses[{idx}]")
        src, mat_id, pass_id, scene_id, tier, draw_mode, paired_gfx, cpk = cu
        if src not in VALID_SOURCES:
            raise PackageError("shader_schema", f"invalid computeUse source {src!r}", field=f"computeUses[{idx}][0]")
        validate_utf8_name(mat_id, f"computeUses[{idx}][1]", error_code="shader_schema")
        validate_utf8_name(pass_id, f"computeUses[{idx}][2]", error_code="shader_schema")
        if src == "project" and mat_id.startswith("Runtime2D."):
            raise PackageError("shader_schema", "project computeUse cannot use Runtime2D. prefix", field=f"computeUses[{idx}][1]")
        if tier not in VALID_TIERS:
            raise PackageError("shader_schema", f"invalid tier {tier!r}", field=f"computeUses[{idx}][4]")
        validate_utf8_name(scene_id, f"computeUses[{idx}][3]", allow_empty=(tier != "scene"), error_code="shader_schema")
        if tier != "scene" and scene_id != "":
            raise PackageError("shader_schema", "non-scene computeUse must have empty sceneId", field=f"computeUses[{idx}][3]")
        if draw_mode not in VALID_COMPUTE_DRAW_MODES:
            raise PackageError("shader_schema", f"invalid compute drawMode {draw_mode!r}", field=f"computeUses[{idx}][5]")
        if paired_gfx != "":
            validate_hex64(paired_gfx, f"computeUses[{idx}][6]", error_code="shader_coverage")
        validate_hex64(cpk, f"computeUses[{idx}][7]", error_code="shader_coverage")
    _check_strictly_sorted(root["computeUses"], _compute_use_sort_key, "computeUses", code="shader_schema")

    if require_builtin and not any(u[0] == "builtin" for u in root["uses"]):
        raise PackageError("shader_coverage", "formal graphics manifest missing builtin uses")

    exp_tiers, exp_builtins, exp_required, exp_total = _derive_indices_v3(
        stages_by_key=stages_by_key,
        programs_by_key=programs_by_key,
        pipelines_by_key=pipelines_by_key,
        uses=root["uses"],
        compute_pipelines_by_key=compute_pipelines_by_key,
        compute_uses=root["computeUses"],
    )
    if root["tiers"] != exp_tiers:
        raise PackageError("shader_coverage", "tiers index disagrees with uses", field="tiers", expected=exp_tiers, actual=root["tiers"])
    if root["builtinPipelines"] != exp_builtins:
        raise PackageError("shader_coverage", "builtinPipelines disagrees with uses", field="builtinPipelines", expected=exp_builtins, actual=root["builtinPipelines"])
    if root["requiredVariants"] != exp_required:
        raise PackageError("shader_coverage", "requiredVariants disagrees with bootstrap/scene uses", field="requiredVariants", expected=exp_required, actual=root["requiredVariants"])
    if total_variants != exp_total:
        raise PackageError("shader_coverage", "totalVariants disagrees with stages length", field="totalVariants", expected=exp_total, actual=total_variants)

    if bundle_bytes_by_path is not None:
        referenced_bundles = {st["bundlePath"] for st in root["stages"]}
        extra_bundles = sorted(set(parsed_bundles.keys()) - referenced_bundles)
        if extra_bundles:
            raise PackageError("shader_coverage", f"unreferenced NVSH bundle(s) mounted: {extra_bundles!r}", path=extra_bundles[0])
        expected_by_bundle: dict[str, set[str]] = {}
        for st in root["stages"]:
            expected_by_bundle.setdefault(st["bundlePath"], set()).add(st["variantKey"])
        for bpath, bundle in parsed_bundles.items():
            variants = set(bundle) if spec.nvsh_version == 2 else {e.variant_key for e in bundle.entries}
            extra_variants = sorted(variants - expected_by_bundle.get(bpath, set()))
            if extra_variants:
                raise PackageError("shader_coverage", f"NVSH bundle {bpath!r} contains unreferenced variantKey {extra_variants[0]!r}",
                                   path=bpath, key=extra_variants[0])

    return root


# ---------------------------------------------------------------------------
# Extensible Compute Section Hook for @p18-compute
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class ComputeSectionContribution:
    """Output emitted by a registered compute section hook into the unified v3 container."""
    stages: tuple[dict[str, Any], ...]
    payloads_by_key: dict[str, bytes]
    compute_pipelines: tuple[dict[str, Any], ...]
    compute_uses: tuple[list, ...]


ComputeSectionHook = Callable[
    [str, str, str, dict[str, dict[str, Any]], dict[str, dict[str, Any]]],
    ComputeSectionContribution,
]


def emit_unified_v3_container(
    *,
    output_dir: Path | None,
    target: str,
    backend_type: str,
    build_id: str,
    stages_by_key: dict[str, dict[str, Any]],
    payloads_by_key: dict[str, bytes],
    programs_by_key: dict[str, dict[str, Any]],
    pipelines_by_key: dict[str, dict[str, Any]],
    uses: list[list],
    compute_pipelines_by_key: dict[str, dict[str, Any]] | None = None,
    compute_uses: list[list] | None = None,
    compute_hooks: list[ComputeSectionHook] | tuple[ComputeSectionHook, ...] = (),
    bundle_name: str = "shaders.nvsh",
    require_builtin: bool = True,
    metal_versions: tuple[int, int] | None = None,
) -> dict[str, Any]:
    """Emit a verified unified v3 container (NVSH + pso_prewarm.json), optionally invoking compute hooks."""
    spec = resolve_target_spec(target, backend_type)
    _check_build_id(build_id)
    validate_rel_path(bundle_name, "bundleName", error_code="shader_artifact")
    if not bundle_name.endswith(".nvsh") or "/" in bundle_name:
        raise PackageError("shader_artifact", f"bundle_name must be a flat *.nvsh filename, got {bundle_name!r}")

    rel_bundle_path = f"shaders/{target}/{backend_type}/{bundle_name}"
    all_stages = dict(stages_by_key)
    all_payloads = dict(payloads_by_key)
    all_cpipes = dict(compute_pipelines_by_key or {})
    all_cuses = list(compute_uses or [])

    if compute_hooks:
        if not spec.supports_compute:
            raise PackageError(
                "shader_target",
                f"compute hooks cannot attach compute sections on ({target}, {backend_type})",
                target=target,
                backend_type=backend_type,
            )
        for hook in compute_hooks:
            contrib = hook(target, backend_type, rel_bundle_path, all_stages, pipelines_by_key)
            for st in contrib.stages:
                vk = st["variantKey"]
                if vk in all_stages and all_stages[vk] != st:
                    raise PackageError("shader_stage", f"compute hook stage conflict for {vk!r}", key=vk)
                all_stages[vk] = st
            for vk, blob in contrib.payloads_by_key.items():
                if vk in all_payloads and all_payloads[vk] != blob:
                    raise PackageError("shader_stage", f"compute hook payload conflict for {vk!r}", key=vk)
                all_payloads[vk] = blob
            for cp in contrib.compute_pipelines:
                cpk = cp["computePipelineKey"]
                if cpk in all_cpipes and all_cpipes[cpk] != cp:
                    raise PackageError("shader_pipeline", f"compute hook pipeline conflict for {cpk!r}", key=cpk)
                all_cpipes[cpk] = cp
            all_cuses.extend(list(cu) for cu in contrib.compute_uses)

    sorted_stage_keys = sorted(all_stages, key=_utf8_key)
    for vk in sorted_stage_keys:
        st = all_stages[vk]
        if not isinstance(st, dict) or st.get("variantKey") != vk:
            raise PackageError("shader_stage", f"stage map key {vk!r} disagrees with variantKey", key=vk)
        if vk not in all_payloads or not isinstance(all_payloads[vk], (bytes, bytearray)):
            raise PackageError("shader_stage", f"missing or invalid payload bytes for stage {vk!r}", key=vk)
        all_payloads[vk] = bytes(all_payloads[vk])
    for pk, pr in programs_by_key.items():
        if not isinstance(pr, dict) or pr.get("programKey") != pk:
            raise PackageError("shader_program", f"program map key {pk!r} disagrees with programKey", key=pk)
    for pk, pl in pipelines_by_key.items():
        if not isinstance(pl, dict) or pl.get("pipelineKey") != pk:
            raise PackageError("shader_pipeline", f"pipeline map key {pk!r} disagrees with pipelineKey", key=pk)
    for cpk, cp in all_cpipes.items():
        if not isinstance(cp, dict) or cp.get("computePipelineKey") != cpk:
            raise PackageError("shader_pipeline", f"computePipeline map key {cpk!r} disagrees with computePipelineKey", key=cpk)

    if spec.nvsh_version == 2:
        if metal_versions is None:
            raise PackageError("shader_target", "ios/Metal requires explicit metal_versions=(min_ios, msl_version)")
        nvsh_bytes = serialize_nvsh_v2(
            [all_stages[vk] for vk in sorted_stage_keys],
            all_payloads,
            min_ios=metal_versions[0],
            msl_version=metal_versions[1],
        )
    else:
        nvsh_entries = [
            build_nvsh_entry_from_stage(all_stages[vk], all_payloads[vk], target=target, backend_type=backend_type)
            for vk in sorted_stage_keys
        ]
        nvsh_bytes = serialize_nvsh_v1(spec.nvsh_backend, nvsh_entries)

    manifest_obj, manifest_bytes = assemble_unified_v3(
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages=[all_stages[vk] for vk in sorted_stage_keys],
        programs=list(programs_by_key.values()),
        pipelines=list(pipelines_by_key.values()),
        uses=uses,
        compute_pipelines=list(all_cpipes.values()),
        compute_uses=all_cuses,
        require_builtin=require_builtin,
    )
    validate_unified_v3(
        manifest_bytes,
        expected_target=target,
        expected_backend=backend_type,
        expected_build_id=build_id,
        bundle_bytes_by_path={rel_bundle_path: nvsh_bytes},
        metal_versions=metal_versions,
        require_builtin=require_builtin,
    )

    if output_dir is not None:
        raw_out = Path(output_dir)
        if raw_out.is_symlink():
            raise PackageError("shader_artifact", "output_dir must not be a symlink", path=str(raw_out))
        out_root = raw_out.resolve()
        for part_dir in (out_root / "shaders", out_root / "shaders" / target, out_root / "shaders" / target / backend_type):
            if part_dir.is_symlink() or (part_dir.exists() and not part_dir.is_dir()):
                raise PackageError(
                    "shader_artifact",
                    "shader output directory component is a symlink or non-directory",
                    path=str(part_dir),
                )
        target_dir = out_root / "shaders" / target / backend_type
        _publish_pair(out_root, target_dir, bundle_name, nvsh_bytes, manifest_bytes)

    return {
        "schemaVersion": UNIFIED_SCHEMA_VERSION,
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "manifestPath": f"shaders/{target}/{backend_type}/pso_prewarm.json",
        "manifestSha256": digest(manifest_bytes),
        "manifestBytes": len(manifest_bytes),
        "manifestRaw": manifest_bytes,
        "bundlePath": rel_bundle_path,
        "bundleSha256": digest(nvsh_bytes),
        "bundleBytes": len(nvsh_bytes),
        "bundleRaw": nvsh_bytes,
        "stageCount": len(manifest_obj["stages"]),
        "programCount": len(manifest_obj["programs"]),
        "pipelineCount": len(manifest_obj["pipelines"]),
        "useCount": len(manifest_obj["uses"]),
        "computePipelineCount": len(manifest_obj["computePipelines"]),
        "computeUseCount": len(manifest_obj["computeUses"]),
        "manifest": manifest_obj,
    }
