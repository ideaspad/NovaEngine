"""G12 / SHADER_PACKAGE.md v2: Canonical shader package, NVSH v1/v2 verification and pso_prewarm.json v2 contract.

Implements the exact read/write format specified in docs/architecture/SHADER_PACKAGE.md:
- Canonical JSON C(x) & SHA-256 H(x) (keys sorted by Unicode code point, U+007F+ escaped as \\uXXXX, no BOM/whitespace)
- Target/backend profile table (web/WebGL2, android/GLES3, android/Vulkan, windows/D3D12, ios/Metal)
- NVSH v1 binary wire format serializer & strict fail-closed verifier matching engine/rendering/shader/shader_artifact.cpp
- Full stage reflection & cross-stage VS+FS merge (materialLayout + mapping + mappingSha256)
- Program & Pipeline canonical key derivation and state validation (including VertexFormat::Unorm8x4 & Uint32)
- Uses, tiers (bootstrap < scene < optional), builtinPipelines, requiredVariants, reachability, and shared error codes
- nova.project.json shaderPasses §1.1 input validation (rejecting legacy shaderVariants/requiredShaderVariants on v2)
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import struct
from typing import Any

from .profiles import ResolveError

PREWARM_V2_SCHEMA_VERSION = 2
PREWARM_V2_ENGINE_CACHE_VERSION = 1
MAX_PREWARM_V2_BYTES = 4 * 1024 * 1024
MAX_PREWARM_V2_TABLE_ENTRIES = 4096
# Aligned with engine/runtime_2d/presentation/assembly/material_pipeline_registry.hpp (TD-019).
MAX_PROJECT_SHADER_PASSES = 128
MAX_MATERIAL_ID_BYTES = 64
MAX_PASS_ID_BYTES = 32

# NVSH v1 binary constants (must match engine/rendering/shader/shader_artifact.hpp)
NVSH_MAGIC = 0x4853564E  # "NVSH" little-endian
NVSH_V1_VERSION = 1
NVSH_V1_HEADER_SIZE = 88
NVSH_V1_ENTRY_SIZE = 176
NVSH_V1_UNIFORM_REMAP_SIZE = 20
NVSH_V1_SAMPLER_REMAP_SIZE = 28
NVSH_V1_CHECKSUM_OFFSET = 56
NVSH_MAX_BUNDLE_VARIANTS = 4096
NVSH_MAX_BUNDLE_REMAPS = 16384
NVSH_MAX_BUNDLE_BYTES = 64 * 1024 * 1024
SPIRV_MAGIC = 0x07230203
MIN_SPIRV_VERSION = 0x00010000
MAX_SPIRV_VERSION = 0x00010300  # Spirv13 on Vulkan 1.1 (ADR-0028)

# RHI BackendType wire IDs (engine/rendering/rhi/device/rhi_types.hpp, RFC-0014 §2.1, SHADER_PACKAGE.md §1)
RHI_BACKEND_WEBGL2 = 2
RHI_BACKEND_VULKAN = 3
RHI_BACKEND_D3D12 = 4
RHI_BACKEND_METAL = 5

# ShaderPayloadFormat wire IDs (engine/rendering/shader/shader_artifact.hpp, SHADER_PACKAGE.md §1)
PAYLOAD_FMT_UNKNOWN = 0
PAYLOAD_FMT_SPIRV13 = 1
PAYLOAD_FMT_GLSL_ES300 = 2
PAYLOAD_FMT_DXIL = 3
PAYLOAD_FMT_METAL_LIBRARY = 4  # In-memory only. NVSH v2 stores the library index.

DXBC_MAGIC = 0x43425844  # 'DXBC' little-endian (SHADER_PACKAGE.md §1)

# ShaderStage bit flags (engine/rendering/rhi/device/rhi_types.hpp)
STAGE_BIT_VERTEX = 1
STAGE_BIT_FRAGMENT = 2

# ShaderSurfaceKind wire IDs (engine/rendering/shader/shader_artifact.hpp)
SURFACE_DIRECT = 0
SURFACE_OFFSCREEN_FBO = 1

# ShaderEntryFlags bits (engine/rendering/shader/shader_artifact.hpp)
ENTRY_FLAG_COMPILED = 1 << 0
ENTRY_FLAG_FIXUP_CLIPSPACE = 1 << 1
ENTRY_FLAG_FLIP_VERT_Y = 1 << 2

HEX64_LOWER_RE = re.compile(r"\A[0-9a-f]{64}\Z")
ZERO_HEX64 = "0" * 64
UINT32_MAX = 0xFFFFFFFF
UINT16_MAX = 0xFFFF
_METAL_SLOT_LIMITS_BY_KIND = {"buffer": 31, "texture": 8, "sampler": 16}

SHADER_ERROR_CODES = (
    "shader_artifact",
    "shader_schema",
    "shader_target",
    "shader_stage",
    "shader_program",
    "shader_pipeline",
    "shader_coverage",
    "shader_device",
)

# Exact 5 formal target/backend profiles from SHADER_PACKAGE.md §1.
SHADER_PACKAGE_TARGETS: dict[tuple[str, str], dict[str, Any]] = {
    ("web", "WebGL2"): {
        "nvshVersion": 1,
        "nvshBackend": RHI_BACKEND_WEBGL2,
        "payloadFormat": PAYLOAD_FMT_GLSL_ES300,
        "essl": True,
        "metal": False,
    },
    ("android", "GLES3"): {
        "nvshVersion": 1,
        "nvshBackend": RHI_BACKEND_WEBGL2,
        "payloadFormat": PAYLOAD_FMT_GLSL_ES300,
        "essl": True,
        "metal": False,
    },
    ("android", "Vulkan"): {
        "nvshVersion": 1,
        "nvshBackend": RHI_BACKEND_VULKAN,
        "payloadFormat": PAYLOAD_FMT_SPIRV13,
        "essl": False,
        "metal": False,
    },
    ("windows", "D3D12"): {
        "nvshVersion": 1,
        "nvshBackend": RHI_BACKEND_D3D12,
        "payloadFormat": PAYLOAD_FMT_DXIL,
        "essl": False,
        "metal": False,
    },
    ("ios", "Metal"): {
        "nvshVersion": 2,
        "nvshBackend": RHI_BACKEND_METAL,
        "payloadFormat": PAYLOAD_FMT_METAL_LIBRARY,
        "essl": False,
        "metal": True,
    },
}

# Exact RHI enum literals (engine/rendering/rhi/binding/pipeline.hpp & rhi_types.hpp + RHI §5 Unorm8x4)
VERTEX_FORMAT_SPEC: dict[str, tuple[str, int, int]] = {
    # name -> (scalar, components, byteSize)
    "Float32": ("f32", 1, 4),
    "Float32x2": ("f32", 2, 8),
    "Float32x3": ("f32", 3, 12),
    "Float32x4": ("f32", 4, 16),
    "Uint8x4": ("u32", 4, 4),
    "Uint16x2": ("u32", 2, 4),
    "Uint16x4": ("u32", 4, 8),
    "Uint32": ("u32", 1, 4),
    "Unorm8x4": ("f32", 4, 4),
}

VALID_PRIMITIVE_TOPOLOGIES = frozenset({"TriangleList", "TriangleStrip", "LineList", "PointList"})
VALID_CULL_MODES = frozenset({"None", "Front", "Back"})
VALID_FRONT_FACES = frozenset({"CounterClockwise", "Clockwise"})
VALID_COMPARE_OPS = frozenset({
    "Never", "Less", "Equal", "LessEqual", "Greater", "NotEqual", "GreaterEqual", "Always",
})
VALID_BLEND_FACTORS = frozenset({
    "Zero", "One", "SrcColor", "OneMinusSrcColor", "SrcAlpha", "OneMinusSrcAlpha",
    "DstColor", "OneMinusDstColor", "DstAlpha", "OneMinusDstAlpha",
})
VALID_BLEND_OPS = frozenset({"Add", "Subtract", "ReverseSubtract", "Min", "Max"})
VALID_FORMATS = frozenset({
    "Undefined",
    "R8Unorm", "RG8Unorm", "RGBA8Unorm", "RGBA8Srgb", "BGRA8Unorm", "BGRA8Srgb",
    "R16Float", "RG16Float", "RGBA16Float", "R32Float", "R32Uint",
    "RGB10A2Unorm", "RG11B10Float",
    "D16Unorm", "D24UnormS8Uint", "D32Float",
    "BC1RGBAUnorm", "BC2RGBAUnorm", "BC3RGBAUnorm", "BC4RUnorm", "BC5RGUnorm",
    "BC6HRGBUfloat", "BC7RGBAUnorm",
    "ETC2RGB8Unorm", "ETC2RGBA8Unorm", "ASTC4x4Unorm",
})
VALID_DEPTH_FORMATS = frozenset({"Undefined", "D16Unorm", "D24UnormS8Uint", "D32Float"})
VALID_COLOR_FORMATS = VALID_FORMATS - {"Undefined", "D16Unorm", "D24UnormS8Uint", "D32Float"}
VALID_ORIENTATIONS_V2 = frozenset({"Direct", "OffscreenFbo"})
VALID_STAGES_V2 = frozenset({"vertex", "fragment"})
VALID_TIERS_V2 = ("bootstrap", "scene", "optional")
VALID_TIER_SET_V2 = frozenset(VALID_TIERS_V2)
VALID_USE_SOURCES = frozenset({"builtin", "project"})
VALID_SLOT_AXES = frozenset({0, 1, 2, 4, 8})

ROOT_KEYS_V2 = frozenset({
    "schemaVersion", "target", "backendType", "buildId", "diskCacheHeader",
    "stages", "programs", "pipelines", "uses", "tiers",
    "builtinPipelines", "requiredVariants", "totalVariants",
})
DISK_CACHE_KEYS_V2 = frozenset({
    "backendType", "buildId", "engineCacheVersion", "gpuVendorId", "deviceId", "driverVersion",
})
STAGE_KEYS_V2 = frozenset({
    "variantKey", "stage", "entryPoint", "outputOrientation", "bundlePath",
    "nvshVersion", "payloadSha256", "layoutSha256", "reflectionSha256", "request", "reflection",
})
REQUEST_KEYS_V2 = frozenset({
    "shaderId", "source", "sourceEntry", "dependencies", "defines", "tools", "options",
})
REFLECTION_KEYS_V2 = frozenset({"layout", "blocks", "pairs", "metalBindings"})
LAYOUT_KEYS_V2 = frozenset({"inputs", "resources"})
PROGRAM_KEYS_V2 = frozenset({
    "programKey", "vs", "fs", "inputs", "materialLayout", "mapping", "mappingSha256", "linkOptions",
})
MAPPING_KEYS_V2 = frozenset({"blocks", "pairs", "metalBindings"})
PIPELINE_KEYS_V2 = frozenset({
    "pipelineKey", "programKey", "vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount",
})
VERTEX_LAYOUT_KEYS_V2 = frozenset({"buffers", "attributes"})
SHADER_PASS_KEYS_V2 = frozenset({
    "materialId", "passId", "vertex", "fragment", "defines", "slotCounts", "orientations", "usage", "state",
})
SHADER_PASS_STATE_KEYS_V2 = frozenset({
    "vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount",
})


class ShaderPackageError(ResolveError):
    """Structured shader package diagnostic carrying shared SHADER_PACKAGE.md §5 codes."""

    def __init__(
        self,
        code: str,
        message: str,
        *,
        target: str = "",
        backend_type: str = "",
        build_id: str = "",
        path: str = "",
        field: str = "",
        key: str = "",
        expected: Any = None,
        actual: Any = None,
        extra: dict[str, Any] | None = None,
    ):
        details: dict[str, Any] = {}
        if target:
            details["target"] = target
        if backend_type:
            details["backendType"] = backend_type
        if build_id:
            details["buildId"] = build_id
        if path:
            details["path"] = path
        if field:
            details["field"] = field
        if key:
            details["key"] = key
        if expected is not None:
            details["expected"] = expected
        if actual is not None:
            details["actual"] = actual
        if extra:
            details.update(extra)
        super().__init__(code, message, details)


def canonical_json_v2_bytes(obj: Any) -> bytes:
    """Exact C(x) per SHADER_PACKAGE.md §1: compact, sorted keys, U+007F+ escaped as \\uXXXX, no BOM/newline."""
    text = json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True, allow_nan=False)
    if "\x7f" in text:
        text = text.replace("\x7f", "\\u007f")
    return text.encode("utf-8")


def canonical_sha256_v2(obj: Any) -> str:
    """Exact H(x) = SHA-256(C(x)) lowercase 64-hex string."""
    return hashlib.sha256(canonical_json_v2_bytes(obj)).hexdigest()


def _utf8_key(s: str) -> bytes:
    return s.encode("utf-8")


def _is_uint32(val: Any) -> bool:
    return type(val) is int and 0 <= val <= UINT32_MAX


def _check_clean_utf8_string(
    val: Any,
    *,
    allow_empty: bool = False,
    code: str = "shader_schema",
    field: str = "",
    ctx: dict[str, Any] | None = None,
) -> str:
    if type(val) is not str:
        raise ShaderPackageError(code, f"{field or 'string'} must be a UTF-8 string", field=field, actual=type(val).__name__, **(ctx or {}))
    if not allow_empty and not val:
        raise ShaderPackageError(code, f"{field or 'string'} must be non-empty", field=field, **(ctx or {}))
    for ch in val:
        cp = ord(ch)
        if cp < 0x20 or cp == 0x7F or 0xD800 <= cp <= 0xDFFF:
            raise ShaderPackageError(
                code,
                f"{field or 'string'} contains forbidden control char or lone surrogate U+{cp:04X}",
                field=field,
                **(ctx or {}),
            )
    return val


def _check_hex64(val: Any, *, code: str = "shader_schema", field: str = "", ctx: dict[str, Any] | None = None) -> str:
    if type(val) is not str or not HEX64_LOWER_RE.fullmatch(val) or val == ZERO_HEX64:
        raise ShaderPackageError(
            code,
            f"{field or 'digest'} must be a non-zero 64-char lowercase hex SHA-256 string",
            field=field,
            actual=val,
            **(ctx or {}),
        )
    return val


def validate_package_rel_path(
    rel: Any,
    *,
    code: str = "shader_artifact",
    field: str = "path",
    ctx: dict[str, Any] | None = None,
) -> str:
    """Validate SHADER_PACKAGE.md §1 relative path: single '/', case-sensitive, no absolute/dot/backslash/colon/percent."""
    s = _check_clean_utf8_string(rel, allow_empty=False, code=code, field=field, ctx=ctx)
    if s.startswith("/") or s.endswith("/") or "\\" in s or ":" in s or "%" in s or "//" in s:
        raise ShaderPackageError(code, f"Invalid relative package path '{s}'", field=field, actual=s, **(ctx or {}))
    parts = s.split("/")
    for part in parts:
        if not part or part in (".", ".."):
            raise ShaderPackageError(code, f"Invalid path segment in '{s}'", field=field, actual=s, **(ctx or {}))
    return s


def _check_exact_keys(
    obj: Any,
    expected_keys: frozenset[str],
    *,
    code: str = "shader_schema",
    field: str = "",
    ctx: dict[str, Any] | None = None,
) -> dict[str, Any]:
    if type(obj) is not dict:
        raise ShaderPackageError(code, f"{field or 'object'} must be a JSON object", field=field, **(ctx or {}))
    actual_keys = set(obj.keys())
    missing = sorted(expected_keys - actual_keys)
    unknown = sorted(actual_keys - expected_keys)
    if missing or unknown:
        raise ShaderPackageError(
            code,
            f"{field or 'object'} key mismatch (missing={missing}, unknown={unknown})",
            field=field,
            expected=sorted(expected_keys),
            actual=sorted(actual_keys),
            **(ctx or {}),
        )
    return obj


def _check_valid_build_id(val: Any, *, field: str = "buildId", ctx: dict[str, Any] | None = None) -> str:
    s = _check_clean_utf8_string(val, allow_empty=False, code="shader_schema", field=field, ctx=ctx)
    raw = s.encode("utf-8")
    if not (1 <= len(raw) <= 63):
        raise ShaderPackageError(
            "shader_schema",
            f"{field} UTF-8 byte length must be in 1..63 (got {len(raw)})",
            field=field,
            actual=len(raw),
            **(ctx or {}),
        )
    return s


def _reject_dup_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"duplicate JSON key '{k}'")
        out[k] = v
    return out


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"forbidden JSON constant '{token}'")


def _compute_nvsh_variant_hash64(
    shader_id: str,
    variant_key: str,
    entry_point: str,
    stage_bit: int,
    target_backend: int,
    payload_format: int,
    surface_kind: int,
    layout_sha256: bytes,
    payload_sha256: bytes,
) -> int:
    """Bit-identical to ComputeCanonicalVariantHash64() in engine/rendering/shader/shader_artifact.cpp."""
    h = hashlib.sha256()
    h.update(b"NVSHVAR1")
    for text in (shader_id, variant_key, entry_point):
        b = text.encode("utf-8")
        h.update(struct.pack("<Q", len(b)))
        if b:
            h.update(b)
    h.update(struct.pack("<IBBBB", stage_bit, target_backend, payload_format, surface_kind, 1))
    h.update(layout_sha256)
    h.update(payload_sha256)
    val = struct.unpack("<Q", h.digest()[:8])[0]
    return 1 if val == 0 else val


def _compute_nvsh_bundle_sha256(raw: bytes) -> bytes:
    """Bit-identical to ComputeBundleSha256() in shader_artifact.cpp (zeroing checksum field [56..88])."""
    h = hashlib.sha256()
    h.update(raw[:NVSH_V1_CHECKSUM_OFFSET])
    h.update(b"\x00" * 32)
    if len(raw) > NVSH_V1_CHECKSUM_OFFSET + 32:
        h.update(memoryview(raw)[NVSH_V1_CHECKSUM_OFFSET + 32 :])
    return h.digest()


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


def _validate_dxil_container(payload: bytes, stage_bit: int, ctx: dict[str, Any]) -> None:
    """Validate framing and shader model independently of offline DXIL signing."""
    def require(valid: bool, message: str) -> None:
        if not valid:
            raise ShaderPackageError("shader_stage", f"Malformed DXIL container: {message}", **ctx)

    require(len(payload) >= 32 and struct.unpack_from("<I", payload)[0] == DXBC_MAGIC, "missing DXBC header")
    require(any(payload[4:20]), "empty DXBC digest")
    version, size, count = struct.unpack_from("<III", payload, 20)
    require(version == 1 and size == len(payload) and 1 <= count <= (size - 32) // 12, "header fields")
    cursor = 32 + count * 4
    found = False
    for i in range(count):
        offset = struct.unpack_from("<I", payload, 32 + 4 * i)[0]
        require(offset == cursor and offset + 8 <= size, "part offset")
        tag, length = struct.unpack_from("<4sI", payload, offset)
        body = offset + 8
        cursor = body + length
        require(cursor <= size, "part length")
        if tag != b"DXIL":
            continue
        require(not found and length >= 28, "duplicate or truncated DXIL part")
        found = True
        model, words, magic, version, start, nbytes = struct.unpack_from("<II4sIII", payload, body)
        require(model >> 16 == (1 if stage_bit == STAGE_BIT_VERTEX else 0)
                and 0x60 <= (model & 0xffff) <= 0x6f, "stage or shader model")
        require(words * 4 == length and magic == b"DXIL" and version >> 8 == 1,
                "DXIL program header")
        bitcode = body + 8 + start
        require(start >= 16 and nbytes >= 4 and 0 <= cursor - bitcode - nbytes <= 3
                and payload[bitcode:bitcode + 4] == b"BC\xc0\xde", "LLVM bitcode")
    require(found and cursor == size, "missing DXIL part or trailing bytes")


def _validate_nvsh_payload(
    target_backend: int,
    payload_format: int,
    stage_bit: int,
    payload: bytes,
    entry_point: str,
    *,
    ctx: dict[str, Any],
) -> None:
    if target_backend not in (RHI_BACKEND_WEBGL2, RHI_BACKEND_VULKAN, RHI_BACKEND_D3D12):
        raise ShaderPackageError("shader_target", f"Unsupported NVSH backend {target_backend}", **ctx)
    if payload_format not in (PAYLOAD_FMT_SPIRV13, PAYLOAD_FMT_GLSL_ES300, PAYLOAD_FMT_DXIL):
        raise ShaderPackageError("shader_target", f"Unsupported NVSH payload format {payload_format}", **ctx)
    if stage_bit not in (STAGE_BIT_VERTEX, STAGE_BIT_FRAGMENT):
        raise ShaderPackageError("shader_stage", f"Unsupported NVSH stage bit {stage_bit}", **ctx)
    if not entry_point or len(entry_point.encode("utf-8")) > 127 or "\x00" in entry_point:
        raise ShaderPackageError("shader_stage", f"Invalid NVSH entry point '{entry_point}'", **ctx)
    if not payload:
        raise ShaderPackageError("shader_stage", "Empty NVSH shader payload", **ctx)

    expected_fmt = (
        PAYLOAD_FMT_SPIRV13 if target_backend == RHI_BACKEND_VULKAN else
        PAYLOAD_FMT_GLSL_ES300 if target_backend == RHI_BACKEND_WEBGL2 else
        PAYLOAD_FMT_DXIL
    )
    if payload_format != expected_fmt:
        raise ShaderPackageError(
            "shader_target",
            f"NVSH payload format {payload_format} disagrees with backend {target_backend}",
            expected=expected_fmt,
            actual=payload_format,
            **ctx,
        )

    if payload_format == PAYLOAD_FMT_SPIRV13:
        if len(payload) < 20 or (len(payload) % 4) != 0:
            raise ShaderPackageError("shader_stage", "Truncated or unaligned SPIR-V payload", **ctx)
        magic, spv_ver, _gen, bound, schema = struct.unpack("<IIIII", payload[:20])
        if magic != SPIRV_MAGIC:
            raise ShaderPackageError("shader_stage", f"Invalid SPIR-V magic 0x{magic:08x}", **ctx)
        if not (MIN_SPIRV_VERSION <= spv_ver <= MAX_SPIRV_VERSION) or spv_ver & 0xFF:
            raise ShaderPackageError("shader_target", f"Unsupported SPIR-V version 0x{spv_ver:08x}", **ctx)
        if bound == 0 or schema != 0:
            raise ShaderPackageError("shader_stage", "Malformed SPIR-V header fields", **ctx)
    elif payload_format == PAYLOAD_FMT_DXIL:
        _validate_dxil_container(payload, stage_bit, ctx)
    else:
        if len(payload) >= 4 and struct.unpack("<I", payload[:4])[0] == SPIRV_MAGIC:
            raise ShaderPackageError("shader_target", "SPIR-V binary payload labeled as GLSL ES 3.00", **ctx)
        if b"\x00" in payload:
            raise ShaderPackageError("shader_stage", "Embedded NUL byte in GLSL ES 3.00 payload", **ctx)
        try:
            text = payload.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderPackageError("shader_stage", f"Invalid UTF-8 in GLSL ES 3.00 payload: {exc}", **ctx) from exc
        if not text.startswith("#version 300 es"):
            raise ShaderPackageError("shader_stage", "GLSL ES 3.00 payload missing '#version 300 es' header", **ctx)
        if _has_forbidden_glsl_es300_directive(text):
            raise ShaderPackageError(
                "shader_stage", "GLSL ES 3.00 payload contains forbidden layout(binding) or #extension", **ctx
            )


def serialize_nvsh_v1_bytes(bundle_backend: int, variants: list[dict[str, Any]]) -> bytes:
    """Serialize deterministic NVSH v1 wire bytes bit-compatible with SerializeShaderBundle()."""
    if type(bundle_backend) is not int or bundle_backend not in (RHI_BACKEND_WEBGL2, RHI_BACKEND_VULKAN, RHI_BACKEND_D3D12):
        raise ShaderPackageError("shader_target", f"Invalid NVSH v1 bundle backend {bundle_backend!r}")
    if type(variants) is not list:
        raise ShaderPackageError("shader_schema", "NVSH v1 variants must be a list")
    if bundle_backend == RHI_BACKEND_D3D12 and not variants:
        raise ShaderPackageError("shader_stage", "Empty DXIL bundle")
    if len(variants) > NVSH_MAX_BUNDLE_VARIANTS:
        raise ShaderPackageError("shader_schema", f"NVSH v1 variant count exceeds {NVSH_MAX_BUNDLE_VARIANTS}")

    string_table = bytearray()

    def _append_str(text: Any, label: str) -> tuple[int, int]:
        if type(text) is not str or not text:
            raise ShaderPackageError("shader_stage", f"Invalid or empty NVSH string '{label}'")
        raw = text.encode("utf-8")
        if b"\x00" in raw:
            raise ShaderPackageError("shader_stage", f"Embedded NUL in NVSH string '{label}'")
        off = len(string_table)
        string_table.extend(raw)
        string_table.append(0)
        return off, len(raw)

    def _check_u16(val: Any, label: str) -> int:
        if type(val) is not int or not (0 <= val <= UINT16_MAX):
            raise ShaderPackageError("shader_schema", f"NVSH {label} must be uint16 (got {val!r})", field=label)
        return val

    def _check_u32_field(val: Any, label: str) -> int:
        if not _is_uint32(val):
            raise ShaderPackageError("shader_schema", f"NVSH {label} must be uint32 (got {val!r})", field=label)
        return val

    entry_metas: list[dict[str, Any]] = []
    uniform_metas: list[tuple[int, int, int, int, int]] = []
    sampler_metas: list[tuple[int, int, int, int, int, int, int]] = []
    seen_variant_keys: set[str] = set()
    payload_cursor = 0

    for idx_v, var in enumerate(variants):
        if type(var) is not dict:
            raise ShaderPackageError("shader_schema", f"NVSH variant[{idx_v}] must be a dict")
        for req_k in ("shaderId", "variantKey", "entryPoint", "stageBit", "targetBackend", "payloadFormat", "surfaceKind", "payload", "reflectionSha256", "layoutSha256"):
            if req_k not in var:
                raise ShaderPackageError("shader_schema", f"NVSH variant[{idx_v}] missing required field '{req_k}'", field=req_k)
        sid_off, sid_len = _append_str(var["shaderId"], f"variants[{idx_v}].shaderId")
        vk_off, vk_len = _append_str(var["variantKey"], f"variants[{idx_v}].variantKey")
        ep_off, ep_len = _append_str(var["entryPoint"], f"variants[{idx_v}].entryPoint")
        if var["variantKey"] in seen_variant_keys:
            raise ShaderPackageError("shader_stage", f"Duplicate variantKey '{var['variantKey']}' in NVSH v1 serialize", key=var["variantKey"])
        seen_variant_keys.add(var["variantKey"])

        u_start = len(uniform_metas)
        raw_u = var.get("uniformBlocks", ())
        if not isinstance(raw_u, (list, tuple)):
            raise ShaderPackageError("shader_schema", f"variants[{idx_v}].uniformBlocks must be a sequence")
        u_list = list(raw_u)
        if len(uniform_metas) + len(u_list) > NVSH_MAX_BUNDLE_REMAPS:
            raise ShaderPackageError("shader_schema", f"NVSH v1 uniform remap count exceeds {NVSH_MAX_BUNDLE_REMAPS}")
        for ui, row in enumerate(u_list):
            if not isinstance(row, (list, tuple)) or len(row) != 4:
                raise ShaderPackageError("shader_schema", f"variants[{idx_v}].uniformBlocks[{ui}] must be 4-tuple")
            grp, bnd, idx, bname = row
            if not (_is_uint32(grp) and grp < 4 and _is_uint32(bnd) and bnd < 16 and _is_uint32(idx)):
                raise ShaderPackageError("shader_stage", f"variants[{idx_v}].uniformBlocks[{ui}] binding out of range")
            n_off, n_len = _append_str(bname, f"variants[{idx_v}].uniformBlocks[{ui}].name")
            uniform_metas.append((grp, bnd, idx, n_off, n_len))

        s_start = len(sampler_metas)
        raw_s = var.get("combinedSamplers", ())
        if not isinstance(raw_s, (list, tuple)):
            raise ShaderPackageError("shader_schema", f"variants[{idx_v}].combinedSamplers must be a sequence")
        s_list = list(raw_s)
        if len(sampler_metas) + len(s_list) > NVSH_MAX_BUNDLE_REMAPS:
            raise ShaderPackageError("shader_schema", f"NVSH v1 sampler remap count exceeds {NVSH_MAX_BUNDLE_REMAPS}")
        for si_idx, row in enumerate(s_list):
            if not isinstance(row, (list, tuple)) or len(row) != 6:
                raise ShaderPackageError("shader_schema", f"variants[{idx_v}].combinedSamplers[{si_idx}] must be 6-tuple")
            ig, ib, sg, sb, unit, uname = row
            if not (
                _is_uint32(ig) and ig < 4 and _is_uint32(ib) and ib < 16
                and _is_uint32(sg) and sg < 4 and _is_uint32(sb) and sb < 16
                and _is_uint32(unit)
            ):
                raise ShaderPackageError("shader_stage", f"variants[{idx_v}].combinedSamplers[{si_idx}] binding out of range")
            n_off, n_len = _append_str(uname, f"variants[{idx_v}].combinedSamplers[{si_idx}].name")
            sampler_metas.append((ig, ib, sg, sb, unit, n_off, n_len))

        raw_payload = var["payload"]
        if not isinstance(raw_payload, (bytes, bytearray, memoryview)):
            raise ShaderPackageError("shader_stage", f"variants[{idx_v}].payload must be bytes-like")
        payload_bytes: bytes = bytes(memoryview(raw_payload).cast("B"))
        payload_cursor = (payload_cursor + 3) & ~3
        payload_rel_off = payload_cursor
        payload_cursor += len(payload_bytes)

        actual_payload_sha = hashlib.sha256(payload_bytes).digest()
        if var.get("payloadSha256") is not None:
            psha_hex = _check_hex64(var["payloadSha256"], code="shader_stage", field=f"variants[{idx_v}].payloadSha256")
            payload_sha = bytes.fromhex(psha_hex)
            if payload_sha != actual_payload_sha:
                raise ShaderPackageError(
                    "shader_stage",
                    f"variants[{idx_v}].payloadSha256 disagrees with payload bytes",
                    expected=actual_payload_sha.hex(),
                    actual=psha_hex,
                )
        else:
            payload_sha = actual_payload_sha
        refl_sha = bytes.fromhex(_check_hex64(var["reflectionSha256"], code="shader_stage", field=f"variants[{idx_v}].reflectionSha256"))
        layout_sha = bytes.fromhex(_check_hex64(var["layoutSha256"], code="shader_stage", field=f"variants[{idx_v}].layoutSha256"))
        stage_bit = _check_u32_field(var["stageBit"], f"variants[{idx_v}].stageBit")
        t_backend = _check_u32_field(var["targetBackend"], f"variants[{idx_v}].targetBackend")
        p_fmt = _check_u32_field(var["payloadFormat"], f"variants[{idx_v}].payloadFormat")
        surf = _check_u32_field(var["surfaceKind"], f"variants[{idx_v}].surfaceKind")
        compiled_flag = var.get("compiled", True)
        fixup_flag = var.get("fixupClipspace", False)
        flip_flag = var.get("flipVertY", False)
        if type(compiled_flag) is not bool or type(fixup_flag) is not bool or type(flip_flag) is not bool:
            raise ShaderPackageError("shader_schema", f"variants[{idx_v}] boolean flags must be bool")
        if t_backend != bundle_backend or (t_backend != RHI_BACKEND_WEBGL2 and (u_list or s_list)):
            raise ShaderPackageError("shader_target", "Invalid v1 backend or unexpected ESSL mapping")
        if (
            surf not in (SURFACE_DIRECT, SURFACE_OFFSCREEN_FBO)
            or (stage_bit == STAGE_BIT_FRAGMENT and (surf != SURFACE_DIRECT or fixup_flag or flip_flag))
            or (t_backend != RHI_BACKEND_WEBGL2 and (fixup_flag or flip_flag))
        ):
            raise ShaderPackageError("shader_target", "Invalid v1 stage orientation")
        _validate_nvsh_payload(t_backend, p_fmt, stage_bit, payload_bytes, var["entryPoint"], ctx={})
        vhash64 = _compute_nvsh_variant_hash64(
            var["shaderId"], var["variantKey"], var["entryPoint"],
            stage_bit, t_backend, p_fmt, surf, layout_sha, payload_sha,
        )
        entry_metas.append({
            "sid_off": sid_off, "sid_len": sid_len,
            "vk_off": vk_off, "vk_len": vk_len,
            "ep_off": ep_off, "ep_len": ep_len,
            "stage_bit": stage_bit, "target_backend": t_backend,
            "payload_format": p_fmt, "surface_kind": surf,
            "compiled": compiled_flag,
            "fixup_clipspace": fixup_flag,
            "flip_vert_y": flip_flag,
            "sampler_slot_count": _check_u16(var.get("samplerSlotCount", len(s_list)), f"variants[{idx_v}].samplerSlotCount"),
            "uniform_block_count": _check_u16(var.get("uniformBlockCount", len(u_list)), f"variants[{idx_v}].uniformBlockCount"),
            "vertex_attr_count": _check_u16(var.get("vertexAttributeCount", 0), f"variants[{idx_v}].vertexAttributeCount"),
            "payload_rel_off": payload_rel_off,
            "payload": payload_bytes,
            "u_start": u_start, "u_len": len(u_list),
            "s_start": s_start, "s_len": len(s_list),
            "vhash64": vhash64,
            "payload_sha": payload_sha, "refl_sha": refl_sha, "layout_sha": layout_sha,
        })

    entry_off = NVSH_V1_HEADER_SIZE
    uniform_off = entry_off + len(entry_metas) * NVSH_V1_ENTRY_SIZE
    sampler_off = uniform_off + len(uniform_metas) * NVSH_V1_UNIFORM_REMAP_SIZE
    string_off = sampler_off + len(sampler_metas) * NVSH_V1_SAMPLER_REMAP_SIZE
    payload_region_off = (string_off + len(string_table) + 3) & ~3
    total_size = payload_region_off + payload_cursor
    if total_size > NVSH_MAX_BUNDLE_BYTES:
        raise ShaderPackageError("shader_artifact", f"NVSH v1 bundle exceeds 64 MiB ({total_size} bytes)")

    buf = bytearray(total_size)
    struct.pack_into(
        "<IHHIBxxxIIIIIIIIII",
        buf,
        0,
        NVSH_MAGIC,
        NVSH_V1_VERSION,
        0,
        NVSH_V1_HEADER_SIZE,
        bundle_backend,
        total_size,
        len(entry_metas),
        entry_off,
        len(uniform_metas),
        uniform_off,
        len(sampler_metas),
        sampler_off,
        string_off,
        len(string_table),
        payload_region_off,
    )

    for idx, m in enumerate(entry_metas):
        e_off = entry_off + idx * NVSH_V1_ENTRY_SIZE
        flags = 0
        if m["compiled"]:
            flags |= ENTRY_FLAG_COMPILED
        if m["fixup_clipspace"]:
            flags |= ENTRY_FLAG_FIXUP_CLIPSPACE
        if m["flip_vert_y"]:
            flags |= ENTRY_FLAG_FLIP_VERT_Y
        abs_payload = payload_region_off + m["payload_rel_off"]
        struct.pack_into(
            "<IIIIIIIBBBBIHHHHIIIIIIIQ",
            buf,
            e_off,
            m["sid_off"], m["sid_len"],
            m["vk_off"], m["vk_len"],
            m["ep_off"], m["ep_len"],
            m["stage_bit"],
            m["target_backend"], m["payload_format"], m["surface_kind"], 0,
            flags,
            m["sampler_slot_count"], m["uniform_block_count"], m["vertex_attr_count"], 0,
            abs_payload, len(m["payload"]),
            m["u_start"], m["u_len"],
            m["s_start"], m["s_len"],
            0,
            m["vhash64"],
        )
        buf[e_off + 80 : e_off + 112] = m["payload_sha"]
        buf[e_off + 112 : e_off + 144] = m["refl_sha"]
        buf[e_off + 144 : e_off + 176] = m["layout_sha"]
        buf[abs_payload : abs_payload + len(m["payload"])] = m["payload"]

    for idx, um in enumerate(uniform_metas):
        struct.pack_into("<IIIII", buf, uniform_off + idx * NVSH_V1_UNIFORM_REMAP_SIZE, *um)
    for idx, sm in enumerate(sampler_metas):
        struct.pack_into("<IIIIIII", buf, sampler_off + idx * NVSH_V1_SAMPLER_REMAP_SIZE, *sm)
    buf[string_off : string_off + len(string_table)] = string_table

    checksum = _compute_nvsh_bundle_sha256(bytes(buf))
    buf[NVSH_V1_CHECKSUM_OFFSET : NVSH_V1_CHECKSUM_OFFSET + 32] = checksum
    return bytes(buf)


def verify_nvsh_v1_bytes(
    raw: bytes,
    *,
    expected_backend: int | None = None,
    expected_payload_format: int | None = None,
    path: str = "",
    target: str = "",
    backend_type: str = "",
    build_id: str = "",
) -> dict[str, Any]:
    """Strictly parse and verify an NVSH v1 bundle, rejecting wrong version, backend Auto, bad offsets, or bad digests."""
    ctx = {"path": path, "target": target, "backend_type": backend_type, "build_id": build_id}
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise ShaderPackageError("shader_artifact", "Invalid NVSH v1 raw buffer type", **ctx)
    raw = bytes(memoryview(raw).cast("B"))
    size = len(raw)
    if size < NVSH_V1_HEADER_SIZE:
        raise ShaderPackageError("shader_stage", f"Truncated NVSH header ({size} < {NVSH_V1_HEADER_SIZE})", **ctx)
    if size > NVSH_MAX_BUNDLE_BYTES:
        raise ShaderPackageError("shader_artifact", f"NVSH bundle exceeds 64 MiB limit ({size})", **ctx)

    magic, version, header_flags, header_size, bundle_backend = struct.unpack_from("<IHHIB", raw, 0)
    if magic != NVSH_MAGIC:
        raise ShaderPackageError("shader_stage", f"Invalid NVSH magic 0x{magic:08x}", **ctx)
    if version != NVSH_V1_VERSION or header_flags != 0:
        raise ShaderPackageError(
            "shader_target",
            f"Unsupported NVSH version {version} (headerFlags=0x{header_flags:04x}, expected v{NVSH_V1_VERSION})",
            expected=NVSH_V1_VERSION,
            actual=version,
            **ctx,
        )
    if header_size != NVSH_V1_HEADER_SIZE:
        raise ShaderPackageError("shader_stage", f"Invalid NVSH header size {header_size}", **ctx)
    if raw[13] != 0 or raw[14] != 0 or raw[15] != 0:
        raise ShaderPackageError("shader_stage", "Non-zero reserved bytes in NVSH v1 header [13..15]", **ctx)
    if bundle_backend == 0 or bundle_backend not in (RHI_BACKEND_WEBGL2, RHI_BACKEND_VULKAN, RHI_BACKEND_D3D12):
        raise ShaderPackageError(
            "shader_target",
            f"Invalid NVSH bundle backend {bundle_backend} (BackendType::Auto forbidden in v2 packages)",
            actual=bundle_backend,
            **ctx,
        )
    if expected_backend is not None and bundle_backend != expected_backend:
        raise ShaderPackageError(
            "shader_target",
            f"NVSH bundle backend {bundle_backend} does not match expected {expected_backend}",
            expected=expected_backend,
            actual=bundle_backend,
            **ctx,
        )

    (
        total_size,
        variant_count, entry_off,
        uniform_count, uniform_off,
        sampler_count, sampler_off,
        string_off, string_size,
        payload_region_off,
    ) = struct.unpack_from("<IIIIIIIIII", raw, 16)

    if bundle_backend == RHI_BACKEND_D3D12 and not variant_count:
        raise ShaderPackageError("shader_stage", "Empty DXIL bundle", **ctx)
    if bundle_backend != RHI_BACKEND_WEBGL2 and (uniform_count or sampler_count):
        raise ShaderPackageError("shader_target", "Non-ESSL bundle carries ESSL mappings", **ctx)
    if total_size != size:
        raise ShaderPackageError(
            "shader_stage", f"NVSH header totalSize {total_size} != actual {size}", expected=total_size, actual=size, **ctx
        )
    if variant_count > NVSH_MAX_BUNDLE_VARIANTS or uniform_count > NVSH_MAX_BUNDLE_REMAPS or sampler_count > NVSH_MAX_BUNDLE_REMAPS:
        raise ShaderPackageError("shader_stage", "NVSH table counts exceed safety limits", **ctx)

    def _check_range(off: int, length: int, label: str) -> None:
        if off < NVSH_V1_HEADER_SIZE or length < 0 or off > size or length > (size - off):
            raise ShaderPackageError(
                "shader_stage", f"NVSH {label} out of bounds or overlaps header (offset={off}, len={length}, size={size})", field=label, **ctx
            )

    entry_len = variant_count * NVSH_V1_ENTRY_SIZE
    uniform_len = uniform_count * NVSH_V1_UNIFORM_REMAP_SIZE
    sampler_len = sampler_count * NVSH_V1_SAMPLER_REMAP_SIZE
    _check_range(entry_off, entry_len, "entryTable")
    _check_range(uniform_off, uniform_len, "uniformRemapTable")
    _check_range(sampler_off, sampler_len, "samplerRemapTable")
    _check_range(string_off, string_size, "stringTable")
    if payload_region_off < NVSH_V1_HEADER_SIZE or payload_region_off > size:
        raise ShaderPackageError("shader_stage", f"NVSH payloadRegionOffset {payload_region_off} invalid for size {size}", field="payloadRegionOffset", **ctx)

    # Verify non-overlapping NVSH sections (header, entry, uniform, sampler, string, payload).
    regions = [
        (0, NVSH_V1_HEADER_SIZE, "header"),
        (entry_off, entry_off + entry_len, "entryTable"),
        (uniform_off, uniform_off + uniform_len, "uniformRemapTable"),
        (sampler_off, sampler_off + sampler_len, "samplerRemapTable"),
        (string_off, string_off + string_size, "stringTable"),
        (payload_region_off, size, "payloadRegion"),
    ]
    non_empty = sorted((r for r in regions if r[1] > r[0]), key=lambda x: (x[0], x[1]))
    for idx in range(1, len(non_empty)):
        prev_start, prev_end, prev_name = non_empty[idx - 1]
        cur_start, _cur_end, cur_name = non_empty[idx]
        if cur_start < prev_end:
            raise ShaderPackageError(
                "shader_stage",
                f"NVSH section '{cur_name}' ({cur_start}) overlaps '{prev_name}' ({prev_start}..{prev_end})",
                field=cur_name,
                **ctx,
            )

    stored_sha = raw[NVSH_V1_CHECKSUM_OFFSET : NVSH_V1_CHECKSUM_OFFSET + 32]
    computed_sha = _compute_nvsh_bundle_sha256(raw)
    if stored_sha != computed_sha:
        raise ShaderPackageError(
            "shader_stage",
            "NVSH whole-bundle SHA-256 checksum mismatch",
            expected=computed_sha.hex(),
            actual=stored_sha.hex(),
            **ctx,
        )

    def _read_str(rel_off: int, slen: int, label: str, allow_empty: bool = False) -> str:
        if not allow_empty and slen == 0:
            raise ShaderPackageError("shader_stage", f"Empty required NVSH string '{label}'", field=label, **ctx)
        if rel_off > string_size or slen > (string_size - rel_off):
            raise ShaderPackageError("shader_stage", f"NVSH string '{label}' out of string table bounds", field=label, **ctx)
        chunk = raw[string_off + rel_off : string_off + rel_off + slen]
        if b"\x00" in chunk:
            raise ShaderPackageError("shader_stage", f"Embedded NUL in NVSH string '{label}'", field=label, **ctx)
        try:
            return chunk.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderPackageError("shader_stage", f"Invalid UTF-8 in NVSH string '{label}': {exc}", field=label, **ctx) from exc

    uniform_remaps: list[tuple[int, int, int, str]] = []
    for i in range(uniform_count):
        grp, bnd, uidx, noff, nlen = struct.unpack_from("<IIIII", raw, uniform_off + i * NVSH_V1_UNIFORM_REMAP_SIZE)
        uniform_remaps.append((grp, bnd, uidx, _read_str(noff, nlen, f"uniformRemaps[{i}].blockName")))

    sampler_remaps: list[tuple[int, int, int, int, int, str]] = []
    for i in range(sampler_count):
        ig, ib, sg, sb, unit, noff, nlen = struct.unpack_from("<IIIIIII", raw, sampler_off + i * NVSH_V1_SAMPLER_REMAP_SIZE)
        sampler_remaps.append((ig, ib, sg, sb, unit, _read_str(noff, nlen, f"samplerRemaps[{i}].uniformName")))

    entries_by_key: dict[str, dict[str, Any]] = {}
    entries_list: list[dict[str, Any]] = []
    payload_sha_cache: dict[tuple[int, int], bytes] = {}
    allowed_entry_flags = ENTRY_FLAG_COMPILED | ENTRY_FLAG_FIXUP_CLIPSPACE | ENTRY_FLAG_FLIP_VERT_Y
    zero32 = b"\x00" * 32
    for i in range(variant_count):
        e_off = entry_off + i * NVSH_V1_ENTRY_SIZE
        (
            sid_off, sid_len,
            vk_off, vk_len,
            ep_off, ep_len,
            stage_bit,
            t_backend, p_fmt, surf, pad0,
            flags,
            samp_cnt, ubo_cnt, vattr_cnt, pad1,
            payload_off, payload_len,
            u_start, u_len,
            s_start, s_len,
            pad2,
            vhash64,
        ) = struct.unpack_from("<IIIIIIIBBBBIHHHHIIIIIIIQ", raw, e_off)
        payload_sha = raw[e_off + 80 : e_off + 112]
        refl_sha = raw[e_off + 112 : e_off + 144]
        layout_sha = raw[e_off + 144 : e_off + 176]

        shader_id = _read_str(sid_off, sid_len, f"entries[{i}].shaderId")
        variant_key = _read_str(vk_off, vk_len, f"entries[{i}].variantKey")
        entry_point = _read_str(ep_off, ep_len, f"entries[{i}].entryPoint")

        if pad0 != 0 or pad1 != 0 or pad2 != 0 or (flags & ~allowed_entry_flags) != 0:
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' has non-zero padding or unknown flags", key=variant_key, **ctx)
        if payload_sha == zero32 or refl_sha == zero32 or layout_sha == zero32:
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' contains all-zero digest", key=variant_key, **ctx)
        if (flags & ENTRY_FLAG_COMPILED) == 0:
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' is marked uncompiled", key=variant_key, **ctx)
        if t_backend != bundle_backend:
            raise ShaderPackageError(
                "shader_target",
                f"NVSH entry '{variant_key}' backend {t_backend} != bundle backend {bundle_backend}",
                key=variant_key,
                expected=bundle_backend,
                actual=t_backend,
                **ctx,
            )
        if expected_payload_format is not None and p_fmt != expected_payload_format:
            raise ShaderPackageError(
                "shader_target",
                f"NVSH entry '{variant_key}' payloadFormat {p_fmt} != expected {expected_payload_format}",
                key=variant_key,
                expected=expected_payload_format,
                actual=p_fmt,
                **ctx,
            )
        if (surf not in (SURFACE_DIRECT, SURFACE_OFFSCREEN_FBO)
                or (stage_bit == STAGE_BIT_FRAGMENT and (surf != SURFACE_DIRECT or (flags & (ENTRY_FLAG_FIXUP_CLIPSPACE | ENTRY_FLAG_FLIP_VERT_Y))))):
            raise ShaderPackageError("shader_target", f"Invalid surfaceKind/flags in NVSH entry '{variant_key}'", key=variant_key, **ctx)
        if t_backend != RHI_BACKEND_WEBGL2 and (flags & (ENTRY_FLAG_FIXUP_CLIPSPACE | ENTRY_FLAG_FLIP_VERT_Y)):
            raise ShaderPackageError("shader_target", "Non-ESSL stage carries GL flags", key=variant_key, **ctx)
        if u_start > uniform_count or u_len > (uniform_count - u_start):
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' uniform remap range out of bounds", key=variant_key, **ctx)
        if s_start > sampler_count or s_len > (sampler_count - s_start):
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' sampler remap range out of bounds", key=variant_key, **ctx)
        if t_backend == RHI_BACKEND_WEBGL2:
            if u_len != ubo_cnt or s_len != samp_cnt:
                raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' WebGL2 remap counts disagree with entry header", key=variant_key, **ctx)
            seen_u_gb: set[tuple[int, int]] = set()
            seen_u_idx: set[int] = set()
            seen_u_names: set[str] = set()
            for grp, bnd, uidx, bname in uniform_remaps[u_start : u_start + u_len]:
                if grp >= 4 or bnd >= 16 or (grp, bnd) in seen_u_gb or uidx in seen_u_idx or bname in seen_u_names:
                    raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' invalid or duplicate uniform remap", key=variant_key, **ctx)
                seen_u_gb.add((grp, bnd))
                seen_u_idx.add(uidx)
                seen_u_names.add(bname)
            seen_s_units: set[int] = set()
            seen_s_pairs: set[tuple[int, int, int, int]] = set()
            seen_s_names: set[str] = set()
            for ig, ib, sg, sb, unit, uname in sampler_remaps[s_start : s_start + s_len]:
                if (
                    ig >= 4 or ib >= 16 or sg >= 4 or sb >= 16
                    or unit in seen_s_units or (ig, ib, sg, sb) in seen_s_pairs
                    or uname in seen_s_names or uname in seen_u_names
                ):
                    raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' invalid or duplicate sampler remap", key=variant_key, **ctx)
                seen_s_units.add(unit)
                seen_s_pairs.add((ig, ib, sg, sb))
                seen_s_names.add(uname)
        if payload_off < payload_region_off or payload_off > size or payload_len > (size - payload_off):
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' payload offset/size out of bounds", key=variant_key, **ctx)
        if p_fmt in (PAYLOAD_FMT_SPIRV13, PAYLOAD_FMT_DXIL) and (payload_off % 4) != 0:
            raise ShaderPackageError("shader_stage", f"NVSH entry '{variant_key}' payload offset not 4-byte aligned", key=variant_key, **ctx)

        payload_bytes = raw[payload_off : payload_off + payload_len]
        _validate_nvsh_payload(t_backend, p_fmt, stage_bit, payload_bytes, entry_point, ctx={**ctx, "key": variant_key})
        cache_key = (payload_off, payload_len)
        actual_payload_sha = payload_sha_cache.get(cache_key)
        if actual_payload_sha is None:
            actual_payload_sha = hashlib.sha256(payload_bytes).digest()
            payload_sha_cache[cache_key] = actual_payload_sha
        if actual_payload_sha != payload_sha:
            raise ShaderPackageError(
                "shader_stage",
                f"NVSH entry '{variant_key}' payload SHA-256 mismatch",
                key=variant_key,
                expected=payload_sha.hex(),
                actual=actual_payload_sha.hex(),
                **ctx,
            )
        expected_vh64 = _compute_nvsh_variant_hash64(
            shader_id, variant_key, entry_point, stage_bit, t_backend, p_fmt, surf, layout_sha, payload_sha
        )
        if vhash64 != expected_vh64:
            raise ShaderPackageError(
                "shader_stage",
                f"NVSH entry '{variant_key}' variantHash64 mismatch",
                key=variant_key,
                expected=expected_vh64,
                actual=vhash64,
                **ctx,
            )

        rec = {
            "shaderId": shader_id,
            "variantKey": variant_key,
            "entryPoint": entry_point,
            "stage": "vertex" if stage_bit == STAGE_BIT_VERTEX else "fragment",
            "targetBackend": t_backend,
            "payloadFormat": p_fmt,
            "outputOrientation": "Direct" if surf == SURFACE_DIRECT else "OffscreenFbo",
            "fixupClipspace": bool(flags & ENTRY_FLAG_FIXUP_CLIPSPACE),
            "flipVertY": bool(flags & ENTRY_FLAG_FLIP_VERT_Y),
            "samplerSlotCount": samp_cnt,
            "uniformBlockCount": ubo_cnt,
            "vertexAttributeCount": vattr_cnt,
            "payloadSha256": payload_sha.hex(),
            "reflectionSha256": refl_sha.hex(),
            "layoutSha256": layout_sha.hex(),
            "uniformBlocks": uniform_remaps[u_start : u_start + u_len],
            "combinedSamplers": sampler_remaps[s_start : s_start + s_len],
            "payloadSize": payload_len,
        }
        if variant_key in entries_by_key:
            raise ShaderPackageError("shader_stage", f"Duplicate variantKey '{variant_key}' inside NVSH bundle", key=variant_key, **ctx)
        entries_by_key[variant_key] = rec
        entries_list.append(rec)

    return {
        "version": version,
        "bundleBackend": bundle_backend,
        "bundleSha256": stored_sha.hex(),
        "entries": entries_list,
        "entriesByKey": entries_by_key,
    }


def _validate_ubo_members(
    members: Any,
    byte_size: int,
    *,
    field: str,
    ctx: dict[str, Any],
) -> None:
    if type(members) is not list:
        raise ShaderPackageError("shader_schema", f"{field} must be a list", field=field, **ctx)
    seen_names: set[str] = set()
    prev_offset = -1
    prev_end = 0
    for idx, mem in enumerate(members):
        mfield = f"{field}[{idx}]"
        if type(mem) is not list or len(mem) != 10:
            raise ShaderPackageError("shader_schema", f"{mfield} must be a 10-element member tuple", field=mfield, **ctx)
        name, scalar, rows, cols, offset, msize, count, arr_stride, mat_stride, row_major = mem
        _check_clean_utf8_string(name, allow_empty=False, code="shader_schema", field=f"{mfield}[0]", ctx=ctx)
        if name in seen_names:
            raise ShaderPackageError("shader_stage", f"Duplicate UBO member name '{name}'", field=mfield, **ctx)
        seen_names.add(name)
        if scalar not in ("f32", "i32", "u32"):
            raise ShaderPackageError("shader_schema", f"Invalid UBO member scalar '{scalar}'", field=f"{mfield}[1]", **ctx)
        if not (_is_uint32(rows) and 1 <= rows <= 4):
            raise ShaderPackageError("shader_schema", f"Invalid UBO member rows {rows}", field=f"{mfield}[2]", **ctx)
        if not (_is_uint32(cols) and 1 <= cols <= 4):
            raise ShaderPackageError("shader_schema", f"Invalid UBO member columns {cols}", field=f"{mfield}[3]", **ctx)
        if not _is_uint32(offset) or not _is_uint32(msize) or msize == 0:
            raise ShaderPackageError("shader_stage", f"Invalid UBO member offset/size", field=mfield, **ctx)
        if not _is_uint32(count) or count < 1:
            raise ShaderPackageError("shader_stage", f"Invalid UBO member count {count}", field=f"{mfield}[6]", **ctx)
        if not _is_uint32(arr_stride) or not _is_uint32(mat_stride) or type(row_major) is not bool:
            raise ShaderPackageError("shader_schema", f"Invalid UBO member stride/rowMajor", field=mfield, **ctx)
        if count == 1 and arr_stride != 0:
            raise ShaderPackageError("shader_stage", f"Non-array UBO member '{name}' must have arrayStride=0", field=mfield, **ctx)
        if count > 1 and arr_stride < 4 * rows:
            raise ShaderPackageError("shader_stage", f"Array UBO member '{name}' arrayStride too small", field=mfield, **ctx)
        if cols == 1:
            if mat_stride != 0 or row_major is not False:
                raise ShaderPackageError("shader_stage", f"Non-matrix UBO member '{name}' must have matrixStride=0, rowMajor=false", field=mfield, **ctx)
            elem_min = 4 * rows
        else:
            vec_len = cols if row_major else rows
            vec_cnt = rows if row_major else cols
            if mat_stride < 4 * vec_len:
                raise ShaderPackageError("shader_stage", f"Matrix UBO member '{name}' matrixStride too small", field=mfield, **ctx)
            elem_min = (vec_cnt - 1) * mat_stride + 4 * vec_len
        min_total = elem_min if count == 1 else (count - 1) * arr_stride + elem_min
        if msize < min_total:
            raise ShaderPackageError(
                "shader_stage",
                f"UBO member '{name}' size {msize} < minimum required {min_total}",
                field=mfield,
                expected=min_total,
                actual=msize,
                **ctx,
            )
        if offset < prev_offset or offset < prev_end:
            raise ShaderPackageError("shader_stage", f"UBO member '{name}' overlaps or is out of offset order", field=mfield, **ctx)
        if offset + msize > byte_size:
            raise ShaderPackageError(
                "shader_stage",
                f"UBO member '{name}' exceeds block byteSize ({offset}+{msize} > {byte_size})",
                field=mfield,
                **ctx,
            )
        prev_offset = offset
        prev_end = offset + msize


def validate_stage_reflection(
    reflection: Any,
    *,
    stage: str,
    is_essl: bool,
    is_metal: bool,
    field: str = "reflection",
    ctx: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Validate stage reflection structure per SHADER_PACKAGE.md §3."""
    c = ctx or {}
    refl = _check_exact_keys(reflection, REFLECTION_KEYS_V2, code="shader_schema", field=field, ctx=c)
    layout = _check_exact_keys(refl["layout"], LAYOUT_KEYS_V2, code="shader_schema", field=f"{field}.layout", ctx=c)

    # 1. inputs
    inputs = layout["inputs"]
    if type(inputs) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.layout.inputs must be a list", field=f"{field}.layout.inputs", **c)
    if stage == "fragment" and inputs:
        raise ShaderPackageError("shader_stage", "Fragment stage reflection.layout.inputs must be empty", field=f"{field}.layout.inputs", **c)
    prev_loc = -1
    for i, item in enumerate(inputs):
        if type(item) is not list or len(item) != 3:
            raise ShaderPackageError("shader_schema", f"{field}.layout.inputs[{i}] must be [location,scalar,components]", field=f"{field}.layout.inputs[{i}]", **c)
        loc, scalar, comps = item
        if not (_is_uint32(loc) and 0 <= loc <= 15) or scalar not in ("f32", "u32") or not (_is_uint32(comps) and 1 <= comps <= 4):
            raise ShaderPackageError("shader_stage", f"Invalid VS input descriptor {item}", field=f"{field}.layout.inputs[{i}]", **c)
        if loc <= prev_loc:
            raise ShaderPackageError("shader_schema", f"VS inputs must be strictly ascending by location", field=f"{field}.layout.inputs[{i}]", **c)
        prev_loc = loc

    # 2. resources
    resources = layout["resources"]
    if type(resources) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.layout.resources must be a list", field=f"{field}.layout.resources", **c)
    res_map: dict[tuple[int, int], tuple[str, int, Any]] = {}
    prev_gb: tuple[int, int] | None = None
    for i, item in enumerate(resources):
        rfield = f"{field}.layout.resources[{i}]"
        if type(item) is not list or len(item) != 5:
            raise ShaderPackageError("shader_schema", f"{rfield} must be [group,binding,kind,byteSize,members]", field=rfield, **c)
        grp, bnd, kind, byte_size, members = item
        if not (_is_uint32(grp) and 0 <= grp <= 3) or not (_is_uint32(bnd) and 0 <= bnd <= 15):
            raise ShaderPackageError("shader_stage", f"Resource group/binding out of range ({grp},{bnd})", field=rfield, **c)
        if kind not in ("buffer", "texture", "sampler"):
            raise ShaderPackageError("shader_stage", f"Unsupported resource kind '{kind}'", field=rfield, **c)
        if not _is_uint32(byte_size):
            raise ShaderPackageError("shader_schema", f"Resource byteSize must be uint32", field=rfield, **c)
        gb = (grp, bnd)
        if prev_gb is not None and gb <= prev_gb:
            raise ShaderPackageError("shader_schema", "resources must be strictly ascending by (group, binding)", field=rfield, **c)
        prev_gb = gb
        if kind == "buffer":
            if byte_size == 0:
                raise ShaderPackageError("shader_stage", f"Buffer resource ({grp},{bnd}) byteSize must be > 0", field=rfield, **c)
            _validate_ubo_members(members, byte_size, field=f"{rfield}[4]", ctx=c)
        else:
            if byte_size != 0 or members != []:
                raise ShaderPackageError("shader_stage", f"Resource '{kind}' ({grp},{bnd}) must have byteSize=0 and members=[]", field=rfield, **c)
        res_map[gb] = (kind, byte_size, members)

    # 3. blocks
    blocks = refl["blocks"]
    if type(blocks) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.blocks must be a list", field=f"{field}.blocks", **c)
    prev_blk: tuple[int, int] | None = None
    for i, item in enumerate(blocks):
        bfield = f"{field}.blocks[{i}]"
        if type(item) is not list or len(item) != 4:
            raise ShaderPackageError("shader_schema", f"{bfield} must be [group,binding,name,mayOptimize]", field=bfield, **c)
        grp, bnd, name, may_opt = item
        if not _is_uint32(grp) or not _is_uint32(bnd) or type(may_opt) is not bool:
            raise ShaderPackageError("shader_schema", f"Invalid block tuple in {bfield}", field=bfield, **c)
        _check_clean_utf8_string(name, allow_empty=False, code="shader_schema", field=f"{bfield}[2]", ctx=c)
        gb = (grp, bnd)
        if prev_blk is not None and gb <= prev_blk:
            raise ShaderPackageError("shader_schema", "blocks must be strictly ascending by (group, binding)", field=bfield, **c)
        prev_blk = gb
        if gb not in res_map or res_map[gb][0] != "buffer":
            raise ShaderPackageError("shader_stage", f"Block ({grp},{bnd}) does not reference a buffer resource", field=bfield, **c)

    # 4. pairs
    pairs = refl["pairs"]
    if type(pairs) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.pairs must be a list", field=f"{field}.pairs", **c)
    prev_pair: tuple[int, int, int, int] | None = None
    for i, item in enumerate(pairs):
        pfield = f"{field}.pairs[{i}]"
        if type(item) is not list or len(item) != 6:
            raise ShaderPackageError("shader_schema", f"{pfield} must be [ig,ib,sg,sb,name,mayOptimize]", field=pfield, **c)
        ig, ib, sg, sb, name, may_opt = item
        if not (_is_uint32(ig) and _is_uint32(ib) and _is_uint32(sg) and _is_uint32(sb)) or type(may_opt) is not bool:
            raise ShaderPackageError("shader_schema", f"Invalid pair tuple in {pfield}", field=pfield, **c)
        _check_clean_utf8_string(name, allow_empty=not is_essl, code="shader_schema", field=f"{pfield}[4]", ctx=c)
        if not is_essl and (name != "" or may_opt is not False):
            raise ShaderPackageError("shader_stage", f"Non-ESSL pair must use name='' and mayOptimize=false", field=pfield, **c)
        pk = (ig, ib, sg, sb)
        if prev_pair is not None and pk <= prev_pair:
            raise ShaderPackageError("shader_schema", "pairs must be strictly ascending by (ig, ib, sg, sb)", field=pfield, **c)
        prev_pair = pk
        if (ig, ib) not in res_map or res_map[(ig, ib)][0] != "texture":
            raise ShaderPackageError("shader_stage", f"Pair image ({ig},{ib}) does not reference a texture resource", field=pfield, **c)
        if (sg, sb) not in res_map or res_map[(sg, sb)][0] != "sampler":
            raise ShaderPackageError("shader_stage", f"Pair sampler ({sg},{sb}) does not reference a sampler resource", field=pfield, **c)

    # 5. metalBindings
    metal_bindings = refl["metalBindings"]
    if type(metal_bindings) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.metalBindings must be a list", field=f"{field}.metalBindings", **c)
    if not is_metal:
        if metal_bindings:
            raise ShaderPackageError("shader_target", "Non-Metal stage reflection.metalBindings must be empty", field=f"{field}.metalBindings", **c)
    else:
        prev_mb: tuple[int, int, int] | None = None
        seen_mb_gb: set[tuple[int, int]] = set()
        next_slot = {"buffer": 2 if stage == "vertex" else 0, "texture": 0, "sampler": 0}
        for i, item in enumerate(metal_bindings):
            mbfield = f"{field}.metalBindings[{i}]"
            if type(item) is not list or len(item) != 5:
                raise ShaderPackageError("shader_schema", f"{mbfield} must be [group,binding,element,kind,index]", field=mbfield, **c)
            grp, bnd, elem, kind, m_idx = item
            if not (_is_uint32(grp) and _is_uint32(bnd) and _is_uint32(elem) and _is_uint32(m_idx)) or elem != 0:
                raise ShaderPackageError("shader_stage", f"Invalid metalBinding entry in {mbfield}", field=mbfield, **c)
            key3 = (grp, bnd, elem)
            if prev_mb is not None and key3 <= prev_mb:
                raise ShaderPackageError("shader_schema", "metalBindings must be strictly ascending by (group,binding,element)", field=mbfield, **c)
            prev_mb = key3
            if (grp, bnd) not in res_map or type(kind) is not str or res_map[(grp, bnd)][0] != kind:
                raise ShaderPackageError("shader_stage", f"metalBinding ({grp},{bnd}) mismatches resource kind '{kind}'", field=mbfield, **c)
            if m_idx != next_slot[kind] or m_idx >= _METAL_SLOT_LIMITS_BY_KIND[kind]:
                raise ShaderPackageError(
                    "shader_target", f"Noncanonical Metal {stage} {kind} index for ({grp},{bnd})",
                    field=mbfield, expected=next_slot[kind], actual=m_idx, **c,
                )
            next_slot[kind] += 1
            seen_mb_gb.add((grp, bnd))
        if seen_mb_gb != set(res_map.keys()):
            raise ShaderPackageError("shader_stage", "Metal stage must declare a metalBinding for every resource", field=f"{field}.metalBindings", **c)

    return refl


