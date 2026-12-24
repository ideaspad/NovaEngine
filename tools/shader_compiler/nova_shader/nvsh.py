"""Canonical NVSH v1 wire serializer and strict verifying parser.

Wire layout, limits, enums, payload checks, and ComputeCanonicalVariantHash64
match engine/rendering/shader/shader_artifact.{hpp,cpp} and
docs/architecture/SHADER_PACKAGE.md §1-§3 bit-for-bit.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
import re
import struct
from typing import Any

from .request import ShaderError, validate_hex64, validate_u32, validate_utf8_name

NVSH_MAGIC = 0x4853564E  # little-endian "NVSH"
NVSH_VERSION_1 = 1
NVSH_HEADER_SIZE = 88
NVSH_ENTRY_SIZE = 176
NVSH_UNIFORM_REMAP_SIZE = 20
NVSH_SAMPLER_REMAP_SIZE = 28
NVSH_MAX_VARIANTS = 4096
NVSH_MAX_REMAPS = 16384
NVSH_MAX_BYTES = 64 * 1024 * 1024
NVSH_MAX_BIND_GROUPS = 4
NVSH_MAX_BINDINGS_PER_GROUP = 16
SPIRV_MAGIC = 0x07230203
SPIRV_MIN_VERSION = 0x00010000
SPIRV_MAX_VERSION = 0x00010300  # Spirv13 on Vulkan 1.1 (ADR-0028)
DXBC_MAGIC = 0x43425844  # little-endian "DXBC" (SM 6.0+ DXIL container)
MAX_ENTRY_POINT_BYTES = 127

# Exact wire enum values from engine/rendering/rhi/device/rhi_types.hpp
BACKEND_ENUM: dict[str, int] = {
    "Auto": 0,
    "Null": 1,
    "WebGL2": 2,
    "Vulkan": 3,
    "D3D12": 4,
    "Metal": 5,
    "WebGPU": 6,
}
BACKEND_NAME_BY_CODE: dict[int, str] = {v: k for k, v in BACKEND_ENUM.items()}

STAGE_ENUM: dict[str, int] = {
    "vertex": 1,
    "fragment": 2,
    "compute": 4,
}
STAGE_NAME_BY_CODE: dict[int, str] = {v: k for k, v in STAGE_ENUM.items()}

FORMAT_ENUM: dict[str, int] = {
    "Unknown": 0,
    "Spirv13": 1,
    "GlslEs300": 2,
    "Dxil": 3,
}
FORMAT_NAME_BY_CODE: dict[int, str] = {v: k for k, v in FORMAT_ENUM.items()}
_EXPECTED_FORMAT_BY_BACKEND: dict[str, str] = {
    "Vulkan": "Spirv13",
    "WebGL2": "GlslEs300",
    "D3D12": "Dxil",
}

SURFACE_ENUM: dict[str, int] = {
    "Direct": 0,
    "OffscreenFbo": 1,
}
SURFACE_NAME_BY_CODE: dict[int, str] = {v: k for k, v in SURFACE_ENUM.items()}

FLAG_COMPILED = 1 << 0
FLAG_FIXUP_CLIPSPACE = 1 << 1
FLAG_FLIP_VERT_Y = 1 << 2


@dataclass(frozen=True)
class TargetSpec:
    target: str
    backend_type: str
    nvsh_version: int
    nvsh_backend: str
    payload_format: str
    is_essl: bool
    supports_compute: bool = False


# Authoritative 5-target table from docs/architecture/SHADER_PACKAGE.md §1 & ADR-0026.
TARGET_SPECS: dict[tuple[str, str], TargetSpec] = {
    ("web", "WebGL2"): TargetSpec("web", "WebGL2", 1, "WebGL2", "GlslEs300", True, False),
    ("android", "GLES3"): TargetSpec("android", "GLES3", 1, "WebGL2", "GlslEs300", True, False),
    ("android", "Vulkan"): TargetSpec("android", "Vulkan", 1, "Vulkan", "Spirv13", False, True),
    ("windows", "D3D12"): TargetSpec("windows", "D3D12", 1, "D3D12", "Dxil", False, True),
    ("ios", "Metal"): TargetSpec("ios", "Metal", 2, "Metal", "MetalLib", False, True),
}


def resolve_target_spec(target: str, backend_type: str) -> TargetSpec:
    spec = TARGET_SPECS.get((target, backend_type))
    if spec is None:
        raise ShaderError("shader_target", f"unsupported (target, backendType)=({target!r}, {backend_type!r})")
    return spec


@dataclass(frozen=True)
class NvshUniformRemap:
    group: int
    binding: int
    uniform_block_index: int
    block_name: str


@dataclass(frozen=True)
class NvshSamplerRemap:
    image_group: int
    image_binding: int
    sampler_group: int
    sampler_binding: int
    texture_unit: int
    uniform_name: str


@dataclass(frozen=True)
class NvshStageEntry:
    shader_id: str
    variant_key: str
    entry_point: str
    stage: str
    target_backend: str
    payload_format: str
    surface_kind: str
    compiled: bool
    fixup_clipspace: bool
    flip_vert_y: bool
    sampler_slot_count: int
    uniform_block_count: int
    vertex_attribute_count: int
    payload: bytes
    payload_sha256: str
    reflection_sha256: str
    layout_sha256: str
    uniform_blocks: tuple[NvshUniformRemap, ...] = ()
    combined_samplers: tuple[NvshSamplerRemap, ...] = ()
    variant_hash64: int = 0


@dataclass(frozen=True)
class NvshBundle:
    version: int
    bundle_backend: str
    bundle_sha256: str
    raw_size: int
    entries: tuple[NvshStageEntry, ...]

    def find_variant(self, variant_key: str, *, stage: str | None = None) -> NvshStageEntry | None:
        for entry in self.entries:
            if entry.variant_key == variant_key and (stage is None or entry.stage == stage):
                return entry
        return None


def compute_canonical_variant_hash64(
    *,
    shader_id: str,
    variant_key: str,
    entry_point: str,
    stage: str,
    target_backend: str,
    payload_format: str,
    surface_kind: str,
    layout_sha256: str,
    payload_sha256: str,
) -> int:
    """Bit-exact match for nova::shader::ComputeCanonicalVariantHash64."""
    h = sha256()
    h.update(b"NVSHVAR1")
    for text in (shader_id, variant_key, entry_point):
        raw = text.encode("utf-8")
        h.update(struct.pack("<Q", len(raw)))
        if raw:
            h.update(raw)
    meta = struct.pack(
        "<IBBBB",
        STAGE_ENUM[stage],
        BACKEND_ENUM[target_backend],
        FORMAT_ENUM[payload_format],
        SURFACE_ENUM[surface_kind],
        1,
    )
    h.update(meta)
    h.update(bytes.fromhex(layout_sha256))
    h.update(bytes.fromhex(payload_sha256))
    val = struct.unpack_from("<Q", h.digest(), 0)[0]
    return 1 if val == 0 else val


def _has_forbidden_glsl_es300_directive(source: str) -> bool:
    if re.search(r"^\s*#\s*extension\b", source, re.M):
        return True
    if re.search(r"\blayout\s*\([^)]*\bbinding\b[^)]*\)", source, re.S):
        return True
    return False


def _validate_dxil_program(payload: bytes, part_count: int, stage: str) -> None:
    # Same bounded little-endian walk as G07 HasDxilProgram. DXC's internal
    # chunk offsets are byte offsets, even when the outer NVSH slice is aligned.
    if not any(payload[4:20]):
        raise ShaderError("shader_stage", "empty DXIL signature")
    cursor = 32 + 4 * part_count
    found = False
    for i in range(part_count):
        offset, = struct.unpack_from("<I", payload, 32 + 4 * i)
        if offset != cursor or offset + 8 > len(payload):
            raise ShaderError("shader_stage", "malformed DXBC part table")
        kind, length = struct.unpack_from("<4sI", payload, offset)
        start = offset + 8
        cursor = start + length
        if cursor > len(payload):
            raise ShaderError("shader_stage", "truncated DXBC part")
        if kind != b"DXIL":
            continue
        if found or length < 28:
            raise ShaderError("shader_stage", "duplicate or truncated DXIL program")
        profile, words, magic, ver, code_off, size = struct.unpack_from("<II4sIII", payload, start)
        bc = start + 8 + code_off
        if (profile >> 16 != {"vertex": 1, "fragment": 0, "compute": 5}[stage]
                or profile & 0xfff0 != 0x60 or words * 4 != length
                or magic != b"DXIL" or ver >> 8 != 1 or code_off < 16 or size < 4
                or not 0 <= cursor - (bc + size) <= 3 or payload[bc:bc + 4] != b"BC\xc0\xde"):
            raise ShaderError("shader_stage", "invalid DXIL shader model, stage or bitcode")
        found = True
    if not found or cursor != len(payload):
        raise ShaderError("shader_stage", "missing DXIL program or unexpected trailing content")


def validate_payload_for_target(
    *,
    target_backend: str,
    payload_format: str,
    stage: str,
    payload: bytes,
    entry_point: str,
) -> None:
    """Bit-exact check matching nova::shader::ValidatePayloadForTarget + DXIL (ADR-0026)."""
    if target_backend not in ("Vulkan", "WebGL2", "D3D12"):
        raise ShaderError("shader_target", f"NVSH v1 does not support backend {target_backend!r}")
    if payload_format not in ("Spirv13", "GlslEs300", "Dxil"):
        raise ShaderError("shader_target", f"unknown NVSH v1 payload format {payload_format!r}")
    if stage not in STAGE_ENUM:
        raise ShaderError("shader_stage", f"invalid shader stage {stage!r}")
    if not isinstance(entry_point, str):
        raise ShaderError("shader_stage", f"invalid entryPoint {entry_point!r}")
    ep_bytes = entry_point.encode("utf-8")
    if not ep_bytes or len(ep_bytes) > MAX_ENTRY_POINT_BYTES or b"\x00" in ep_bytes:
        raise ShaderError("shader_stage", f"invalid entryPoint {entry_point!r}")
    if not isinstance(payload, (bytes, bytearray)) or not payload:
        raise ShaderError("shader_stage", "empty or invalid shader payload")

    expected_format = _EXPECTED_FORMAT_BY_BACKEND[target_backend]
    if payload_format != expected_format:
        raise ShaderError(
            "shader_target",
            f"payload format {payload_format!r} disagrees with backend {target_backend!r} (expected {expected_format!r})",
        )

    if payload_format == "Spirv13":
        if len(payload) < 20 or (len(payload) % 4) != 0:
            raise ShaderError("shader_stage", "truncated or unaligned SPIR-V payload")
        magic, version, _gen, bound, schema = struct.unpack_from("<IIIII", payload, 0)
        if magic != SPIRV_MAGIC:
            raise ShaderError("shader_stage", "invalid SPIR-V magic word")
        if not (SPIRV_MIN_VERSION <= version <= SPIRV_MAX_VERSION) or version & 0xFF:
            raise ShaderError("shader_stage", f"unsupported SPIR-V version 0x{version:08x}")
        if bound == 0 or schema != 0:
            raise ShaderError("shader_stage", "malformed SPIR-V header fields")
        return

    if payload_format == "Dxil":
        # Real DXC / Slang signed DXBC containers are not always 4-byte multiples in byte length;
        # inter-payload alignment inside NVSH v1 is handled by _align4(payload_cursor).
        if len(payload) < 32:
            raise ShaderError("shader_stage", "truncated DXIL (DXBC) payload")
        magic = struct.unpack_from("<I", payload, 0)[0]
        if magic != DXBC_MAGIC:
            raise ShaderError("shader_stage", f"invalid DXBC magic 0x{magic:08x} (expected 0x43425844)")
        version, declared_size, part_count = struct.unpack_from("<III", payload, 20)
        max_parts = (len(payload) - 32) // 4
        if version != 1 or declared_size != len(payload) or part_count == 0 or part_count > max_parts:
            raise ShaderError("shader_stage", "malformed DXBC container header fields")
        _validate_dxil_program(payload, part_count, stage)
        return

    # GLSL ES 3.00
    if stage == "compute":
        raise ShaderError("shader_target", "GLSL ES 3.00 does not support compute shaders")
    if len(payload) >= 4 and struct.unpack_from("<I", payload, 0)[0] == SPIRV_MAGIC:
        raise ShaderError("shader_stage", "SPIR-V binary payload labeled as GLSL ES 3.00")
    if b"\x00" in payload:
        raise ShaderError("shader_stage", "embedded NUL byte in GLSL ES 3.00 payload")
    try:
        text = payload.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ShaderError("shader_stage", f"non-UTF-8 GLSL ES 3.00 payload: {exc}") from exc
    if not text.startswith("#version 300 es"):
        raise ShaderError("shader_stage", "GLSL ES 3.00 payload missing #version 300 es header")
    if _has_forbidden_glsl_es300_directive(text):
        raise ShaderError("shader_stage", "GLSL ES 3.00 payload contains forbidden layout(binding) or #extension")


def _append_string(table: bytearray, text: str) -> tuple[int, int]:
    raw = text.encode("utf-8")
    if not raw or b"\x00" in raw:
        raise ShaderError("shader_stage", f"empty or NUL-containing NVSH metadata string: {text!r}")
    off = len(table)
    if off + len(raw) + 1 > 0xFFFFFFFF:
        raise ShaderError("shader_artifact", "NVSH string table overflow")
    table.extend(raw)
    table.append(0)
    return off, len(raw)


def _align4(value: int) -> int:
    return (value + 3) & ~3


def _validate_v1_stage_flags(
    *,
    target_backend: str,
    stage: str,
    surface_kind: str,
    fixup_clipspace: bool,
    flip_vert_y: bool,
    context: str = "",
) -> None:
    prefix = f"{context}: " if context else ""
    if stage == "compute" and (surface_kind != "Direct" or fixup_clipspace or flip_vert_y):
        raise ShaderError("shader_stage", f"{prefix}compute stage has invalid orientation or flags")
    if target_backend == "D3D12" and (
        fixup_clipspace or flip_vert_y or (stage != "vertex" and surface_kind != "Direct")
    ):
        raise ShaderError("shader_stage", f"{prefix}D3D12 stage has invalid orientation or flags")


def _validate_v1_remaps(
    *,
    target_backend: str,
    uniform_blocks: tuple[NvshUniformRemap, ...] | list[NvshUniformRemap],
    combined_samplers: tuple[NvshSamplerRemap, ...] | list[NvshSamplerRemap],
    uniform_block_count: int,
    sampler_slot_count: int,
    context: str = "",
) -> None:
    prefix = f"{context}: " if context else ""
    if target_backend != "WebGL2":
        if uniform_blocks or combined_samplers:
            raise ShaderError("shader_stage", f"{prefix}{target_backend} NVSH v1 must not carry ESSL remap tables")
        return
    if len(uniform_blocks) != uniform_block_count or len(combined_samplers) != sampler_slot_count:
        raise ShaderError("shader_stage", f"{prefix}WebGL2 remap counts disagree with uniformBlockCount/samplerSlotCount")

    seen_u_gb: set[tuple[int, int]] = set()
    seen_u_idx: set[int] = set()
    seen_u_names: set[str] = set()
    for u in uniform_blocks:
        grp = validate_u32(u.group, "uniform.group", error_code="shader_stage")
        bnd = validate_u32(u.binding, "uniform.binding", error_code="shader_stage")
        idx = validate_u32(u.uniform_block_index, "uniform.uniformBlockIndex", error_code="shader_stage")
        if grp >= NVSH_MAX_BIND_GROUPS or bnd >= NVSH_MAX_BINDINGS_PER_GROUP:
            raise ShaderError("shader_stage", f"{prefix}uniform remap binding ({grp},{bnd}) out of range")
        if (grp, bnd) in seen_u_gb or idx in seen_u_idx or u.block_name in seen_u_names:
            raise ShaderError("shader_stage", f"{prefix}duplicate WebGL2 uniform block remap entry or name")
        seen_u_gb.add((grp, bnd))
        seen_u_idx.add(idx)
        seen_u_names.add(u.block_name)

    seen_s_units: set[int] = set()
    seen_s_pairs: set[tuple[int, int, int, int]] = set()
    seen_s_names: set[str] = set()
    for s in combined_samplers:
        ig = validate_u32(s.image_group, "sampler.imageGroup", error_code="shader_stage")
        ib = validate_u32(s.image_binding, "sampler.imageBinding", error_code="shader_stage")
        sg = validate_u32(s.sampler_group, "sampler.samplerGroup", error_code="shader_stage")
        sb = validate_u32(s.sampler_binding, "sampler.samplerBinding", error_code="shader_stage")
        unit = validate_u32(s.texture_unit, "sampler.textureUnit", error_code="shader_stage")
        if (
            ig >= NVSH_MAX_BIND_GROUPS
            or ib >= NVSH_MAX_BINDINGS_PER_GROUP
            or sg >= NVSH_MAX_BIND_GROUPS
            or sb >= NVSH_MAX_BINDINGS_PER_GROUP
        ):
            raise ShaderError("shader_stage", f"{prefix}sampler remap binding out of range")
        pair = (ig, ib, sg, sb)
        if unit in seen_s_units or pair in seen_s_pairs or s.uniform_name in seen_s_names or s.uniform_name in seen_u_names:
            raise ShaderError("shader_stage", f"{prefix}duplicate or colliding WebGL2 sampler remap")
        seen_s_units.add(unit)
        seen_s_pairs.add(pair)
        seen_s_names.add(s.uniform_name)


def serialize_nvsh_v1(bundle_backend: str, entries: list[NvshStageEntry] | tuple[NvshStageEntry, ...]) -> bytes:
    """Serialize deterministic NVSH v1 bytes matching shader_artifact.cpp + ADR-0026 D3D12/DXIL."""
    if bundle_backend not in ("Vulkan", "WebGL2", "D3D12"):
        raise ShaderError("shader_target", f"NVSH v1 requires explicit WebGL2, Vulkan, or D3D12 backend (got {bundle_backend!r})")
    if not isinstance(entries, (list, tuple)):
        raise ShaderError("shader_artifact", "NVSH entries must be a list or tuple")
    if len(entries) > NVSH_MAX_VARIANTS:
        raise ShaderError("shader_artifact", f"too many NVSH variants: {len(entries)} > {NVSH_MAX_VARIANTS}")
    if bundle_backend == "D3D12" and len(entries) == 0:
        raise ShaderError("shader_stage", "D3D12 NVSH v1 bundle must contain at least one variant")

    for item in entries:
        if not isinstance(item, NvshStageEntry):
            raise ShaderError("shader_stage", "NVSH entry must be an NvshStageEntry")
        validate_utf8_name(item.variant_key, "variantKey", error_code="shader_stage")
        if not isinstance(item.target_backend, str):
            raise ShaderError("shader_target", f"invalid entry target_backend {item.target_backend!r}")

    ordered_entries = sorted(entries, key=lambda e: (e.variant_key.encode("utf-8"), e.target_backend))

    str_table = bytearray()
    wire_entries: list[dict[str, Any]] = []
    wire_uniforms: list[tuple[int, int, int, int, int]] = []
    wire_samplers: list[tuple[int, int, int, int, int, int, int]] = []
    seen_keys: set[tuple[str, str]] = set()
    payload_cursor = 0

    for item in ordered_entries:
        if item.target_backend != bundle_backend:
            raise ShaderError(
                "shader_target",
                f"entry backend {item.target_backend!r} disagrees with bundle backend {bundle_backend!r}",
            )
        if type(item.compiled) is not bool or type(item.fixup_clipspace) is not bool or type(item.flip_vert_y) is not bool:
            raise ShaderError("shader_stage", f"entry flags must be booleans for {item.variant_key!r}")
        if not item.compiled:
            raise ShaderError("shader_stage", f"uncompiled entry {item.variant_key!r} cannot be serialized")
        dedup_key = (item.variant_key, item.target_backend)
        if dedup_key in seen_keys:
            raise ShaderError("shader_stage", f"duplicate NVSH variantKey {item.variant_key!r}")
        seen_keys.add(dedup_key)

        validate_utf8_name(item.shader_id, "shaderId", error_code="shader_stage")
        validate_utf8_name(item.variant_key, "variantKey", error_code="shader_stage")
        validate_utf8_name(item.entry_point, "entryPoint", error_code="shader_stage")
        if not isinstance(item.payload, (bytes, bytearray)):
            raise ShaderError("shader_stage", f"payload must be bytes for {item.variant_key!r}")
        payload_bytes = bytes(item.payload)
        validate_payload_for_target(
            target_backend=item.target_backend,
            payload_format=item.payload_format,
            stage=item.stage,
            payload=payload_bytes,
            entry_point=item.entry_point,
        )
        if item.surface_kind not in SURFACE_ENUM:
            raise ShaderError("shader_stage", f"invalid surfaceKind {item.surface_kind!r}")
        _validate_v1_stage_flags(
            target_backend=item.target_backend,
            stage=item.stage,
            surface_kind=item.surface_kind,
            fixup_clipspace=item.fixup_clipspace,
            flip_vert_y=item.flip_vert_y,
            context=item.variant_key,
        )
        for count_name, count_val in (
            ("samplerSlotCount", item.sampler_slot_count),
            ("uniformBlockCount", item.uniform_block_count),
            ("vertexAttributeCount", item.vertex_attribute_count),
        ):
            if type(count_val) is not int or not (0 <= count_val <= 0xFFFF):
                raise ShaderError("shader_stage", f"{count_name} out of u16 range: {count_val!r}")
        actual_payload_sha = sha256(payload_bytes).hexdigest()
        payload_sha = validate_hex64(item.payload_sha256 or actual_payload_sha, "payloadSha256", error_code="shader_stage")
        if payload_sha != actual_payload_sha:
            raise ShaderError("shader_stage", "payloadSha256 does not match payload bytes")
        refl_sha = validate_hex64(item.reflection_sha256, "reflectionSha256", error_code="shader_stage")
        layout_sha = validate_hex64(item.layout_sha256, "layoutSha256", error_code="shader_stage")

        _validate_v1_remaps(
            target_backend=item.target_backend,
            uniform_blocks=item.uniform_blocks,
            combined_samplers=item.combined_samplers,
            uniform_block_count=item.uniform_block_count,
            sampler_slot_count=item.sampler_slot_count,
            context=item.variant_key,
        )
        ordered_uniforms = sorted(
            item.uniform_blocks,
            key=lambda u: (u.group, u.binding, u.uniform_block_index, u.block_name.encode("utf-8")),
        )
        ordered_samplers = sorted(
            item.combined_samplers,
            key=lambda s: (
                s.image_group,
                s.image_binding,
                s.sampler_group,
                s.sampler_binding,
                s.texture_unit,
                s.uniform_name.encode("utf-8"),
            ),
        )

        sid_off, sid_len = _append_string(str_table, item.shader_id)
        vk_off, vk_len = _append_string(str_table, item.variant_key)
        ep_off, ep_len = _append_string(str_table, item.entry_point)

        u_start = len(wire_uniforms)
        for u in ordered_uniforms:
            name_off, name_len = _append_string(str_table, u.block_name)
            wire_uniforms.append((
                validate_u32(u.group, "uniform.group", error_code="shader_stage"),
                validate_u32(u.binding, "uniform.binding", error_code="shader_stage"),
                validate_u32(u.uniform_block_index, "uniform.uniformBlockIndex", error_code="shader_stage"),
                name_off,
                name_len,
            ))
        u_len = len(ordered_uniforms)

        s_start = len(wire_samplers)
        for s in ordered_samplers:
            name_off, name_len = _append_string(str_table, s.uniform_name)
            wire_samplers.append((
                validate_u32(s.image_group, "sampler.imageGroup", error_code="shader_stage"),
                validate_u32(s.image_binding, "sampler.imageBinding", error_code="shader_stage"),
                validate_u32(s.sampler_group, "sampler.samplerGroup", error_code="shader_stage"),
                validate_u32(s.sampler_binding, "sampler.samplerBinding", error_code="shader_stage"),
                validate_u32(s.texture_unit, "sampler.textureUnit", error_code="shader_stage"),
                name_off,
                name_len,
            ))
        s_len = len(ordered_samplers)

        if len(wire_uniforms) > NVSH_MAX_REMAPS or len(wire_samplers) > NVSH_MAX_REMAPS:
            raise ShaderError("shader_artifact", "NVSH remap table exceeds maximum entries")

        payload_cursor = _align4(payload_cursor)
        payload_rel_off = payload_cursor
        payload_cursor += len(payload_bytes)

        flags = FLAG_COMPILED if item.compiled else 0
        if item.fixup_clipspace:
            flags |= FLAG_FIXUP_CLIPSPACE
        if item.flip_vert_y:
            flags |= FLAG_FLIP_VERT_Y

        vhash64 = compute_canonical_variant_hash64(
            shader_id=item.shader_id,
            variant_key=item.variant_key,
            entry_point=item.entry_point,
            stage=item.stage,
            target_backend=item.target_backend,
            payload_format=item.payload_format,
            surface_kind=item.surface_kind,
            layout_sha256=layout_sha,
            payload_sha256=payload_sha,
        )

        wire_entries.append({
            "sid_off": sid_off,
            "sid_len": sid_len,
            "vk_off": vk_off,
            "vk_len": vk_len,
            "ep_off": ep_off,
            "ep_len": ep_len,
            "stage": STAGE_ENUM[item.stage],
            "backend": BACKEND_ENUM[item.target_backend],
            "format": FORMAT_ENUM[item.payload_format],
            "surface": SURFACE_ENUM[item.surface_kind],
            "flags": flags,
            "sampler_slots": item.sampler_slot_count,
            "ubo_count": item.uniform_block_count,
            "vattr_count": item.vertex_attribute_count,
            "payload_rel_off": payload_rel_off,
            "payload": payload_bytes,
            "u_start": u_start,
            "u_len": u_len,
            "s_start": s_start,
            "s_len": s_len,
            "vhash64": vhash64,
            "payload_sha": bytes.fromhex(payload_sha),
            "refl_sha": bytes.fromhex(refl_sha),
            "layout_sha": bytes.fromhex(layout_sha),
        })

    entry_offset = NVSH_HEADER_SIZE
    uniform_offset = entry_offset + len(wire_entries) * NVSH_ENTRY_SIZE
    sampler_offset = uniform_offset + len(wire_uniforms) * NVSH_UNIFORM_REMAP_SIZE
    string_offset = sampler_offset + len(wire_samplers) * NVSH_SAMPLER_REMAP_SIZE
    payload_region_offset = _align4(string_offset + len(str_table))
    total_size = payload_region_offset + payload_cursor
    if total_size > NVSH_MAX_BYTES or total_size > 0xFFFFFFFF:
        raise ShaderError("shader_artifact", f"NVSH bundle size {total_size} exceeds 64 MiB cap")

    buf = bytearray(total_size)
    struct.pack_into(
        "<IHHIB3xIIIIIIIIII",
        buf,
        0,
        NVSH_MAGIC,
        NVSH_VERSION_1,
        0,
        NVSH_HEADER_SIZE,
        BACKEND_ENUM[bundle_backend],
        total_size,
        len(wire_entries),
        entry_offset,
        len(wire_uniforms),
        uniform_offset,
        len(wire_samplers),
        sampler_offset,
        string_offset,
        len(str_table),
        payload_region_offset,
    )

    for i, e in enumerate(wire_entries):
        off = entry_offset + i * NVSH_ENTRY_SIZE
        abs_payload_off = payload_region_offset + e["payload_rel_off"]
        struct.pack_into(
            "<IIIIIIIBBBBIHHHHIIIIIIIQ",
            buf,
            off,
            e["sid_off"],
            e["sid_len"],
            e["vk_off"],
            e["vk_len"],
            e["ep_off"],
            e["ep_len"],
            e["stage"],
            e["backend"],
            e["format"],
            e["surface"],
            0,
            e["flags"],
            e["sampler_slots"],
            e["ubo_count"],
            e["vattr_count"],
            0,
            abs_payload_off,
            len(e["payload"]),
            e["u_start"],
            e["u_len"],
            e["s_start"],
            e["s_len"],
            0,
            e["vhash64"],
        )
        buf[off + 80 : off + 112] = e["payload_sha"]
        buf[off + 112 : off + 144] = e["refl_sha"]
        buf[off + 144 : off + 176] = e["layout_sha"]
        buf[abs_payload_off : abs_payload_off + len(e["payload"])] = e["payload"]

    for i, u in enumerate(wire_uniforms):
        struct.pack_into("<IIIII", buf, uniform_offset + i * NVSH_UNIFORM_REMAP_SIZE, *u)

    for i, s in enumerate(wire_samplers):
        struct.pack_into("<IIIIIII", buf, sampler_offset + i * NVSH_SAMPLER_REMAP_SIZE, *s)

    buf[string_offset : string_offset + len(str_table)] = str_table
    buf[56:88] = sha256(buf).digest()
    return bytes(buf)


def _check_range(total: int, offset: int, count: int) -> bool:
    return offset >= 0 and count >= 0 and offset <= total and count <= (total - offset)


def _read_string_ref(raw: bytes, str_off: int, str_size: int, rel_off: int, length: int) -> str:
    if length == 0 or not _check_range(str_size, rel_off, length):
        raise ShaderError("shader_stage", "NVSH string table reference out of bounds or empty")
    chunk = raw[str_off + rel_off : str_off + rel_off + length]
    if b"\x00" in chunk:
        raise ShaderError("shader_stage", "embedded NUL in NVSH string table entry")
    try:
        return chunk.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ShaderError("shader_stage", f"invalid UTF-8 in NVSH string table: {exc}") from exc


def parse_nvsh_v1(
    data: bytes,
    *,
    verify_checksums: bool = True,
    validate_payloads: bool = True,
    reject_uncompiled: bool = True,
    reject_auto_backend: bool = True,
) -> NvshBundle:
    """Strict NVSH v1 reader mirroring ShaderArtifactBundle::LoadFromBytes."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise ShaderError("shader_artifact", "expected bytes for NVSH bundle")
    if len(data) < NVSH_HEADER_SIZE:
        raise ShaderError("shader_stage", "truncated NVSH bundle header")
    if len(data) > NVSH_MAX_BYTES:
        raise ShaderError("shader_artifact", "NVSH bundle exceeds 64 MiB limit")
    raw = bytes(data)

    (
        magic,
        version,
        _reserved,
        header_size,
        bundle_backend_code,
        total_size,
        variant_count,
        entry_offset,
        uniform_count,
        uniform_offset,
        sampler_count,
        sampler_offset,
        string_offset,
        string_size,
        payload_region_offset,
    ) = struct.unpack_from("<IHHIB3xIIIIIIIIII", raw, 0)

    if magic != NVSH_MAGIC:
        raise ShaderError("shader_stage", f"invalid NVSH magic 0x{magic:08x}")
    if version != NVSH_VERSION_1:
        raise ShaderError("shader_target", f"unsupported NVSH version {version} (expected 1)")
    if _reserved != 0 or raw[13:16] != b"\x00\x00\x00":
        raise ShaderError("shader_stage", "non-zero reserved/padding bytes in NVSH header")
    if header_size != NVSH_HEADER_SIZE:
        raise ShaderError("shader_stage", f"invalid NVSH header size {header_size}")
    bundle_backend = BACKEND_NAME_BY_CODE.get(bundle_backend_code)
    if bundle_backend is None or (reject_auto_backend and bundle_backend == "Auto"):
        raise ShaderError("shader_target", f"invalid NVSH v1 bundle backend code {bundle_backend_code}")
    if bundle_backend not in ("Vulkan", "WebGL2", "D3D12", "Auto"):
        raise ShaderError("shader_target", f"unsupported NVSH v1 bundle backend {bundle_backend!r}")
    if total_size != len(raw):
        raise ShaderError("shader_stage", f"NVSH totalSize {total_size} != actual {len(raw)}")
    if variant_count > NVSH_MAX_VARIANTS or uniform_count > NVSH_MAX_REMAPS or sampler_count > NVSH_MAX_REMAPS:
        raise ShaderError("shader_stage", "NVSH table counts exceed limits")
    if bundle_backend == "D3D12" and (variant_count == 0 or uniform_count != 0 or sampler_count != 0):
        raise ShaderError("shader_stage", "D3D12 NVSH v1 bundle must have >=1 variant and zero ESSL remap tables")
    if bundle_backend == "Vulkan" and (uniform_count != 0 or sampler_count != 0):
        raise ShaderError("shader_stage", "Vulkan NVSH v1 bundle must have zero ESSL remap tables")

    entry_bytes = variant_count * NVSH_ENTRY_SIZE
    uniform_bytes = uniform_count * NVSH_UNIFORM_REMAP_SIZE
    sampler_bytes = sampler_count * NVSH_SAMPLER_REMAP_SIZE
    if (
        entry_offset < NVSH_HEADER_SIZE
        or not _check_range(len(raw), entry_offset, entry_bytes)
        or uniform_offset < entry_offset + entry_bytes
        or not _check_range(len(raw), uniform_offset, uniform_bytes)
        or sampler_offset < uniform_offset + uniform_bytes
        or not _check_range(len(raw), sampler_offset, sampler_bytes)
        or string_offset < sampler_offset + sampler_bytes
        or not _check_range(len(raw), string_offset, string_size)
        or payload_region_offset < string_offset + string_size
        or payload_region_offset > len(raw)
    ):
        raise ShaderError("shader_stage", "NVSH section out of bounds or overlapping")

    stored_bundle_sha = raw[56:88]
    if verify_checksums:
        h = sha256()
        h.update(raw[:56])
        h.update(b"\x00" * 32)
        h.update(raw[88:])
        if h.digest() != stored_bundle_sha:
            raise ShaderError("shader_stage", "NVSH whole-bundle SHA-256 checksum mismatch")

    uniforms: list[NvshUniformRemap] = []
    for i in range(uniform_count):
        grp, bnd, idx, noff, nlen = struct.unpack_from("<IIIII", raw, uniform_offset + i * NVSH_UNIFORM_REMAP_SIZE)
        name = _read_string_ref(raw, string_offset, string_size, noff, nlen)
        uniforms.append(NvshUniformRemap(grp, bnd, idx, name))

    samplers: list[NvshSamplerRemap] = []
    for i in range(sampler_count):
        ig, ib, sg, sb, unit, noff, nlen = struct.unpack_from(
            "<IIIIIII", raw, sampler_offset + i * NVSH_SAMPLER_REMAP_SIZE
        )
        name = _read_string_ref(raw, string_offset, string_size, noff, nlen)
        samplers.append(NvshSamplerRemap(ig, ib, sg, sb, unit, name))

    entries: list[NvshStageEntry] = []
    seen: set[tuple[str, str]] = set()
    for i in range(variant_count):
        off = entry_offset + i * NVSH_ENTRY_SIZE
        (
            sid_off,
            sid_len,
            vk_off,
            vk_len,
            ep_off,
            ep_len,
            stage_code,
            backend_code,
            format_code,
            surface_code,
            _pad0,
            flags,
            sampler_slots,
            ubo_count,
            vattr_count,
            _pad1,
            payload_off,
            payload_size,
            u_start,
            u_len,
            s_start,
            s_len,
            _pad2,
            vhash64,
        ) = struct.unpack_from("<IIIIIIIBBBBIHHHHIIIIIIIQ", raw, off)

        shader_id = _read_string_ref(raw, string_offset, string_size, sid_off, sid_len)
        variant_key = _read_string_ref(raw, string_offset, string_size, vk_off, vk_len)
        entry_point = _read_string_ref(raw, string_offset, string_size, ep_off, ep_len)
        if ep_len > MAX_ENTRY_POINT_BYTES:
            raise ShaderError("shader_stage", f"NVSH entryPoint exceeds {MAX_ENTRY_POINT_BYTES} bytes at index {i}")
        stage = STAGE_NAME_BY_CODE.get(stage_code)
        target_backend = BACKEND_NAME_BY_CODE.get(backend_code)
        payload_format = FORMAT_NAME_BY_CODE.get(format_code)
        surface_kind = SURFACE_NAME_BY_CODE.get(surface_code)
        if stage is None or target_backend not in ("Vulkan", "WebGL2", "D3D12") or payload_format not in ("Spirv13", "GlslEs300", "Dxil") or surface_kind is None:
            raise ShaderError("shader_stage", f"invalid NVSH entry metadata at index {i}")
        if bundle_backend != "Auto" and target_backend != bundle_backend:
            raise ShaderError("shader_target", "NVSH entry backend disagrees with bundle backend")
        if payload_format != _EXPECTED_FORMAT_BY_BACKEND[target_backend]:
            raise ShaderError("shader_target", f"NVSH entry payload format {payload_format!r} disagrees with backend {target_backend!r} at index {i}")

        if _pad0 != 0 or _pad1 != 0 or _pad2 != 0:
            raise ShaderError("shader_stage", f"non-zero reserved/padding fields in NVSH entry {i}")
        if (flags & ~(FLAG_COMPILED | FLAG_FIXUP_CLIPSPACE | FLAG_FLIP_VERT_Y)) != 0:
            raise ShaderError("shader_stage", f"unknown NVSH entry flags 0x{flags:x} at index {i}")
        compiled = bool(flags & FLAG_COMPILED)
        fixup = bool(flags & FLAG_FIXUP_CLIPSPACE)
        flip_y = bool(flags & FLAG_FLIP_VERT_Y)
        if not compiled and reject_uncompiled:
            raise ShaderError("shader_stage", f"uncompiled NVSH variant at index {i}")
        _validate_v1_stage_flags(
            target_backend=target_backend,
            stage=stage,
            surface_kind=surface_kind,
            fixup_clipspace=fixup,
            flip_vert_y=flip_y,
            context=f"entry[{i}]",
        )

        if payload_off < payload_region_offset or not _check_range(len(raw), payload_off, payload_size):
            raise ShaderError("shader_stage", f"NVSH payload slice out of bounds at index {i}")
        if payload_format in ("Spirv13", "Dxil") and (payload_off % 4) != 0:
            raise ShaderError("shader_stage", f"{payload_format} payload offset not 4-byte aligned at index {i}")
        payload = raw[payload_off : payload_off + payload_size]

        if not _check_range(len(uniforms), u_start, u_len) or not _check_range(len(samplers), s_start, s_len):
            raise ShaderError("shader_stage", f"NVSH remap slice out of bounds at index {i}")
        u_slice = tuple(uniforms[u_start : u_start + u_len])
        s_slice = tuple(samplers[s_start : s_start + s_len])
        _validate_v1_remaps(
            target_backend=target_backend,
            uniform_blocks=u_slice,
            combined_samplers=s_slice,
            uniform_block_count=ubo_count,
            sampler_slot_count=sampler_slots,
            context=f"entry[{i}]",
        )

        payload_sha = raw[off + 80 : off + 112].hex()
        refl_sha = raw[off + 112 : off + 144].hex()
        layout_sha = raw[off + 144 : off + 176].hex()

        if compiled:
            if verify_checksums:
                if payload_sha == "0" * 64 or sha256(payload).hexdigest() != payload_sha:
                    raise ShaderError("shader_stage", f"NVSH payload SHA-256 mismatch at index {i}")
            expected_h64 = compute_canonical_variant_hash64(
                shader_id=shader_id,
                variant_key=variant_key,
                entry_point=entry_point,
                stage=stage,
                target_backend=target_backend,
                payload_format=payload_format,
                surface_kind=surface_kind,
                layout_sha256=layout_sha,
                payload_sha256=payload_sha,
            )
            if vhash64 != expected_h64:
                raise ShaderError("shader_stage", f"NVSH variantHash64 mismatch at index {i}")
            if validate_payloads:
                validate_payload_for_target(
                    target_backend=target_backend,
                    payload_format=payload_format,
                    stage=stage,
                    payload=payload,
                    entry_point=entry_point,
                )

        dedup_key = (variant_key, target_backend)
        if dedup_key in seen:
            raise ShaderError("shader_stage", f"duplicate NVSH variantKey {variant_key!r}")
        seen.add(dedup_key)

        entries.append(NvshStageEntry(
            shader_id=shader_id,
            variant_key=variant_key,
            entry_point=entry_point,
            stage=stage,
            target_backend=target_backend,
            payload_format=payload_format,
            surface_kind=surface_kind,
            compiled=compiled,
            fixup_clipspace=fixup,
            flip_vert_y=flip_y,
            sampler_slot_count=sampler_slots,
            uniform_block_count=ubo_count,
            vertex_attribute_count=vattr_count,
            payload=payload,
            payload_sha256=payload_sha,
            reflection_sha256=refl_sha,
            layout_sha256=layout_sha,
            uniform_blocks=u_slice,
            combined_samplers=s_slice,
            variant_hash64=vhash64,
        ))

    return NvshBundle(
        version=version,
        bundle_backend=bundle_backend,
        bundle_sha256=stored_bundle_sha.hex(),
        raw_size=len(raw),
        entries=tuple(entries),
    )


