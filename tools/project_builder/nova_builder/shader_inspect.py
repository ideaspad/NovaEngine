"""Pure-Python zero-dependency NVSH v1 & v2 binary shader package inspector.

Matches the fail-closed validation and diagnostic summary semantics of the Wave 11
C++ inspector (`engine/rendering/shader/shader_inspector.{hpp,cpp}`), supporting:
  - NVSH v1: Vulkan (SPIR-V 1.3), WebGL2/GLES3 (GLSL ES 3.00), D3D12 (DXIL/DXBC),
    and legacy multi-backend `Auto` bundles.
  - NVSH v2: iPhoneOS Metal (`MTLB` device libraries, RFC-0014 §6.1).

On any integrity failure, all untrusted stage, payload-format, binding, and entry-point
aggregates are cleared to zero/empty and `integrityStatus` reports one of:
  `truncated`, `bad_magic`, `unsupported_version`, `corrupt_table`, `bounds_overflow`.
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import struct
from typing import Any

# NVSH container constants (matching engine/rendering/shader/shader_artifact.hpp & shader_inspector.cpp)
NVSH_MAGIC = 0x4853564E  # "NVSH" little-endian
NVSH_V1_VERSION = 1
NVSH_V2_VERSION = 2
NVSH_HEADER_SIZE = 88
NVSH_BUNDLE_CHECKSUM_OFFSET = 56
NVSH_SHA256_SIZE = 32

NVSH_MAX_BUNDLE_BYTES = 64 * 1024 * 1024
NVSH_MAX_BUNDLE_VARIANTS = 4096
NVSH_MAX_BUNDLE_REMAPS = 16384

NVSH_V1_ENTRY_SIZE = 176
NVSH_V1_UNIFORM_REMAP_SIZE = 20
NVSH_V1_SAMPLER_REMAP_SIZE = 28

NVSH_V2_STAGE_SIZE = 128
NVSH_V2_LIBRARY_SIZE = 48
NVSH_V2_REMAP_SIZE = 20

MAX_ENTRY_POINT_BYTES = 127
DEFAULT_MAX_BIND_GROUPS = 4
DEFAULT_MAX_BINDINGS_PER_BIND_GROUP = 16
DEFAULT_MAX_SAMPLED_TEXTURES_PER_STAGE = 8
MAX_METAL_BINDINGS_PER_STAGE = 64

MIN_METAL_IOS_VERSION = 0x000F0000  # iOS / iPadOS 15.0 (ADR-0031)
MIN_METAL_MSL_VERSION = 0x00020400  # MSL 2.4 (ADR-0031)

SPIRV_MAGIC = 0x07230203
MIN_SPIRV_VERSION = 0x00010000
MAX_SPIRV_VERSION = 0x00010300  # SPIR-V 1.3 (ADR-0028)

DXBC_MAGIC = 0x43425844  # "DXBC" little-endian
DXIL_FOURCC = 0x4C495844  # "DXIL" little-endian
LLVM_BITCODE_MAGIC = 0xDEC04342  # "BC\xc0\xde" little-endian

# RHI BackendType IDs (engine/rendering/rhi/device/rhi_types.hpp)
BACKEND_AUTO = 0
BACKEND_NULL = 1
BACKEND_WEBGL2 = 2
BACKEND_VULKAN = 3
BACKEND_D3D12 = 4
BACKEND_METAL = 5
BACKEND_WEBGPU = 6

BACKEND_NAMES: dict[int, str] = {
    BACKEND_AUTO: "Auto",
    BACKEND_NULL: "Null",
    BACKEND_WEBGL2: "WebGL2",
    BACKEND_VULKAN: "Vulkan",
    BACKEND_D3D12: "D3D12",
    BACKEND_METAL: "Metal",
    BACKEND_WEBGPU: "WebGPU",
}

NVSH_V1_BACKENDS = frozenset({BACKEND_WEBGL2, BACKEND_VULKAN, BACKEND_D3D12})

# RHI ShaderStage bit values (engine/rendering/rhi/device/rhi_types.hpp)
STAGE_NONE = 0
STAGE_VERTEX = 1 << 0
STAGE_FRAGMENT = 1 << 1
STAGE_COMPUTE = 1 << 2

VALID_STAGES = frozenset({STAGE_VERTEX, STAGE_FRAGMENT, STAGE_COMPUTE})
STAGE_SHORT_NAMES: dict[int, str] = {
    STAGE_VERTEX: "VS",
    STAGE_FRAGMENT: "PS",
    STAGE_COMPUTE: "CS",
}
STAGE_CANONICAL_ORDER: tuple[int, ...] = (STAGE_VERTEX, STAGE_FRAGMENT, STAGE_COMPUTE)

# ShaderPayloadFormat IDs (engine/rendering/shader/shader_artifact.hpp)
PAYLOAD_FMT_UNKNOWN = 0
PAYLOAD_FMT_SPIRV13 = 1
PAYLOAD_FMT_GLSL_ES300 = 2
PAYLOAD_FMT_DXIL = 3
PAYLOAD_FMT_METAL_LIBRARY = 4

PAYLOAD_FORMAT_NAMES: dict[int, str] = {
    PAYLOAD_FMT_UNKNOWN: "Unknown",
    PAYLOAD_FMT_SPIRV13: "Spirv13",
    PAYLOAD_FMT_GLSL_ES300: "GlslEs300",
    PAYLOAD_FMT_DXIL: "Dxil",
    PAYLOAD_FMT_METAL_LIBRARY: "MetalLibrary",
}
PAYLOAD_FORMAT_CANONICAL_ORDER: tuple[int, ...] = (
    PAYLOAD_FMT_SPIRV13,
    PAYLOAD_FMT_GLSL_ES300,
    PAYLOAD_FMT_DXIL,
    PAYLOAD_FMT_METAL_LIBRARY,
)

EXPECTED_V1_PAYLOAD_FORMAT: dict[int, int] = {
    BACKEND_VULKAN: PAYLOAD_FMT_SPIRV13,
    BACKEND_WEBGL2: PAYLOAD_FMT_GLSL_ES300,
    BACKEND_D3D12: PAYLOAD_FMT_DXIL,
}

# ShaderSurfaceKind IDs
SURFACE_DIRECT = 0
SURFACE_OFFSCREEN_FBO = 1
VALID_SURFACE_KINDS = frozenset({SURFACE_DIRECT, SURFACE_OFFSCREEN_FBO})

# ShaderEntryFlags bits
ENTRY_FLAG_COMPILED = 1 << 0
ENTRY_FLAG_FIXUP_CLIPSPACE = 1 << 1
ENTRY_FLAG_FLIP_VERT_Y = 1 << 2

# MTLB function TYPE codes
_MTLB_STAGE_TO_TYPE: dict[int, int] = {
    STAGE_VERTEX: 0,
    STAGE_FRAGMENT: 1,
    STAGE_COMPUTE: 2,
}

_ZERO_SHA256 = b"\x00" * NVSH_SHA256_SIZE

VALID_INTEGRITY_STATUSES = frozenset({
    "ok",
    "truncated",
    "bad_magic",
    "unsupported_version",
    "corrupt_table",
    "bounds_overflow",
})


class ShaderInspectError(Exception):
    """Raised when `nova_build.py shader-inspect` cannot open/read the target path."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def _backend_name(backend_id: int) -> str:
    return BACKEND_NAMES.get(backend_id, f"Unknown({backend_id})")


def _format_packed_version(packed: int) -> str | None:
    if packed == 0:
        return None
    major = (packed >> 16) & 0xFFFF
    minor = (packed >> 8) & 0xFF
    patch = packed & 0xFF
    return f"{major}.{minor}.{patch}"


def _check_range(total: int, offset: int, count: int) -> bool:
    return 0 <= offset <= total and 0 <= count <= (total - offset)