def merge_program_reflection(
    vs_reflection: dict[str, Any],
    fs_reflection: dict[str, Any],
    *,
    is_essl: bool,
    is_metal: bool = False,
    ctx: dict[str, Any] | None = None,
) -> tuple[list[Any], list[Any], dict[str, Any], str]:
    """Independently derive (inputs, materialLayout, mapping, mappingSha256) from VS + FS reflections (SHADER_PACKAGE.md §3)."""
    c = ctx or {}
    inputs = [list(x) for x in vs_reflection["layout"]["inputs"]]

    # 1. Merge resources: shared (group, binding) must be byte-for-byte identical; visibility = bitwise OR.
    merged_res: dict[tuple[int, int], tuple[list[Any], int]] = {}
    for stage_bit, refl in ((STAGE_BIT_VERTEX, vs_reflection), (STAGE_BIT_FRAGMENT, fs_reflection)):
        for res in refl["layout"]["resources"]:
            gb = (int(res[0]), int(res[1]))
            if gb in merged_res:
                existing_res, existing_vis = merged_res[gb]
                if existing_res != res:
                    raise ShaderPackageError(
                        "shader_program",
                        f"Conflicting resource declaration at ({gb[0]},{gb[1]}) across VS and FS",
                        expected=existing_res,
                        actual=res,
                        **c,
                    )
                merged_res[gb] = (existing_res, existing_vis | stage_bit)
            else:
                merged_res[gb] = (list(res), stage_bit)

    material_layout = [[*res, vis] for _, (res, vis) in sorted(merged_res.items())]

    # 2. Merge blocks by (group, binding), renumbering point 0..N-1 in ascending logical order.
    blk_aliases: dict[tuple[int, int], list[list[Any]]] = {}
    essl_block_name_owner: dict[str, tuple[int, int]] = {}
    for stage_bit, refl in ((STAGE_BIT_VERTEX, vs_reflection), (STAGE_BIT_FRAGMENT, fs_reflection)):
        for grp, bnd, name, may_opt in refl["blocks"]:
            gb = (int(grp), int(bnd))
            if is_essl:
                prev_owner = essl_block_name_owner.get(name)
                if prev_owner is not None and prev_owner != gb:
                    raise ShaderPackageError(
                        "shader_program",
                        f"ESSL uniform block name '{name}' maps to conflicting logical bindings {prev_owner} vs {gb}",
                        **c,
                    )
                essl_block_name_owner[name] = gb
            blk_aliases.setdefault(gb, []).append([stage_bit, name, bool(may_opt)])

    merged_blocks: list[list[Any]] = []
    for point, (gb, aliases) in enumerate(sorted(blk_aliases.items())):
        aliases_sorted = sorted(aliases, key=lambda a: a[0])
        merged_blocks.append([gb[0], gb[1], point, aliases_sorted])

    # 3. Merge pairs by (imageGroup, imageBinding, samplerGroup, samplerBinding), renumbering unit 0..M-1.
    pair_aliases: dict[tuple[int, int, int, int], list[list[Any]]] = {}
    essl_pair_name_owner: dict[str, tuple[int, int, int, int]] = {}
    for stage_bit, refl in ((STAGE_BIT_VERTEX, vs_reflection), (STAGE_BIT_FRAGMENT, fs_reflection)):
        for ig, ib, sg, sb, name, may_opt in refl["pairs"]:
            pk = (int(ig), int(ib), int(sg), int(sb))
            if is_essl:
                prev_owner = essl_pair_name_owner.get(name)
                if prev_owner is not None and prev_owner != pk:
                    raise ShaderPackageError(
                        "shader_program",
                        f"ESSL combined sampler name '{name}' maps to conflicting logical pairs {prev_owner} vs {pk}",
                        **c,
                    )
                essl_pair_name_owner[name] = pk
            pair_aliases.setdefault(pk, []).append([stage_bit, name, bool(may_opt)])

    merged_pairs: list[list[Any]] = []
    for unit, (pk, aliases) in enumerate(sorted(pair_aliases.items())):
        aliases_sorted = sorted(aliases, key=lambda a: a[0])
        merged_pairs.append([pk[0], pk[1], pk[2], pk[3], unit, aliases_sorted])

    # 4. Merge metalBindings (VS first, then FS, prepending stageBit).
    merged_metal: list[list[Any]] = []
    if is_metal:
        for stage_bit, refl in ((STAGE_BIT_VERTEX, vs_reflection), (STAGE_BIT_FRAGMENT, fs_reflection)):
            for mb in refl["metalBindings"]:
                merged_metal.append([stage_bit, *mb])

    mapping = {
        "blocks": merged_blocks,
        "metalBindings": merged_metal,
        "pairs": merged_pairs,
    }
    mapping_sha = canonical_sha256_v2(mapping)
    return inputs, material_layout, mapping, mapping_sha