def build_nvsh_entry_from_stage(
    stage_record: dict[str, Any],
    payload: bytes,
    *,
    target: str,
    backend_type: str,
) -> NvshStageEntry:
    """Build an NVSH v1 entry guaranteed consistent with a SHADER_PACKAGE.md v2 stage record."""
    spec = resolve_target_spec(target, backend_type)
    if spec.nvsh_version != 1:
        raise ShaderError("shader_target", f"({target}, {backend_type}) requires NVSH v{spec.nvsh_version}, not v1")
    stage = stage_record["stage"]
    orient = stage_record["outputOrientation"]
    if stage == "compute" and not spec.supports_compute:
        raise ShaderError("shader_target", f"compute stage is not supported on ({target}, {backend_type})")
    if stage != "vertex" and orient != "Direct":
        raise ShaderError("shader_stage", f"{stage} stage requires Direct outputOrientation, got {orient!r}")
    refl = stage_record["reflection"]
    layout = refl["layout"]
    blocks = refl["blocks"]
    pairs = refl["pairs"]

    uniform_remaps: tuple[NvshUniformRemap, ...] = ()
    sampler_remaps: tuple[NvshSamplerRemap, ...] = ()
    if spec.is_essl:
        uniform_remaps = tuple(
            NvshUniformRemap(int(b[0]), int(b[1]), idx, str(b[2]))
            for idx, b in enumerate(blocks)
        )
        sampler_remaps = tuple(
            NvshSamplerRemap(int(p[0]), int(p[1]), int(p[2]), int(p[3]), idx, str(p[4]))
            for idx, p in enumerate(pairs)
        )

    fixup = bool(spec.is_essl and stage == "vertex")
    flip_y = bool(spec.is_essl and stage == "vertex" and orient == "OffscreenFbo")
    return NvshStageEntry(
        shader_id=stage_record["request"]["shaderId"],
        variant_key=stage_record["variantKey"],
        entry_point=stage_record["entryPoint"],
        stage=stage,
        target_backend=spec.nvsh_backend,
        payload_format=spec.payload_format,
        surface_kind=orient,
        compiled=True,
        fixup_clipspace=fixup,
        flip_vert_y=flip_y,
        sampler_slot_count=len(pairs),
        uniform_block_count=len(blocks),
        vertex_attribute_count=len(layout["inputs"]),
        payload=payload,
        payload_sha256=stage_record["payloadSha256"],
        reflection_sha256=stage_record["reflectionSha256"],
        layout_sha256=stage_record["layoutSha256"],
        uniform_blocks=uniform_remaps,
        combined_samplers=sampler_remaps,
    )