def _compute_bundle_sha256(raw: memoryview) -> bytes:
    """Bit-identical to ComputeBundleSha256() in shader_inspector.cpp (zeroing [56..88])."""
    h = hashlib.sha256()
    h.update(raw[:NVSH_BUNDLE_CHECKSUM_OFFSET])
    h.update(_ZERO_SHA256)
    tail_offset = NVSH_BUNDLE_CHECKSUM_OFFSET + NVSH_SHA256_SIZE
    if len(raw) > tail_offset:
        h.update(raw[tail_offset:])
    return h.digest()


def _compute_canonical_variant_hash64(
    shader_id: bytes,
    variant_key: bytes,
    entry_point: bytes,
    stage: int,
    target_backend: int,
    payload_format: int,
    surface_kind: int,
    layout_sha: bytes,
    payload_sha: bytes,
) -> int:
    """Bit-identical to ComputeCanonicalVariantHash64() in shader_artifact.cpp."""
    h = hashlib.sha256()
    h.update(b"NVSHVAR1")
    for part in (shader_id, variant_key, entry_point):
        h.update(struct.pack("<Q", len(part)))
        if part:
            h.update(part)
    h.update(struct.pack("<IBBBB", stage, target_backend, payload_format, surface_kind, 1))
    h.update(layout_sha)
    h.update(payload_sha)
    val = struct.unpack_from("<Q", h.digest(), 0)[0]
    return 1 if val == 0 else val


def _make_failed_report(
    *,
    integrity_status: str,
    cpp_status: str,
    error: str,
    file_sha256: str,
    total_bytes: int,
    format_version: int = 0,
    bundle_backend: int = BACKEND_NULL,
    failed_index: int = 0,
    file_path: str | None = None,
) -> dict[str, Any]:
    """Fail-closed report: clears all untrusted stage/binding/entry-point aggregates."""
    report: dict[str, Any] = {
        "ok": False,
        "integrityStatus": integrity_status,
        "cppIntegrityStatus": cpp_status,
        "failedIndex": failed_index,
        "error": error,
        "formatVersion": format_version,
        "bundleBackend": _backend_name(bundle_backend),
        "totalBytes": total_bytes,
        "totalPayloadBytes": 0,
        "fileSha256": file_sha256,
        "bundleSha256": "",
        "variantCount": 0,
        "compiledVariantCount": 0,
        "uncompiledVariantCount": 0,
        "stageMask": [],
        "stageMaskBits": 0,
        "payloadFormats": [],
        "entryPoints": [],
        "entryPointDetails": [],
        "uniformBlockCount": 0,
        "uniformRemapCount": 0,
        "samplerBindingCount": 0,
        "samplerRemapCount": 0,
        "metalBindingCount": 0,
        "totalBindingCount": 0,
        "vertexAttributeCount": 0,
        "metalLibraryCount": 0,
        "metalMinIosVersion": None,
        "metalMslVersion": None,
    }
    if file_path is not None:
        report["file"] = file_path
    return report


def _read_checked_string_ref(
    raw: memoryview,
    string_table_offset: int,
    string_table_size: int,
    rel_offset: int,
    length: int,
) -> tuple[bytes | None, str | None, str | None]:
    """Read a string table slice.

    Returns (utf8_bytes, failure_status, failure_reason).
    """
    if length == 0:
        return None, "corrupt_table", "empty required string reference"
    if not _check_range(string_table_size, rel_offset, length):
        return None, "bounds_overflow", (
            f"string reference (offset={rel_offset}, len={length}) exceeds string table size {string_table_size}"
        )
    chunk = bytes(raw[string_table_offset + rel_offset : string_table_offset + rel_offset + length])
    if b"\x00" in chunk:
        return None, "corrupt_table", "embedded NUL byte in string table entry"
    try:
        chunk.decode("utf-8")
    except UnicodeDecodeError:
        return None, "corrupt_table", "invalid UTF-8 in string table entry"
    return chunk, None, None


def _has_forbidden_glsl_es300_directive(source: str) -> bool:
    for line in source.split("\n"):
        trimmed = line.lstrip(" \t\r")
        if trimmed.startswith("#extension "):
            return True
        if "layout" in trimmed and "binding" in trimmed:
            idx = 0
            while True:
                k = trimmed.find("layout", idx)
                if k < 0:
                    break
                p = k + 6
                while p < len(trimmed) and trimmed[p] in (" ", "\t"):
                    p += 1
                if p < len(trimmed) and trimmed[p] == "(":
                    close = trimmed.find(")", p + 1)
                    if close >= 0 and "binding" in trimmed[p + 1 : close]:
                        return True
                idx = k + 6
    return False


def _validate_dxil_payload(payload: memoryview, stage: int) -> str | None:
    """Validate DXBC container & DXIL stage program matching shader_artifact.cpp."""
    size = len(payload)
    if size < 32:
        return "truncated DXIL payload (< 32 bytes)"
    magic = struct.unpack_from("<I", payload, 0)[0]
    if magic != DXBC_MAGIC:
        return f"invalid DXBC magic 0x{magic:08x}"
    if not any(payload[4:20]):
        return "unsigned/zero DXBC digest"
    dxbc_version, declared_size, part_count = struct.unpack_from("<III", payload, 20)
    max_parts = (size - 32) // 12
    if dxbc_version != 1 or declared_size != size or part_count == 0 or part_count > max_parts:
        return "malformed DXBC container header fields"

    expected_kind = 1 if stage == STAGE_VERTEX else (0 if stage == STAGE_FRAGMENT else 5)
    cursor = 32 + 4 * part_count
    found = False
    for i in range(part_count):
        offset = struct.unpack_from("<I", payload, 32 + 4 * i)[0]
        if offset != cursor or cursor + 8 > size:
            return "invalid DXBC part offset"
        fourcc, length = struct.unpack_from("<II", payload, offset)
        cursor += 8 + length
        if cursor > size:
            return "DXBC part length exceeds payload bounds"
        if fourcc != DXIL_FOURCC:
            continue
        if found or length < 28:
            return "duplicate or truncated DXIL part"
        program_off = offset + 8
        profile, words, dxil_magic, dxil_ver, bitcode_off, bitcode_size = struct.unpack_from(
            "<6I", payload, program_off
        )
        bitcode_end = 8 + bitcode_off + bitcode_size
        if (
            (profile >> 16) != expected_kind
            or (profile & 0xFFF0) != 0x60
            or words * 4 != length
            or dxil_magic != DXIL_FOURCC
            or (dxil_ver >> 8) != 1
            or bitcode_off < 16
            or bitcode_size < 4
            or bitcode_end > length
            or (length - bitcode_end) > 3
            or struct.unpack_from("<I", payload, program_off + 8 + bitcode_off)[0] != LLVM_BITCODE_MAGIC
        ):
            return "malformed DXIL stage program header or LLVM bitcode magic"
        found = True
    if not found or cursor != size:
        return "missing DXIL part or trailing bytes in DXBC container"
    return None