def compute_stage_variant_key(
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
    return canonical_sha256_v2([
        "stage",
        PREWARM_V2_SCHEMA_VERSION,
        target,
        backend_type,
        nvsh_version,
        stage,
        entry_point,
        output_orientation,
        request,
        layout_sha256,
    ])


def compute_program_key(
    *,
    target: str,
    backend_type: str,
    vs_key: str,
    fs_key: str,
    vs_payload_sha256: str,
    fs_payload_sha256: str,
    vs_reflection_sha256: str,
    fs_reflection_sha256: str,
    inputs: list[Any],
    material_layout: list[Any],
    mapping_sha256: str,
    link_options: list[str],
) -> str:
    return canonical_sha256_v2([
        "program",
        PREWARM_V2_SCHEMA_VERSION,
        target,
        backend_type,
        vs_key,
        fs_key,
        vs_payload_sha256,
        fs_payload_sha256,
        vs_reflection_sha256,
        fs_reflection_sha256,
        inputs,
        material_layout,
        mapping_sha256,
        link_options,
    ])


def compute_pipeline_key(
    *,
    program_key: str,
    vertex_layout: dict[str, Any],
    primitive: list[Any],
    depth_stencil: list[Any],
    color_targets: list[Any],
    sample_count: int,
) -> str:
    return canonical_sha256_v2([
        "graphics",
        PREWARM_V2_SCHEMA_VERSION,
        program_key,
        vertex_layout,
        primitive,
        depth_stencil,
        color_targets,
        sample_count,
    ])


def _validate_pipeline_fixed_state(
    *,
    vertex_layout: Any,
    primitive: Any,
    depth_stencil: Any,
    color_targets: Any,
    sample_count: Any,
    program_inputs: list[Any] | None = None,
    field: str = "state",
    ctx: dict[str, Any] | None = None,
) -> None:
    c = ctx or {}
    vl = _check_exact_keys(vertex_layout, VERTEX_LAYOUT_KEYS_V2, code="shader_pipeline", field=f"{field}.vertexLayout", ctx=c)
    buffers = vl["buffers"]
    attrs = vl["attributes"]
    if type(buffers) is not list or type(attrs) is not list:
        raise ShaderPackageError("shader_pipeline", "vertexLayout.buffers and attributes must be lists", field=f"{field}.vertexLayout", **c)

    buf_strides: dict[int, int] = {}
    prev_slot = -1
    for i, b in enumerate(buffers):
        bf = f"{field}.vertexLayout.buffers[{i}]"
        if type(b) is not list or len(b) != 3:
            raise ShaderPackageError("shader_pipeline", f"{bf} must be [slot,stride,perInstance]", field=bf, **c)
        slot, stride, per_inst = b
        if not (_is_uint32(slot) and slot < 8) or not (_is_uint32(stride) and stride > 0) or type(per_inst) is not bool:
            raise ShaderPackageError("shader_pipeline", f"Invalid vertex buffer descriptor {b}", field=bf, **c)
        if slot <= prev_slot:
            raise ShaderPackageError("shader_schema", "vertexLayout.buffers must be strictly ascending by slot", field=bf, **c)
        prev_slot = slot
        buf_strides[slot] = stride

    attr_inputs: list[list[Any]] = []
    slot_ranges: dict[int, list[tuple[int, int, int]]] = {}
    prev_loc = -1
    for i, a in enumerate(attrs):
        af = f"{field}.vertexLayout.attributes[{i}]"
        if type(a) is not list or len(a) != 4:
            raise ShaderPackageError("shader_pipeline", f"{af} must be [location,slot,format,offset]", field=af, **c)
        loc, slot, fmt, off = a
        if not (_is_uint32(loc) and loc < 16) or not _is_uint32(slot) or not _is_uint32(off):
            raise ShaderPackageError("shader_pipeline", f"Invalid vertex attribute numbers {a}", field=af, **c)
        if type(fmt) is not str or fmt not in VERTEX_FORMAT_SPEC:
            raise ShaderPackageError("shader_pipeline", f"Unsupported vertex format '{fmt}'", field=af, actual=fmt, **c)
        if loc <= prev_loc:
            raise ShaderPackageError("shader_schema", "vertexLayout.attributes must be strictly ascending by location", field=af, **c)
        prev_loc = loc
        if slot not in buf_strides:
            raise ShaderPackageError("shader_pipeline", f"Vertex attribute location {loc} references undeclared buffer slot {slot}", field=af, **c)
        scalar, comps, bsize = VERTEX_FORMAT_SPEC[fmt]
        if off + bsize > buf_strides[slot]:
            raise ShaderPackageError(
                "shader_pipeline",
                f"Vertex attribute location {loc} exceeds buffer {slot} stride ({off}+{bsize} > {buf_strides[slot]})",
                field=af,
                **c,
            )
        end_off = off + bsize
        for prev_start, prev_end, prev_attr_loc in slot_ranges.setdefault(slot, []):
            if off < prev_end and prev_start < end_off:
                raise ShaderPackageError(
                    "shader_pipeline",
                    f"Vertex attribute location {loc} ([{off},{end_off})) overlaps location {prev_attr_loc} ([{prev_start},{prev_end})) in buffer slot {slot}",
                    field=af,
                    **c,
                )
        slot_ranges[slot].append((off, end_off, loc))
        attr_inputs.append([loc, scalar, comps])

    if program_inputs is not None and attr_inputs != program_inputs:
        raise ShaderPackageError(
            "shader_pipeline",
            "vertexLayout attributes do not match program VS reflected inputs (scalar/components/location)",
            field=f"{field}.vertexLayout.attributes",
            expected=program_inputs,
            actual=attr_inputs,
            **c,
        )

    if type(primitive) is not list or len(primitive) != 3:
        raise ShaderPackageError("shader_pipeline", "primitive must be [topology,cullMode,frontFace]", field=f"{field}.primitive", **c)
    if (
        type(primitive[0]) is not str or primitive[0] not in VALID_PRIMITIVE_TOPOLOGIES
        or type(primitive[1]) is not str or primitive[1] not in VALID_CULL_MODES
        or type(primitive[2]) is not str or primitive[2] not in VALID_FRONT_FACES
    ):
        raise ShaderPackageError("shader_pipeline", f"Invalid primitive state {primitive}", field=f"{field}.primitive", **c)

    if type(depth_stencil) is not list or len(depth_stencil) != 4:
        raise ShaderPackageError("shader_pipeline", "depthStencil must be [format,depthWriteEnabled,depthCompare,stencilEnabled]", field=f"{field}.depthStencil", **c)
    ds_fmt, ds_write, ds_cmp, ds_stencil = depth_stencil
    if (
        type(ds_fmt) is not str or ds_fmt not in VALID_DEPTH_FORMATS
        or type(ds_write) is not bool
        or type(ds_cmp) is not str or ds_cmp not in VALID_COMPARE_OPS
        or type(ds_stencil) is not bool
    ):
        raise ShaderPackageError("shader_pipeline", f"Invalid depthStencil state {depth_stencil}", field=f"{field}.depthStencil", **c)

    if type(color_targets) is not list or not color_targets or len(color_targets) > 4:
        raise ShaderPackageError("shader_pipeline", "colorTargets must be a non-empty list of 1..4 attachments", field=f"{field}.colorTargets", **c)
    for i, ct in enumerate(color_targets):
        cf = f"{field}.colorTargets[{i}]"
        if type(ct) is not list or len(ct) != 5:
            raise ShaderPackageError("shader_pipeline", f"{cf} must be [format,writeMask,enabled,color,alpha]", field=cf, **c)
        ct_fmt, mask, enabled, color_blend, alpha_blend = ct
        if type(ct_fmt) is not str or ct_fmt not in VALID_COLOR_FORMATS or not (_is_uint32(mask) and mask <= 15) or type(enabled) is not bool:
            raise ShaderPackageError("shader_pipeline", f"Invalid colorTarget {ct}", field=cf, **c)
        for bname, comp in (("color", color_blend), ("alpha", alpha_blend)):
            if type(comp) is not list or len(comp) != 3:
                raise ShaderPackageError("shader_pipeline", f"{cf}.{bname} must be [srcFactor,dstFactor,operation]", field=cf, **c)
            if (
                type(comp[0]) is not str or comp[0] not in VALID_BLEND_FACTORS
                or type(comp[1]) is not str or comp[1] not in VALID_BLEND_FACTORS
                or type(comp[2]) is not str or comp[2] not in VALID_BLEND_OPS
            ):
                raise ShaderPackageError("shader_pipeline", f"Invalid blend component {comp} in {cf}.{bname}", field=cf, **c)
            if not enabled and comp != ["One", "Zero", "Add"]:
                raise ShaderPackageError(
                    "shader_pipeline",
                    f"Disabled blend in {cf}.{bname} must use ['One','Zero','Add']",
                    field=cf,
                    expected=["One", "Zero", "Add"],
                    actual=comp,
                    **c,
                )

    if not (_is_uint32(sample_count) and sample_count >= 1 and sample_count in (1, 2, 4, 8)):
        raise ShaderPackageError("shader_pipeline", f"Invalid sampleCount {sample_count}", field=f"{field}.sampleCount", **c)


def _validate_stage_request(req: Any, *, field: str, ctx: dict[str, Any]) -> dict[str, Any]:
    r = _check_exact_keys(req, REQUEST_KEYS_V2, code="shader_schema", field=field, ctx=ctx)
    _check_clean_utf8_string(r["shaderId"], allow_empty=False, code="shader_schema", field=f"{field}.shaderId", ctx=ctx)
    _check_clean_utf8_string(r["sourceEntry"], allow_empty=False, code="shader_schema", field=f"{field}.sourceEntry", ctx=ctx)

    src = r["source"]
    if type(src) is not list or len(src) != 2:
        raise ShaderPackageError("shader_schema", f"{field}.source must be [path,sha256]", field=f"{field}.source", **ctx)
    src_path = validate_package_rel_path(src[0], code="shader_schema", field=f"{field}.source[0]", ctx=ctx)
    _check_hex64(src[1], code="shader_schema", field=f"{field}.source[1]", ctx=ctx)

    deps = r["dependencies"]
    if type(deps) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.dependencies must be a list", field=f"{field}.dependencies", **ctx)
    prev_dep: bytes | None = None
    for i, d in enumerate(deps):
        if type(d) is not list or len(d) != 2:
            raise ShaderPackageError("shader_schema", f"{field}.dependencies[{i}] must be [path,sha256]", field=f"{field}.dependencies[{i}]", **ctx)
        dp = validate_package_rel_path(d[0], code="shader_schema", field=f"{field}.dependencies[{i}][0]", ctx=ctx)
        if dp == src_path:
            raise ShaderPackageError("shader_schema", f"dependencies must exclude primary source '{src_path}'", field=f"{field}.dependencies[{i}]", **ctx)
        _check_hex64(d[1], code="shader_schema", field=f"{field}.dependencies[{i}][1]", ctx=ctx)
        dp_b = _utf8_key(dp)
        if prev_dep is not None and dp_b <= prev_dep:
            raise ShaderPackageError("shader_schema", "request.dependencies must be strictly ascending by path", field=f"{field}.dependencies[{i}]", **ctx)
        prev_dep = dp_b

    defines = r["defines"]
    if type(defines) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.defines must be a list", field=f"{field}.defines", **ctx)
    prev_def: bytes | None = None
    for i, item in enumerate(defines):
        if type(item) is not list or len(item) != 2:
            raise ShaderPackageError("shader_schema", f"{field}.defines[{i}] must be [name,value]", field=f"{field}.defines[{i}]", **ctx)
        dname = _check_clean_utf8_string(item[0], allow_empty=False, code="shader_schema", field=f"{field}.defines[{i}][0]", ctx=ctx)
        _check_clean_utf8_string(item[1], allow_empty=True, code="shader_schema", field=f"{field}.defines[{i}][1]", ctx=ctx)
        dn_b = _utf8_key(dname)
        if prev_def is not None and dn_b <= prev_def:
            raise ShaderPackageError("shader_schema", "request.defines must be strictly ascending by unique macro name", field=f"{field}.defines[{i}]", **ctx)
        prev_def = dn_b

    tools = r["tools"]
    if type(tools) is not list or not tools:
        raise ShaderPackageError("shader_schema", f"{field}.tools must be a non-empty list", field=f"{field}.tools", **ctx)
    tool_names: set[str] = set()
    prev_tool: bytes | None = None
    for i, t in enumerate(tools):
        if type(t) is not list or len(t) != 3:
            raise ShaderPackageError("shader_schema", f"{field}.tools[{i}] must be [name,version,sha256]", field=f"{field}.tools[{i}]", **ctx)
        tname = _check_clean_utf8_string(t[0], allow_empty=False, code="shader_schema", field=f"{field}.tools[{i}][0]", ctx=ctx)
        _check_clean_utf8_string(t[1], allow_empty=False, code="shader_schema", field=f"{field}.tools[{i}][1]", ctx=ctx)
        _check_hex64(t[2], code="shader_schema", field=f"{field}.tools[{i}][2]", ctx=ctx)
        tn_b = _utf8_key(tname)
        if prev_tool is not None and tn_b <= prev_tool:
            raise ShaderPackageError("shader_schema", "request.tools must be strictly ascending by tool name", field=f"{field}.tools[{i}]", **ctx)
        prev_tool = tn_b
        tool_names.add(tname)

    options = r["options"]
    if type(options) is not list:
        raise ShaderPackageError("shader_schema", f"{field}.options must be a list", field=f"{field}.options", **ctx)
    for i, opt in enumerate(options):
        if type(opt) is not list or len(opt) != 2 or type(opt[1]) is not list:
            raise ShaderPackageError("shader_schema", f"{field}.options[{i}] must be [toolName, args[]]", field=f"{field}.options[{i}]", **ctx)
        tname = _check_clean_utf8_string(opt[0], allow_empty=False, code="shader_schema", field=f"{field}.options[{i}][0]", ctx=ctx)
        if tname not in tool_names:
            raise ShaderPackageError("shader_schema", f"request.options[{i}] references undeclared tool '{tname}'", field=f"{field}.options[{i}]", **ctx)
        for j, arg in enumerate(opt[1]):
            _check_clean_utf8_string(arg, allow_empty=True, code="shader_schema", field=f"{field}.options[{i}][1][{j}]", ctx=ctx)
    return r


def _derive_indices_from_uses(
    uses: list[list[Any]],
    pipelines_by_key: dict[str, dict[str, Any]],
    programs_by_key: dict[str, dict[str, Any]],
) -> tuple[dict[str, list[str]], list[str], list[str]]:
    """Derive canonical (tiers, builtinPipelines, requiredVariants) from validated uses (SHADER_PACKAGE.md §5)."""
    tier_rank = {"bootstrap": 0, "scene": 1, "optional": 2}
    earliest_tier: dict[str, str] = {}
    builtin_set: set[str] = set()

    for source, _mat_id, _pass_id, _scene_id, tier, _k, pkey in uses:
        if pkey not in earliest_tier or tier_rank[tier] < tier_rank[earliest_tier[pkey]]:
            earliest_tier[pkey] = tier
        if source == "builtin":
            builtin_set.add(pkey)

    tiers: dict[str, list[str]] = {"bootstrap": [], "scene": [], "optional": []}
    for pkey, tname in earliest_tier.items():
        tiers[tname].append(pkey)
    for tname in VALID_TIERS_V2:
        tiers[tname].sort(key=_utf8_key)

    builtin_pipelines = sorted(builtin_set, key=_utf8_key)
    req_var_set: set[str] = set()
    for tname in ("bootstrap", "scene"):
        for pkey in tiers[tname]:
            prog = programs_by_key[pipelines_by_key[pkey]["programKey"]]
            req_var_set.add(prog["vs"])
            req_var_set.add(prog["fs"])
    required_variants = sorted(req_var_set, key=_utf8_key)
    return tiers, builtin_pipelines, required_variants


def build_pso_prewarm_v2(
    *,
    target: str,
    backend_type: str,
    build_id: str,
    stages: list[dict[str, Any]],
    programs: list[dict[str, Any]],
    pipelines: list[dict[str, Any]],
    uses: list[list[Any]],
    engine_cache_version: int = PREWARM_V2_ENGINE_CACHE_VERSION,
) -> dict[str, Any]:
    """Assemble, deduplicate, sort, compute derived indices, and validate a canonical pso_prewarm.json v2 document."""
    profile = SHADER_PACKAGE_TARGETS.get((target, backend_type)) if (type(target) is str and type(backend_type) is str) else None
    if profile is None:
        raise ShaderPackageError(
            "shader_target",
            f"Unsupported (target, backendType) pair ({target!r}, {backend_type!r})",
            target=target if type(target) is str else "",
            backend_type=backend_type if type(backend_type) is str else "",
            build_id=build_id if type(build_id) is str else "",
        )
    ctx = {"target": target, "backend_type": backend_type, "build_id": build_id if type(build_id) is str else ""}
    _check_valid_build_id(build_id, ctx=ctx)
    if type(engine_cache_version) is not int or engine_cache_version != PREWARM_V2_ENGINE_CACHE_VERSION:
        raise ShaderPackageError(
            "shader_schema",
            f"engineCacheVersion must be {PREWARM_V2_ENGINE_CACHE_VERSION} (got {engine_cache_version!r})",
            field="engineCacheVersion",
            expected=PREWARM_V2_ENGINE_CACHE_VERSION,
            actual=engine_cache_version,
            **ctx,
        )
    for tname, tval in (("stages", stages), ("programs", programs), ("pipelines", pipelines), ("uses", uses)):
        if type(tval) is not list:
            raise ShaderPackageError("shader_schema", f"{tname} must be a list", field=tname, **ctx)

    def _clone_json_obj(val: Any, label: str) -> dict[str, Any]:
        if type(val) is not dict:
            raise ShaderPackageError("shader_schema", f"{label} must be a JSON object", field=label, **ctx)
        try:
            cloned = json.loads(
                canonical_json_v2_bytes(val).decode("utf-8"),
                object_pairs_hook=_reject_dup_keys,
                parse_constant=_reject_json_constant,
            )
        except (TypeError, ValueError, RecursionError) as exc:
            raise ShaderPackageError("shader_schema", f"Non-canonical value in {label}: {exc}", field=label, **ctx) from exc
        return cloned

    # Deduplicate stages by variantKey, aborting on conflicting payloads or reflection for same key.
    required_stage_in = frozenset({"stage", "entryPoint", "outputOrientation", "bundlePath", "payloadSha256", "request", "reflection"})
    stages_by_key: dict[str, dict[str, Any]] = {}
    for idx_s, st in enumerate(stages):
        sfield = f"stages[{idx_s}]"
        st_copy = _clone_json_obj(st, sfield)
        unknown_s = sorted(set(st_copy.keys()) - STAGE_KEYS_V2)
        missing_s = sorted(required_stage_in - set(st_copy.keys()))
        if unknown_s or missing_s:
            raise ShaderPackageError("shader_schema", f"{sfield} key mismatch (missing={missing_s}, unknown={unknown_s})", field=sfield, **ctx)
        stage_name = st_copy["stage"]
        if type(stage_name) is not str or stage_name not in VALID_STAGES_V2:
            raise ShaderPackageError("shader_stage", f"Invalid stage '{stage_name}'", field=f"{sfield}.stage", **ctx)
        entry_pt = _check_clean_utf8_string(st_copy["entryPoint"], code="shader_stage", field=f"{sfield}.entryPoint", ctx=ctx)
        if profile["essl"] and entry_pt != "main":
            raise ShaderPackageError("shader_stage", f"ESSL stage entryPoint must be 'main' (got '{entry_pt}')", field=f"{sfield}.entryPoint", **ctx)
        orient = st_copy["outputOrientation"]
        if type(orient) is not str or orient not in VALID_ORIENTATIONS_V2:
            raise ShaderPackageError("shader_target", f"Invalid outputOrientation '{orient}'", field=f"{sfield}.outputOrientation", **ctx)
        if stage_name == "fragment" and orient != "Direct":
            raise ShaderPackageError("shader_target", "Fragment stage outputOrientation must be 'Direct'", field=f"{sfield}.outputOrientation", **ctx)
        refl = validate_stage_reflection(
            st_copy["reflection"],
            stage=stage_name,
            is_essl=profile["essl"],
            is_metal=profile["metal"],
            field=f"{sfield}.reflection",
            ctx=ctx,
        )
        layout_sha = canonical_sha256_v2(refl["layout"])
        refl_sha = canonical_sha256_v2(refl)
        req = _validate_stage_request(st_copy["request"], field=f"{sfield}.request", ctx=ctx)
        vkey = compute_stage_variant_key(
            target=target,
            backend_type=backend_type,
            nvsh_version=profile["nvshVersion"],
            stage=stage_name,
            entry_point=entry_pt,
            output_orientation=orient,
            request=req,
            layout_sha256=layout_sha,
        )
        norm_st = {
            "variantKey": vkey,
            "stage": stage_name,
            "entryPoint": entry_pt,
            "outputOrientation": orient,
            "bundlePath": validate_package_rel_path(st_copy["bundlePath"], code="shader_artifact", field=f"{sfield}.bundlePath", ctx=ctx),
            "nvshVersion": profile["nvshVersion"],
            "payloadSha256": _check_hex64(st_copy["payloadSha256"], code="shader_stage", field=f"{sfield}.payloadSha256", ctx=ctx),
            "layoutSha256": layout_sha,
            "reflectionSha256": refl_sha,
            "request": req,
            "reflection": refl,
        }
        for name in ("variantKey", "layoutSha256", "reflectionSha256", "nvshVersion"):
            if name in st_copy and (type(st_copy[name]) is not type(norm_st[name]) or st_copy[name] != norm_st[name]):
                raise ShaderPackageError("shader_stage", f"Stage {name} disagrees with the target or reflection",
                                         field=name, expected=norm_st[name], actual=st_copy[name], **ctx)
        if vkey in stages_by_key:
            if stages_by_key[vkey] != norm_st:
                raise ShaderPackageError(
                    "shader_stage",
                    f"Conflicting stage records share identical variantKey '{vkey}'",
                    key=vkey,
                    **ctx,
                )
        else:
            stages_by_key[vkey] = norm_st

    # Build & deduplicate programs from VS+FS reflections.
    programs_by_key: dict[str, dict[str, Any]] = {}
    for idx_p, pr_raw in enumerate(programs):
        pfield = f"programs[{idx_p}]"
        pr = _clone_json_obj(pr_raw, pfield)
        unknown_p = sorted(set(pr.keys()) - PROGRAM_KEYS_V2)
        missing_p = sorted({"vs", "fs"} - set(pr.keys()))
        if unknown_p or missing_p:
            raise ShaderPackageError("shader_schema", f"{pfield} key mismatch (missing={missing_p}, unknown={unknown_p})", field=pfield, **ctx)
        vs_key = _check_hex64(pr["vs"], code="shader_program", field=f"{pfield}.vs", ctx=ctx)
        fs_key = _check_hex64(pr["fs"], code="shader_program", field=f"{pfield}.fs", ctx=ctx)
        if vs_key not in stages_by_key or fs_key not in stages_by_key:
            raise ShaderPackageError("shader_program", f"Program references missing stage (vs={vs_key}, fs={fs_key})", field=pfield, **ctx)
        vs_rec = stages_by_key[vs_key]
        fs_rec = stages_by_key[fs_key]
        if vs_rec["stage"] != "vertex" or fs_rec["stage"] != "fragment":
            raise ShaderPackageError("shader_program", "Program vs/fs stage roles mismatch", field=pfield, **ctx)
        raw_lo = pr.get("linkOptions", [])
        if type(raw_lo) is not list or raw_lo:
            raise ShaderPackageError("shader_program", "v2 first edition requires linkOptions=[]", field=f"{pfield}.linkOptions", **ctx)
        link_opts: list[str] = []
        inputs, mat_layout, mapping, mapping_sha = merge_program_reflection(
            vs_rec["reflection"], fs_rec["reflection"], is_essl=profile["essl"], is_metal=profile["metal"], ctx=ctx
        )
        pkey = compute_program_key(
            target=target,
            backend_type=backend_type,
            vs_key=vs_key,
            fs_key=fs_key,
            vs_payload_sha256=vs_rec["payloadSha256"],
            fs_payload_sha256=fs_rec["payloadSha256"],
            vs_reflection_sha256=vs_rec["reflectionSha256"],
            fs_reflection_sha256=fs_rec["reflectionSha256"],
            inputs=inputs,
            material_layout=mat_layout,
            mapping_sha256=mapping_sha,
            link_options=link_opts,
        )
        norm_pr = {
            "programKey": pkey,
            "vs": vs_key,
            "fs": fs_key,
            "inputs": inputs,
            "materialLayout": mat_layout,
            "mapping": mapping,
            "mappingSha256": mapping_sha,
            "linkOptions": link_opts,
        }
        for name in ("programKey", "inputs", "materialLayout", "mapping", "mappingSha256"):
            if name in pr and (type(pr[name]) is not type(norm_pr[name]) or pr[name] != norm_pr[name]):
                raise ShaderPackageError(
                    "shader_program",
                    f"Program {name} disagrees with derived value",
                    field=name,
                    expected=norm_pr[name],
                    actual=pr[name],
                    **ctx,
                )
        if pkey in programs_by_key and programs_by_key[pkey] != norm_pr:
            raise ShaderPackageError("shader_program", f"Conflicting program records share programKey '{pkey}'", key=pkey, **ctx)
        programs_by_key[pkey] = norm_pr

    # Build & deduplicate pipelines.
    required_pl_in = frozenset({"programKey", "vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount"})
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    for idx_pl, pl_raw in enumerate(pipelines):
        plfield = f"pipelines[{idx_pl}]"
        pl = _clone_json_obj(pl_raw, plfield)
        unknown_pl = sorted(set(pl.keys()) - PIPELINE_KEYS_V2)
        missing_pl = sorted(required_pl_in - set(pl.keys()))
        if unknown_pl or missing_pl:
            raise ShaderPackageError("shader_schema", f"{plfield} key mismatch (missing={missing_pl}, unknown={unknown_pl})", field=plfield, **ctx)
        prog_key = _check_hex64(pl["programKey"], code="shader_pipeline", field=f"{plfield}.programKey", ctx=ctx)
        if prog_key not in programs_by_key:
            raise ShaderPackageError("shader_pipeline", f"Pipeline references missing programKey '{prog_key}'", field=plfield, **ctx)
        _validate_pipeline_fixed_state(
            vertex_layout=pl["vertexLayout"],
            primitive=pl["primitive"],
            depth_stencil=pl["depthStencil"],
            color_targets=pl["colorTargets"],
            sample_count=pl["sampleCount"],
            program_inputs=programs_by_key[prog_key]["inputs"],
            field=plfield,
            ctx=ctx,
        )
        pl_key = compute_pipeline_key(
            program_key=prog_key,
            vertex_layout=pl["vertexLayout"],
            primitive=pl["primitive"],
            depth_stencil=pl["depthStencil"],
            color_targets=pl["colorTargets"],
            sample_count=pl["sampleCount"],
        )
        if "pipelineKey" in pl and (type(pl["pipelineKey"]) is not str or pl["pipelineKey"] != pl_key):
            raise ShaderPackageError(
                "shader_pipeline",
                f"Pipeline pipelineKey disagrees with derived value",
                field="pipelineKey",
                expected=pl_key,
                actual=pl["pipelineKey"],
                **ctx,
            )
        norm_pl = {
            "pipelineKey": pl_key,
            "programKey": prog_key,
            "vertexLayout": pl["vertexLayout"],
            "primitive": pl["primitive"],
            "depthStencil": pl["depthStencil"],
            "colorTargets": pl["colorTargets"],
            "sampleCount": pl["sampleCount"],
        }
        if pl_key in pipelines_by_key and pipelines_by_key[pl_key] != norm_pl:
            raise ShaderPackageError("shader_pipeline", f"Conflicting pipeline records share pipelineKey '{pl_key}'", key=pl_key, **ctx)
        pipelines_by_key[pl_key] = norm_pl

    # Deduplicate & sort uses.
    unique_uses_map: dict[tuple[Any, ...], list[Any]] = {}
    for idx_u, u in enumerate(uses):
        ufield = f"uses[{idx_u}]"
        if type(u) is not list or len(u) != 7:
            raise ShaderPackageError("shader_schema", "Each use entry must be a 7-element tuple", field=ufield, **ctx)
        source, mat_id, pass_id, scene_id, tier, k_val, pl_key = u
        if type(source) is not str or source not in VALID_USE_SOURCES:
            raise ShaderPackageError("shader_schema", f"Invalid use source '{source}'", field=f"{ufield}[0]", **ctx)
        _check_clean_utf8_string(mat_id, allow_empty=False, code="shader_schema", field=f"{ufield}[1]", ctx=ctx)
        _check_clean_utf8_string(pass_id, allow_empty=False, code="shader_schema", field=f"{ufield}[2]", ctx=ctx)
        _check_clean_utf8_string(scene_id, allow_empty=True, code="shader_schema", field=f"{ufield}[3]", ctx=ctx)
        if type(tier) is not str or tier not in VALID_TIER_SET_V2:
            raise ShaderPackageError("shader_coverage", f"Invalid use tier '{tier}'", field=f"{ufield}[4]", **ctx)
        if not _is_uint32(k_val) or k_val not in VALID_SLOT_AXES:
            raise ShaderPackageError("shader_schema", f"Invalid use slot count k={k_val!r}", field=f"{ufield}[5]", **ctx)
        _check_hex64(pl_key, code="shader_coverage", field=f"{ufield}[6]", ctx=ctx)
        if pl_key not in pipelines_by_key:
            raise ShaderPackageError("shader_coverage", f"{ufield} references missing pipelineKey '{pl_key}'", field=ufield, key=pl_key, **ctx)
        key_tuple = (
            _utf8_key(source),
            _utf8_key(mat_id),
            _utf8_key(pass_id),
            _utf8_key(scene_id),
            _utf8_key(tier),
            k_val,
            _utf8_key(pl_key),
        )
        unique_uses_map[key_tuple] = [source, mat_id, pass_id, scene_id, tier, k_val, pl_key]
    sorted_uses = [unique_uses_map[k] for k in sorted(unique_uses_map)]

    tiers, builtin_pipelines, required_variants = _derive_indices_from_uses(sorted_uses, pipelines_by_key, programs_by_key)

    sorted_stages = [stages_by_key[k] for k in sorted(stages_by_key, key=_utf8_key)]
    sorted_programs = [programs_by_key[k] for k in sorted(programs_by_key, key=_utf8_key)]
    sorted_pipelines = [pipelines_by_key[k] for k in sorted(pipelines_by_key, key=_utf8_key)]

    root = {
        "schemaVersion": PREWARM_V2_SCHEMA_VERSION,
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "diskCacheHeader": {
            "backendType": backend_type,
            "buildId": build_id,
            "engineCacheVersion": engine_cache_version,
            "gpuVendorId": None,
            "deviceId": None,
            "driverVersion": None,
        },
        "stages": sorted_stages,
        "programs": sorted_programs,
        "pipelines": sorted_pipelines,
        "uses": sorted_uses,
        "tiers": tiers,
        "builtinPipelines": builtin_pipelines,
        "requiredVariants": required_variants,
        "totalVariants": len(sorted_stages),
    }

    # Self-verify generated canonical bytes via the strict reader before returning.
    raw = canonical_json_v2_bytes(root)
    validate_pso_prewarm_v2(raw, expected_target=target, expected_backend=backend_type, expected_build_id=build_id)
    return root


def _runtime2d_viewport_resource() -> list[Any]:
    # Both builtin vertex stages bind the same std140 camera rows at group 1, binding 0.
    return [1, 0, "buffer", 32, [
        ["viewport", "f32", 4, 1, 0, 16, 1, 0, 0, False],
        ["viewportY", "f32", 4, 1, 16, 16, 1, 0, 0, False],
    ]]


def validate_pso_prewarm_v2(
    raw_bytes: bytes,
    *,
    package_root: Path | None = None,
    expected_target: str | None = None,
    expected_backend: str | None = None,
    expected_build_id: str | None = None,
    manifest_rel_path: str = "",
    expected_min_ios: int | None = None,
    expected_msl: int | None = None,
) -> dict[str, Any]:
    """Strictly parse and validate raw pso_prewarm.json v2 bytes + optional on-disk NVSH files per SHADER_PACKAGE.md."""
    base_ctx = {
        "target": expected_target or "",
        "backend_type": expected_backend or "",
        "build_id": expected_build_id or "",
        "path": manifest_rel_path,
    }
    if not isinstance(raw_bytes, (bytes, bytearray, memoryview)):
        raise ShaderPackageError("shader_artifact", "pso_prewarm.json v2 input must be bytes-like", **base_ctx)
    raw_bytes = bytes(memoryview(raw_bytes).cast("B"))
    if len(raw_bytes) == 0:
        raise ShaderPackageError("shader_artifact", "Empty pso_prewarm.json v2 file", **base_ctx)
    if len(raw_bytes) > MAX_PREWARM_V2_BYTES:
        raise ShaderPackageError(
            "shader_artifact",
            f"pso_prewarm.json v2 exceeds 4 MiB limit ({len(raw_bytes)} bytes)",
            expected=MAX_PREWARM_V2_BYTES,
            actual=len(raw_bytes),
            **base_ctx,
        )
    if raw_bytes.startswith(b"\xef\xbb\xbf"):
        raise ShaderPackageError("shader_schema", "pso_prewarm.json v2 must not contain UTF-8 BOM", **base_ctx)

    try:
        text = raw_bytes.decode("utf-8")
        root = json.loads(text, object_pairs_hook=_reject_dup_keys, parse_constant=_reject_json_constant)
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError, RecursionError) as exc:
        raise ShaderPackageError("shader_schema", f"Malformed pso_prewarm.json v2 JSON: {exc}", **base_ctx) from exc

    # Reject non-canonical JSON bytes (whitespace, trailing newline, unsorted keys, bad escapes).
    try:
        canonical_reencoded = canonical_json_v2_bytes(root)
    except (TypeError, ValueError, RecursionError) as exc:
        raise ShaderPackageError("shader_schema", f"Non-canonical JSON value in pso_prewarm.json v2: {exc}", **base_ctx) from exc
    if raw_bytes != canonical_reencoded:
        raise ShaderPackageError("shader_schema", "pso_prewarm.json v2 is not encoded as canonical C(root) bytes", **base_ctx)

    _check_exact_keys(root, ROOT_KEYS_V2, code="shader_schema", field="root", ctx=base_ctx)

    if type(root["schemaVersion"]) is not int or root["schemaVersion"] != PREWARM_V2_SCHEMA_VERSION:
        raise ShaderPackageError(
            "shader_schema",
            f"Unsupported pso_prewarm.json schemaVersion {root['schemaVersion']!r} (expected 2)",
            field="schemaVersion",
            expected=PREWARM_V2_SCHEMA_VERSION,
            actual=root["schemaVersion"],
            **base_ctx,
        )

    target = _check_clean_utf8_string(root["target"], code="shader_schema", field="target", ctx=base_ctx)
    backend_type = _check_clean_utf8_string(root["backendType"], code="shader_schema", field="backendType", ctx=base_ctx)
    build_id = _check_valid_build_id(root["buildId"], field="buildId", ctx=base_ctx)

    ctx = {"target": target, "backend_type": backend_type, "build_id": build_id, "path": manifest_rel_path}

    profile = SHADER_PACKAGE_TARGETS.get((target, backend_type))
    if profile is None:
        raise ShaderPackageError(
            "shader_target", f"Unsupported (target, backendType) ({target!r}, {backend_type!r})", field="target", **ctx
        )
    if expected_target is not None and target != expected_target:
        raise ShaderPackageError(
            "shader_target",
            f"Prewarm target '{target}' disagrees with package target '{expected_target}'",
            field="target",
            expected=expected_target,
            actual=target,
            **ctx,
        )
    if expected_backend is not None and backend_type != expected_backend:
        raise ShaderPackageError(
            "shader_target",
            f"Prewarm backendType '{backend_type}' disagrees with package backend '{expected_backend}'",
            field="backendType",
            expected=expected_backend,
            actual=backend_type,
            **ctx,
        )
    if expected_build_id is not None and build_id != expected_build_id:
        raise ShaderPackageError(
            "shader_target",
            f"Prewarm buildId '{build_id}' disagrees with package buildId '{expected_build_id}'",
            field="buildId",
            expected=expected_build_id,
            actual=build_id,
            **ctx,
        )

    # diskCacheHeader
    dch = _check_exact_keys(root["diskCacheHeader"], DISK_CACHE_KEYS_V2, code="shader_schema", field="diskCacheHeader", ctx=ctx)
    if dch["backendType"] != backend_type:
        raise ShaderPackageError("shader_target", "diskCacheHeader.backendType mismatch", field="diskCacheHeader.backendType", expected=backend_type, actual=dch["backendType"], **ctx)
    if dch["buildId"] != build_id:
        raise ShaderPackageError("shader_target", "diskCacheHeader.buildId mismatch", field="diskCacheHeader.buildId", expected=build_id, actual=dch["buildId"], **ctx)
    if type(dch["engineCacheVersion"]) is not int or dch["engineCacheVersion"] != PREWARM_V2_ENGINE_CACHE_VERSION:
        raise ShaderPackageError(
            "shader_schema",
            f"diskCacheHeader.engineCacheVersion must be {PREWARM_V2_ENGINE_CACHE_VERSION}",
            field="diskCacheHeader.engineCacheVersion",
            expected=PREWARM_V2_ENGINE_CACHE_VERSION,
            actual=dch["engineCacheVersion"],
            **ctx,
        )
    for null_field in ("gpuVendorId", "deviceId", "driverVersion"):
        if dch[null_field] is not None:
            raise ShaderPackageError(
                "shader_schema",
                f"Published diskCacheHeader.{null_field} must be null",
                field=f"diskCacheHeader.{null_field}",
                expected=None,
                actual=dch[null_field],
                **ctx,
            )

    # Table type & size limits
    for tname in ("stages", "programs", "pipelines", "uses", "builtinPipelines", "requiredVariants"):
        if type(root[tname]) is not list:
            raise ShaderPackageError("shader_schema", f"{tname} must be a JSON array", field=tname, **ctx)
    for tname in ("stages", "programs", "pipelines"):
        if len(root[tname]) > MAX_PREWARM_V2_TABLE_ENTRIES:
            raise ShaderPackageError(
                "shader_schema",
                f"{tname} exceeds {MAX_PREWARM_V2_TABLE_ENTRIES} entries ({len(root[tname])})",
                field=tname,
                expected=MAX_PREWARM_V2_TABLE_ENTRIES,
                actual=len(root[tname]),
                **ctx,
            )
    if not _is_uint32(root["totalVariants"]) or root["totalVariants"] != len(root["stages"]):
        raise ShaderPackageError(
            "shader_coverage",
            f"totalVariants ({root['totalVariants']}) != len(stages) ({len(root['stages'])})",
            field="totalVariants",
            expected=len(root["stages"]),
            actual=root["totalVariants"],
            **ctx,
        )

    # 1. Validate stages
    stages_by_key: dict[str, dict[str, Any]] = {}
    nvsh_cache: dict[str, dict[str, Any]] = {}
    prev_stage_key: bytes | None = None
    expected_prefix = f"shaders/{target}/{backend_type}/"

    if manifest_rel_path and manifest_rel_path != expected_prefix + "pso_prewarm.json":
        raise ShaderPackageError("shader_target", "Manifest path does not match target/backend", **ctx)

    for i, st_raw in enumerate(root["stages"]):
        sfield = f"stages[{i}]"
        st = _check_exact_keys(st_raw, STAGE_KEYS_V2, code="shader_schema", field=sfield, ctx=ctx)
        vkey = _check_hex64(st["variantKey"], code="shader_schema", field=f"{sfield}.variantKey", ctx=ctx)
        vk_b = _utf8_key(vkey)
        if prev_stage_key is not None and vk_b <= prev_stage_key:
            raise ShaderPackageError("shader_schema", "stages must be strictly ascending by variantKey", field=sfield, key=vkey, **ctx)
        prev_stage_key = vk_b

        stage = st["stage"]
        if type(stage) is not str or stage not in VALID_STAGES_V2:
            raise ShaderPackageError("shader_stage", f"Invalid stage '{stage}'", field=f"{sfield}.stage", key=vkey, **ctx)
        entry_point = _check_clean_utf8_string(st["entryPoint"], code="shader_stage", field=f"{sfield}.entryPoint", ctx=ctx)
        if profile["essl"] and entry_point != "main":
            raise ShaderPackageError("shader_stage", f"ESSL stage entryPoint must be 'main' (got '{entry_point}')", field=f"{sfield}.entryPoint", key=vkey, **ctx)
        orient = st["outputOrientation"]
        if type(orient) is not str or orient not in VALID_ORIENTATIONS_V2:
            raise ShaderPackageError("shader_target", f"Invalid outputOrientation '{orient}'", field=f"{sfield}.outputOrientation", key=vkey, **ctx)
        if stage == "fragment" and orient != "Direct":
            raise ShaderPackageError("shader_target", "Fragment stage outputOrientation must be 'Direct'", field=f"{sfield}.outputOrientation", key=vkey, **ctx)

        bundle_path = validate_package_rel_path(st["bundlePath"], code="shader_artifact", field=f"{sfield}.bundlePath", ctx=ctx)
        if (not bundle_path.startswith(expected_prefix) or not bundle_path.endswith(".nvsh")
                or "/" in bundle_path[len(expected_prefix):]):
            raise ShaderPackageError(
                "shader_artifact",
                f"Stage bundlePath '{bundle_path}' must live under '{expected_prefix}' and end with '.nvsh'",
                field=f"{sfield}.bundlePath",
                key=vkey,
                **ctx,
            )
        nvsh_ver = st["nvshVersion"]
        if type(nvsh_ver) is not int or nvsh_ver != profile["nvshVersion"]:
            raise ShaderPackageError(
                "shader_target",
                f"Stage nvshVersion {nvsh_ver} != expected {profile['nvshVersion']} for ({target},{backend_type})",
                field=f"{sfield}.nvshVersion",
                key=vkey,
                expected=profile["nvshVersion"],
                actual=nvsh_ver,
                **ctx,
            )

        payload_sha = _check_hex64(st["payloadSha256"], code="shader_stage", field=f"{sfield}.payloadSha256", ctx=ctx)
        layout_sha = _check_hex64(st["layoutSha256"], code="shader_stage", field=f"{sfield}.layoutSha256", ctx=ctx)
        refl_sha = _check_hex64(st["reflectionSha256"], code="shader_stage", field=f"{sfield}.reflectionSha256", ctx=ctx)

        req = _validate_stage_request(st["request"], field=f"{sfield}.request", ctx={**ctx, "key": vkey})
        refl = validate_stage_reflection(
            st["reflection"],
            stage=stage,
            is_essl=profile["essl"],
            is_metal=profile["metal"],
            field=f"{sfield}.reflection",
            ctx={**ctx, "key": vkey},
        )
        # A previous engine can produce a self-consistent package with a single
        # viewport row. Its hashes alone do not establish renderer compatibility.
        if req["shaderId"] in ("Runtime2D.quad.vertex", "Runtime2D.mesh.vertex"):
            if stage != "vertex" or refl["layout"]["resources"] != [_runtime2d_viewport_resource()]:
                raise ShaderPackageError(
                    "shader_stage", "Runtime2D viewport layout changed, re-export from source with this engine",
                    field=f"{sfield}.reflection.layout.resources", key=vkey, **ctx,
                )
        recomp_layout = canonical_sha256_v2(refl["layout"])
        if recomp_layout != layout_sha:
            raise ShaderPackageError(
                "shader_stage",
                f"Stage layoutSha256 mismatch for '{vkey}'",
                field=f"{sfield}.layoutSha256",
                key=vkey,
                expected=recomp_layout,
                actual=layout_sha,
                **ctx,
            )
        recomp_refl = canonical_sha256_v2(refl)
        if recomp_refl != refl_sha:
            raise ShaderPackageError(
                "shader_stage",
                f"Stage reflectionSha256 mismatch for '{vkey}'",
                field=f"{sfield}.reflectionSha256",
                key=vkey,
                expected=recomp_refl,
                actual=refl_sha,
                **ctx,
            )
        recomp_vkey = compute_stage_variant_key(
            target=target,
            backend_type=backend_type,
            nvsh_version=nvsh_ver,
            stage=stage,
            entry_point=entry_point,
            output_orientation=orient,
            request=req,
            layout_sha256=layout_sha,
        )
        if recomp_vkey != vkey:
            raise ShaderPackageError(
                "shader_stage",
                f"Stage variantKey mismatch: expected '{recomp_vkey}', got '{vkey}'",
                field=f"{sfield}.variantKey",
                key=vkey,
                expected=recomp_vkey,
                actual=vkey,
                **ctx,
            )

        # If package_root is provided, verify actual NVSH binary file and stage cross-consistency!
        if package_root is not None:
            resolved_pkg_root = package_root.resolve()
            cur_seg = resolved_pkg_root
            for seg in bundle_path.split("/"):
                cur_seg = cur_seg / seg
                if cur_seg.is_symlink():
                    raise ShaderPackageError(
                        "shader_artifact",
                        f"Symlink NVSH bundle rejected: '{bundle_path}'",
                        field=f"{sfield}.bundlePath",
                        key=vkey,
                        **ctx,
                    )
            nvsh_disk = cur_seg.resolve()
            if not nvsh_disk.is_relative_to(resolved_pkg_root) or not nvsh_disk.is_file():
                raise ShaderPackageError(
                    "shader_artifact",
                    f"Missing or escaped NVSH bundle file '{bundle_path}'",
                    field=f"{sfield}.bundlePath",
                    key=vkey,
                    **ctx,
                )
            if bundle_path not in nvsh_cache:
                nvsh_file_size = nvsh_disk.stat().st_size
                if nvsh_file_size > NVSH_MAX_BUNDLE_BYTES:
                    raise ShaderPackageError(
                        "shader_artifact",
                        f"NVSH bundle '{bundle_path}' exceeds 64 MiB safety cap ({nvsh_file_size} bytes)",
                        field=f"{sfield}.bundlePath",
                        key=vkey,
                        **ctx,
                    )
                info = dict(path=bundle_path, target=target, backend_type=backend_type, build_id=build_id)
                data = nvsh_disk.read_bytes()
                # Select the parser from the trusted profile, never by retrying a failed version.
                if nvsh_ver == 1:
                    nvsh_cache[bundle_path] = verify_nvsh_v1_bytes(
                        data, expected_backend=profile["nvshBackend"],
                        expected_payload_format=profile["payloadFormat"], **info)
                else:
                    from .prewarm_metal import verify_nvsh_v2_bytes
                    nvsh_cache[bundle_path] = verify_nvsh_v2_bytes(
                        data, expected_min_ios=expected_min_ios, expected_msl=expected_msl, **info)
            parsed_nvsh = nvsh_cache[bundle_path]
            nvsh_entry = parsed_nvsh["entriesByKey"].pop(vkey, None)
            if nvsh_entry is None:
                raise ShaderPackageError(
                    "shader_stage",
                    f"Stage variantKey '{vkey}' not found in NVSH bundle '{bundle_path}'",
                    field=sfield,
                    key=vkey,
                    **ctx,
                )
            if (
                (nvsh_ver == 1 and nvsh_entry["shaderId"] != req["shaderId"])
                or nvsh_entry["stage"] != stage
                or nvsh_entry["entryPoint"] != entry_point
                or nvsh_entry["outputOrientation"] != orient
                or nvsh_entry["payloadSha256"] != payload_sha
                or nvsh_entry["layoutSha256"] != layout_sha
                or nvsh_entry["reflectionSha256"] != refl_sha
            ):
                raise ShaderPackageError(
                    "shader_stage",
                    f"Stage '{vkey}' metadata disagrees with NVSH bundle '{bundle_path}'",
                    field=sfield,
                    key=vkey,
                    **ctx,
                )
            if nvsh_ver == 2:
                if nvsh_entry["metalBindings"] != refl["metalBindings"]:
                    raise ShaderPackageError("shader_stage", "Metal bindings disagree with stage reflection",
                                             field=f"{sfield}.reflection.metalBindings", key=vkey, **ctx)
                stages_by_key[vkey] = st
                continue
            if (
                nvsh_entry["vertexAttributeCount"] != len(refl["layout"]["inputs"])
                or nvsh_entry["uniformBlockCount"] != len(refl["blocks"])
                or nvsh_entry["samplerSlotCount"] != len(refl["pairs"])
            ):
                raise ShaderPackageError(
                    "shader_stage",
                    f"Stage '{vkey}' reflection counts disagree with NVSH entry",
                    field=sfield,
                    key=vkey,
                    **ctx,
                )
            if profile["essl"]:
                expected_u_remaps = [(b[0], b[1], idx, b[2]) for idx, b in enumerate(refl["blocks"])]
                expected_s_remaps = [(p[0], p[1], p[2], p[3], idx, p[4]) for idx, p in enumerate(refl["pairs"])]
            else:
                expected_u_remaps = []
                expected_s_remaps = []
            if nvsh_entry["uniformBlocks"] != expected_u_remaps:
                raise ShaderPackageError(
                    "shader_stage",
                    f"Stage '{vkey}' NVSH uniformRemaps disagree with reflection.blocks",
                    field=f"{sfield}.reflection.blocks",
                    key=vkey,
                    expected=expected_u_remaps,
                    actual=nvsh_entry["uniformBlocks"],
                    **ctx,
                )
            if nvsh_entry["combinedSamplers"] != expected_s_remaps:
                raise ShaderPackageError(
                    "shader_stage",
                    f"Stage '{vkey}' NVSH samplerRemaps disagree with reflection.pairs",
                    field=f"{sfield}.reflection.pairs",
                    key=vkey,
                    expected=expected_s_remaps,
                    actual=nvsh_entry["combinedSamplers"],
                    **ctx,
                )
            expected_fixup = bool(profile["essl"] and stage == "vertex")
            expected_flip = bool(profile["essl"] and stage == "vertex" and orient == "OffscreenFbo")
            if nvsh_entry["fixupClipspace"] != expected_fixup or nvsh_entry["flipVertY"] != expected_flip:
                raise ShaderPackageError(
                    "shader_target",
                    f"Stage '{vkey}' orientation flags mismatch (fixup={nvsh_entry['fixupClipspace']}, flip={nvsh_entry['flipVertY']})",
                    field=sfield,
                    key=vkey,
                    **ctx,
                )

        stages_by_key[vkey] = st

    for bundle_path in sorted(nvsh_cache, key=_utf8_key):
        bundle = nvsh_cache[bundle_path]
        if bundle["entriesByKey"]:
            raise ShaderPackageError("shader_coverage", f"Unreferenced stage in NVSH bundle '{bundle_path}'",
                                     key=min(bundle["entriesByKey"], key=_utf8_key), **ctx)

    # 2. Validate programs
    programs_by_key: dict[str, dict[str, Any]] = {}
    prev_prog_key: bytes | None = None
    for i, pr_raw in enumerate(root["programs"]):
        pfield = f"programs[{i}]"
        pr = _check_exact_keys(pr_raw, PROGRAM_KEYS_V2, code="shader_schema", field=pfield, ctx=ctx)
        pkey = _check_hex64(pr["programKey"], code="shader_schema", field=f"{pfield}.programKey", ctx=ctx)
        pk_b = _utf8_key(pkey)
        if prev_prog_key is not None and pk_b <= prev_prog_key:
            raise ShaderPackageError("shader_schema", "programs must be strictly ascending by programKey", field=pfield, key=pkey, **ctx)
        prev_prog_key = pk_b

        vs_key = _check_hex64(pr["vs"], code="shader_program", field=f"{pfield}.vs", ctx=ctx)
        fs_key = _check_hex64(pr["fs"], code="shader_program", field=f"{pfield}.fs", ctx=ctx)
        if vs_key not in stages_by_key or fs_key not in stages_by_key:
            raise ShaderPackageError("shader_program", f"Program '{pkey}' references missing stage", field=pfield, key=pkey, **ctx)
        vs_st = stages_by_key[vs_key]
        fs_st = stages_by_key[fs_key]
        if vs_st["stage"] != "vertex" or fs_st["stage"] != "fragment":
            raise ShaderPackageError("shader_program", f"Program '{pkey}' has swapped/wrong stage kinds", field=pfield, key=pkey, **ctx)

        if pr["linkOptions"] != []:
            raise ShaderPackageError("shader_program", f"Program '{pkey}' linkOptions must be [] in v2", field=f"{pfield}.linkOptions", key=pkey, **ctx)

        _check_exact_keys(pr["mapping"], MAPPING_KEYS_V2, code="shader_program", field=f"{pfield}.mapping", ctx={**ctx, "key": pkey})
        recomp_inputs, recomp_mat_layout, recomp_mapping, recomp_map_sha = merge_program_reflection(
            vs_st["reflection"], fs_st["reflection"], is_essl=profile["essl"], is_metal=profile["metal"], ctx={**ctx, "key": pkey}
        )
        if pr["inputs"] != recomp_inputs:
            raise ShaderPackageError("shader_program", f"Program '{pkey}' inputs != VS reflected inputs", field=f"{pfield}.inputs", key=pkey, **ctx)
        if pr["materialLayout"] != recomp_mat_layout:
            raise ShaderPackageError("shader_program", f"Program '{pkey}' materialLayout disagrees with merged reflections", field=f"{pfield}.materialLayout", key=pkey, **ctx)
        if pr["mapping"] != recomp_mapping:
            raise ShaderPackageError("shader_program", f"Program '{pkey}' mapping disagrees with merged reflections", field=f"{pfield}.mapping", key=pkey, **ctx)
        map_sha = _check_hex64(pr["mappingSha256"], code="shader_program", field=f"{pfield}.mappingSha256", ctx=ctx)
        if map_sha != recomp_map_sha:
            raise ShaderPackageError(
                "shader_program",
                f"Program '{pkey}' mappingSha256 mismatch",
                field=f"{pfield}.mappingSha256",
                key=pkey,
                expected=recomp_map_sha,
                actual=map_sha,
                **ctx,
            )
        recomp_pkey = compute_program_key(
            target=target,
            backend_type=backend_type,
            vs_key=vs_key,
            fs_key=fs_key,
            vs_payload_sha256=vs_st["payloadSha256"],
            fs_payload_sha256=fs_st["payloadSha256"],
            vs_reflection_sha256=vs_st["reflectionSha256"],
            fs_reflection_sha256=fs_st["reflectionSha256"],
            inputs=recomp_inputs,
            material_layout=recomp_mat_layout,
            mapping_sha256=recomp_map_sha,
            link_options=pr["linkOptions"],
        )
        if recomp_pkey != pkey:
            raise ShaderPackageError(
                "shader_program",
                f"Program key mismatch: expected '{recomp_pkey}', got '{pkey}'",
                field=f"{pfield}.programKey",
                key=pkey,
                expected=recomp_pkey,
                actual=pkey,
                **ctx,
            )
        programs_by_key[pkey] = pr

    # 3. Validate pipelines
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    prev_pl_key: bytes | None = None
    for i, pl_raw in enumerate(root["pipelines"]):
        plfield = f"pipelines[{i}]"
        pl = _check_exact_keys(pl_raw, PIPELINE_KEYS_V2, code="shader_schema", field=plfield, ctx=ctx)
        pl_key = _check_hex64(pl["pipelineKey"], code="shader_schema", field=f"{plfield}.pipelineKey", ctx=ctx)
        plk_b = _utf8_key(pl_key)
        if prev_pl_key is not None and plk_b <= prev_pl_key:
            raise ShaderPackageError("shader_schema", "pipelines must be strictly ascending by pipelineKey", field=plfield, key=pl_key, **ctx)
        prev_pl_key = plk_b

        prog_key = _check_hex64(pl["programKey"], code="shader_pipeline", field=f"{plfield}.programKey", ctx=ctx)
        if prog_key not in programs_by_key:
            raise ShaderPackageError("shader_pipeline", f"Pipeline '{pl_key}' references missing programKey '{prog_key}'", field=plfield, key=pl_key, **ctx)

        _validate_pipeline_fixed_state(
            vertex_layout=pl["vertexLayout"],
            primitive=pl["primitive"],
            depth_stencil=pl["depthStencil"],
            color_targets=pl["colorTargets"],
            sample_count=pl["sampleCount"],
            program_inputs=programs_by_key[prog_key]["inputs"],
            field=plfield,
            ctx={**ctx, "key": pl_key},
        )
        recomp_pl_key = compute_pipeline_key(
            program_key=prog_key,
            vertex_layout=pl["vertexLayout"],
            primitive=pl["primitive"],
            depth_stencil=pl["depthStencil"],
            color_targets=pl["colorTargets"],
            sample_count=pl["sampleCount"],
        )
        if recomp_pl_key != pl_key:
            raise ShaderPackageError(
                "shader_pipeline",
                f"Pipeline key mismatch: expected '{recomp_pl_key}', got '{pl_key}'",
                field=f"{plfield}.pipelineKey",
                key=pl_key,
                expected=recomp_pl_key,
                actual=pl_key,
                **ctx,
            )
        pipelines_by_key[pl_key] = pl

    # 4. Validate uses, reachability, uniqueness, and derived indices (tiers, builtinPipelines, requiredVariants).
    uses = root["uses"]
    if not uses:
        raise ShaderPackageError("shader_coverage", "Formal graphics package must contain at least builtin uses", field="uses", **ctx)

    prev_use_sort: tuple[Any, ...] | None = None
    reachable_pipelines: set[str] = set()
    reachable_programs: set[str] = set()
    reachable_stages: set[str] = set()
    has_builtin = False
    use_disambig: dict[tuple[Any, ...], str] = {}

    for i, u in enumerate(uses):
        ufield = f"uses[{i}]"
        if type(u) is not list or len(u) != 7:
            raise ShaderPackageError("shader_schema", f"{ufield} must be 7-element tuple", field=ufield, **ctx)
        source, mat_id, pass_id, scene_id, tier, k_val, pl_key = u
        if type(source) is not str or source not in VALID_USE_SOURCES:
            raise ShaderPackageError("shader_schema", f"Invalid use source '{source}'", field=f"{ufield}[0]", **ctx)
        _check_clean_utf8_string(mat_id, allow_empty=False, code="shader_schema", field=f"{ufield}[1]", ctx=ctx)
        _check_clean_utf8_string(pass_id, allow_empty=False, code="shader_schema", field=f"{ufield}[2]", ctx=ctx)
        _check_clean_utf8_string(scene_id, allow_empty=True, code="shader_schema", field=f"{ufield}[3]", ctx=ctx)
        if type(tier) is not str or tier not in VALID_TIER_SET_V2:
            raise ShaderPackageError("shader_coverage", f"Invalid use tier '{tier}'", field=f"{ufield}[4]", **ctx)
        if tier == "scene" and not scene_id:
            raise ShaderPackageError("shader_coverage", "scene tier use requires non-empty sceneId", field=f"{ufield}[3]", **ctx)
        if tier != "scene" and scene_id != "":
            raise ShaderPackageError("shader_coverage", f"Non-scene tier '{tier}' must have empty sceneId", field=f"{ufield}[3]", **ctx)
        if not _is_uint32(k_val) or k_val not in VALID_SLOT_AXES:
            raise ShaderPackageError("shader_schema", f"Invalid use slot count k={k_val!r}", field=f"{ufield}[5]", **ctx)
        _check_hex64(pl_key, code="shader_coverage", field=f"{ufield}[6]", ctx=ctx)
        if pl_key not in pipelines_by_key:
            raise ShaderPackageError("shader_coverage", f"{ufield} references missing pipelineKey '{pl_key}'", field=ufield, key=pl_key, **ctx)

        sort_key = (
            _utf8_key(source),
            _utf8_key(mat_id),
            _utf8_key(pass_id),
            _utf8_key(scene_id),
            _utf8_key(tier),
            k_val,
            _utf8_key(pl_key),
        )
        if prev_use_sort is not None and sort_key <= prev_use_sort:
            raise ShaderPackageError("shader_schema", "uses must be strictly ascending without duplicates", field=ufield, **ctx)
        prev_use_sort = sort_key

        if source == "builtin":
            has_builtin = True
        elif mat_id.startswith("Runtime2D."):
            raise ShaderPackageError(
                "shader_schema",
                f"Project use '{mat_id}' cannot use reserved builtin prefix 'Runtime2D.'",
                field=f"{ufield}[1]",
                key=pl_key,
                **ctx,
            )
        pl = pipelines_by_key[pl_key]
        pr = programs_by_key[pl["programKey"]]
        vs_st = stages_by_key[pr["vs"]]
        fs_st = stages_by_key[pr["fs"]]
        slot_macro = "NOVA_TEXTURE_SLOTS"
        declared_slots = dict(fs_st["request"]["defines"]).get(slot_macro)
        images = {tuple(pair[:2]) for pair in fs_st["reflection"]["pairs"]}
        if (slot_macro in dict(vs_st["request"]["defines"])
                or declared_slots != (str(k_val) if k_val else None)
                or len(images) < k_val):
            raise ShaderPackageError(
                "shader_coverage", f"{ufield} slot count disagrees with fragment macro or sampled images",
                field=f"{ufield}[5]", key=pl_key, expected=k_val,
                actual={"macro": declared_slots, "images": len(images)}, **ctx,
            )
        reachable_pipelines.add(pl_key)
        reachable_programs.add(pl["programKey"])
        reachable_stages.add(pr["vs"])
        reachable_stages.add(pr["fs"])

        attachments_sig = canonical_json_v2_bytes(
            [[ct[0] for ct in pl["colorTargets"]], pl["depthStencil"][0], pl["sampleCount"]]
        )
        disambig_key = (source, mat_id, pass_id, vs_st["outputOrientation"], attachments_sig, k_val)
        if disambig_key in use_disambig and use_disambig[disambig_key] != pl_key:
            raise ShaderPackageError(
                "shader_coverage",
                f"Ambiguous use ({mat_id}/{pass_id}, orientation={vs_st['outputOrientation']}, k={k_val}) maps to multiple pipelines",
                field=ufield,
                key=pl_key,
                **ctx,
            )
        use_disambig[disambig_key] = pl_key

    if not has_builtin:
        raise ShaderPackageError("shader_coverage", "Formal graphics package requires at least one builtin use", field="uses", **ctx)
    if reachable_pipelines != set(pipelines_by_key.keys()):
        raise ShaderPackageError("shader_coverage", "Unreachable pipeline record in pipelines table", field="pipelines", **ctx)
    if reachable_programs != set(programs_by_key.keys()):
        raise ShaderPackageError("shader_coverage", "Unreachable program record in programs table", field="programs", **ctx)
    if reachable_stages != set(stages_by_key.keys()):
        raise ShaderPackageError("shader_coverage", "Unreachable stage record in stages table", field="stages", **ctx)

    # A self-consistent older package can still omit blends or assign a different
    # pipeline to a builtin. Validate engine uses separately from project passes.
    if target == "web" and manifest_rel_path:
        declarations = {row["materialId"]: row for row in read_builtin_passes()}
        for source, material, pass_id, scene, tier, slots, key in root["uses"]:
            if source != "builtin":
                continue
            row = declarations.pop(material, None)
            pipeline = pipelines_by_key[key]
            program = programs_by_key[pipeline["programKey"]]
            vs = stages_by_key[program["vs"]]
            fs = stages_by_key[program["fs"]]
            if (row is None or pass_id != row["passId"] or [tier, scene] not in row["usage"]
                    or slots not in row["slotCounts"] or vs["outputOrientation"] not in row["orientations"]
                    or vs["request"]["shaderId"] != row["vertex"][0]
                    or fs["request"]["shaderId"] != row["fragment"][0]
                    or any(pipeline[field] != value for field, value in row["state"].items())):
                raise ShaderPackageError("shader_coverage", f"Runtime2D builtin pipeline mismatch: {material}",
                                         field="uses", key=key, **ctx)
        if declarations:
            raise ShaderPackageError("shader_coverage", f"Missing Runtime2D builtin pipelines: {sorted(declarations)}",
                                     field="uses", **ctx)

    expected_tiers, expected_builtins, expected_required = _derive_indices_from_uses(uses, pipelines_by_key, programs_by_key)
    tiers_obj = _check_exact_keys(root["tiers"], VALID_TIER_SET_V2, code="shader_schema", field="tiers", ctx=ctx)
    if tiers_obj != expected_tiers:
        raise ShaderPackageError("shader_coverage", "tiers index disagrees with uses", field="tiers", expected=expected_tiers, actual=tiers_obj, **ctx)
    if root["builtinPipelines"] != expected_builtins:
        raise ShaderPackageError("shader_coverage", "builtinPipelines disagrees with uses", field="builtinPipelines", expected=expected_builtins, actual=root["builtinPipelines"], **ctx)
    if root["requiredVariants"] != expected_required:
        raise ShaderPackageError("shader_coverage", "requiredVariants disagrees with bootstrap+scene uses", field="requiredVariants", expected=expected_required, actual=root["requiredVariants"], **ctx)

    return root


