"""Versioned Material binary payload (NMT1 v1) encoder and validator.

Strictly follows docs/architecture/presentation/material.md §2.2 and §5.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import math
import struct

from .catalog import KIND_ATLAS, KIND_SPRITE_MAP, KIND_TEXTURE, format_guid, parse_guid_u64
from .registry import CookError, document

NMT1_MAGIC = b"NMT1"
NMT1_VERSION = 1
NMT1_HEADER_SIZE = 112

HEADER_STRUCT = struct.Struct("<4sHHIIQ32s32s4H4I")  # 112 bytes
FIELD_STRUCT = struct.Struct("<QHBBHHHH4f2fI")  # 48 bytes
DEP_STRUCT = struct.Struct("<QIHH")  # 16 bytes

MAX_CUSTOM_TEXTURES = 4
MAX_FIXED_BLOCK_BYTES = 256
MAX_MATERIAL_FIELDS = 256

FIELD_TYPE_F32 = 1
FIELD_TYPE_VEC4 = 2
FIELD_TYPE_U32 = 3
FIELD_TYPE_TEXTURE = 4
FIELD_TYPE_UNORM8 = 5

FIELD_TYPE_NAMES = {
    "f32": FIELD_TYPE_F32,
    "vec4": FIELD_TYPE_VEC4,
    "u32": FIELD_TYPE_U32,
    "texture": FIELD_TYPE_TEXTURE,
    "unorm8": FIELD_TYPE_UNORM8,
}

FREQ_FIXED_BLOCK = 0
FREQ_FIXED_TEXTURE = 1
FREQ_INLINE_WORD = 2
FREQ_PARAM_PAGE = 3

FREQ_NAMES = {
    "fixed_block": FREQ_FIXED_BLOCK,
    "fixed_texture": FREQ_FIXED_TEXTURE,
    "inline_word": FREQ_INLINE_WORD,
    "param_page": FREQ_PARAM_PAGE,
}

ENC_RAW = 0
ENC_STRAIGHT_RGBA = 1
ENC_PREMUL_RGBA = 2
ENC_UNORM8_0_1 = 3
ENC_ENUM_U32 = 4

ENC_NAMES = {
    "raw": ENC_RAW,
    "straight_rgba": ENC_STRAIGHT_RGBA,
    "premul_rgba": ENC_PREMUL_RGBA,
    "unorm8_0_1": ENC_UNORM8_0_1,
    "enum_u32": ENC_ENUM_U32,
}

BLEND_PRESETS = {
    "Opaque": 0,
    "Alpha": 1,
    "Premul": 2,
    "Additive": 3,
    "SpinePmaAdditive": 4,
    "Multiply": 5,
    "Screen": 6,
}

MAT_FLAG_INLINE_WORD = 1 << 0
MAT_FLAG_PARAM_PAGE = 1 << 1
MAT_VALID_FLAGS = MAT_FLAG_INLINE_WORD | MAT_FLAG_PARAM_PAGE

_ALLOWED_DEP_KINDS = {KIND_TEXTURE, KIND_ATLAS, KIND_SPRITE_MAP}
_DEP_KIND_NAMES = {"Texture": KIND_TEXTURE, "Atlas": KIND_ATLAS, "SpriteMap": KIND_SPRITE_MAP}


def _clean_f32(val, field: str, **ctx) -> float:
    if isinstance(val, bool) or not isinstance(val, (int, float)):
        raise CookError("material_invalid_float", field=field, value=val, **ctx)
    f = float(val)
    if not math.isfinite(f):
        raise CookError("material_non_finite", field=field, value=val, **ctx)
    f32 = struct.unpack("<f", struct.pack("<f", f))[0]
    return 0.0 if f32 == 0.0 else f32


@dataclass(frozen=True)
class MaterialBakeResult:
    nmt1_body: bytes
    asset_guid: int
    material_id: str
    pass_id: str
    field_table_sha256: bytes
    dep_table_sha256: bytes
    dependencies: tuple[tuple[int, int], ...]  # (guid, variant)


def bake_material(asset_guid: int, spec: dict, *, path: str = "") -> MaterialBakeResult:
    """Encode a presentation Material specification into NMT1 v1 binary body."""
    asset_guid = parse_guid_u64(asset_guid)
    ctx = {"asset": format_guid(asset_guid), "path": path}

    allowed_top = {
        "schema", "asset", "materialId", "passId", "blend", "fixedBlockBytes",
        "fields", "dependencies", "paramPage",
    }
    if set(spec) - allowed_top:
        raise CookError("material_unknown_fields", fields=sorted(set(spec) - allowed_top), **ctx)
    if spec.get("schema", 1) != 1:
        raise CookError("material_unsupported_schema", schema=spec.get("schema"), **ctx)
    if "asset" in spec and parse_guid_u64(spec["asset"]) != asset_guid:
        raise CookError("material_guid_mismatch", declared=spec["asset"], **ctx)

    material_id = spec.get("materialId")
    pass_id = spec.get("passId")
    if not isinstance(material_id, str) or not material_id or "\x00" in material_id:
        raise CookError("material_invalid_id", materialId=material_id, **ctx)
    if not isinstance(pass_id, str) or not pass_id or "\x00" in pass_id:
        raise CookError("material_invalid_pass", passId=pass_id, **ctx)
    mat_id_bytes = material_id.encode("utf-8")
    pass_id_bytes = pass_id.encode("utf-8")
    if len(mat_id_bytes) > 0xFFFF or len(pass_id_bytes) > 0xFFFF:
        raise CookError("material_id_too_long", **ctx)

    blend_name = spec.get("blend", "Premul")
    if blend_name not in BLEND_PRESETS:
        raise CookError("material_unknown_blend", blend=blend_name, **ctx)
    blend_code = BLEND_PRESETS[blend_name]

    fixed_block_bytes = spec.get("fixedBlockBytes", 0)
    if (isinstance(fixed_block_bytes, bool) or not isinstance(fixed_block_bytes, int)
            or not 0 <= fixed_block_bytes <= MAX_FIXED_BLOCK_BYTES):
        raise CookError("material_invalid_fixed_block", bytes=fixed_block_bytes, **ctx)

    dep_map: dict[tuple[int, int], int] = {}
    for dep in spec.get("dependencies", []):
        if isinstance(dep, str):
            dep_map[(parse_guid_u64(dep), 0)] = KIND_TEXTURE
        elif isinstance(dep, dict):
            dg = parse_guid_u64(dep.get("guid"))
            dv = dep.get("variant", 0)
            if isinstance(dv, bool) or not isinstance(dv, int) or not 0 <= dv <= 0xFFFFFFFF:
                raise CookError("material_invalid_dep_variant", variant=dv, **ctx)
            dk_raw = dep.get("kind", "Texture")
            dk = _DEP_KIND_NAMES.get(dk_raw, dk_raw)
            if dk not in _ALLOWED_DEP_KINDS:
                raise CookError("material_invalid_dep_kind", kind=dk_raw, **ctx)
            dep_map[(dg, dv)] = dk
        else:
            raise CookError("material_invalid_dep", dep=dep, **ctx)

    raw_fields = spec.get("fields", [])
    if not isinstance(raw_fields, list) or len(raw_fields) > MAX_MATERIAL_FIELDS:
        raise CookError("material_invalid_fields", **ctx)

    # First pass: collect any texture field dependencies so dep indices are sorted & stable.
    for rf in raw_fields:
        if isinstance(rf, dict) and rf.get("type") == "texture" and "defaultTexture" in rf:
            dt = rf["defaultTexture"]
            if isinstance(dt, dict):
                dg = parse_guid_u64(dt.get("guid"))
                dv = dt.get("variant", 0)
            else:
                dg = parse_guid_u64(dt)
                dv = 0
            dep_map.setdefault((dg, dv), KIND_TEXTURE)

    sorted_deps = sorted(dep_map.items(), key=lambda item: item[0])
    dep_key_to_idx = {k: idx for idx, (k, _) in enumerate(sorted_deps)}

    parsed_fields = []
    seen_ids: set[int] = set()
    used_fixed_bytes: list[tuple[int, int]] = []
    used_inline_bits: list[tuple[int, int]] = []
    custom_tex_count = 0
    flags = MAT_FLAG_PARAM_PAGE if spec.get("paramPage", False) else 0

    for idx, rf in enumerate(raw_fields):
        if not isinstance(rf, dict):
            raise CookError("material_invalid_field_entry", index=idx, **ctx)
        fid = rf.get("id")
        if isinstance(fid, bool) or not isinstance(fid, int) or not 1 <= fid <= 0xFFFFFFFFFFFFFFFF:
            raise CookError("material_invalid_field_id", index=idx, id=fid, **ctx)
        if fid in seen_ids:
            raise CookError("material_duplicate_field_id", fieldId=fid, **ctx)
        seen_ids.add(fid)

        ftype = FIELD_TYPE_NAMES.get(rf.get("type"))
        if ftype is None:
            raise CookError("material_unknown_field_type", fieldId=fid, type=rf.get("type"), **ctx)
        freq = FREQ_NAMES.get(rf.get("frequency"))
        if freq is None:
            raise CookError("material_unknown_frequency", fieldId=fid, frequency=rf.get("frequency"), **ctx)
        enc = ENC_NAMES.get(rf.get("encoding", "raw"))
        if enc is None:
            raise CookError("material_unknown_encoding", fieldId=fid, encoding=rf.get("encoding"), **ctx)

        slot = rf.get("slot", 0)
        off = rf.get("offset", 0)
        size = rf.get("size", 0)
        for nm, val in (("slot", slot), ("offset", off), ("size", size)):
            if isinstance(val, bool) or not isinstance(val, int) or not 0 <= val <= 0xFFFF:
                raise CookError("material_invalid_layout_int", fieldId=fid, field=nm, value=val, **ctx)

        if freq == FREQ_FIXED_BLOCK:
            if size == 0 or off + size > MAX_FIXED_BLOCK_BYTES:
                raise CookError("material_fixed_block_oob", fieldId=fid, offset=off, size=size, **ctx)
            for s0, e0 in used_fixed_bytes:
                if off < e0 and s0 < off + size:
                    raise CookError("material_fixed_block_overlap", fieldId=fid, offset=off, size=size, **ctx)
            used_fixed_bytes.append((off, off + size))
            fixed_block_bytes = max(fixed_block_bytes, off + size)
        elif freq == FREQ_FIXED_TEXTURE:
            custom_tex_count += 1
            if custom_tex_count > MAX_CUSTOM_TEXTURES:
                raise CookError("material_texture_limit", limit=MAX_CUSTOM_TEXTURES, **ctx)
        elif freq == FREQ_INLINE_WORD:
            flags |= MAT_FLAG_INLINE_WORD
            if size == 0 or off + size > 32:
                raise CookError("material_inline_bit_oob", fieldId=fid, bitStart=off, bitWidth=size, **ctx)
            for b0, b1 in used_inline_bits:
                if off < b1 and b0 < off + size:
                    raise CookError("material_inline_bit_overlap", fieldId=fid, bitStart=off, bitWidth=size, **ctx)
            used_inline_bits.append((off, off + size))
        elif freq == FREQ_PARAM_PAGE:
            flags |= MAT_FLAG_PARAM_PAGE

        r_min = _clean_f32(rf.get("min", 0.0), "min", fieldId=fid, **ctx)
        r_max = _clean_f32(rf.get("max", 0.0), "max", fieldId=fid, **ctx)
        def_f = [0.0, 0.0, 0.0, 0.0]
        def_u = 0

        if ftype == FIELD_TYPE_VEC4:
            dv = rf.get("default", [1.0, 1.0, 1.0, 1.0])
            if not isinstance(dv, list) or len(dv) != 4:
                raise CookError("material_invalid_default", fieldId=fid, **ctx)
            def_f = [_clean_f32(x, "default", fieldId=fid, **ctx) for x in dv]
        elif ftype in (FIELD_TYPE_F32, FIELD_TYPE_UNORM8):
            dv = _clean_f32(rf.get("default", 0.0), "default", fieldId=fid, **ctx)
            if ftype == FIELD_TYPE_UNORM8 and not (0.0 <= dv <= 1.0):
                raise CookError("material_unorm8_oob", fieldId=fid, value=dv, **ctx)
            if r_max > r_min and not (r_min <= dv <= r_max):
                raise CookError("material_default_out_of_range", fieldId=fid, value=dv, range=[r_min, r_max], **ctx)
            def_f[0] = dv
        elif ftype == FIELD_TYPE_U32:
            dv = rf.get("default", 0)
            if isinstance(dv, bool) or not isinstance(dv, int) or not 0 <= dv <= 0xFFFFFFFF:
                raise CookError("material_invalid_u32_default", fieldId=fid, value=dv, **ctx)
            if r_max > r_min and not (r_min <= dv <= r_max):
                raise CookError("material_default_out_of_range", fieldId=fid, value=dv, range=[r_min, r_max], **ctx)
            def_u = dv
        elif ftype == FIELD_TYPE_TEXTURE:
            if "defaultTexture" not in rf:
                raise CookError("material_missing_default_texture", fieldId=fid, **ctx)
            dt = rf["defaultTexture"]
            dkey = (parse_guid_u64(dt["guid"]), dt.get("variant", 0)) if isinstance(dt, dict) else (parse_guid_u64(dt), 0)
            def_u = dep_key_to_idx[dkey]

        parsed_fields.append((fid, ftype, freq, enc, slot, off, size, def_f, r_min, r_max, def_u))

    parsed_fields.sort(key=lambda item: item[0])
    field_blob = bytearray()
    for fid, ftype, freq, enc, slot, off, size, def_f, r_min, r_max, def_u in parsed_fields:
        field_blob.extend(FIELD_STRUCT.pack(
            fid, ftype, freq, enc, slot, off, size, 0,
            def_f[0], def_f[1], def_f[2], def_f[3],
            r_min, r_max, def_u,
        ))

    dep_blob = bytearray()
    for (dg, dv), dk in sorted_deps:
        dep_blob.extend(DEP_STRUCT.pack(dg, dv, dk, 0))

    field_sha = hashlib.sha256(field_blob).digest()
    dep_sha = hashlib.sha256(dep_blob).digest()
    body_bytes = NMT1_HEADER_SIZE + len(mat_id_bytes) + len(pass_id_bytes) + len(field_blob) + len(dep_blob)

    header = HEADER_STRUCT.pack(
        NMT1_MAGIC,
        NMT1_VERSION,
        NMT1_HEADER_SIZE,
        body_bytes,
        0,
        asset_guid,
        field_sha,
        dep_sha,
        len(mat_id_bytes),
        len(pass_id_bytes),
        len(parsed_fields),
        len(sorted_deps),
        fixed_block_bytes,
        blend_code,
        flags,
        0,
    )
    body = bytes(header + mat_id_bytes + pass_id_bytes + field_blob + dep_blob)
    return MaterialBakeResult(
        nmt1_body=body,
        asset_guid=asset_guid,
        material_id=material_id,
        pass_id=pass_id,
        field_table_sha256=field_sha,
        dep_table_sha256=dep_sha,
        dependencies=tuple(k for k, _ in sorted_deps),
    )


def decode_and_validate_nmt1(body: bytes) -> dict:
    """Strictly decode and validate an NMT1 v1 Material binary body."""
    if len(body) < NMT1_HEADER_SIZE:
        raise CookError("nmt1_truncated_header", size=len(body))
    (magic, ver, hdr_sz, total_bytes, res0, asset_guid, field_sha, dep_sha,
     mat_len, pass_len, field_cnt, dep_cnt, fixed_bytes, blend, flags, res1) = HEADER_STRUCT.unpack_from(body, 0)
    if magic != NMT1_MAGIC:
        raise CookError("nmt1_bad_magic", magic=magic.hex())
    if ver != NMT1_VERSION or hdr_sz != NMT1_HEADER_SIZE or res0 != 0 or res1 != 0:
        raise CookError("nmt1_invalid_header", version=ver, headerSize=hdr_sz)
    if asset_guid == 0 or mat_len == 0 or pass_len == 0 or blend not in BLEND_PRESETS.values():
        raise CookError("nmt1_invalid_metadata", guid=f"{asset_guid:016x}", blend=blend)
    if flags & ~MAT_VALID_FLAGS or fixed_bytes > MAX_FIXED_BLOCK_BYTES:
        raise CookError("nmt1_invalid_flags_or_block", flags=flags, fixedBytes=fixed_bytes)

    expected = NMT1_HEADER_SIZE + mat_len + pass_len + field_cnt * FIELD_STRUCT.size + dep_cnt * DEP_STRUCT.size
    if total_bytes != len(body) or expected != total_bytes:
        raise CookError("nmt1_length_mismatch", declared=total_bytes, expected=expected, actual=len(body))

    pos = NMT1_HEADER_SIZE
    try:
        material_id = body[pos:pos + mat_len].decode("utf-8")
        pos += mat_len
        pass_id = body[pos:pos + pass_len].decode("utf-8")
        pos += pass_len
    except UnicodeDecodeError as exc:
        raise CookError("nmt1_invalid_utf8") from exc

    field_blob = body[pos:pos + field_cnt * FIELD_STRUCT.size]
    if hashlib.sha256(field_blob).digest() != field_sha:
        raise CookError("nmt1_field_sha_mismatch")
    pos += len(field_blob)

    dep_blob = body[pos:pos + dep_cnt * DEP_STRUCT.size]
    if hashlib.sha256(dep_blob).digest() != dep_sha:
        raise CookError("nmt1_dep_sha_mismatch")

    deps = []
    prev_dep = None
    for i in range(dep_cnt):
        dg, dv, dk, dr = DEP_STRUCT.unpack_from(dep_blob, i * DEP_STRUCT.size)
        if dg == 0 or dk not in _ALLOWED_DEP_KINDS or dr != 0:
            raise CookError("nmt1_invalid_dep", index=i)
        if prev_dep is not None and (dg, dv) <= prev_dep:
            raise CookError("nmt1_unsorted_deps", index=i)
        prev_dep = (dg, dv)
        deps.append((dg, dv, dk))

    fields = []
    prev_fid = 0
    for i in range(field_cnt):
        (fid, ftype, freq, enc, slot, off, size, f_res,
         f0, f1, f2, f3, r_min, r_max, def_u) = FIELD_STRUCT.unpack_from(field_blob, i * FIELD_STRUCT.size)
        if fid == 0 or fid <= prev_fid or f_res != 0:
            raise CookError("nmt1_invalid_field_order", index=i, fieldId=fid)
        prev_fid = fid
        if not all(math.isfinite(x) for x in (f0, f1, f2, f3, r_min, r_max)):
            raise CookError("nmt1_non_finite_field", index=i, fieldId=fid)
        if ftype == FIELD_TYPE_TEXTURE and def_u >= dep_cnt:
            raise CookError("nmt1_texture_dep_oob", index=i, fieldId=fid, depIndex=def_u, depCount=dep_cnt)
        fields.append({
            "id": fid, "type": ftype, "frequency": freq, "encoding": enc,
            "slot": slot, "offset": off, "size": size,
            "default_floats": (f0, f1, f2, f3), "range": (r_min, r_max), "default_u32": def_u,
        })

    return {
        "asset_guid": asset_guid,
        "material_id": material_id,
        "pass_id": pass_id,
        "blend": blend,
        "fixed_block_bytes": fixed_bytes,
        "flags": flags,
        "fields": fields,
        "dependencies": deps,
    }


def material_asset(asset) -> MaterialBakeResult:
    """Cook a presentation Material Asset from its JSON source."""
    return bake_material(parse_guid_u64(asset.id), document(asset.data, asset.name), path=asset.name)