def _validate_v1_payload(
    target_backend: int,
    payload_format: int,
    stage: int,
    payload: memoryview,
) -> str | None:
    """Validate SPIR-V 1.3, DXIL/DXBC, or GLSL ES 3.00 payload matching ValidatePayloadForTarget()."""
    size = len(payload)
    if size == 0:
        return "empty shader payload"

    if payload_format == PAYLOAD_FMT_SPIRV13:
        if size < 20 or (size % 4) != 0:
            return "truncated or unaligned SPIR-V payload"
        magic, spv_ver, _gen, bound, schema = struct.unpack_from("<5I", payload, 0)
        if magic != SPIRV_MAGIC:
            return f"invalid SPIR-V magic 0x{magic:08x}"
        if spv_ver < MIN_SPIRV_VERSION or spv_ver > MAX_SPIRV_VERSION or (spv_ver & 0xFF) != 0:
            return f"unsupported SPIR-V version 0x{spv_ver:08x}"
        if bound == 0 or schema != 0:
            return "malformed SPIR-V header fields"
        return None

    if payload_format == PAYLOAD_FMT_DXIL:
        return _validate_dxil_payload(payload, stage)

    if payload_format == PAYLOAD_FMT_GLSL_ES300:
        if stage == STAGE_COMPUTE:
            return "WebGL2 GLSL ES 3.00 does not support compute shaders"
        if size >= 4 and struct.unpack_from("<I", payload, 0)[0] == SPIRV_MAGIC:
            return "SPIR-V binary payload labeled as GLSL ES 3.00"
        raw_bytes = bytes(payload)
        if b"\x00" in raw_bytes:
            return "embedded NUL byte in GLSL ES 3.00 source"
        try:
            text = raw_bytes.decode("utf-8")
        except UnicodeDecodeError:
            return "invalid UTF-8 in GLSL ES 3.00 source"
        if not text.startswith("#version 300 es"):
            return "GLSL ES 3.00 source missing '#version 300 es' header"
        if _has_forbidden_glsl_es300_directive(text):
            return "GLSL ES 3.00 source contains forbidden layout(binding) or #extension"
        return None

    return f"unsupported payload format {payload_format} for backend {target_backend}"


def _is_zero_metal_padding(raw: memoryview, start: int, end: int, total_size: int) -> bool:
    expected_end = (start + 7) & ~7
    if end != expected_end or end > total_size or start > end:
        return False
    return not any(raw[start:end])


def _inspect_mtlb_functions(data: memoryview, min_ios: int, msl: int) -> dict[str, int] | None:
    """Validate iPhoneOS MTLB envelope and return {func_name: func_type} or None on error."""
    size = len(data)
    if (
        min_ios < MIN_METAL_IOS_VERSION
        or (msl >> 16) == 0
        or (msl & 0xFF) != 0
        or ((msl >> 8) & 0xFF) > 99
        or size < 92
        or bytes(data[0:4]) != b"MTLB"
        or struct.unpack_from("<H", data, 4)[0] != 1
        or data[10] != 0
        or data[11] != 0x82
    ):
        return None

    ios_major, ios_minor, ios_patch = struct.unpack_from("<HBB", data, 12)
    if (ios_major << 16 | ios_minor << 8 | ios_patch) != min_ios:
        return None

    declared_size, start, length = struct.unpack_from("<QQQ", data, 16)
    modules, module_bytes = struct.unpack_from("<QQ", data, 72)
    if (
        declared_size != size
        or start < 88
        or start > size - 4
        or length > size - start - 4
        or modules < start + 4 + length
        or modules > size
        or module_bytes == 0
        or module_bytes > size - modules
    ):
        return None

    count = struct.unpack_from("<I", data, start)[0]
    if count == 0 or count > length // 8:
        return None
    cursor = start + 4
    end = cursor + length
    functions: dict[str, int] = {}
    msl_major_expected = msl >> 16
    msl_minor_expected = (msl >> 8) & 0xFF

    for _ in range(count):
        if cursor + 4 > end:
            return None
        record_bytes = struct.unpack_from("<I", data, cursor)[0]
        stop = cursor + record_bytes
        if record_bytes < 8 or stop > end or bytes(data[stop - 4 : stop]) != b"ENDT":
            return None
        cursor += 4
        tag_limit = stop - 4
        found_vers = False
        func_name: str | None = None
        func_type: int | None = None
        while cursor < tag_limit:
            if cursor + 6 > tag_limit:
                return None
            tag = bytes(data[cursor : cursor + 4])
            n = struct.unpack_from("<H", data, cursor + 4)[0]
            val_off = cursor + 6
            cursor = val_off + n
            if cursor > tag_limit:
                return None
            if tag == b"VERS":
                if found_vers or n != 8:
                    return None
                air_major, _air_minor, msl_major, msl_minor = struct.unpack_from("<4H", data, val_off)
                if air_major == 0 or msl_major != msl_major_expected or msl_minor != msl_minor_expected:
                    return None
                found_vers = True
            elif tag == b"NAME":
                if func_name is not None or n < 2 or data[val_off + n - 1] != 0:
                    return None
                raw_name = bytes(data[val_off : val_off + n - 1])
                if b"\x00" in raw_name:
                    return None
                try:
                    decoded = raw_name.decode("utf-8")
                except UnicodeDecodeError:
                    return None
                if decoded in functions:
                    return None
                func_name = decoded
            elif tag == b"TYPE":
                if func_type is not None or n != 1 or data[val_off] > 2:
                    return None
                func_type = int(data[val_off])
        if not found_vers or func_name is None or func_type is None:
            return None
        functions[func_name] = func_type
        cursor = stop

    if count == 0 or cursor != end:
        return None
    return functions


def _validate_metal_binding_rows(
    raw: memoryview,
    start_offset: int,
    count: int,
    stage: int,
) -> tuple[bool, int, int]:
    """Validate Metal binding rows matching ValidateMetalBindingRows() in shader_inspector.cpp."""
    if stage not in VALID_STAGES or count > MAX_METAL_BINDINGS_PER_STAGE:
        return False, 0, 0
    next_slot = [0, 2 if stage == STAGE_VERTEX else 0, 0, 0]
    previous = -1
    buffer_count = 0
    tex_sampler_count = 0
    for i in range(count):
        group, binding, element, kind, index = struct.unpack_from(
            "<5I", raw, start_offset + i * NVSH_V2_REMAP_SIZE
        )
        if (
            group >= DEFAULT_MAX_BIND_GROUPS
            or binding >= DEFAULT_MAX_BINDINGS_PER_BIND_GROUP
            or element != 0
            or kind < 1
            or kind > 3
            or index != next_slot[kind]
            or (kind == 1 and index >= 31)
            or (kind == 2 and index >= DEFAULT_MAX_SAMPLED_TEXTURES_PER_STAGE)
            or (kind == 3 and index >= 16)
        ):
            return False, 0, 0
        key = group * DEFAULT_MAX_BINDINGS_PER_BIND_GROUP + binding
        if i != 0 and key <= previous:
            return False, 0, 0
        if kind == 1:
            buffer_count += 1
        else:
            tex_sampler_count += 1
        next_slot[kind] += 1
        previous = key
    return True, buffer_count, tex_sampler_count