def _infer_blend_mode_2d(color_targets: list[Any]) -> str:
    """Deterministically map colorTargets[0] blend spec to Runtime2D BlendMode2D literal (TD-019/TD-025)."""
    if not color_targets or type(color_targets[0]) is not list or len(color_targets[0]) != 5:
        return "Custom"
    _, _, enabled, color_blend, alpha_blend = color_targets[0]
    if not enabled and color_blend == ["One", "Zero", "Add"] and alpha_blend == ["One", "Zero", "Add"]:
        return "Opaque"
    if enabled and alpha_blend == ["One", "OneMinusSrcAlpha", "Add"]:
        if color_blend == ["SrcAlpha", "OneMinusSrcAlpha", "Add"]:
            return "Alpha"
        if color_blend == ["One", "OneMinusSrcAlpha", "Add"]:
            return "Premul"
        if color_blend == ["DstColor", "OneMinusSrcAlpha", "Add"]:
            return "Multiply"
        if color_blend == ["One", "OneMinusSrcColor", "Add"]:
            return "Screen"
    if enabled and alpha_blend == ["One", "One", "Add"] and color_blend in (
        ["SrcAlpha", "One", "Add"],
        ["One", "One", "Add"],
    ):
        return "Additive"
    return "Custom"


def _infer_is_mesh(vertex_layout: dict[str, Any]) -> bool:
    """Infer quad (perInstance=True) vs mesh (perInstance=False) from primary vertex buffer slot."""
    buffers = vertex_layout.get("buffers", [])
    if not buffers:
        return False
    return not bool(buffers[0][2])


def extract_project_material_bindings(package: dict[str, Any]) -> list[dict[str, Any]]:
    """Extract deterministic per-material layout & pipeline bindings for all project uses (TD-019/TD-025)."""
    if type(package) is not dict:
        raise ShaderPackageError("shader_schema", "Shader package must be a JSON object")
    ctx = {
        "target": str(package.get("target", "")),
        "backend_type": str(package.get("backendType", "")),
        "build_id": str(package.get("buildId", "")),
    }
    try:
        stages_by_key = {st["variantKey"]: st for st in package.get("stages", [])}
        programs_by_key = {pr["programKey"]: pr for pr in package.get("programs", [])}
        pipelines_by_key = {pl["pipelineKey"]: pl for pl in package.get("pipelines", [])}
    except (TypeError, KeyError) as exc:
        raise ShaderPackageError("shader_schema", f"Malformed shader package tables: {exc}", **ctx) from exc

    raw_uses = package.get("uses", [])
    if type(raw_uses) is not list:
        raise ShaderPackageError("shader_schema", "Shader package 'uses' must be a list", field="uses", **ctx)
    unique_pairs = sorted(
        {
            (use[1], use[2])
            for use in raw_uses
            if type(use) is list and len(use) == 7 and use[0] == "project"
        },
        key=lambda pair: (_utf8_key(pair[0]), _utf8_key(pair[1])),
    )
    if len(unique_pairs) > MAX_PROJECT_SHADER_PASSES:
        raise ShaderPackageError(
            "shader_coverage",
            f"Project material passes ({len(unique_pairs)}) exceed maximum runtime slots ({MAX_PROJECT_SHADER_PASSES})",
            field="uses",
            expected=MAX_PROJECT_SHADER_PASSES,
            actual=len(unique_pairs),
            **ctx,
        )
    slot_id_by_pair = {pair: idx + 1 for idx, pair in enumerate(unique_pairs)}

    bindings: list[dict[str, Any]] = []
    for use in raw_uses:
        if type(use) is not list or len(use) != 7:
            raise ShaderPackageError("shader_schema", "Use entry must be a 7-element list", field="uses", **ctx)
        source, mat_id, pass_id, scene_id, tier, slot_count, pl_key = use
        if source != "project":
            continue
        if pl_key not in pipelines_by_key:
            raise ShaderPackageError("shader_coverage", f"Project use references unknown pipelineKey '{pl_key}'", field="uses", key=str(pl_key), **ctx)
        pl = pipelines_by_key[pl_key]
        if pl["programKey"] not in programs_by_key:
            raise ShaderPackageError("shader_coverage", f"Pipeline '{pl_key}' references unknown programKey", field="pipelines", key=str(pl_key), **ctx)
        pr = programs_by_key[pl["programKey"]]
        if pr["vs"] not in stages_by_key or pr["fs"] not in stages_by_key:
            raise ShaderPackageError("shader_coverage", f"Program '{pr['programKey']}' references unknown stage", field="programs", key=str(pr["programKey"]), **ctx)
        vs = stages_by_key[pr["vs"]]
        fs = stages_by_key[pr["fs"]]
        bindings.append({
            "materialSlotId": slot_id_by_pair[(mat_id, pass_id)],
            "materialId": mat_id,
            "passId": pass_id,
            "sceneId": scene_id,
            "tier": tier,
            "slotCount": slot_count,
            "orientation": vs["outputOrientation"],
            "blendMode": _infer_blend_mode_2d(pl["colorTargets"]),
            "isMesh": _infer_is_mesh(pl["vertexLayout"]),
            "pipelineKey": pl_key,
            "programKey": pr["programKey"],
            "vsVariantKey": pr["vs"],
            "fsVariantKey": pr["fs"],
            "vsBundlePath": vs["bundlePath"],
            "fsBundlePath": fs["bundlePath"],
            "vsLayoutSha256": vs["layoutSha256"],
            "fsLayoutSha256": fs["layoutSha256"],
            "materialLayoutSha256": canonical_sha256_v2(pr["materialLayout"]),
            "mappingSha256": pr["mappingSha256"],
            "vertexLayoutSha256": canonical_sha256_v2(pl["vertexLayout"]),
            "colorTargetsSha256": canonical_sha256_v2(pl["colorTargets"]),
        })
    bindings.sort(
        key=lambda row: (
            _utf8_key(row["materialId"]),
            _utf8_key(row["passId"]),
            _utf8_key(row["sceneId"]),
            _utf8_key(row["tier"]),
            row["slotCount"],
            _utf8_key(row["orientation"]),
            _utf8_key(row["pipelineKey"]),
        )
    )
    return bindings