def _inspect_nvsh_v1(
    raw: memoryview,
    bundle_backend: int,
    stored_bundle_sha: bytes,
    file_sha256: str,
    *,
    verify_checksums: bool,
    validate_payloads: bool,
    allow_legacy_auto_backend: bool,
    file_path: str | None,
) -> dict[str, Any]:
    total_bytes = len(raw)

    def fail(status: str, cpp_status: str, error: str, failed_index: int = 0) -> dict[str, Any]:
        return _make_failed_report(
            integrity_status=status,
            cpp_status=cpp_status,
            error=error,
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=NVSH_V1_VERSION,
            bundle_backend=bundle_backend,
            failed_index=failed_index,
            file_path=file_path,
        )

    if raw[13] != 0 or raw[14] != 0 or raw[15] != 0:
        return fail("corrupt_table", "InvalidBackend", "non-zero reserved bytes in NVSH v1 header [13..15]")

    valid_header_backend = (bundle_backend in NVSH_V1_BACKENDS) or (
        allow_legacy_auto_backend and bundle_backend == BACKEND_AUTO
    )
    if not valid_header_backend:
        return fail("corrupt_table", "InvalidBackend", f"unsupported NVSH v1 bundle backend {_backend_name(bundle_backend)}")

    (
        variant_count,
        entry_table_offset,
        uniform_remap_count,
        uniform_remap_offset,
        sampler_remap_count,
        sampler_remap_offset,
        string_table_offset,
        string_table_size,
        payload_region_offset,
    ) = struct.unpack_from("<9I", raw, 20)

    if (
        variant_count > NVSH_MAX_BUNDLE_VARIANTS
        or uniform_remap_count > NVSH_MAX_BUNDLE_REMAPS
        or sampler_remap_count > NVSH_MAX_BUNDLE_REMAPS
    ):
        return fail(
            "bounds_overflow",
            "ExceedsLimits",
            f"NVSH v1 table counts exceed limits (variants={variant_count}, uniforms={uniform_remap_count}, samplers={sampler_remap_count})",
        )

    if bundle_backend == BACKEND_D3D12 and (
        variant_count == 0 or uniform_remap_count != 0 or sampler_remap_count != 0
    ):
        return fail(
            "corrupt_table",
            "InvalidRemapTable",
            "D3D12 NVSH v1 bundle must have >=1 variant and zero ESSL remap tables",
        )
    if bundle_backend == BACKEND_VULKAN and (uniform_remap_count != 0 or sampler_remap_count != 0):
        return fail(
            "corrupt_table",
            "InvalidRemapTable",
            "Vulkan NVSH v1 bundle must have zero ESSL remap tables",
        )

    entry_table_bytes = variant_count * NVSH_V1_ENTRY_SIZE
    uniform_table_bytes = uniform_remap_count * NVSH_V1_UNIFORM_REMAP_SIZE
    sampler_table_bytes = sampler_remap_count * NVSH_V1_SAMPLER_REMAP_SIZE

    if (
        entry_table_offset < NVSH_HEADER_SIZE
        or not _check_range(total_bytes, entry_table_offset, entry_table_bytes)
        or (uniform_table_bytes > 0 and uniform_remap_offset < NVSH_HEADER_SIZE)
        or not _check_range(total_bytes, uniform_remap_offset, uniform_table_bytes)
        or (sampler_table_bytes > 0 and sampler_remap_offset < NVSH_HEADER_SIZE)
        or not _check_range(total_bytes, sampler_remap_offset, sampler_table_bytes)
        or (string_table_size > 0 and string_table_offset < NVSH_HEADER_SIZE)
        or not _check_range(total_bytes, string_table_offset, string_table_size)
        or payload_region_offset < NVSH_HEADER_SIZE
        or payload_region_offset > total_bytes
    ):
        return fail(
            "bounds_overflow",
            "TableOutOfBounds",
            "NVSH v1 section table offset/size exceeds bundle bounds or overlaps header",
        )

    sections = [
        (0, NVSH_HEADER_SIZE, "header"),
        (entry_table_offset, entry_table_offset + entry_table_bytes, "entryTable"),
        (uniform_remap_offset, uniform_remap_offset + uniform_table_bytes, "uniformRemapTable"),
        (sampler_remap_offset, sampler_remap_offset + sampler_table_bytes, "samplerRemapTable"),
        (string_table_offset, string_table_offset + string_table_size, "stringTable"),
        (payload_region_offset, total_bytes, "payloadRegion"),
    ]
    non_empty_sections = sorted((s for s in sections if s[1] > s[0]), key=lambda x: (x[0], x[1]))
    for idx in range(1, len(non_empty_sections)):
        prev_start, prev_end, prev_name = non_empty_sections[idx - 1]
        cur_start, _cur_end, cur_name = non_empty_sections[idx]
        if cur_start < prev_end:
            return fail(
                "corrupt_table",
                "TableOutOfBounds",
                f"NVSH v1 section '{cur_name}' ({cur_start}) overlaps '{prev_name}' ({prev_start}..{prev_end})",
            )

    # Validate uniform & sampler remap string references upfront.
    uniform_remaps: list[tuple[int, int, int, bytes]] = []
    for i in range(uniform_remap_count):
        u_off = uniform_remap_offset + i * NVSH_V1_UNIFORM_REMAP_SIZE
        group, binding, block_idx, name_off, name_len = struct.unpack_from("<5I", raw, u_off)
        block_name, err_status, err_msg = _read_checked_string_ref(
            raw, string_table_offset, string_table_size, name_off, name_len
        )
        if block_name is None:
            return fail(err_status or "corrupt_table", "InvalidStringRef", f"uniformRemap[{i}]: {err_msg}", i + 1)
        uniform_remaps.append((group, binding, block_idx, block_name))

    sampler_remaps: list[tuple[int, int, int, int, int, bytes]] = []
    for i in range(sampler_remap_count):
        s_off = sampler_remap_offset + i * NVSH_V1_SAMPLER_REMAP_SIZE
        img_g, img_b, smp_g, smp_b, unit, name_off, name_len = struct.unpack_from("<7I", raw, s_off)
        uniform_name, err_status, err_msg = _read_checked_string_ref(
            raw, string_table_offset, string_table_size, name_off, name_len
        )
        if uniform_name is None:
            return fail(err_status or "corrupt_table", "InvalidStringRef", f"samplerRemap[{i}]: {err_msg}", i + 1)
        sampler_remaps.append((img_g, img_b, smp_g, smp_b, unit, uniform_name))

    stage_mask_bits = 0
    payload_format_set: set[int] = set()
    uniform_block_total = 0
    sampler_binding_total = 0
    total_binding_count = 0
    vertex_attr_total = 0
    compiled_count = 0
    uncompiled_count = 0
    total_payload_bytes = 0
    seen_variant_keys: set[tuple[bytes, int]] = set()
    entry_point_details: list[dict[str, str]] = []
    seen_entry_detail_keys: set[tuple[str, str, str]] = set()
    entry_point_names: list[str] = []
    seen_entry_names: set[str] = set()
    payload_sha_cache: dict[tuple[int, int], bytes] = {}
    allowed_entry_flags = ENTRY_FLAG_COMPILED | ENTRY_FLAG_FIXUP_CLIPSPACE | ENTRY_FLAG_FLIP_VERT_Y

    for i in range(variant_count):
        pos = i + 1
        e_off = entry_table_offset + i * NVSH_V1_ENTRY_SIZE
        (
            sid_off,
            sid_len,
            vk_off,
            vk_len,
            ep_off,
            ep_len,
            stage,
            target_backend,
            payload_format,
            surface_kind,
            pad0,
            flags,
            sampler_slot_count,
            uniform_block_count,
            vertex_attr_count,
            pad1,
            payload_offset,
            payload_size,
            uniform_start,
            uniform_len,
            sampler_start,
            sampler_len,
            pad2,
            variant_hash64,
        ) = struct.unpack_from("<7I4BI4H7IQ", raw, e_off)

        shader_id, s_err, s_msg = _read_checked_string_ref(raw, string_table_offset, string_table_size, sid_off, sid_len)
        if shader_id is None:
            return fail(s_err or "corrupt_table", "InvalidStringRef", f"entry[{i}].shaderId: {s_msg}", pos)
        variant_key, v_err, v_msg = _read_checked_string_ref(raw, string_table_offset, string_table_size, vk_off, vk_len)
        if variant_key is None:
            return fail(v_err or "corrupt_table", "InvalidStringRef", f"entry[{i}].variantKey: {v_msg}", pos)
        entry_point_bytes, e_err, e_msg = _read_checked_string_ref(raw, string_table_offset, string_table_size, ep_off, ep_len)
        if entry_point_bytes is None:
            return fail(e_err or "corrupt_table", "InvalidStringRef", f"entry[{i}].entryPoint: {e_msg}", pos)
        if len(entry_point_bytes) > MAX_ENTRY_POINT_BYTES:
            return fail(
                "corrupt_table",
                "InvalidStringRef",
                f"entry[{i}].entryPoint exceeds {MAX_ENTRY_POINT_BYTES} bytes",
                pos,
            )

        if stage not in VALID_STAGES or surface_kind not in VALID_SURFACE_KINDS or pad0 != 0 or pad1 != 0 or pad2 != 0 or (flags & ~allowed_entry_flags) != 0:
            return fail("corrupt_table", "InvalidEntry", f"entry[{i}] has invalid stage/surfaceKind/flags/padding", pos)

        if target_backend not in NVSH_V1_BACKENDS or (
            bundle_backend != BACKEND_AUTO and target_backend != bundle_backend
        ):
            return fail(
                "corrupt_table",
                "InvalidBackend",
                f"entry[{i}] backend {_backend_name(target_backend)} incompatible with bundle backend {_backend_name(bundle_backend)}",
                pos,
            )

        if payload_format != EXPECTED_V1_PAYLOAD_FORMAT.get(target_backend, PAYLOAD_FMT_UNKNOWN):
            return fail(
                "corrupt_table",
                "InvalidEntry",
                f"entry[{i}] payload format {payload_format} mismatches target backend {_backend_name(target_backend)}",
                pos,
            )

        compiled = bool(flags & ENTRY_FLAG_COMPILED)
        fixup_clipspace = bool(flags & ENTRY_FLAG_FIXUP_CLIPSPACE)
        flip_vert_y = bool(flags & ENTRY_FLAG_FLIP_VERT_Y)

        if stage != STAGE_VERTEX and (surface_kind != SURFACE_DIRECT or fixup_clipspace or flip_vert_y):
            return fail("corrupt_table", "InvalidEntry", f"entry[{i}] non-vertex stage has invalid orientation/flags", pos)

        if target_backend != BACKEND_WEBGL2 and (fixup_clipspace or flip_vert_y):
            return fail("corrupt_table", "InvalidEntry", f"entry[{i}] non-WebGL2 stage has invalid GL orientation flags", pos)

        if payload_offset < payload_region_offset or not _check_range(total_bytes, payload_offset, payload_size):
            return fail(
                "bounds_overflow",
                "InvalidPayloadRange",
                f"entry[{i}] payload range [{payload_offset}, +{payload_size}) out of bundle bounds",
                pos,
            )

        if payload_format in (PAYLOAD_FMT_SPIRV13, PAYLOAD_FMT_DXIL) and (payload_offset % 4) != 0:
            return fail(
                "corrupt_table",
                "InvalidPayloadRange",
                f"entry[{i}] binary payload offset {payload_offset} is not 4-byte aligned",
                pos,
            )

        if target_backend != BACKEND_WEBGL2 and (uniform_len != 0 or sampler_len != 0):
            return fail(
                "corrupt_table",
                "InvalidRemapTable",
                f"entry[{i}] non-WebGL2 variant declares ESSL remap entries",
                pos,
            )

        if not _check_range(uniform_remap_count, uniform_start, uniform_len) or not _check_range(
            sampler_remap_count, sampler_start, sampler_len
        ):
            return fail(
                "bounds_overflow",
                "InvalidRemapTable",
                f"entry[{i}] remap slice exceeds remap table bounds",
                pos,
            )

        if target_backend == BACKEND_WEBGL2:
            if uniform_len != uniform_block_count or sampler_len != sampler_slot_count:
                return fail(
                    "corrupt_table",
                    "InvalidRemapTable",
                    f"entry[{i}] WebGL2 remap counts disagree with uniformBlockCount/samplerSlotCount",
                    pos,
                )
            seen_u_gb: set[tuple[int, int]] = set()
            seen_u_idx: set[int] = set()
            seen_u_names: set[bytes] = set()
            for ui in range(uniform_start, uniform_start + uniform_len):
                grp, bnd, bidx, bname = uniform_remaps[ui]
                if grp >= DEFAULT_MAX_BIND_GROUPS or bnd >= DEFAULT_MAX_BINDINGS_PER_BIND_GROUP:
                    return fail("corrupt_table", "InvalidRemapTable", f"entry[{i}] uniform remap binding out of range", pos)
                if (grp, bnd) in seen_u_gb or bidx in seen_u_idx or bname in seen_u_names:
                    return fail("corrupt_table", "InvalidRemapTable", f"entry[{i}] duplicate uniform block remap", pos)
                seen_u_gb.add((grp, bnd))
                seen_u_idx.add(bidx)
                seen_u_names.add(bname)

            seen_s_units: set[int] = set()
            seen_s_pairs: set[tuple[int, int, int, int]] = set()
            seen_s_names: set[bytes] = set()
            for si in range(sampler_start, sampler_start + sampler_len):
                ig, ib, sg, sb, unit, uname = sampler_remaps[si]
                if (
                    ig >= DEFAULT_MAX_BIND_GROUPS
                    or ib >= DEFAULT_MAX_BINDINGS_PER_BIND_GROUP
                    or sg >= DEFAULT_MAX_BIND_GROUPS
                    or sb >= DEFAULT_MAX_BINDINGS_PER_BIND_GROUP
                ):
                    return fail("corrupt_table", "InvalidRemapTable", f"entry[{i}] sampler remap binding out of range", pos)
                if unit in seen_s_units or (ig, ib, sg, sb) in seen_s_pairs or uname in seen_s_names or uname in seen_u_names:
                    return fail("corrupt_table", "InvalidRemapTable", f"entry[{i}] duplicate or colliding sampler remap", pos)
                seen_s_units.add(unit)
                seen_s_pairs.add((ig, ib, sg, sb))
                seen_s_names.add(uname)

        vk_identity = (variant_key, target_backend)
        if vk_identity in seen_variant_keys:
            return fail("corrupt_table", "InvalidEntry", f"entry[{i}] duplicate (variantKey, targetBackend)", pos)
        seen_variant_keys.add(vk_identity)

        payload_sha = bytes(raw[e_off + 80 : e_off + 112])
        layout_sha = bytes(raw[e_off + 144 : e_off + 176])
        payload_view = raw[payload_offset : payload_offset + payload_size]

        if compiled:
            if verify_checksums:
                cache_key = (payload_offset, payload_size)
                actual_payload_sha = payload_sha_cache.get(cache_key)
                if actual_payload_sha is None:
                    actual_payload_sha = hashlib.sha256(payload_view).digest()
                    payload_sha_cache[cache_key] = actual_payload_sha
                if payload_sha == _ZERO_SHA256 or actual_payload_sha != payload_sha:
                    return fail("corrupt_table", "ChecksumMismatch", f"entry[{i}] payload SHA-256 mismatch", pos)
            expected_hash = _compute_canonical_variant_hash64(
                shader_id,
                variant_key,
                entry_point_bytes,
                stage,
                target_backend,
                payload_format,
                surface_kind,
                layout_sha,
                payload_sha,
            )
            if variant_hash64 != expected_hash:
                return fail("corrupt_table", "ChecksumMismatch", f"entry[{i}] canonical variantHash64 mismatch", pos)
            if validate_payloads:
                payload_err = _validate_v1_payload(target_backend, payload_format, stage, payload_view)
                if payload_err is not None:
                    return fail("corrupt_table", "InvalidPayloadRange", f"entry[{i}] {payload_err}", pos)
            compiled_count += 1
        else:
            uncompiled_count += 1

        stage_mask_bits |= stage
        payload_format_set.add(payload_format)
        uniform_block_total += uniform_block_count
        sampler_binding_total += sampler_slot_count
        total_binding_count += uniform_block_count + sampler_slot_count
        vertex_attr_total += vertex_attr_count
        total_payload_bytes = min(0xFFFFFFFF, total_payload_bytes + payload_size)

        ep_str = entry_point_bytes.decode("utf-8")
        stage_str = STAGE_SHORT_NAMES[stage]
        fmt_str = PAYLOAD_FORMAT_NAMES[payload_format]
        detail_key = (ep_str, stage_str, fmt_str)
        if detail_key not in seen_entry_detail_keys:
            seen_entry_detail_keys.add(detail_key)
            entry_point_details.append({"name": ep_str, "stage": stage_str, "payloadFormat": fmt_str})
        if ep_str not in seen_entry_names:
            seen_entry_names.add(ep_str)
            entry_point_names.append(ep_str)

    report: dict[str, Any] = {
        "ok": True,
        "integrityStatus": "ok",
        "cppIntegrityStatus": "Valid",
        "failedIndex": 0,
        "error": None,
        "formatVersion": NVSH_V1_VERSION,
        "bundleBackend": _backend_name(bundle_backend),
        "totalBytes": total_bytes,
        "totalPayloadBytes": total_payload_bytes,
        "fileSha256": file_sha256,
        "bundleSha256": stored_bundle_sha.hex(),
        "variantCount": variant_count,
        "compiledVariantCount": compiled_count,
        "uncompiledVariantCount": uncompiled_count,
        "stageMask": [STAGE_SHORT_NAMES[s] for s in STAGE_CANONICAL_ORDER if stage_mask_bits & s],
        "stageMaskBits": stage_mask_bits,
        "payloadFormats": [PAYLOAD_FORMAT_NAMES[f] for f in PAYLOAD_FORMAT_CANONICAL_ORDER if f in payload_format_set],
        "entryPoints": entry_point_names,
        "entryPointDetails": entry_point_details,
        "uniformBlockCount": uniform_block_total,
        "uniformRemapCount": uniform_remap_count,
        "samplerBindingCount": sampler_binding_total,
        "samplerRemapCount": sampler_remap_count,
        "metalBindingCount": 0,
        "totalBindingCount": total_binding_count,
        "vertexAttributeCount": vertex_attr_total,
        "metalLibraryCount": 0,
        "metalMinIosVersion": None,
        "metalMslVersion": None,
    }
    if file_path is not None:
        report["file"] = file_path
    return report