def validate_project_shader_passes_package(
    package: dict[str, Any],
    project_passes: list[dict[str, Any]],
    *,
    target: str = "",
    backend_type: str = "",
    build_id: str = "",
) -> list[dict[str, Any]]:
    """Cross-check compiled project shaderPasses against declared shader IDs, fixed states, and layout digests (TD-019)."""
    if type(package) is not dict or type(project_passes) is not list:
        raise ShaderPackageError("shader_schema", "Invalid package or project_passes input type", target=target, backend_type=backend_type, build_id=build_id)
    ctx = {"target": target or package.get("target", ""), "backend_type": backend_type or package.get("backendType", ""), "build_id": build_id or package.get("buildId", "")}
    stages_by_key = {st["variantKey"]: st for st in package.get("stages", [])}
    programs_by_key = {pr["programKey"]: pr for pr in package.get("programs", [])}
    pipelines_by_key = {pl["pipelineKey"]: pl for pl in package.get("pipelines", [])}

    declared_by_pair: dict[tuple[str, str], dict[str, Any]] = {}
    expected_project_uses: set[tuple[str, str, str, str, int, str]] = set()
    for row in project_passes:
        pair = (row["materialId"], row["passId"])
        if pair in declared_by_pair:
            raise ShaderPackageError(
                "shader_schema",
                f"Duplicate project shaderPass declaration ({pair[0]!r}, {pair[1]!r})",
                field="shaderPasses",
                **ctx,
            )
        declared_by_pair[pair] = row
        for orient in row["orientations"]:
            for slots in row["slotCounts"]:
                for tier, scene_id in row["usage"]:
                    expected_project_uses.add((row["materialId"], row["passId"], scene_id, tier, slots, orient))

    actual_project_uses: set[tuple[str, str, str, str, int, str]] = set()
    for use in package.get("uses", []):
        source, mat_id, pass_id, scene_id, tier, slots, pl_key = use
        if source != "project":
            continue
        row = declared_by_pair.get((mat_id, pass_id))
        if row is None:
            raise ShaderPackageError(
                "shader_coverage",
                f"Undeclared project shader pass use ({mat_id!r}, {pass_id!r})",
                field="uses",
                key=pl_key,
                **ctx,
            )
        if pl_key not in pipelines_by_key:
            raise ShaderPackageError(
                "shader_coverage",
                f"Project shader pass use ({mat_id!r}, {pass_id!r}) references unknown pipelineKey '{pl_key}'",
                field="uses",
                key=str(pl_key),
                **ctx,
            )
        pl = pipelines_by_key[pl_key]
        if pl["programKey"] not in programs_by_key:
            raise ShaderPackageError("shader_coverage", f"Pipeline '{pl_key}' references unknown programKey", field="pipelines", key=str(pl_key), **ctx)
        pr = programs_by_key[pl["programKey"]]
        if pr["vs"] not in stages_by_key or pr["fs"] not in stages_by_key:
            raise ShaderPackageError("shader_coverage", f"Program '{pr['programKey']}' references unknown stage", field="programs", key=str(pr["programKey"]), **ctx)
        vs = stages_by_key[pr["vs"]]
        fs = stages_by_key[pr["fs"]]
        orient = vs["outputOrientation"]
        actual_project_uses.add((mat_id, pass_id, scene_id, tier, slots, orient))

        if (vs["request"]["shaderId"] != row["vertex"][0]
                or vs["request"]["sourceEntry"] != row["vertex"][2]
                or fs["request"]["shaderId"] != row["fragment"][0]
                or fs["request"]["sourceEntry"] != row["fragment"][2]):
            raise ShaderPackageError(
                "shader_stage",
                f"Compiled shaderId/entryPoint mismatch for project pass ({mat_id!r}, {pass_id!r})",
                field="uses",
                key=pl_key,
                expected={"vertex": [row["vertex"][0], row["vertex"][2]], "fragment": [row["fragment"][0], row["fragment"][2]]},
                actual={"vertex": [vs["request"]["shaderId"], vs["request"]["sourceEntry"]], "fragment": [fs["request"]["shaderId"], fs["request"]["sourceEntry"]]},
                **ctx,
            )
        for state_field, expected_val in row["state"].items():
            if pl.get(state_field) != expected_val:
                raise ShaderPackageError(
                    "shader_pipeline",
                    f"Compiled pipeline '{state_field}' layout/state mismatch for project pass ({mat_id!r}, {pass_id!r})",
                    field=f"pipelines.{state_field}",
                    key=pl_key,
                    expected=expected_val,
                    actual=pl.get(state_field),
                    **ctx,
                )
        for role_name, stage_obj in (("vertex", vs), ("fragment", fs)):
            recomp_layout_sha = canonical_sha256_v2(stage_obj["reflection"]["layout"])
            if stage_obj["layoutSha256"] != recomp_layout_sha:
                raise ShaderPackageError(
                    "shader_stage",
                    f"Project pass ({mat_id!r}, {pass_id!r}) {role_name} layoutSha256 mismatch",
                    field="stages.layoutSha256",
                    key=stage_obj["variantKey"],
                    expected=recomp_layout_sha,
                    actual=stage_obj["layoutSha256"],
                    **ctx,
                )

    if actual_project_uses != expected_project_uses:
        raise ShaderPackageError(
            "shader_coverage",
            "Compiled project shaderPasses uses do not match project declarations",
            field="uses",
            expected=sorted(expected_project_uses),
            actual=sorted(actual_project_uses),
            **ctx,
        )
    return extract_project_material_bindings(package)