def _inspect_nvsh_v2(
    raw: memoryview,
    bundle_backend: int,
    stored_bundle_sha: bytes,
    file_sha256: str,
    *,
    verify_checksums: bool,
    validate_payloads: bool,
    file_path: str | None,
) -> dict[str, Any]:
    total_bytes = len(raw)

    def fail(status: str, cpp_status: str, error: str, failed_index: int = 0) -> dict[str, Any]:
        return _make_failed_report(
            integrity_status=status,
            cpp_status=cpp_status,
            error=error,
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=NVSH_V2_VERSION,
            bundle_backend=bundle_backend,
            failed_index=failed_index,
            file_path=file_path,
        )

    if bundle_backend != BACKEND_METAL or raw[13] != 1 or raw[14] != 1 or raw[15] != 0:
        return fail(
            "corrupt_table",
            "InvalidBackend",
            "NVSH v2 requires Metal backend (5) with iPhoneOS arm64 header markers (1, 1, 0)",
        )

    (
        stages,
        stage_offset,
        libraries,
        declared_lib_offset,
        mappings,
        declared_map_offset,
        declared_names_offset,
        names_size,
        payload_offset,
    ) = struct.unpack_from("<9I", raw, 20)

    if stages == 0 or libraries == 0 or libraries > stages:
        return fail(
            "corrupt_table",
            "InvalidEntry",
            f"invalid NVSH v2 table counts (stages={stages}, libraries={libraries})",
        )
    if stages > NVSH_MAX_BUNDLE_VARIANTS or mappings > NVSH_MAX_BUNDLE_REMAPS:
        return fail(
            "bounds_overflow",
            "ExceedsLimits",
            f"NVSH v2 table counts exceed limits (stages={stages}, mappings={mappings})",
        )

    library_offset = NVSH_HEADER_SIZE + NVSH_V2_STAGE_SIZE * stages
    mapping_offset = library_offset + NVSH_V2_LIBRARY_SIZE * libraries
    names_offset = mapping_offset + NVSH_V2_REMAP_SIZE * mappings
    names_end = names_offset + names_size

    if names_end > total_bytes or payload_offset > total_bytes:
        return fail("bounds_overflow", "TableOutOfBounds", "NVSH v2 table layout exceeds bundle bounds")
    if (
        stage_offset != NVSH_HEADER_SIZE
        or declared_lib_offset != library_offset
        or declared_map_offset != mapping_offset
        or declared_names_offset != names_offset
        or not _is_zero_metal_padding(raw, names_end, payload_offset, total_bytes)
    ):
        return fail("corrupt_table", "TableOutOfBounds", "NVSH v2 section offsets or name-table padding invalid")

    cursor = payload_offset
    prev_lib_digest = _ZERO_SHA256
    metal_min_ios = 0
    metal_msl = 0
    total_payload_bytes = 0
    lib_records: list[tuple[int, int, int, dict[str, int] | None]] = []

    for i in range(libraries):
        pos = i + 1
        lib_off = library_offset + i * NVSH_V2_LIBRARY_SIZE
        lib_digest = bytes(raw[lib_off : lib_off + NVSH_SHA256_SIZE])
        offset, length, min_ios, msl = struct.unpack_from("<4I", raw, lib_off + 32)
        if offset > total_bytes or length > total_bytes - offset:
            return fail(
                "bounds_overflow",
                "InvalidMetalLibrary",
                f"libraries[{i}] payload range [{offset}, +{length}) out of bundle bounds",
                pos,
            )
        if (
            length == 0
            or lib_digest == _ZERO_SHA256
            or not _is_zero_metal_padding(raw, cursor, offset, total_bytes)
            or (i != 0 and lib_digest <= prev_lib_digest)
            or min_ios < MIN_METAL_IOS_VERSION
            or (msl >> 16) == 0
            or (msl & 0xFF) != 0
            or ((msl >> 8) & 0xFF) > 99
        ):
            return fail(
                "corrupt_table",
                "InvalidMetalLibrary",
                f"libraries[{i}] invalid range/order/padding or iOS/MSL version",
                pos,
            )
        prev_lib_digest = lib_digest
        lib_view = raw[offset : offset + length]
        if verify_checksums and hashlib.sha256(lib_view).digest() != lib_digest:
            return fail("corrupt_table", "ChecksumMismatch", f"libraries[{i}] SHA-256 mismatch", pos)

        mtlb_funcs: dict[str, int] | None = None
        if validate_payloads:
            mtlb_funcs = _inspect_mtlb_functions(lib_view, min_ios, msl)
            if mtlb_funcs is None:
                return fail("corrupt_table", "InvalidMetalLibrary", f"libraries[{i}] invalid MTLB device library", pos)

        if i == 0:
            metal_min_ios = min_ios
            metal_msl = msl
        total_payload_bytes += length
        cursor = offset + length
        lib_records.append((offset, length, msl, mtlb_funcs))

    if cursor != total_bytes:
        return fail(
            "bounds_overflow",
            "SizeMismatch",
            f"trailing bytes after NVSH v2 Metal libraries (cursor={cursor}, totalBytes={total_bytes})",
        )

    used_libs: set[int] = set()
    next_name = names_offset
    next_map = 0
    prev_stage_key = _ZERO_SHA256
    alias_signatures: dict[tuple[int, str], tuple[int, bytes, bytes, bytes]] = {}

    stage_mask_bits = 0
    uniform_block_total = 0
    sampler_binding_total = 0
    total_binding_count = 0
    entry_point_details: list[dict[str, str]] = []
    seen_entry_detail_keys: set[tuple[str, str, str]] = set()
    entry_point_names: list[str] = []
    seen_entry_names: set[str] = set()

    for i in range(stages):
        pos = i + 1
        row_off = NVSH_HEADER_SIZE + i * NVSH_V2_STAGE_SIZE
        key = bytes(raw[row_off : row_off + 32])
        layout_sha = bytes(raw[row_off + 32 : row_off + 64])
        reflection_sha = bytes(raw[row_off + 64 : row_off + 96])
        (
            stage,
            surface_kind,
            reserved,
            library_index,
            name_offset,
            name_size,
            map_offset,
            map_count,
            tail,
        ) = struct.unpack_from("<BBH5IQ", raw, row_off + 96)

        if library_index >= libraries or reserved != 0 or tail != 0:
            return fail("corrupt_table", "InvalidEntry", f"stages[{i}] invalid libraryIndex or non-zero reserved field", pos)
        if name_offset > names_end or name_size > names_end - name_offset:
            return fail("bounds_overflow", "InvalidStringRef", f"stages[{i}] entryPoint exceeds name table bounds", pos)
        if name_offset != next_name or name_size == 0 or name_size > MAX_ENTRY_POINT_BYTES:
            return fail("corrupt_table", "InvalidStringRef", f"stages[{i}] invalid entryPoint offset/length", pos)
        if map_offset > mappings or map_count > mappings - map_offset:
            return fail("bounds_overflow", "InvalidRemapTable", f"stages[{i}] metalBindings exceed mapping table bounds", pos)
        if map_offset != next_map:
            return fail("corrupt_table", "InvalidRemapTable", f"stages[{i}] non-contiguous metalBindings offset", pos)

        if (
            key == _ZERO_SHA256
            or layout_sha == _ZERO_SHA256
            or reflection_sha == _ZERO_SHA256
            or (i != 0 and key <= prev_stage_key)
        ):
            return fail("corrupt_table", "InvalidEntry", f"stages[{i}] zero digest or out-of-order variantKey", pos)
        prev_stage_key = key

        if (
            stage not in VALID_STAGES
            or surface_kind not in VALID_SURFACE_KINDS
            or (stage != STAGE_VERTEX and surface_kind != SURFACE_DIRECT)
        ):
            return fail("corrupt_table", "InvalidEntry", f"stages[{i}] invalid stage or orientation", pos)

        raw_ep = bytes(raw[next_name : next_name + name_size])
        if b"\x00" in raw_ep:
            return fail("corrupt_table", "InvalidStringRef", f"stages[{i}] embedded NUL in entryPoint", pos)
        try:
            ep_str = raw_ep.decode("utf-8")
        except UnicodeDecodeError:
            return fail("corrupt_table", "InvalidStringRef", f"stages[{i}] invalid UTF-8 in entryPoint", pos)

        _lib_off, _lib_len, lib_msl, mtlb_funcs = lib_records[library_index]
        if stage == STAGE_COMPUTE and lib_msl < MIN_METAL_MSL_VERSION:
            return fail("corrupt_table", "InvalidMetalLibrary", f"stages[{i}] compute stage requires MSL >= 2.4", pos)

        if validate_payloads and mtlb_funcs is not None:
            actual_type = mtlb_funcs.get(ep_str)
            if actual_type is None or actual_type != _MTLB_STAGE_TO_TYPE[stage]:
                return fail(
                    "corrupt_table",
                    "InvalidMetalLibrary",
                    f"stages[{i}] entryPoint '{ep_str}' missing or stage type mismatch in MTLB",
                    pos,
                )

        map_byte_off = mapping_offset + next_map * NVSH_V2_REMAP_SIZE
        valid_bindings, stage_buf_cnt, stage_tex_smp_cnt = _validate_metal_binding_rows(
            raw, map_byte_off, map_count, stage
        )
        if not valid_bindings:
            return fail("corrupt_table", "InvalidRemapTable", f"stages[{i}] invalid Metal binding remap table", pos)

        raw_map_slice = bytes(raw[map_byte_off : map_byte_off + map_count * NVSH_V2_REMAP_SIZE])
        sig = (stage, layout_sha, reflection_sha, raw_map_slice)
        alias_key = (library_index, ep_str)
        existing_sig = alias_signatures.get(alias_key)
        if existing_sig is not None and existing_sig != sig:
            return fail(
                "corrupt_table",
                "InvalidEntry",
                f"stages[{i}] conflicting metadata for shared (library={library_index}, entryPoint='{ep_str}')",
                pos,
            )
        alias_signatures[alias_key] = sig

        used_libs.add(library_index)
        stage_mask_bits |= stage
        uniform_block_total += stage_buf_cnt
        sampler_binding_total += stage_tex_smp_cnt
        total_binding_count += map_count

        stage_str = STAGE_SHORT_NAMES[stage]
        fmt_str = PAYLOAD_FORMAT_NAMES[PAYLOAD_FMT_METAL_LIBRARY]
        detail_key = (ep_str, stage_str, fmt_str)
        if detail_key not in seen_entry_detail_keys:
            seen_entry_detail_keys.add(detail_key)
            entry_point_details.append({"name": ep_str, "stage": stage_str, "payloadFormat": fmt_str})
        if ep_str not in seen_entry_names:
            seen_entry_names.add(ep_str)
            entry_point_names.append(ep_str)

        next_name += name_size
        next_map += map_count

    if next_name != names_end or next_map != mappings:
        return fail("bounds_overflow", "TableOutOfBounds", "unreferenced trailing entries in NVSH v2 name or binding table")

    for li in range(libraries):
        if li not in used_libs:
            return fail("corrupt_table", "InvalidMetalLibrary", f"libraries[{li}] is unreferenced by any stage", li + 1)

    report: dict[str, Any] = {
        "ok": True,
        "integrityStatus": "ok",
        "cppIntegrityStatus": "Valid",
        "failedIndex": 0,
        "error": None,
        "formatVersion": NVSH_V2_VERSION,
        "bundleBackend": _backend_name(bundle_backend),
        "totalBytes": total_bytes,
        "totalPayloadBytes": total_payload_bytes,
        "fileSha256": file_sha256,
        "bundleSha256": stored_bundle_sha.hex(),
        "variantCount": stages,
        "compiledVariantCount": stages,
        "uncompiledVariantCount": 0,
        "stageMask": [STAGE_SHORT_NAMES[s] for s in STAGE_CANONICAL_ORDER if stage_mask_bits & s],
        "stageMaskBits": stage_mask_bits,
        "payloadFormats": [PAYLOAD_FORMAT_NAMES[PAYLOAD_FMT_METAL_LIBRARY]],
        "entryPoints": entry_point_names,
        "entryPointDetails": entry_point_details,
        "uniformBlockCount": uniform_block_total,
        "uniformRemapCount": 0,
        "samplerBindingCount": sampler_binding_total,
        "samplerRemapCount": 0,
        "metalBindingCount": mappings,
        "totalBindingCount": total_binding_count,
        "vertexAttributeCount": 0,
        "metalLibraryCount": libraries,
        "metalMinIosVersion": _format_packed_version(metal_min_ios),
        "metalMslVersion": _format_packed_version(metal_msl),
    }
    if file_path is not None:
        report["file"] = file_path
    return report