def validate_shader_passes_config(
    project_config: dict[str, Any],
    *,
    project_dir: Path | None = None,
    target: str = "",
    backend_type: str = "",
    build_id: str = "",
) -> list[dict[str, Any]]:
    """Validate nova.project.json shaderPasses per SHADER_PACKAGE.md §1.1, rejecting non-empty legacy tables."""
    ctx = {"target": target, "backend_type": backend_type, "build_id": build_id}
    if type(project_config) is not dict:
        raise ShaderPackageError("shader_schema", "project_config must be a JSON object", **ctx)
    legacy_variants = project_config.get("shaderVariants")
    legacy_required = project_config.get("requiredShaderVariants")
    if (
        (legacy_variants is not None and (type(legacy_variants) is not list or bool(legacy_variants)))
        or (legacy_required is not None and (type(legacy_required) is not list or bool(legacy_required)))
    ):
        bad_fields: list[str] = []
        legacy_keys: list[str] = []
        if legacy_variants is not None and (type(legacy_variants) is not list or bool(legacy_variants)):
            bad_fields.append("shaderVariants")
            if isinstance(legacy_variants, list):
                for item in legacy_variants:
                    if isinstance(item, dict) and item.get("variantKey"):
                        legacy_keys.append(str(item["variantKey"]))
        if legacy_required is not None and (type(legacy_required) is not list or bool(legacy_required)):
            bad_fields.append("requiredShaderVariants")
            if isinstance(legacy_required, list):
                legacy_keys.extend(str(k) for k in legacy_required)
        raise ShaderPackageError(
            "shader_schema",
            f"Legacy fields {bad_fields} cannot be used for formal v2 shader packages; migrate to 'shaderPasses'",
            field=",".join(bad_fields),
            extra={"legacyFields": bad_fields, "keysToMigrate": sorted(set(legacy_keys))},
            **ctx,
        )

    raw_passes = project_config.get("shaderPasses")
    if raw_passes is None:
        return []
    if type(raw_passes) is not list:
        raise ShaderPackageError("shader_schema", "shaderPasses must be a JSON array", field="shaderPasses", **ctx)
    if len(raw_passes) > MAX_PROJECT_SHADER_PASSES:
        raise ShaderPackageError(
            "shader_schema",
            f"shaderPasses count ({len(raw_passes)}) exceeds maximum {MAX_PROJECT_SHADER_PASSES} project material passes",
            field="shaderPasses",
            expected=MAX_PROJECT_SHADER_PASSES,
            actual=len(raw_passes),
            **ctx,
        )

    validated: list[dict[str, Any]] = []
    seen_pairs: set[tuple[str, str]] = set()
    total_expanded_uses = 0
    resolved_project_root = project_dir.resolve() if project_dir is not None else None
    for i, item in enumerate(raw_passes):
        pfield = f"shaderPasses[{i}]"
        p = _check_exact_keys(item, SHADER_PASS_KEYS_V2, code="shader_schema", field=pfield, ctx=ctx)
        mat_id = _check_clean_utf8_string(p["materialId"], allow_empty=False, code="shader_schema", field=f"{pfield}.materialId", ctx=ctx)
        pass_id = _check_clean_utf8_string(p["passId"], allow_empty=False, code="shader_schema", field=f"{pfield}.passId", ctx=ctx)
        if len(mat_id.encode("utf-8")) > MAX_MATERIAL_ID_BYTES:
            raise ShaderPackageError(
                "shader_schema",
                f"{pfield}.materialId exceeds {MAX_MATERIAL_ID_BYTES} UTF-8 bytes",
                field=f"{pfield}.materialId",
                expected=MAX_MATERIAL_ID_BYTES,
                actual=len(mat_id.encode("utf-8")),
                **ctx,
            )
        if len(pass_id.encode("utf-8")) > MAX_PASS_ID_BYTES:
            raise ShaderPackageError(
                "shader_schema",
                f"{pfield}.passId exceeds {MAX_PASS_ID_BYTES} UTF-8 bytes",
                field=f"{pfield}.passId",
                expected=MAX_PASS_ID_BYTES,
                actual=len(pass_id.encode("utf-8")),
                **ctx,
            )
        if mat_id.startswith("Runtime2D."):
            raise ShaderPackageError("shader_schema", f"Prefix 'Runtime2D.' is reserved for engine builtins ({mat_id})", field=f"{pfield}.materialId", **ctx)
        if (mat_id, pass_id) in seen_pairs:
            raise ShaderPackageError("shader_schema", f"Duplicate (materialId, passId) ({mat_id!r}, {pass_id!r})", field=pfield, **ctx)
        seen_pairs.add((mat_id, pass_id))

        for role in ("vertex", "fragment"):
            st = p[role]
            if type(st) is not list or len(st) != 3:
                raise ShaderPackageError("shader_schema", f"{pfield}.{role} must be [shaderId,relPath,sourceEntry]", field=f"{pfield}.{role}", **ctx)
            _check_clean_utf8_string(st[0], allow_empty=False, code="shader_schema", field=f"{pfield}.{role}[0]", ctx=ctx)
            rel = validate_package_rel_path(st[1], code="shader_artifact", field=f"{pfield}.{role}[1]", ctx=ctx)
            _check_clean_utf8_string(st[2], allow_empty=False, code="shader_schema", field=f"{pfield}.{role}[2]", ctx=ctx)
            if resolved_project_root is not None:
                raw_src = resolved_project_root.joinpath(*rel.split("/"))
                cur = resolved_project_root
                for seg in rel.split("/"):
                    cur = cur / seg
                    if cur.is_symlink():
                        raise ShaderPackageError(
                            "shader_artifact",
                            f"Symlink shader source rejected: '{rel}' for {pfield}.{role}",
                            field=f"{pfield}.{role}[1]",
                            **ctx,
                        )
                src_file = raw_src.resolve()
                if not src_file.is_relative_to(resolved_project_root) or not src_file.is_file():
                    raise ShaderPackageError("shader_artifact", f"Missing shader source '{rel}' for {pfield}.{role}", field=f"{pfield}.{role}[1]", **ctx)

        defines = p["defines"]
        if type(defines) is not list:
            raise ShaderPackageError("shader_schema", f"{pfield}.defines must be an array", field=f"{pfield}.defines", **ctx)
        seen_defs: dict[str, str] = {}
        for j, d in enumerate(defines):
            if type(d) is not list or len(d) != 2:
                raise ShaderPackageError("shader_schema", f"{pfield}.defines[{j}] must be [name,value]", field=f"{pfield}.defines[{j}]", **ctx)
            dname = _check_clean_utf8_string(d[0], allow_empty=False, code="shader_schema", field=f"{pfield}.defines[{j}][0]", ctx=ctx)
            dval = _check_clean_utf8_string(d[1], allow_empty=True, code="shader_schema", field=f"{pfield}.defines[{j}][1]", ctx=ctx)
            if dname == "NOVA_TEXTURE_SLOTS":
                raise ShaderPackageError("shader_schema", "Project shaderPasses must not set reserved macro 'NOVA_TEXTURE_SLOTS'", field=f"{pfield}.defines[{j}]", **ctx)
            if dname in seen_defs and seen_defs[dname] != dval:
                raise ShaderPackageError("shader_schema", f"Conflicting macro '{dname}' in {pfield}.defines", field=f"{pfield}.defines[{j}]", **ctx)
            seen_defs[dname] = dval

        slots = p["slotCounts"]
        if type(slots) is not list or not slots or any(not _is_uint32(s) for s in slots):
            raise ShaderPackageError("shader_schema", f"{pfield}.slotCounts must be non-empty ascending uint32 array", field=f"{pfield}.slotCounts", **ctx)
        if slots != sorted(set(slots)):
            raise ShaderPackageError("shader_schema", f"{pfield}.slotCounts must be strictly ascending and unique", field=f"{pfield}.slotCounts", **ctx)
        if slots != [0] and not all(s in (1, 2, 4, 8) for s in slots):
            raise ShaderPackageError("shader_schema", f"{pfield}.slotCounts must be [0] or non-empty subset of [1,2,4,8]", field=f"{pfield}.slotCounts", **ctx)

        orients = p["orientations"]
        if (
            type(orients) is not list
            or not orients
            or any(type(o) is not str or o not in VALID_ORIENTATIONS_V2 for o in orients)
            or len(orients) != len(set(orients))
        ):
            raise ShaderPackageError("shader_target", f"{pfield}.orientations must be non-empty unique subset of ['Direct','OffscreenFbo']", field=f"{pfield}.orientations", **ctx)

        usage = p["usage"]
        if type(usage) is not list or not usage:
            raise ShaderPackageError("shader_coverage", f"{pfield}.usage must be a non-empty array of [tier,sceneId]", field=f"{pfield}.usage", **ctx)
        for j, u in enumerate(usage):
            if type(u) is not list or len(u) != 2 or type(u[0]) is not str or u[0] not in VALID_TIER_SET_V2:
                raise ShaderPackageError("shader_coverage", f"{pfield}.usage[{j}] must be [tier,sceneId]", field=f"{pfield}.usage[{j}]", **ctx)
            _check_clean_utf8_string(u[1], allow_empty=True, code="shader_schema", field=f"{pfield}.usage[{j}][1]", ctx=ctx)
            if u[0] == "scene" and not u[1]:
                raise ShaderPackageError("shader_coverage", f"{pfield}.usage[{j}] scene tier requires non-empty sceneId", field=f"{pfield}.usage[{j}]", **ctx)
            if u[0] != "scene" and u[1] != "":
                raise ShaderPackageError("shader_coverage", f"{pfield}.usage[{j}] non-scene tier requires empty sceneId", field=f"{pfield}.usage[{j}]", **ctx)

        state = _check_exact_keys(p["state"], SHADER_PASS_STATE_KEYS_V2, code="shader_pipeline", field=f"{pfield}.state", ctx=ctx)
        _validate_pipeline_fixed_state(
            vertex_layout=state["vertexLayout"],
            primitive=state["primitive"],
            depth_stencil=state["depthStencil"],
            color_targets=state["colorTargets"],
            sample_count=state["sampleCount"],
            field=f"{pfield}.state",
            ctx=ctx,
        )
        total_expanded_uses += len(orients) * len(slots) * len(usage)
        if total_expanded_uses > MAX_PREWARM_V2_TABLE_ENTRIES:
            raise ShaderPackageError(
                "shader_schema",
                f"Expanded project shaderPasses uses ({total_expanded_uses}) exceed table cap ({MAX_PREWARM_V2_TABLE_ENTRIES})",
                field="shaderPasses",
                expected=MAX_PREWARM_V2_TABLE_ENTRIES,
                actual=total_expanded_uses,
                **ctx,
            )
        validated.append(p)
    return validated


_BUILTIN_SHADERS_ROOT = Path(__file__).resolve().parents[3] / "engine" / "runtime_2d" / "shaders"


def _load_compiled_runtime2d_glsl_builtins() -> dict[tuple[str, str], bytes]:
    """Load real Slang-compiled GLSL ES 3.00 shaders from engine/runtime_2d/shaders/generated/webgl2/runtime2d_shaders.hpp."""
    hdr = _BUILTIN_SHADERS_ROOT / "generated" / "webgl2" / "runtime2d_shaders.hpp"
    if not hdr.is_file():
        raise ShaderPackageError(
            "shader_artifact",
            f"Missing compiled Runtime2D GLSL ES 3.00 header: {hdr}",
            path=str(hdr),
        )
    text = hdr.read_text(encoding="utf-8")
    wanted = {
        ("quad", "vertex"): "kQuadVsGlsl",
        ("quad", "fragment"): "kQuadFsGlsl",
        ("mesh", "vertex"): "kMeshVsGlsl",
        ("mesh", "fragment"): "kMeshFsGlsl",
    }
    out: dict[tuple[str, str], bytes] = {}
    for key, sym in wanted.items():
        m = re.search(rf"{sym}\s*=\s*R\"NOVA_GLSL\((.*?)\)NOVA_GLSL\"", text, re.S)
        if not m:
            raise ShaderPackageError(
                "shader_artifact",
                f"Missing compiled shader symbol '{sym}' in {hdr}",
                path=str(hdr),
            )
        out[key] = m.group(1).encode("utf-8")
    return out


def _load_compiled_runtime2d_spirv_builtins() -> dict[tuple[str, str], bytes]:
    """Load real Slang-compiled SPIR-V 1.3 shaders from engine/runtime_2d/shaders/generated/vulkan/runtime2d_shaders.hpp."""
    hdr = _BUILTIN_SHADERS_ROOT / "generated" / "vulkan" / "runtime2d_shaders.hpp"
    if not hdr.is_file():
        raise ShaderPackageError(
            "shader_artifact",
            f"Missing compiled Runtime2D SPIR-V 1.3 header: {hdr}",
            path=str(hdr),
        )
    text = hdr.read_text(encoding="utf-8")
    wanted = {
        ("quad", "vertex"): "kQuadVsSpv",
        ("quad", "fragment"): "kQuadFsSpv",
        ("mesh", "vertex"): "kMeshVsSpv",
        ("mesh", "fragment"): "kMeshFsSpv",
    }
    out: dict[tuple[str, str], bytes] = {}
    for key, sym in wanted.items():
        m = re.search(rf"{sym}\s*\[\s*\]\s*=\s*\{{(.*?)\}};", text, re.S)
        if not m:
            raise ShaderPackageError(
                "shader_artifact",
                f"Missing compiled SPIR-V symbol '{sym}' in {hdr}",
                path=str(hdr),
            )
        hex_bytes = re.findall(r"0x([0-9a-fA-F]{2})u?", m.group(1))
        if not hex_bytes:
            raise ShaderPackageError(
                "shader_artifact",
                f"Empty SPIR-V byte array '{sym}' in {hdr}",
                path=str(hdr),
            )
        out[key] = bytes(int(h, 16) for h in hex_bytes)
    return out


def read_builtin_passes() -> list[dict[str, Any]]:
    source = _BUILTIN_SHADERS_ROOT / "builtin_shader_passes.json"
    try:
        rows = json.loads(
            source.read_bytes(),
            object_pairs_hook=_reject_dup_keys,
            parse_constant=_reject_json_constant,
        )["shaderPasses"]
    except (OSError, KeyError, ValueError, TypeError, RecursionError) as exc:
        raise ShaderPackageError("shader_artifact", f"Cannot load Runtime2D passes: {exc}") from exc
    required = {f"Runtime2D.{family}{blend}" for family in ("Quad", "Mesh")
                for blend in ("Alpha", "Premul", "Opaque", "Additive", "Multiply")}
    if (not isinstance(rows, list) or len(rows) != len(required)
            or any(not isinstance(row, dict) or not isinstance(row.get("materialId"), str) for row in rows)
            or {row["materialId"] for row in rows} != required):
        raise ShaderPackageError("shader_coverage", "Missing, duplicate or unknown Runtime2D builtin declarations")
    return rows


def build_default_builtin_prewarm_v2(
    *,
    target: str,
    backend_type: str,
    build_id: str,
) -> tuple[dict[str, Any], dict[str, bytes]]:
    """Build deterministic v2 pso_prewarm.json + NVSH v1 bundle from real compiled Runtime2D builtin shaders.

    Reads real compiled GLSL ES 3.00 / SPIR-V 1.3 payloads from engine/runtime_2d/shaders/generated/ (no fake
    binary stubs). Targets without precompiled shaders must use the G06 toolchain.
    """
    profile = SHADER_PACKAGE_TARGETS.get((target, backend_type)) if (type(target) is str and type(backend_type) is str) else None
    if profile is None:
        raise ShaderPackageError(
            "shader_target", f"Unsupported v2 target/backend ({target!r}, {backend_type!r})",
            target=target if type(target) is str else "",
            backend_type=backend_type if type(backend_type) is str else "",
            build_id=build_id if type(build_id) is str else "",
        )
    _check_valid_build_id(build_id, ctx={"target": target, "backend_type": backend_type, "build_id": build_id if type(build_id) is str else ""})
    nvsh_rel = f"shaders/{target}/{backend_type}/builtin_runtime2d.nvsh"
    is_essl = profile["essl"]
    nvsh_ver = profile["nvshVersion"]

    compiled_payloads: dict[tuple[str, str], bytes] = {}
    if is_essl:
        compiled_payloads = _load_compiled_runtime2d_glsl_builtins()
    elif profile["payloadFormat"] == PAYLOAD_FMT_SPIRV13:
        compiled_payloads = _load_compiled_runtime2d_spirv_builtins()
    else:
        raise ShaderPackageError(
            "shader_artifact",
            f"No precompiled Runtime2D builtin shaders available for ({target!r}, {backend_type!r}); supply compiled shaderPackageV2 inputs",
            target=target, backend_type=backend_type, build_id=build_id,
        )

    compile_script = _BUILTIN_SHADERS_ROOT / "compile_shaders.py"
    tool_sha = (
        hashlib.sha256(compile_script.read_bytes()).hexdigest()
        if compile_script.is_file()
        else hashlib.sha256(b"nova-builtin-shader-pack-v2").hexdigest()
    )
    tools_meta = [["compile_shaders.py", "2.0.0", tool_sha]]
    options_meta = [["compile_shaders.py", [f"--target={target}", f"--backend={backend_type}"]]]

    rows = read_builtin_passes()
    # All Runtime2D shaders consume packed color and flags as integer attributes.
    specs = {}
    for row in rows:
        kind = row["vertex"][0].split(".")[1]
        if row["orientations"] != ["Direct"] or len(row["slotCounts"]) != 1 or row["defines"]:
            raise ShaderPackageError("shader_artifact", f"No matching prebuilt stages for {row['materialId']}")
        attrs = row["state"]["vertexLayout"]["attributes"]
        inputs = [[loc, *VERTEX_FORMAT_SPEC[fmt][:2]] for loc, _, fmt, _ in attrs]
        spec = (row["vertex"], row["fragment"], inputs, row["slotCounts"][0])
        if specs.setdefault(kind, spec) != spec:
            raise ShaderPackageError("shader_artifact", f"Conflicting declarations for prebuilt {kind}")

    vs_ubo_res = _runtime2d_viewport_resource()

    def _make_vs_refl(inputs: list[Any]) -> dict[str, Any]:
        return {
            "layout": {"inputs": inputs, "resources": [vs_ubo_res]},
            "blocks": [[1, 0, "ViewportParams_std140", False]],
            "pairs": [],
            "metalBindings": [],
        }

    def _make_fs_refl(slot_count: int) -> dict[str, Any]:
        resources = []
        pairs = []
        for s in range(slot_count):
            tex_b = s
            smp_b = s + slot_count
            resources.append([0, tex_b, "texture", 0, []])
            resources.append([0, smp_b, "sampler", 0, []])
            pairs.append([0, tex_b, 0, smp_b, f"SPIRV_Cross_Combinedtex{s}samp{s}" if is_essl else "", False])
        return {
            "layout": {"inputs": [], "resources": sorted(resources)},
            "blocks": [],
            "pairs": pairs,
            "metalBindings": [],
        }

    stage_records: list[dict[str, Any]] = []
    nvsh_inputs: list[dict[str, Any]] = []
    stage_key_map: dict[tuple[str, str], str] = {}

    for kind_name, (vs, fs, v_inputs, fs_slots) in specs.items():
        for stage, src, refl in (
            ("vertex", vs, _make_vs_refl(v_inputs)),
            ("fragment", fs, _make_fs_refl(fs_slots)),
        ):
            shader_id, src_file, src_entry = src
            source = _BUILTIN_SHADERS_ROOT / src_file
            if not source.is_file() or (kind_name, stage) not in compiled_payloads:
                raise ShaderPackageError("shader_artifact", f"Missing builtin source or payload for {shader_id}")
            src_sha = hashlib.sha256(source.read_bytes()).hexdigest()
            entry_point = "main" if is_essl else src_entry
            payload_bytes = compiled_payloads[(kind_name, stage)]
            payload_sha = hashlib.sha256(payload_bytes).hexdigest()
            layout_sha = canonical_sha256_v2(refl["layout"])
            refl_sha = canonical_sha256_v2(refl)
            req = {
                "shaderId": shader_id,
                "source": [src_file, src_sha],
                "sourceEntry": src_entry,
                "dependencies": [],
                "defines": [["NOVA_TEXTURE_SLOTS", str(fs_slots)]] if stage == "fragment" else [],
                "tools": tools_meta,
                "options": options_meta,
            }
            vkey = compute_stage_variant_key(
                target=target,
                backend_type=backend_type,
                nvsh_version=nvsh_ver,
                stage=stage,
                entry_point=entry_point,
                output_orientation="Direct",
                request=req,
                layout_sha256=layout_sha,
            )
            stage_key_map[(kind_name, stage)] = vkey
            stage_records.append({
                "variantKey": vkey,
                "stage": stage,
                "entryPoint": entry_point,
                "outputOrientation": "Direct",
                "bundlePath": nvsh_rel,
                "nvshVersion": nvsh_ver,
                "payloadSha256": payload_sha,
                "layoutSha256": layout_sha,
                "reflectionSha256": refl_sha,
                "request": req,
                "reflection": refl,
            })
            u_remaps = [(g, b, idx, name) for idx, (g, b, name, _) in enumerate(refl["blocks"])] if is_essl else []
            s_remaps = [(ig, ib, sg, sb, idx, name) for idx, (ig, ib, sg, sb, name, _) in enumerate(refl["pairs"])] if is_essl else []
            nvsh_inputs.append({
                "shaderId": shader_id,
                "variantKey": vkey,
                "entryPoint": entry_point,
                "stageBit": STAGE_BIT_VERTEX if stage == "vertex" else STAGE_BIT_FRAGMENT,
                "targetBackend": profile["nvshBackend"],
                "payloadFormat": profile["payloadFormat"],
                "surfaceKind": SURFACE_DIRECT,
                "compiled": True,
                "fixupClipspace": bool(is_essl and stage == "vertex"),
                "flipVertY": False,
                "samplerSlotCount": len(refl["pairs"]),
                "uniformBlockCount": len(refl["blocks"]),
                "vertexAttributeCount": len(refl["layout"]["inputs"]),
                "payloadSha256": payload_sha,
                "reflectionSha256": refl_sha,
                "layoutSha256": layout_sha,
                "payload": payload_bytes,
                "uniformBlocks": u_remaps,
                "combinedSamplers": s_remaps,
            })

    programs_in = [
        {"vs": stage_key_map[(kind, "vertex")], "fs": stage_key_map[(kind, "fragment")], "linkOptions": []}
        for kind in specs
    ]

    # Blend state belongs to the pipeline. Each geometry family shares its program.
    stage_by_k = {s["variantKey"]: s for s in stage_records}
    prog_keys: dict[str, str] = {}
    for kind_name, pr in zip(specs, programs_in):
        vs_st = stage_by_k[pr["vs"]]
        fs_st = stage_by_k[pr["fs"]]
        inp, ml, _mp, msha = merge_program_reflection(vs_st["reflection"], fs_st["reflection"], is_essl=is_essl, is_metal=False)
        prog_keys[kind_name] = compute_program_key(
            target=target, backend_type=backend_type,
            vs_key=pr["vs"], fs_key=pr["fs"],
            vs_payload_sha256=vs_st["payloadSha256"], fs_payload_sha256=fs_st["payloadSha256"],
            vs_reflection_sha256=vs_st["reflectionSha256"], fs_reflection_sha256=fs_st["reflectionSha256"],
            inputs=inp, material_layout=ml, mapping_sha256=msha, link_options=[],
        )

    pipelines_in: list[dict[str, Any]] = []
    uses_in: list[list[Any]] = []
    for row in rows:
        kind_name = row["vertex"][0].split(".")[1]
        pl_rec = {"programKey": prog_keys[kind_name], **row["state"]}
        pl_key = compute_pipeline_key(
            program_key=pl_rec["programKey"],
            vertex_layout=pl_rec["vertexLayout"],
            primitive=pl_rec["primitive"],
            depth_stencil=pl_rec["depthStencil"],
            color_targets=pl_rec["colorTargets"],
            sample_count=pl_rec["sampleCount"],
        )
        pipelines_in.append(pl_rec)
        for tier, scene in row["usage"]:
            uses_in.append(["builtin", row["materialId"], row["passId"], scene, tier, row["slotCounts"][0], pl_key])

    prewarm_v2 = build_pso_prewarm_v2(
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages=stage_records,
        programs=programs_in,
        pipelines=pipelines_in,
        uses=uses_in,
    )
    nvsh_inputs.sort(key=lambda item: _utf8_key(item["variantKey"]))
    nvsh_bytes = serialize_nvsh_v1_bytes(profile["nvshBackend"], nvsh_inputs)
    verify_nvsh_v1_bytes(
        nvsh_bytes,
        expected_backend=profile["nvshBackend"],
        expected_payload_format=profile["payloadFormat"],
        path=nvsh_rel,
        target=target,
        backend_type=backend_type,
        build_id=build_id,
    )
    return prewarm_v2, {nvsh_rel: nvsh_bytes}