def inspect_shader_package_bytes(
    data: bytes | bytearray | memoryview,
    *,
    verify_checksums: bool = True,
    validate_payloads: bool = True,
    allow_legacy_auto_backend: bool = True,
    file_path: str | None = None,
) -> dict[str, Any]:
    """Fail-closed inspector for raw NVSH v1 or NVSH v2 bytes."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise ShaderInspectError(
            "invalid_input",
            f"NVSH inspector expects bytes-like object (got {type(data).__name__})",
            {"type": type(data).__name__},
        )
    raw = memoryview(data).cast("B")
    total_bytes = len(raw)
    file_sha256 = hashlib.sha256(raw).hexdigest() if total_bytes <= NVSH_MAX_BUNDLE_BYTES else ""

    if total_bytes == 0:
        return _make_failed_report(
            integrity_status="truncated",
            cpp_status="EmptyInput",
            error="empty NVSH input (0 bytes)",
            file_sha256=file_sha256,
            total_bytes=0,
            file_path=file_path,
        )

    if total_bytes > NVSH_MAX_BUNDLE_BYTES:
        return _make_failed_report(
            integrity_status="bounds_overflow",
            cpp_status="ExceedsLimits",
            error=f"NVSH bundle size {total_bytes} exceeds 64 MiB limit ({NVSH_MAX_BUNDLE_BYTES})",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            file_path=file_path,
        )

    if total_bytes < 8:
        return _make_failed_report(
            integrity_status="truncated",
            cpp_status="TruncatedHeader",
            error=f"truncated NVSH header ({total_bytes} < 8 bytes)",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            file_path=file_path,
        )

    magic, version, header_flags = struct.unpack_from("<IHH", raw, 0)
    if magic != NVSH_MAGIC:
        return _make_failed_report(
            integrity_status="bad_magic",
            cpp_status="InvalidMagic",
            error=f"invalid NVSH magic 0x{magic:08x} (expected 0x{NVSH_MAGIC:08x} 'NVSH')",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            file_path=file_path,
        )

    if version not in (NVSH_V1_VERSION, NVSH_V2_VERSION) or header_flags != 0:
        return _make_failed_report(
            integrity_status="unsupported_version",
            cpp_status="UnsupportedVersion",
            error=f"unsupported NVSH format version {version} (headerFlags=0x{header_flags:04x})",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=version,
            file_path=file_path,
        )

    if total_bytes < NVSH_HEADER_SIZE:
        return _make_failed_report(
            integrity_status="truncated",
            cpp_status="TruncatedHeader",
            error=f"truncated NVSH v{version} header ({total_bytes} < {NVSH_HEADER_SIZE} bytes)",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=version,
            file_path=file_path,
        )

    header_size = struct.unpack_from("<I", raw, 8)[0]
    bundle_backend = int(raw[12])
    if header_size != NVSH_HEADER_SIZE:
        return _make_failed_report(
            integrity_status="corrupt_table",
            cpp_status="InvalidHeaderSize",
            error=f"invalid NVSH headerSize {header_size} (expected {NVSH_HEADER_SIZE})",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=version,
            bundle_backend=bundle_backend,
            file_path=file_path,
        )

    declared_size = struct.unpack_from("<I", raw, 16)[0]
    if declared_size != total_bytes:
        status = "truncated" if total_bytes < declared_size else "bounds_overflow"
        return _make_failed_report(
            integrity_status=status,
            cpp_status="SizeMismatch",
            error=f"NVSH declared totalSize {declared_size} != actual file size {total_bytes}",
            file_sha256=file_sha256,
            total_bytes=total_bytes,
            format_version=version,
            bundle_backend=bundle_backend,
            file_path=file_path,
        )

    stored_bundle_sha = bytes(raw[NVSH_BUNDLE_CHECKSUM_OFFSET : NVSH_BUNDLE_CHECKSUM_OFFSET + NVSH_SHA256_SIZE])
    if verify_checksums:
        computed = _compute_bundle_sha256(raw)
        if stored_bundle_sha != computed:
            return _make_failed_report(
                integrity_status="corrupt_table",
                cpp_status="ChecksumMismatch",
                error="NVSH whole-bundle SHA-256 checksum mismatch",
                file_sha256=file_sha256,
                total_bytes=total_bytes,
                format_version=version,
                bundle_backend=bundle_backend,
                file_path=file_path,
            )

    if version == NVSH_V2_VERSION:
        return _inspect_nvsh_v2(
            raw,
            bundle_backend,
            stored_bundle_sha,
            file_sha256,
            verify_checksums=verify_checksums,
            validate_payloads=validate_payloads,
            file_path=file_path,
        )
    return _inspect_nvsh_v1(
        raw,
        bundle_backend,
        stored_bundle_sha,
        file_sha256,
        verify_checksums=verify_checksums,
        validate_payloads=validate_payloads,
        allow_legacy_auto_backend=allow_legacy_auto_backend,
        file_path=file_path,
    )


def inspect_shader_package_file(
    path: Path | str,
    *,
    verify_checksums: bool = True,
    validate_payloads: bool = True,
    allow_legacy_auto_backend: bool = True,
) -> dict[str, Any]:
    """Read and inspect an NVSH v1 or v2 binary file on disk."""
    p = Path(path)
    if not p.exists():
        raise ShaderInspectError(
            "missing_shader_package",
            f"Shader package file '{p}' does not exist",
            {"file": str(p)},
        )
    if not p.is_file():
        raise ShaderInspectError(
            "not_a_file",
            f"Shader package path '{p}' is not a regular file",
            {"file": str(p)},
        )
    resolved = str(p.resolve())
    try:
        st_size = p.stat().st_size
    except OSError as exc:
        raise ShaderInspectError(
            "read_failed",
            f"Failed to stat shader package '{p}': {exc}",
            {"file": resolved},
        ) from exc

    if st_size > NVSH_MAX_BUNDLE_BYTES:
        return _make_failed_report(
            integrity_status="bounds_overflow",
            cpp_status="ExceedsLimits",
            error=f"NVSH bundle size {st_size} exceeds 64 MiB limit ({NVSH_MAX_BUNDLE_BYTES})",
            file_sha256="",
            total_bytes=st_size,
            file_path=resolved,
        )

    try:
        with p.open("rb") as fh:
            data = fh.read(NVSH_MAX_BUNDLE_BYTES + 1)
    except OSError as exc:
        raise ShaderInspectError(
            "read_failed",
            f"Failed to read shader package '{p}': {exc}",
            {"file": resolved},
        ) from exc

    return inspect_shader_package_bytes(
        data,
        verify_checksums=verify_checksums,
        validate_payloads=validate_payloads,
        allow_legacy_auto_backend=allow_legacy_auto_backend,
        file_path=resolved,
    )


def format_shader_inspect_report(report: dict[str, Any]) -> str:
    """Format an inspection summary as human-readable terminal text."""
    lines: list[str] = []
    if report["ok"]:
        lines.append(f"NovaEngine Shader Package Inspector: OK (NVSH v{report['formatVersion']})")
    else:
        lines.append(f"NovaEngine Shader Package Inspector: FAIL ({report['integrityStatus']})")

    if report.get("file"):
        lines.append(f"File: {report['file']}")

    if report["ok"]:
        lines.append(f"Integrity: {report['integrityStatus']} ({report['cppIntegrityStatus']})")
    else:
        lines.append(
            f"Integrity: {report['integrityStatus']} "
            f"({report['cppIntegrityStatus']}, failedIndex={report['failedIndex']})"
        )
        if report.get("error"):
            lines.append(f"Error: {report['error']}")
        lines.append(f"Format Version: {report['formatVersion']}")

    lines.append(f"Backend: {report['bundleBackend']}")
    if report["ok"]:
        lines.append(f"Total Size: {report['totalBytes']} bytes (payload: {report['totalPayloadBytes']} bytes)")
    else:
        lines.append(f"Total Size: {report['totalBytes']} bytes")

    if report.get("fileSha256"):
        lines.append(f"File SHA-256: {report['fileSha256']}")

    if not report["ok"]:
        return "\n".join(lines)

    lines.append(f"Bundle SHA-256: {report['bundleSha256']}")
    stages_label = ", ".join(report["stageMask"]) if report["stageMask"] else "none"
    lines.append(f"Stages: {stages_label} (mask=0x{report['stageMaskBits']:x})")
    formats_label = ", ".join(report["payloadFormats"]) if report["payloadFormats"] else "none"
    lines.append(f"Payload Formats: {formats_label}")
    lines.append(
        f"Variants: {report['variantCount']} total "
        f"({report['compiledVariantCount']} compiled, {report['uncompiledVariantCount']} uncompiled)"
    )
    if report["entryPointDetails"]:
        ep_items = ", ".join(
            f"{d['name']} [{d['stage']}/{d['payloadFormat']}]" for d in report["entryPointDetails"]
        )
    else:
        ep_items = "none"
    lines.append(f"Entry Points ({len(report['entryPoints'])}): {ep_items}")
    lines.append(
        f"Bindings: total={report['totalBindingCount']} "
        f"(uniformBlocks={report['uniformBlockCount']}, uniformRemaps={report['uniformRemapCount']}, "
        f"samplerBindings={report['samplerBindingCount']}, samplerRemaps={report['samplerRemapCount']}, "
        f"metalBindings={report['metalBindingCount']}, vertexAttributes={report['vertexAttributeCount']})"
    )
    if report["formatVersion"] == NVSH_V2_VERSION:
        lines.append(
            f"Metal: libraries={report['metalLibraryCount']}, "
            f"minIOS={report['metalMinIosVersion']}, MSL={report['metalMslVersion']}"
        )
    return "\n".join(lines)
