"""Unified SHADER_PACKAGE.md v2 request, reflection, program merger, pipeline, and prewarm manifest engine.

Implements docs/architecture/SHADER_PACKAGE.md §1-§6 identically for both builtin
(engine/runtime_2d/shaders) and project (nova.project.json shaderPasses) build inputs.
"""
from __future__ import annotations

from hashlib import sha256
from pathlib import Path
from shutil import copyfile
from tempfile import TemporaryDirectory
from typing import Any

from .metal_bundle import metal_bindings, parse_nvsh_v2, serialize_nvsh_v2
from .nvsh import (
    NvshStageEntry,
    TargetSpec,
    build_nvsh_entry_from_stage,
    parse_nvsh_v1,
    resolve_target_spec,
    serialize_nvsh_v1,
)
from .request import (
    ShaderError,
    canonical_v2,
    digest,
    hash_v2,
    parse_strict_json,
    validate_hex64,
    validate_rel_path,
    validate_u32,
    validate_utf8_name,
)

MAX_PREWARM_BYTES = 4 * 1024 * 1024
MAX_BUNDLE_BYTES = 64 * 1024 * 1024
MAX_TABLE_ENTRIES = 4096
MAX_USES = MAX_TABLE_ENTRIES * 4
MAX_ENTRY_POINT_BYTES = 127
MAX_STAGE_INPUTS = 16
MAX_STAGE_RESOURCES = 64
MAX_STAGE_BLOCKS = 64
MAX_STAGE_PAIRS = 64
MAX_STAGE_METAL_BINDINGS = 64
MAX_UBO_MEMBERS = 256
MAX_REQUEST_DEFINES = 256
MAX_REQUEST_DEPENDENCIES = 256
MAX_REQUEST_TOOLS = 32
MAX_REQUEST_OPTIONS = 64
MAX_REQUEST_OPTION_ARGS = 128
MAX_VERTEX_BUFFERS = 8
MAX_VERTEX_ATTRIBUTES = 16
VALID_TIERS = ("bootstrap", "scene", "optional")
VALID_SOURCES = ("builtin", "project")
VALID_ORIENTATIONS = ("Direct", "OffscreenFbo")
VALID_SLOT_COUNTS = (0, 1, 2, 4, 8)
VALID_SCALARS_INPUT = ("f32", "u32")
VALID_SCALARS_UBO = ("f32", "i32", "u32")
VALID_RESOURCE_KINDS = ("buffer", "texture", "sampler")

# Exact enum names from engine/rendering/rhi/binding/pipeline.hpp & device/rhi_types.hpp + Unorm8x4.
VERTEX_FORMATS: dict[str, tuple[str, int, int]] = {
    # name -> (expected_vs_scalar, components, byte_size)
    "Float32": ("f32", 1, 4),
    "Float32x2": ("f32", 2, 8),
    "Float32x3": ("f32", 3, 12),
    "Float32x4": ("f32", 4, 16),
    "Unorm8x4": ("f32", 4, 4),
    "Uint8x4": ("u32", 4, 4),
    "Uint16x2": ("u32", 2, 4),
    "Uint16x4": ("u32", 4, 8),
    "Uint32": ("u32", 1, 4),
}

PRIMITIVE_TOPOLOGIES = frozenset({"TriangleList", "TriangleStrip", "LineList", "PointList"})
CULL_MODES = frozenset({"None", "Front", "Back"})
FRONT_FACES = frozenset({"CounterClockwise", "Clockwise"})
COMPARE_OPS = frozenset({"Never", "Less", "Equal", "LessEqual", "Greater", "NotEqual", "GreaterEqual", "Always"})
BLEND_FACTORS = frozenset({
    "Zero", "One", "SrcColor", "OneMinusSrcColor", "SrcAlpha", "OneMinusSrcAlpha",
    "DstColor", "OneMinusDstColor", "DstAlpha", "OneMinusDstAlpha",
})
BLEND_OPS = frozenset({"Add", "Subtract", "ReverseSubtract", "Min", "Max"})
RHI_FORMATS = frozenset({
    "Undefined", "R8Unorm", "RG8Unorm", "RGBA8Unorm", "RGBA8Srgb", "BGRA8Unorm", "BGRA8Srgb",
    "R16Float", "RG16Float", "RGBA16Float", "R32Float", "R32Uint", "RGB10A2Unorm", "RG11B10Float",
    "D16Unorm", "D24UnormS8Uint", "D32Float",
    "BC1RGBAUnorm", "BC2RGBAUnorm", "BC3RGBAUnorm", "BC4RUnorm", "BC5RGUnorm",
    "BC6HRGBUfloat", "BC7RGBAUnorm", "ETC2RGB8Unorm", "ETC2RGBA8Unorm", "ASTC4x4Unorm",
})
COLOR_TARGET_FORMATS = frozenset({
    "R8Unorm", "RG8Unorm", "RGBA8Unorm", "RGBA8Srgb", "BGRA8Unorm", "BGRA8Srgb",
    "R16Float", "RG16Float", "RGBA16Float", "R32Float", "RGB10A2Unorm", "RG11B10Float",
})
DEPTH_STENCIL_FORMATS = frozenset({"Undefined", "D16Unorm", "D24UnormS8Uint", "D32Float"})
VALID_SAMPLE_COUNTS = frozenset({1, 2, 4, 8})
DISABLED_BLEND_COMPONENT = ["One", "Zero", "Add"]

_ROOT_KEYS = frozenset({
    "schemaVersion", "target", "backendType", "buildId", "diskCacheHeader",
    "stages", "programs", "pipelines", "uses", "tiers",
    "builtinPipelines", "requiredVariants", "totalVariants",
})
_DISK_CACHE_KEYS = frozenset({
    "backendType", "buildId", "engineCacheVersion", "gpuVendorId", "deviceId", "driverVersion",
})
_STAGE_KEYS = frozenset({
    "variantKey", "stage", "entryPoint", "outputOrientation", "bundlePath", "nvshVersion",
    "payloadSha256", "layoutSha256", "reflectionSha256", "request", "reflection",
})
_REQUEST_KEYS = frozenset({"shaderId", "source", "sourceEntry", "dependencies", "defines", "tools", "options"})
_REFLECTION_KEYS = frozenset({"layout", "blocks", "pairs", "metalBindings"})
_LAYOUT_KEYS = frozenset({"inputs", "resources"})
_PROGRAM_KEYS = frozenset({
    "programKey", "vs", "fs", "inputs", "materialLayout", "mapping", "mappingSha256", "linkOptions",
})
_MAPPING_KEYS = frozenset({"blocks", "pairs", "metalBindings"})
_PIPELINE_KEYS = frozenset({
    "pipelineKey", "programKey", "vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount",
})
_VERTEX_LAYOUT_KEYS = frozenset({"buffers", "attributes"})
_STATE_KEYS = frozenset({"vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount"})
_PASS_SPEC_KEYS = frozenset({
    "materialId", "passId", "vertex", "fragment", "defines", "slotCounts", "orientations", "usage", "state",
})
_TIERS_KEYS = frozenset({"bootstrap", "scene", "optional"})


class PackageError(ShaderError):
    """Structured SHADER_PACKAGE.md §5 diagnostic error."""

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
    ):
        self.detail = {
            "code": code,
            "target": target,
            "backendType": backend_type,
            "buildId": build_id,
            "path": path,
            "field": field,
            "key": key,
            "expected": expected,
            "actual": actual,
        }
        loc = path or field or "<shader_package>"
        super().__init__(code, message, loc)


def _check_exact_keys(obj: Any, expected: frozenset[str], field: str, code: str = "shader_schema") -> dict[str, Any]:
    if not isinstance(obj, dict):
        raise PackageError(code, f"{field} must be a JSON object", field=field)
    actual = set(obj.keys())
    if actual != expected:
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        raise PackageError(
            code,
            f"{field} key mismatch (missing={missing}, unknown={extra})",
            field=field,
            expected=sorted(expected),
            actual=sorted(actual),
        )
    return obj


def _check_bool(val: Any, field: str, code: str = "shader_schema") -> bool:
    if type(val) is not bool:
        raise PackageError(code, f"{field} must be a JSON boolean", field=field)
    return val


def _check_build_id(build_id: Any, field: str = "buildId", code: str = "shader_schema") -> str:
    validate_utf8_name(build_id, field, allow_empty=False, error_code=code)
    raw = build_id.encode("utf-8")
    if not (1 <= len(raw) <= 63):
        raise PackageError(code, f"{field} must be 1..63 UTF-8 bytes", field=field)
    return build_id


def _utf8_key(s: str) -> bytes:
    return s.encode("utf-8")


def _canonical_wire(obj: Any, field: str, code: str = "shader_schema") -> bytes:
    try:
        return canonical_v2(obj)
    except (TypeError, ValueError) as exc:
        raise PackageError(code, f"{field} is not valid canonical JSON: {exc}", field=field) from exc


def _validate_stage_bundle_path(
    bundle_path: Any,
    *,
    target: str,
    backend_type: str,
    field: str = "bundlePath",
    key: str = "",
) -> str:
    bpath = validate_rel_path(bundle_path, field, error_code="shader_artifact")
    expected_prefix = f"shaders/{target}/{backend_type}/"
    if not bpath.startswith(expected_prefix):
        raise PackageError(
            "shader_target",
            f"bundlePath {bpath!r} must reside under {expected_prefix!r} with .nvsh suffix",
            field=field,
            path=bpath,
            key=key,
        )
    leaf = bpath[len(expected_prefix):]
    if "/" in leaf or not leaf.endswith(".nvsh") or len(leaf) <= 5:
        raise PackageError(
            "shader_target",
            f"bundlePath {bpath!r} must be a flat <name>.nvsh file directly under {expected_prefix!r}",
            field=field,
            path=bpath,
            key=key,
        )
    return bpath


def _validate_use_row(u: Any, idx: int) -> list:
    if not isinstance(u, (list, tuple)) or len(u) != 7:
        raise PackageError("shader_schema", f"uses[{idx}] must be a 7-tuple", field=f"uses[{idx}]")
    src, mat_id, pass_id, scene_id, tier, k, pkey = u
    if not isinstance(src, str) or src not in VALID_SOURCES:
        raise PackageError("shader_schema", f"invalid use source {src!r}", field=f"uses[{idx}][0]")
    validate_utf8_name(mat_id, f"uses[{idx}][1]", error_code="shader_schema")
    validate_utf8_name(pass_id, f"uses[{idx}][2]", error_code="shader_schema")
    if src == "project" and mat_id.startswith("Runtime2D."):
        raise PackageError("shader_schema", "project use cannot use Runtime2D. prefix", field=f"uses[{idx}][1]")
    if not isinstance(tier, str) or tier not in VALID_TIERS:
        raise PackageError("shader_schema", f"invalid tier {tier!r}", field=f"uses[{idx}][4]")
    validate_utf8_name(scene_id, f"uses[{idx}][3]", allow_empty=(tier != "scene"), error_code="shader_schema")
    if tier != "scene" and scene_id != "":
        raise PackageError("shader_schema", "non-scene use must have empty sceneId", field=f"uses[{idx}][3]")
    validate_u32(k, f"uses[{idx}][5]", error_code="shader_schema")
    if k not in VALID_SLOT_COUNTS:
        raise PackageError("shader_schema", f"invalid slot count k={k}", field=f"uses[{idx}][5]")
    validate_hex64(pkey, f"uses[{idx}][6]", error_code="shader_coverage")
    return [src, mat_id, pass_id, scene_id, tier, k, pkey]


def _check_strictly_sorted(items: list, key_fn, field: str, code: str = "shader_schema") -> None:
    prev = None
    for idx, item in enumerate(items):
        cur = key_fn(item)
        if prev is not None and not (prev < cur):
            raise PackageError(
                code,
                f"{field}[{idx}] violates strict ascending order or duplicates previous key",
                field=f"{field}[{idx}]",
            )
        prev = cur


# ---------------------------------------------------------------------------
# §1.1 Unified Builtin / Project ShaderPass Request Validation
# ---------------------------------------------------------------------------

def validate_project_config_no_legacy(project_config: dict[str, Any]) -> None:
    """Reject non-empty legacy shaderVariants / requiredShaderVariants on formal v2 export (§1.1)."""
    if not isinstance(project_config, dict):
        raise PackageError("shader_schema", "project config must be a JSON object")
    for legacy_key in ("shaderVariants", "requiredShaderVariants"):
        val = project_config.get(legacy_key)
        if legacy_key in project_config and not isinstance(val, (list, dict)):
            raise PackageError("shader_schema", f"invalid legacy '{legacy_key}'", field=legacy_key)
        if val:
            raise PackageError(
                "shader_schema",
                f"legacy '{legacy_key}' cannot be used in v2 export; migrate to 'shaderPasses'",
                field=legacy_key,
                actual=len(val),
            )


def validate_pass_spec(spec: dict[str, Any], *, source: str) -> dict[str, Any]:
    """Validate one builtin or project shaderPasses entry per SHADER_PACKAGE.md §1.1."""
    if source not in VALID_SOURCES:
        raise PackageError("shader_schema", f"invalid pass source {source!r}", field="source")
    _check_exact_keys(spec, _PASS_SPEC_KEYS, "shaderPass", code="shader_schema")

    material_id = validate_utf8_name(spec["materialId"], "materialId", error_code="shader_schema")
    pass_id = validate_utf8_name(spec["passId"], "passId", error_code="shader_schema")
    if source == "project" and material_id.startswith("Runtime2D."):
        raise PackageError(
            "shader_schema",
            f"materialId {material_id!r} uses reserved 'Runtime2D.' prefix",
            field="materialId",
        )

    for stage_field in ("vertex", "fragment"):
        tup = spec[stage_field]
        if not isinstance(tup, list) or len(tup) != 3:
            raise PackageError("shader_schema", f"{stage_field} must be [shaderId, relPath, sourceEntry]", field=stage_field)
        validate_utf8_name(tup[0], f"{stage_field}[0]", error_code="shader_schema")
        validate_rel_path(tup[1], f"{stage_field}[1]", error_code="shader_artifact")
        validate_utf8_name(tup[2], f"{stage_field}[2]", error_code="shader_schema")

    defines = spec["defines"]
    if not isinstance(defines, list):
        raise PackageError("shader_schema", "defines must be an array of [name, value]", field="defines")
    seen_defs: dict[str, str] = {}
    for idx, pair in enumerate(defines):
        if not isinstance(pair, list) or len(pair) != 2:
            raise PackageError("shader_schema", f"defines[{idx}] must be [name, value]", field=f"defines[{idx}]")
        k = validate_utf8_name(pair[0], f"defines[{idx}][0]", error_code="shader_schema")
        v = validate_utf8_name(pair[1], f"defines[{idx}][1]", allow_empty=True, error_code="shader_schema")
        if k == "NOVA_TEXTURE_SLOTS":
            raise PackageError(
                "shader_schema",
                "shaderPasses must not manually set NOVA_TEXTURE_SLOTS; use slotCounts",
                field=f"defines[{idx}]",
            )
        if k in seen_defs and seen_defs[k] != v:
            raise PackageError("shader_schema", f"conflicting duplicate define {k!r}", field=f"defines[{idx}]")
        seen_defs[k] = v

    slot_counts = spec["slotCounts"]
    if not isinstance(slot_counts, list) or not slot_counts:
        raise PackageError("shader_schema", "slotCounts must be a non-empty array", field="slotCounts")
    for idx, k in enumerate(slot_counts):
        validate_u32(k, f"slotCounts[{idx}]", error_code="shader_schema")
        if k not in VALID_SLOT_COUNTS:
            raise PackageError("shader_schema", f"invalid slotCount {k}", field=f"slotCounts[{idx}]")
    _check_strictly_sorted(slot_counts, lambda x: x, "slotCounts", code="shader_schema")
    if 0 in slot_counts and len(slot_counts) > 1:
        raise PackageError("shader_schema", "slotCounts cannot mix 0 with positive slot counts", field="slotCounts")

    orientations = spec["orientations"]
    if not isinstance(orientations, list) or not orientations:
        raise PackageError("shader_schema", "orientations must be a non-empty array", field="orientations")
    for idx, o in enumerate(orientations):
        validate_utf8_name(o, f"orientations[{idx}]")
        if o not in VALID_ORIENTATIONS:
            raise PackageError("shader_target", f"unsupported orientation {o!r}", field=f"orientations[{idx}]")
    if len(set(orientations)) != len(orientations):
        raise PackageError("shader_schema", "duplicate orientation in orientations", field="orientations")

    usage = spec["usage"]
    if not isinstance(usage, list) or not usage:
        raise PackageError("shader_schema", "usage must be a non-empty array of [tier, sceneId]", field="usage")
    for idx, row in enumerate(usage):
        if not isinstance(row, list) or len(row) != 2:
            raise PackageError("shader_schema", f"usage[{idx}] must be [tier, sceneId]", field=f"usage[{idx}]")
        tier, scene_id = row
        if tier not in VALID_TIERS:
            raise PackageError("shader_schema", f"invalid tier {tier!r}", field=f"usage[{idx}][0]")
        validate_utf8_name(scene_id, f"usage[{idx}][1]", allow_empty=(tier != "scene"), error_code="shader_schema")
        if tier != "scene" and scene_id != "":
            raise PackageError("shader_schema", f"non-scene tier {tier!r} must have empty sceneId", field=f"usage[{idx}][1]")

    _check_exact_keys(spec["state"], _STATE_KEYS, "state", code="shader_schema")
    validate_fixed_state(spec["state"])
    return spec


def validate_pass_specs_list(specs: list[dict[str, Any]], *, source: str) -> list[dict[str, Any]]:
    if source not in VALID_SOURCES:
        raise PackageError("shader_schema", f"invalid pass source {source!r}", field="source")
    if not isinstance(specs, list):
        raise PackageError("shader_schema", "shaderPasses must be an array", field="shaderPasses")
    seen_ids: set[tuple[str, str]] = set()
    for idx, item in enumerate(specs):
        validate_pass_spec(item, source=source)
        pair = (item["materialId"], item["passId"])
        if pair in seen_ids:
            raise PackageError(
                "shader_schema",
                f"duplicate (materialId, passId)={pair!r}",
                field=f"shaderPasses[{idx}]",
            )
        seen_ids.add(pair)
    return specs


# ---------------------------------------------------------------------------
# §2 & §3 Stage Request, Reflection, and Key Calculation
# ---------------------------------------------------------------------------

def validate_stage_request(req: Any, *, field: str = "request") -> dict[str, Any]:
    _check_exact_keys(req, _REQUEST_KEYS, field, code="shader_schema")
    validate_utf8_name(req["shaderId"], f"{field}.shaderId", error_code="shader_schema")
    validate_utf8_name(req["sourceEntry"], f"{field}.sourceEntry", error_code="shader_schema")

    src = req["source"]
    if not isinstance(src, list) or len(src) != 2:
        raise PackageError("shader_schema", f"{field}.source must be [path, sha256]", field=f"{field}.source")
    main_path = validate_rel_path(src[0], f"{field}.source[0]", error_code="shader_artifact")
    validate_hex64(src[1], f"{field}.source[1]", error_code="shader_schema")

    deps = req["dependencies"]
    if not isinstance(deps, list):
        raise PackageError("shader_schema", f"{field}.dependencies must be an array", field=f"{field}.dependencies")
    if len(deps) > MAX_REQUEST_DEPENDENCIES:
        raise PackageError("shader_schema", f"{field}.dependencies exceeds {MAX_REQUEST_DEPENDENCIES} entries", field=f"{field}.dependencies")
    for idx, dep in enumerate(deps):
        if not isinstance(dep, list) or len(dep) != 2:
            raise PackageError("shader_schema", f"{field}.dependencies[{idx}] must be [path, sha256]", field=f"{field}.dependencies[{idx}]")
        p = validate_rel_path(dep[0], f"{field}.dependencies[{idx}][0]", error_code="shader_artifact")
        if p == main_path:
            raise PackageError("shader_schema", f"{field}.dependencies must exclude main source {main_path!r}", field=f"{field}.dependencies[{idx}]")
        validate_hex64(dep[1], f"{field}.dependencies[{idx}][1]", error_code="shader_schema")
    _check_strictly_sorted(deps, lambda d: _utf8_key(d[0]), f"{field}.dependencies", code="shader_schema")

    defines = req["defines"]
    if not isinstance(defines, list):
        raise PackageError("shader_schema", f"{field}.defines must be an array", field=f"{field}.defines")
    if len(defines) > MAX_REQUEST_DEFINES:
        raise PackageError("shader_schema", f"{field}.defines exceeds {MAX_REQUEST_DEFINES} entries", field=f"{field}.defines")
    for idx, d in enumerate(defines):
        if not isinstance(d, list) or len(d) != 2:
            raise PackageError("shader_schema", f"{field}.defines[{idx}] must be [name, value]", field=f"{field}.defines[{idx}]")
        validate_utf8_name(d[0], f"{field}.defines[{idx}][0]", error_code="shader_schema")
        validate_utf8_name(d[1], f"{field}.defines[{idx}][1]", allow_empty=True, error_code="shader_schema")
    _check_strictly_sorted(defines, lambda d: _utf8_key(d[0]), f"{field}.defines", code="shader_schema")

    tools = req["tools"]
    if not isinstance(tools, list) or not tools:
        raise PackageError("shader_schema", f"{field}.tools must be a non-empty array", field=f"{field}.tools")
    if len(tools) > MAX_REQUEST_TOOLS:
        raise PackageError("shader_schema", f"{field}.tools exceeds {MAX_REQUEST_TOOLS} entries", field=f"{field}.tools")
    tool_names: set[str] = set()
    for idx, t in enumerate(tools):
        if not isinstance(t, list) or len(t) != 3:
            raise PackageError("shader_schema", f"{field}.tools[{idx}] must be [name, version, sha256]", field=f"{field}.tools[{idx}]")
        tname = validate_utf8_name(t[0], f"{field}.tools[{idx}][0]", error_code="shader_schema")
        validate_utf8_name(t[1], f"{field}.tools[{idx}][1]", error_code="shader_schema")
        validate_hex64(t[2], f"{field}.tools[{idx}][2]", error_code="shader_schema")
        tool_names.add(tname)
    _check_strictly_sorted(tools, lambda t: _utf8_key(t[0]), f"{field}.tools", code="shader_schema")

    options = req["options"]
    if not isinstance(options, list):
        raise PackageError("shader_schema", f"{field}.options must be an array", field=f"{field}.options")
    if len(options) > MAX_REQUEST_OPTIONS:
        raise PackageError("shader_schema", f"{field}.options exceeds {MAX_REQUEST_OPTIONS} entries", field=f"{field}.options")
    for idx, o in enumerate(options):
        if not isinstance(o, list) or len(o) != 2 or not isinstance(o[1], list):
            raise PackageError("shader_schema", f"{field}.options[{idx}] must be [toolName, args[]]", field=f"{field}.options[{idx}]")
        if len(o[1]) > MAX_REQUEST_OPTION_ARGS:
            raise PackageError("shader_schema", f"{field}.options[{idx}][1] exceeds {MAX_REQUEST_OPTION_ARGS} args", field=f"{field}.options[{idx}][1]")
        tname = validate_utf8_name(o[0], f"{field}.options[{idx}][0]", error_code="shader_schema")
        if tname not in tool_names:
            raise PackageError("shader_schema", f"{field}.options[{idx}] references undeclared tool {tname!r}", field=f"{field}.options[{idx}]")
        for a_idx, arg in enumerate(o[1]):
            validate_utf8_name(arg, f"{field}.options[{idx}][1][{a_idx}]", allow_empty=True, error_code="shader_schema")
    return req


def validate_reflection_v2(
    refl: Any,
    *,
    stage: str,
    target: str,
    backend_type: str,
    field: str = "reflection",
) -> dict[str, Any]:
    """Validate SHADER_PACKAGE.md §3 reflection object."""
    spec = resolve_target_spec(target, backend_type)
    if not isinstance(stage, str) or stage not in ("vertex", "fragment"):
        raise PackageError("shader_stage", f"invalid stage {stage!r}", field=field)
    _check_exact_keys(refl, _REFLECTION_KEYS, field, code="shader_schema")
    layout = _check_exact_keys(refl["layout"], _LAYOUT_KEYS, f"{field}.layout", code="shader_schema")

    # 1. inputs
    inputs = layout["inputs"]
    if not isinstance(inputs, list):
        raise PackageError("shader_schema", f"{field}.layout.inputs must be an array", field=f"{field}.layout.inputs")
    if len(inputs) > MAX_STAGE_INPUTS:
        raise PackageError("shader_schema", f"{field}.layout.inputs exceeds {MAX_STAGE_INPUTS} entries", field=f"{field}.layout.inputs")
    if stage == "fragment" and len(inputs) != 0:
        raise PackageError("shader_stage", "fragment reflection.layout.inputs must be empty", field=f"{field}.layout.inputs")
    for idx, inp in enumerate(inputs):
        if not isinstance(inp, list) or len(inp) != 3:
            raise PackageError("shader_schema", f"invalid input tuple at {field}.layout.inputs[{idx}]", field=f"{field}.layout.inputs[{idx}]")
        loc = validate_u32(inp[0], f"{field}.layout.inputs[{idx}][0]", error_code="shader_schema")
        scalar = validate_utf8_name(inp[1], f"{field}.layout.inputs[{idx}][1]", error_code="shader_schema")
        comps = validate_u32(inp[2], f"{field}.layout.inputs[{idx}][2]", error_code="shader_schema")
        if loc > 15 or scalar not in VALID_SCALARS_INPUT or not (1 <= comps <= 4):
            raise PackageError("shader_stage", f"invalid input spec {inp!r}", field=f"{field}.layout.inputs[{idx}]")
    _check_strictly_sorted(inputs, lambda x: x[0], f"{field}.layout.inputs", code="shader_schema")

    # 2. resources
    resources = layout["resources"]
    if not isinstance(resources, list):
        raise PackageError("shader_schema", f"{field}.layout.resources must be an array", field=f"{field}.layout.resources")
    if len(resources) > MAX_STAGE_RESOURCES:
        raise PackageError("shader_schema", f"{field}.layout.resources exceeds {MAX_STAGE_RESOURCES} entries", field=f"{field}.layout.resources")
    res_by_slot: dict[tuple[int, int], tuple[str, int, list]] = {}
    for idx, res in enumerate(resources):
        if not isinstance(res, list) or len(res) != 5:
            raise PackageError("shader_schema", f"invalid resource tuple at {field}.layout.resources[{idx}]", field=f"{field}.layout.resources[{idx}]")
        grp = validate_u32(res[0], f"{field}.layout.resources[{idx}][0]", error_code="shader_schema")
        bnd = validate_u32(res[1], f"{field}.layout.resources[{idx}][1]", error_code="shader_schema")
        kind = validate_utf8_name(res[2], f"{field}.layout.resources[{idx}][2]", error_code="shader_schema")
        byte_size = validate_u32(res[3], f"{field}.layout.resources[{idx}][3]", error_code="shader_schema")
        members = res[4]
        if grp > 3 or bnd > 15:
            raise PackageError("shader_stage", f"resource slot ({grp},{bnd}) exceeds Nova limits", field=f"{field}.layout.resources[{idx}]")
        if kind not in VALID_RESOURCE_KINDS:
            raise PackageError("shader_stage", f"unsupported 2D resource kind {kind!r}", field=f"{field}.layout.resources[{idx}]")
        if not isinstance(members, list):
            raise PackageError("shader_schema", "resource members must be an array", field=f"{field}.layout.resources[{idx}][4]")
        if kind in ("texture", "sampler"):
            if byte_size != 0 or members:
                raise PackageError("shader_stage", f"{kind} resource must have byteSize=0 and members=[]", field=f"{field}.layout.resources[{idx}]")
        else:
            if byte_size == 0:
                raise PackageError("shader_stage", "buffer resource must have byteSize > 0", field=f"{field}.layout.resources[{idx}]")
            _validate_ubo_members(members, byte_size, f"{field}.layout.resources[{idx}][4]")
        res_by_slot[(grp, bnd)] = (kind, byte_size, members)
    _check_strictly_sorted(resources, lambda r: (r[0], r[1]), f"{field}.layout.resources", code="shader_schema")

    # 3. blocks
    blocks = refl["blocks"]
    if not isinstance(blocks, list):
        raise PackageError("shader_schema", f"{field}.blocks must be an array", field=f"{field}.blocks")
    if len(blocks) > MAX_STAGE_BLOCKS:
        raise PackageError("shader_schema", f"{field}.blocks exceeds {MAX_STAGE_BLOCKS} entries", field=f"{field}.blocks")
    for idx, blk in enumerate(blocks):
        if not isinstance(blk, list) or len(blk) != 4:
            raise PackageError("shader_schema", f"invalid block entry at {field}.blocks[{idx}]", field=f"{field}.blocks[{idx}]")
        grp = validate_u32(blk[0], f"{field}.blocks[{idx}][0]", error_code="shader_schema")
        bnd = validate_u32(blk[1], f"{field}.blocks[{idx}][1]", error_code="shader_schema")
        validate_utf8_name(blk[2], f"{field}.blocks[{idx}][2]", error_code="shader_stage")
        _check_bool(blk[3], f"{field}.blocks[{idx}][3]", code="shader_schema")
        if res_by_slot.get((grp, bnd), (None,))[0] != "buffer":
            raise PackageError("shader_stage", f"block ({grp},{bnd}) does not reference a buffer resource", field=f"{field}.blocks[{idx}]")
    _check_strictly_sorted(blocks, lambda b: (b[0], b[1]), f"{field}.blocks", code="shader_schema")
    buffer_slots = {slot for slot, info in res_by_slot.items() if info[0] == "buffer"}
    if {(b[0], b[1]) for b in blocks} != buffer_slots:
        raise PackageError("shader_stage", "blocks set does not match buffer resources", field=f"{field}.blocks")

    # 4. pairs
    pairs = refl["pairs"]
    if not isinstance(pairs, list):
        raise PackageError("shader_schema", f"{field}.pairs must be an array", field=f"{field}.pairs")
    if len(pairs) > MAX_STAGE_PAIRS:
        raise PackageError("shader_schema", f"{field}.pairs exceeds {MAX_STAGE_PAIRS} entries", field=f"{field}.pairs")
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
    if len(metal) > MAX_STAGE_METAL_BINDINGS:
        raise PackageError("shader_schema", f"{field}.metalBindings exceeds {MAX_STAGE_METAL_BINDINGS} entries", field=f"{field}.metalBindings")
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
            kind = validate_utf8_name(mb[3], f"{field}.metalBindings[{idx}][3]", error_code="shader_schema")
            validate_u32(mb[4], f"{field}.metalBindings[{idx}][4]", error_code="shader_schema")
            if elem != 0 or res_by_slot.get((grp, bnd), (None,))[0] != kind:
                raise PackageError("shader_stage", f"invalid metalBinding {mb!r}", field=f"{field}.metalBindings[{idx}]")
        _check_strictly_sorted(metal, lambda m: (m[0], m[1], m[2]), f"{field}.metalBindings", code="shader_schema")
        if metal != metal_bindings(resources, stage):
            raise PackageError("shader_stage", "missing or mismatched Metal resource indices", field=f"{field}.metalBindings")

    return refl


def _validate_ubo_members(members: list, block_size: int, field: str) -> None:
    if len(members) > MAX_UBO_MEMBERS:
        raise PackageError("shader_schema", f"UBO member list {field} exceeds {MAX_UBO_MEMBERS} entries", field=field)
    seen_names: set[str] = set()
    prev_end = 0
    prev_off = -1
    for idx, m in enumerate(members):
        if not isinstance(m, list) or len(m) != 10:
            raise PackageError("shader_schema", f"UBO member {field}[{idx}] must have 10 fields", field=f"{field}[{idx}]")
        name = validate_utf8_name(m[0], f"{field}[{idx}][0]", error_code="shader_stage")
        if name in seen_names:
            raise PackageError("shader_stage", f"duplicate UBO member name {name!r}", field=f"{field}[{idx}]")
        seen_names.add(name)
        scalar = m[1]
        rows = validate_u32(m[2], f"{field}[{idx}][2]", error_code="shader_schema")
        cols = validate_u32(m[3], f"{field}[{idx}][3]", error_code="shader_schema")
        offset = validate_u32(m[4], f"{field}[{idx}][4]", error_code="shader_schema")
        size = validate_u32(m[5], f"{field}[{idx}][5]", error_code="shader_schema")
        count = validate_u32(m[6], f"{field}[{idx}][6]", error_code="shader_schema")
        arr_stride = validate_u32(m[7], f"{field}[{idx}][7]", error_code="shader_schema")
        mat_stride = validate_u32(m[8], f"{field}[{idx}][8]", error_code="shader_schema")
        row_major = _check_bool(m[9], f"{field}[{idx}][9]", code="shader_schema")

        if scalar not in VALID_SCALARS_UBO or not (1 <= rows <= 4) or not (1 <= cols <= 4):
            raise PackageError("shader_stage", f"invalid UBO member type {m[:4]!r}", field=f"{field}[{idx}]")
        if count < 1 or size == 0:
            raise PackageError("shader_stage", f"invalid UBO member count/size for {name!r}", field=f"{field}[{idx}]")
        if (offset % 4) != 0 or (size % 4) != 0 or (arr_stride % 4) != 0 or (mat_stride % 4) != 0:
            raise PackageError(
                "shader_stage",
                f"UBO member {name!r} offset/size/stride must be 4-byte aligned",
                field=f"{field}[{idx}]",
            )
        if count == 1 and arr_stride != 0:
            raise PackageError("shader_stage", f"non-array member {name!r} must have arrayStride=0", field=f"{field}[{idx}]")
        if cols == 1 and (mat_stride != 0 or row_major):
            raise PackageError("shader_stage", f"non-matrix member {name!r} must have matrixStride=0 and rowMajor=false", field=f"{field}[{idx}]")
        elem_min = 4 * rows * cols
        if cols > 1:
            major_dim = rows if row_major else cols
            minor_dim = cols if row_major else rows
            if mat_stride < 4 * minor_dim:
                raise PackageError("shader_stage", f"matrixStride too small for {name!r}", field=f"{field}[{idx}]")
            elem_min = mat_stride * major_dim
        if count > 1:
            if arr_stride < elem_min:
                raise PackageError("shader_stage", f"arrayStride too small for {name!r}", field=f"{field}[{idx}]")
            min_total = arr_stride * count
        else:
            min_total = elem_min
        if size < min_total:
            raise PackageError("shader_stage", f"UBO member size {size} < minimum {min_total} for {name!r}", field=f"{field}[{idx}]")
        if offset < prev_off or offset < prev_end:
            raise PackageError("shader_stage", f"UBO member {name!r} overlaps or is unsorted", field=f"{field}[{idx}]")
        if offset + size > block_size:
            raise PackageError("shader_stage", f"UBO member {name!r} exceeds block byteSize {block_size}", field=f"{field}[{idx}]")
        prev_off = offset
        prev_end = offset + size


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
    """Exact variantKey formula from SHADER_PACKAGE.md §2."""
    return hash_v2([
        "stage", 2, target, backend_type, nvsh_version, stage,
        entry_point, output_orientation, request, layout_sha256,
    ])


def build_stage_record(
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
    """Construct and validate a SHADER_PACKAGE.md §2 stage record."""
    spec = resolve_target_spec(target, backend_type)
    if not isinstance(stage, str) or stage not in ("vertex", "fragment"):
        raise PackageError("shader_stage", f"invalid stage {stage!r}")
    if not isinstance(output_orientation, str) or output_orientation not in VALID_ORIENTATIONS:
        raise PackageError("shader_target", f"invalid outputOrientation {output_orientation!r}")
    if stage == "fragment" and output_orientation != "Direct":
        raise PackageError("shader_stage", "fragment stage outputOrientation must be 'Direct'")
    validate_utf8_name(entry_point, "entryPoint", error_code="shader_stage")
    if len(entry_point.encode("utf-8")) > MAX_ENTRY_POINT_BYTES:
        raise PackageError("shader_stage", f"entryPoint exceeds {MAX_ENTRY_POINT_BYTES} UTF-8 bytes: {entry_point!r}")
    if spec.is_essl and entry_point != "main":
        raise PackageError("shader_stage", f"ESSL entryPoint must be 'main', got {entry_point!r}")
    if not isinstance(payload, (bytes, bytearray)):
        raise PackageError("shader_stage", "payload must be bytes")
    payload = bytes(payload)
    if not (1 <= len(payload) <= MAX_BUNDLE_BYTES):
        raise PackageError("shader_stage", f"payload size {len(payload)} invalid (must be 1..{MAX_BUNDLE_BYTES})")
    _validate_stage_bundle_path(bundle_path, target=target, backend_type=backend_type, field="bundlePath")
    validate_stage_request(request)
    validate_reflection_v2(reflection, stage=stage, target=target, backend_type=backend_type)

    payload_sha = digest(payload)
    layout_sha = hash_v2(reflection["layout"])
    refl_sha = hash_v2(reflection)
    vkey = compute_stage_variant_key(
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


# ---------------------------------------------------------------------------
# §3 & §4 Program Merging and Pipeline Validation
# ---------------------------------------------------------------------------

def merge_program_reflection(
    vs_refl: dict[str, Any],
    fs_refl: dict[str, Any],
    *,
    target: str,
    backend_type: str,
) -> tuple[list, list, dict[str, Any], str]:
    """Merge VS (stageBit=1) and FS (stageBit=2) reflection per SHADER_PACKAGE.md §3.

    Returns (inputs, materialLayout, mapping, mappingSha256).
    """
    spec = resolve_target_spec(target, backend_type)
    inputs = list(vs_refl["layout"]["inputs"])

    # 1. Merge logical resources across stages (exact equality required on shared slot).
    merged_res: dict[tuple[int, int], tuple[list, bytes, int]] = {}
    for stage_bit, refl in ((1, vs_refl), (2, fs_refl)):
        for res in refl["layout"]["resources"]:
            slot = (res[0], res[1])
            body = res[2:]  # [kind, byteSize, members]
            body_wire = _canonical_wire(body, f"resource({slot[0]},{slot[1]})", code="shader_program")
            if slot in merged_res:
                prev_body, prev_wire, prev_vis = merged_res[slot]
                if prev_wire != body_wire:
                    raise PackageError(
                        "shader_program",
                        f"cross-stage resource conflict at ({slot[0]},{slot[1]})",
                        target=target,
                        backend_type=backend_type,
                        expected=prev_body,
                        actual=body,
                    )
                merged_res[slot] = (prev_body, prev_wire, prev_vis | stage_bit)
            else:
                merged_res[slot] = (body, body_wire, stage_bit)
    material_layout = [
        [slot[0], slot[1], body[0], body[1], body[2], vis]
        for slot, (body, _, vis) in sorted(merged_res.items())
    ]

    # 2. Merge UBO blocks across stages -> sequential point 0, 1, ...
    merged_blocks: dict[tuple[int, int], list] = {}
    essl_block_name_owner: dict[str, tuple[int, int]] = {}
    for stage_bit, refl in ((1, vs_refl), (2, fs_refl)):
        for blk in refl["blocks"]:
            slot = (blk[0], blk[1])
            name, may_opt = blk[2], blk[3]
            if spec.is_essl and name:
                owner = essl_block_name_owner.get(name)
                if owner is not None and owner != slot:
                    raise PackageError(
                        "shader_program",
                        f"ESSL UBO alias collision: {name!r} maps to both {owner} and {slot}",
                        target=target,
                        backend_type=backend_type,
                    )
                essl_block_name_owner[name] = slot
            merged_blocks.setdefault(slot, []).append([stage_bit, name, may_opt])
    out_blocks = [
        [slot[0], slot[1], point, aliases]
        for point, (slot, aliases) in enumerate(sorted(merged_blocks.items()))
    ]

    # 3. Merge combined image+sampler pairs across stages -> sequential unit 0, 1, ...
    merged_pairs: dict[tuple[int, int, int, int], list] = {}
    essl_pair_name_owner: dict[str, tuple[int, int, int, int]] = {}
    for stage_bit, refl in ((1, vs_refl), (2, fs_refl)):
        for pair in refl["pairs"]:
            key = (pair[0], pair[1], pair[2], pair[3])
            name, may_opt = pair[4], pair[5]
            if spec.is_essl and name:
                owner = essl_pair_name_owner.get(name)
                if owner is not None and owner != key:
                    raise PackageError(
                        "shader_program",
                        f"ESSL combined sampler alias collision: {name!r} maps to both {owner} and {key}",
                        target=target,
                        backend_type=backend_type,
                    )
                essl_pair_name_owner[name] = key
            merged_pairs.setdefault(key, []).append([stage_bit, name, may_opt])
    out_pairs = [
        [key[0], key[1], key[2], key[3], unit, aliases]
        for unit, (key, aliases) in enumerate(sorted(merged_pairs.items()))
    ]
    if len(out_pairs) > MAX_STAGE_PAIRS:
        raise PackageError(
            "shader_schema",
            f"merged program mapping.pairs exceeds {MAX_STAGE_PAIRS} entries ({len(out_pairs)})",
            target=target,
            backend_type=backend_type,
            field="mapping.pairs",
        )

    # 4. Metal bindings: prepend stageBit, VS first then FS.
    out_metal = []
    for stage_bit, refl in ((1, vs_refl), (2, fs_refl)):
        for mb in refl["metalBindings"]:
            out_metal.append([stage_bit, *mb])

    mapping = {
        "blocks": out_blocks,
        "pairs": out_pairs,
        "metalBindings": out_metal,
    }
    return inputs, material_layout, mapping, hash_v2(mapping)


def build_program_record(
    vs_stage: dict[str, Any],
    fs_stage: dict[str, Any],
    *,
    target: str,
    backend_type: str,
    link_options: list[str] | tuple[str, ...] = (),
) -> dict[str, Any]:
    """Merge a VS and FS stage record into a SHADER_PACKAGE.md §4 program record."""
    if not isinstance(vs_stage, dict) or not isinstance(fs_stage, dict):
        raise PackageError("shader_schema", "program stages must be stage record dicts")
    if vs_stage.get("stage") != "vertex" or fs_stage.get("stage") != "fragment":
        raise PackageError("shader_program", "program requires one vertex stage and one fragment stage")
    if not isinstance(link_options, (list, tuple)):
        raise PackageError("shader_schema", "linkOptions must be a list or tuple", field="linkOptions")
    link_opts = list(link_options)
    if link_opts:
        raise PackageError("shader_program", "v2 first edition requires linkOptions=[]", actual=link_opts)
    inputs, material_layout, mapping, mapping_sha = merge_program_reflection(
        vs_stage["reflection"],
        fs_stage["reflection"],
        target=target,
        backend_type=backend_type,
    )
    prog_key = hash_v2([
        "program", 2, target, backend_type,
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


def validate_fixed_state(
    state: dict[str, Any],
    *,
    vs_inputs: list | None = None,
    field: str = "pipeline",
) -> None:
    """Validate vertexLayout, primitive, depthStencil, colorTargets, sampleCount per SHADER_PACKAGE.md §4."""
    vlayout = _check_exact_keys(state["vertexLayout"], _VERTEX_LAYOUT_KEYS, f"{field}.vertexLayout", code="shader_schema")
    buffers = vlayout["buffers"]
    attributes = vlayout["attributes"]
    if not isinstance(buffers, list) or not isinstance(attributes, list):
        raise PackageError("shader_schema", "vertexLayout.buffers and attributes must be arrays", field=f"{field}.vertexLayout")
    if len(buffers) > MAX_VERTEX_BUFFERS:
        raise PackageError("shader_schema", f"{field}.vertexLayout.buffers exceeds {MAX_VERTEX_BUFFERS} entries", field=f"{field}.vertexLayout.buffers")
    if len(attributes) > MAX_VERTEX_ATTRIBUTES:
        raise PackageError("shader_schema", f"{field}.vertexLayout.attributes exceeds {MAX_VERTEX_ATTRIBUTES} entries", field=f"{field}.vertexLayout.attributes")

    buf_strides: dict[int, int] = {}
    for idx, buf in enumerate(buffers):
        if not isinstance(buf, list) or len(buf) != 3:
            raise PackageError("shader_schema", f"invalid vertex buffer tuple at {field}.vertexLayout.buffers[{idx}]", field=f"{field}.vertexLayout.buffers[{idx}]")
        slot = validate_u32(buf[0], f"{field}.vertexLayout.buffers[{idx}][0]", error_code="shader_schema")
        stride = validate_u32(buf[1], f"{field}.vertexLayout.buffers[{idx}][1]", error_code="shader_schema")
        _check_bool(buf[2], f"{field}.vertexLayout.buffers[{idx}][2]", code="shader_schema")
        if slot >= 8 or stride == 0 or stride > 4096 or (stride % 4) != 0:
            raise PackageError("shader_pipeline", f"invalid vertex buffer slot/stride {buf!r}", field=f"{field}.vertexLayout.buffers[{idx}]")
        buf_strides[slot] = stride
    _check_strictly_sorted(buffers, lambda b: b[0], f"{field}.vertexLayout.buffers", code="shader_schema")

    attr_by_loc: dict[int, tuple[str, int]] = {}
    slot_ranges: dict[int, list[tuple[int, int, int]]] = {}
    _fmt_align = {
        "Float32": 4, "Float32x2": 4, "Float32x3": 4, "Float32x4": 4,
        "Uint32": 4, "Uint16x2": 2, "Uint16x4": 2, "Unorm8x4": 4, "Uint8x4": 4,
    }
    for idx, attr in enumerate(attributes):
        if not isinstance(attr, list) or len(attr) != 4:
            raise PackageError("shader_schema", f"invalid vertex attribute tuple at {field}.vertexLayout.attributes[{idx}]", field=f"{field}.vertexLayout.attributes[{idx}]")
        loc = validate_u32(attr[0], f"{field}.vertexLayout.attributes[{idx}][0]", error_code="shader_schema")
        slot = validate_u32(attr[1], f"{field}.vertexLayout.attributes[{idx}][1]", error_code="shader_schema")
        fmt = validate_utf8_name(attr[2], f"{field}.vertexLayout.attributes[{idx}][2]")
        offset = validate_u32(attr[3], f"{field}.vertexLayout.attributes[{idx}][3]", error_code="shader_schema")
        if loc > 15 or fmt not in VERTEX_FORMATS:
            raise PackageError("shader_pipeline", f"invalid vertex attribute {attr!r}", field=f"{field}.vertexLayout.attributes[{idx}]")
        if slot not in buf_strides:
            raise PackageError("shader_pipeline", f"vertex attribute references undeclared buffer slot {slot}", field=f"{field}.vertexLayout.attributes[{idx}]")
        exp_scalar, comps, byte_size = VERTEX_FORMATS[fmt]
        if (offset % _fmt_align[fmt]) != 0:
            raise PackageError(
                "shader_pipeline",
                f"vertex attribute location {loc} offset {offset} is not aligned for {fmt}",
                field=f"{field}.vertexLayout.attributes[{idx}]",
            )
        if offset + byte_size > buf_strides[slot]:
            raise PackageError(
                "shader_pipeline",
                f"vertex attribute location {loc} range [{offset},{offset + byte_size}) exceeds buffer {slot} stride {buf_strides[slot]}",
                field=f"{field}.vertexLayout.attributes[{idx}]",
            )
        for prev_start, prev_end, prev_loc in slot_ranges.get(slot, ()):
            if not (offset + byte_size <= prev_start or prev_end <= offset):
                raise PackageError(
                    "shader_pipeline",
                    f"vertex attribute location {loc} [{offset},{offset + byte_size}) overlaps location {prev_loc} "
                    f"[{prev_start},{prev_end}) in buffer slot {slot}",
                    field=f"{field}.vertexLayout.attributes[{idx}]",
                )
        slot_ranges.setdefault(slot, []).append((offset, offset + byte_size, loc))
        attr_by_loc[loc] = (exp_scalar, comps)
    _check_strictly_sorted(attributes, lambda a: a[0], f"{field}.vertexLayout.attributes", code="shader_schema")

    unused_slots = sorted(set(buf_strides) - set(slot_ranges))
    if unused_slots:
        raise PackageError(
            "shader_pipeline",
            f"unused vertex buffer slot(s) declared without attributes: {unused_slots}",
            field=f"{field}.vertexLayout.buffers",
        )

    if vs_inputs is not None:
        if not isinstance(vs_inputs, list):
            raise PackageError("shader_schema", "vs_inputs must be an array", field=f"{field}.vertexLayout.attributes")
        expected_locs: dict[int, tuple[str, int]] = {}
        for idx, inp in enumerate(vs_inputs):
            if not isinstance(inp, list) or len(inp) != 3:
                raise PackageError("shader_schema", f"invalid vs_inputs[{idx}]", field=f"vs_inputs[{idx}]")
            in_loc = validate_u32(inp[0], f"vs_inputs[{idx}][0]", error_code="shader_schema")
            in_scalar = validate_utf8_name(inp[1], f"vs_inputs[{idx}][1]", error_code="shader_schema")
            in_comps = validate_u32(inp[2], f"vs_inputs[{idx}][2]", error_code="shader_schema")
            expected_locs[in_loc] = (in_scalar, in_comps)
        if attr_by_loc != expected_locs:
            raise PackageError(
                "shader_pipeline",
                "vertexLayout attributes do not match VS reflection inputs (location/scalar/components)",
                field=f"{field}.vertexLayout.attributes",
                expected=expected_locs,
                actual=attr_by_loc,
            )

    prim = state["primitive"]
    if not isinstance(prim, list) or len(prim) != 3:
        raise PackageError("shader_schema", f"{field}.primitive must be [topology, cullMode, frontFace]", field=f"{field}.primitive")
    for index, name in enumerate(prim):
        validate_utf8_name(name, f"{field}.primitive[{index}]")
    if prim[0] not in PRIMITIVE_TOPOLOGIES or prim[1] not in CULL_MODES or prim[2] not in FRONT_FACES:
        raise PackageError("shader_pipeline", f"invalid primitive state {prim!r}", field=f"{field}.primitive")

    ds = state["depthStencil"]
    if not isinstance(ds, list) or len(ds) != 4:
        raise PackageError("shader_schema", f"{field}.depthStencil must be [format, depthWriteEnabled, depthCompare, stencilEnabled]", field=f"{field}.depthStencil")
    validate_utf8_name(ds[0], f"{field}.depthStencil[0]")
    validate_utf8_name(ds[2], f"{field}.depthStencil[2]")
    if ds[0] not in DEPTH_STENCIL_FORMATS:
        raise PackageError("shader_pipeline", f"invalid depthStencil format {ds[0]!r}", field=f"{field}.depthStencil")
    dw = _check_bool(ds[1], f"{field}.depthStencil[1]", code="shader_schema")
    if ds[2] not in COMPARE_OPS:
        raise PackageError("shader_pipeline", f"invalid depthCompare {ds[2]!r}", field=f"{field}.depthStencil[2]")
    se = _check_bool(ds[3], f"{field}.depthStencil[3]", code="shader_schema")
    if ds[0] == "Undefined" and (dw or ds[2] != "Always" or se):
        raise PackageError("shader_pipeline", "Undefined depthStencil must be ['Undefined', false, 'Always', false]", field=f"{field}.depthStencil")
    if se and ds[0] != "D24UnormS8Uint":
        raise PackageError("shader_pipeline", "stencilEnabled requires depthStencil format 'D24UnormS8Uint'", field=f"{field}.depthStencil")

    targets = state["colorTargets"]
    if not isinstance(targets, list) or not targets or len(targets) > 4:
        raise PackageError("shader_pipeline", f"{field}.colorTargets must have 1..4 entries", field=f"{field}.colorTargets")
    for idx, ct in enumerate(targets):
        if not isinstance(ct, list) or len(ct) != 5:
            raise PackageError("shader_schema", f"{field}.colorTargets[{idx}] must have 5 fields", field=f"{field}.colorTargets[{idx}]")
        fmt = validate_utf8_name(ct[0], f"{field}.colorTargets[{idx}][0]")
        if fmt not in COLOR_TARGET_FORMATS:
            raise PackageError("shader_pipeline", f"non-renderable or invalid color target format {fmt!r}", field=f"{field}.colorTargets[{idx}][0]")
        mask = validate_u32(ct[1], f"{field}.colorTargets[{idx}][1]", error_code="shader_schema")
        if mask > 15:
            raise PackageError("shader_pipeline", f"colorTarget writeMask {mask} > 15", field=f"{field}.colorTargets[{idx}][1]")
        enabled = _check_bool(ct[2], f"{field}.colorTargets[{idx}][2]", code="shader_schema")
        for b_idx, b_name in ((3, "color"), (4, "alpha")):
            comp = ct[b_idx]
            if not isinstance(comp, list) or len(comp) != 3:
                raise PackageError("shader_schema", f"blend {b_name} must be [src, dst, op]", field=f"{field}.colorTargets[{idx}][{b_idx}]")
            for index, name in enumerate(comp):
                validate_utf8_name(name, f"{field}.colorTargets[{idx}][{b_idx}][{index}]")
            if comp[0] not in BLEND_FACTORS or comp[1] not in BLEND_FACTORS or comp[2] not in BLEND_OPS:
                raise PackageError("shader_pipeline", f"invalid blend component {comp!r}", field=f"{field}.colorTargets[{idx}][{b_idx}]")
            if not enabled and comp != DISABLED_BLEND_COMPONENT:
                raise PackageError(
                    "shader_pipeline",
                    f"disabled blend {b_name} must be ['One','Zero','Add'], got {comp!r}",
                    field=f"{field}.colorTargets[{idx}][{b_idx}]",
                )

    sample_count = validate_u32(state["sampleCount"], f"{field}.sampleCount", error_code="shader_schema")
    if sample_count not in VALID_SAMPLE_COUNTS:
        raise PackageError("shader_pipeline", f"invalid sampleCount {sample_count}", field=f"{field}.sampleCount")


def build_pipeline_record(program: dict[str, Any], state: dict[str, Any]) -> dict[str, Any]:
    """Validate fixed state against program VS inputs and compute SHADER_PACKAGE.md §4 pipeline record."""
    _check_exact_keys(state, _STATE_KEYS, "state", code="shader_schema")
    validate_fixed_state(state, vs_inputs=program["inputs"], field="pipeline")
    pkey = hash_v2([
        "graphics", 2, program["programKey"],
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


# ---------------------------------------------------------------------------
# §5 Prewarm Manifest v2 Assembly and Strict Verifying Reader
# ---------------------------------------------------------------------------

def _use_sort_key(use: list) -> tuple:
    return (
        _utf8_key(use[0]),
        _utf8_key(use[1]),
        _utf8_key(use[2]),
        _utf8_key(use[3]),
        _utf8_key(use[4]),
        use[5],
        _utf8_key(use[6]),
    )


def _derive_indices(
    *,
    stages_by_key: dict[str, dict[str, Any]],
    programs_by_key: dict[str, dict[str, Any]],
    pipelines_by_key: dict[str, dict[str, Any]],
    uses: list[list],
) -> tuple[dict[str, list[str]], list[str], list[str], int]:
    """Derive tiers, builtinPipelines, requiredVariants, totalVariants per §5."""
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

        # Check (source, materialId, passId, orientation, attachments, k) uniqueness
        pipe = pipelines_by_key[pkey]
        prog_key = pipe.get("programKey")
        if prog_key not in programs_by_key:
            raise PackageError("shader_pipeline", f"pipeline {pkey!r} references unknown programKey {prog_key!r}", key=pkey)
        prog = programs_by_key[prog_key]
        vs_key = prog.get("vs")
        fs_key = prog.get("fs")
        if vs_key not in stages_by_key or fs_key not in stages_by_key:
            raise PackageError("shader_program", f"program {prog_key!r} references unknown stage", key=prog_key)
        vs_stage = stages_by_key[vs_key]
        if fs_key not in slot_counts:
            fs = stages_by_key[fs_key]
            declared = dict(fs["request"]["defines"]).get("NOVA_TEXTURE_SLOTS")
            # A dual sampler on one image still supplies just one texture slot.
            # Extra material bindings are permitted, so this is a lower bound.
            images = {(p[0], p[1]) for p in fs["reflection"]["pairs"]}
            if declared in ("1", "2", "4", "8") and len(images) < int(declared):
                raise PackageError("shader_coverage", "not enough distinct sampled images for slot variant",
                                   field=f"uses[{idx}][5]", key=fs_key, expected=int(declared), actual=len(images))
            slot_counts[fs_key] = declared
        if slot_counts[fs_key] != (str(k) if k else None):
            raise PackageError("shader_coverage", "slot count disagrees with fragment NOVA_TEXTURE_SLOTS",
                               field=f"uses[{idx}][5]", key=fs_key, expected=slot_counts[fs_key], actual=k)
        attachments_sig = (
            pipe["depthStencil"][0],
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

    # Reachability closure: uses -> pipelines -> programs -> stages
    if used_pipelines != set(pipelines_by_key):
        orphan = sorted(set(pipelines_by_key) - used_pipelines)[0]
        raise PackageError("shader_coverage", f"unreachable pipeline {orphan!r}", key=orphan)

    used_programs = {pipelines_by_key[pk]["programKey"] for pk in used_pipelines}
    if used_programs != set(programs_by_key):
        orphan = sorted(set(programs_by_key) - used_programs)[0]
        raise PackageError("shader_coverage", f"unreachable program {orphan!r}", key=orphan)

    used_stages: set[str] = set()
    for prog_key in used_programs:
        prog = programs_by_key[prog_key]
        used_stages.add(prog["vs"])
        used_stages.add(prog["fs"])
    if used_stages != set(stages_by_key):
        orphan = sorted(set(stages_by_key) - used_stages)[0]
        raise PackageError("shader_coverage", f"unreachable stage {orphan!r}", key=orphan)

    tiers: dict[str, list[str]] = {"bootstrap": [], "optional": [], "scene": []}
    for pkey, tier in earliest_tier.items():
        tiers[tier].append(pkey)
    for tier in tiers:
        tiers[tier].sort(key=_utf8_key)

    builtin_pipelines = sorted(builtin_set, key=_utf8_key)

    req_stage_set: set[str] = set()
    for pkey in tiers["bootstrap"] + tiers["scene"]:
        prog = programs_by_key[pipelines_by_key[pkey]["programKey"]]
        req_stage_set.add(prog["vs"])
        req_stage_set.add(prog["fs"])
    required_variants = sorted(req_stage_set, key=_utf8_key)
    return tiers, builtin_pipelines, required_variants, len(stages_by_key)


def assemble_prewarm_v2(
    *,
    target: str,
    backend_type: str,
    build_id: str,
    stages: list[dict[str, Any]],
    programs: list[dict[str, Any]],
    pipelines: list[dict[str, Any]],
    uses: list[list],
    disk_cache_header: dict[str, Any] | None = None,
    require_builtin: bool = True,
) -> tuple[dict[str, Any], bytes]:
    """Deduplicate, sort, verify closure, and emit canonical C(root) bytes for pso_prewarm.json v2."""
    resolve_target_spec(target, backend_type)
    _check_build_id(build_id)

    for arg_name, arg_val in (("stages", stages), ("programs", programs), ("pipelines", pipelines), ("uses", uses)):
        if not isinstance(arg_val, list):
            raise PackageError("shader_schema", f"{arg_name} must be a list", field=arg_name)

    # Deduplicate stages/programs/pipelines with wire-exact conflict check (rejects bool-as-int discrepancies).
    stages_map: dict[str, dict[str, Any]] = {}
    stages_wire: dict[str, bytes] = {}
    for idx, st in enumerate(stages):
        if not isinstance(st, dict):
            raise PackageError("shader_schema", f"stages[{idx}] must be a dict", field=f"stages[{idx}]")
        vk = validate_hex64(st.get("variantKey"), f"stages[{idx}].variantKey", error_code="shader_schema")
        wire = _canonical_wire(st, f"stages[{idx}]", code="shader_schema")
        if vk in stages_map and stages_wire[vk] != wire:
            raise PackageError("shader_stage", f"conflicting duplicate stage {vk!r}", key=vk)
        stages_map[vk] = st
        stages_wire[vk] = wire

    programs_map: dict[str, dict[str, Any]] = {}
    programs_wire: dict[str, bytes] = {}
    for idx, pr in enumerate(programs):
        if not isinstance(pr, dict):
            raise PackageError("shader_schema", f"programs[{idx}] must be a dict", field=f"programs[{idx}]")
        pk = validate_hex64(pr.get("programKey"), f"programs[{idx}].programKey", error_code="shader_schema")
        wire = _canonical_wire(pr, f"programs[{idx}]", code="shader_schema")
        if pk in programs_map and programs_wire[pk] != wire:
            raise PackageError("shader_program", f"conflicting duplicate program {pk!r}", key=pk)
        programs_map[pk] = pr
        programs_wire[pk] = wire

    pipelines_map: dict[str, dict[str, Any]] = {}
    pipelines_wire: dict[str, bytes] = {}
    for idx, pl in enumerate(pipelines):
        if not isinstance(pl, dict):
            raise PackageError("shader_schema", f"pipelines[{idx}] must be a dict", field=f"pipelines[{idx}]")
        pk = validate_hex64(pl.get("pipelineKey"), f"pipelines[{idx}].pipelineKey", error_code="shader_schema")
        wire = _canonical_wire(pl, f"pipelines[{idx}]", code="shader_schema")
        if pk in pipelines_map and pipelines_wire[pk] != wire:
            raise PackageError("shader_pipeline", f"conflicting duplicate pipeline {pk!r}", key=pk)
        pipelines_map[pk] = pl
        pipelines_wire[pk] = wire

    if len(stages_map) > MAX_TABLE_ENTRIES or len(programs_map) > MAX_TABLE_ENTRIES or len(pipelines_map) > MAX_TABLE_ENTRIES:
        raise PackageError("shader_schema", "table exceeds 4096 entry limit")

    # Validate each use row before deduplicating so bool-as-int (False==0, True==1) can never collide silently.
    dedup_uses_map: dict[tuple, list] = {}
    for idx, u in enumerate(uses):
        row = _validate_use_row(u, idx)
        dedup_uses_map[tuple(row)] = row
    if len(dedup_uses_map) > MAX_USES:
        raise PackageError("shader_schema", f"uses exceeds {MAX_USES} entries", field="uses")
    sorted_uses = sorted(dedup_uses_map.values(), key=_use_sort_key)

    if require_builtin and not any(u[0] == "builtin" for u in sorted_uses):
        raise PackageError("shader_coverage", "formal graphics package requires at least one builtin use")

    tiers, builtin_pipelines, required_variants, total_variants = _derive_indices(
        stages_by_key=stages_map,
        programs_by_key=programs_map,
        pipelines_by_key=pipelines_map,
        uses=sorted_uses,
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
        "schemaVersion": 2,
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "diskCacheHeader": header,
        "stages": [stages_map[k] for k in sorted(stages_map, key=_utf8_key)],
        "programs": [programs_map[k] for k in sorted(programs_map, key=_utf8_key)],
        "pipelines": [pipelines_map[k] for k in sorted(pipelines_map, key=_utf8_key)],
        "uses": sorted_uses,
        "tiers": tiers,
        "builtinPipelines": builtin_pipelines,
        "requiredVariants": required_variants,
        "totalVariants": total_variants,
    }
    raw = canonical_v2(root)
    if len(raw) > MAX_PREWARM_BYTES:
        raise PackageError("shader_artifact", f"pso_prewarm.json exceeds 4 MiB limit ({len(raw)} bytes)")
    # Self-verify with strict reader before returning
    validate_prewarm_v2(
        raw,
        expected_target=target,
        expected_backend=backend_type,
        expected_build_id=build_id,
        require_builtin=require_builtin,
    )
    return root, raw


def validate_prewarm_v2(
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
    """Validate raw pso_prewarm.json v2 bytes (+ optional NVSH bundles) in exact §5 error precedence."""
    # 1. shader_artifact: size cap
    if not isinstance(raw_bytes, (bytes, bytearray)):
        raise PackageError("shader_artifact", "manifest input must be bytes")
    data = bytes(raw_bytes)
    if not data or len(data) > MAX_PREWARM_BYTES:
        raise PackageError("shader_artifact", f"manifest size {len(data)} invalid (must be 1..{MAX_PREWARM_BYTES})")

    # 2. shader_schema: strict canonical JSON, root keys, version=2, table limits, types
    root = parse_strict_json(data, require_canonical=True, error_code="shader_schema")
    if not isinstance(root, dict):
        raise PackageError("shader_schema", "manifest root must be a JSON object")
    if root.get("schemaVersion") != 2 or type(root.get("schemaVersion")) is not int:
        raise PackageError(
            "shader_schema",
            f"unsupported pso_prewarm.json schemaVersion {root.get('schemaVersion')!r} (expected 2)",
            field="schemaVersion",
            expected=2,
            actual=root.get("schemaVersion"),
        )
    _check_exact_keys(root, _ROOT_KEYS, "root", code="shader_schema")

    target = validate_utf8_name(root["target"], "target", error_code="shader_schema")
    backend_type = validate_utf8_name(root["backendType"], "backendType", error_code="shader_schema")
    build_id = _check_build_id(root["buildId"], "buildId", code="shader_schema")

    header = _check_exact_keys(root["diskCacheHeader"], _DISK_CACHE_KEYS, "diskCacheHeader", code="shader_schema")
    validate_utf8_name(header["backendType"], "diskCacheHeader.backendType", error_code="shader_schema")
    _check_build_id(header["buildId"], "diskCacheHeader.buildId", code="shader_schema")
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

    for table_name in ("stages", "programs", "pipelines", "uses", "builtinPipelines", "requiredVariants"):
        if not isinstance(root[table_name], list):
            raise PackageError("shader_schema", f"{table_name} must be an array", field=table_name)
    for capped in ("stages", "programs", "pipelines", "builtinPipelines", "requiredVariants"):
        if len(root[capped]) > MAX_TABLE_ENTRIES:
            raise PackageError("shader_schema", f"{capped} exceeds {MAX_TABLE_ENTRIES} entries", field=capped)
    if len(root["uses"]) > MAX_USES:
        raise PackageError("shader_schema", f"uses exceeds {MAX_USES} entries", field="uses")
    _check_exact_keys(root["tiers"], _TIERS_KEYS, "tiers", code="shader_schema")
    for tname in VALID_TIERS:
        tlist = root["tiers"][tname]
        if not isinstance(tlist, list):
            raise PackageError("shader_schema", f"tiers.{tname} must be an array", field=f"tiers.{tname}")
        if len(tlist) > MAX_TABLE_ENTRIES:
            raise PackageError("shader_schema", f"tiers.{tname} exceeds {MAX_TABLE_ENTRIES} entries", field=f"tiers.{tname}")
        for idx, item in enumerate(tlist):
            validate_hex64(item, f"tiers.{tname}[{idx}]", error_code="shader_schema")
        _check_strictly_sorted(tlist, _utf8_key, f"tiers.{tname}", code="shader_schema")
    for idx_name in ("builtinPipelines", "requiredVariants"):
        for idx, item in enumerate(root[idx_name]):
            validate_hex64(item, f"{idx_name}[{idx}]", error_code="shader_schema")
        _check_strictly_sorted(root[idx_name], _utf8_key, idx_name, code="shader_schema")
    total_variants = validate_u32(root["totalVariants"], "totalVariants", error_code="shader_schema")

    # 3. shader_target: target/backend pair, buildId/header agreement
    spec = resolve_target_spec(target, backend_type)
    if header["backendType"] != backend_type or header["buildId"] != build_id:
        raise PackageError(
            "shader_target",
            "diskCacheHeader backendType/buildId disagrees with root",
            target=target,
            backend_type=backend_type,
            build_id=build_id,
        )
    if expected_target is not None and target != expected_target:
        raise PackageError(
            "shader_target",
            f"target mismatch: expected {expected_target!r}, got {target!r}",
            target=target,
            backend_type=backend_type,
            build_id=build_id,
            expected=expected_target,
            actual=target,
        )
    if expected_backend is not None and backend_type != expected_backend:
        raise PackageError(
            "shader_target",
            f"backendType mismatch: expected {expected_backend!r}, got {backend_type!r}",
            target=target,
            backend_type=backend_type,
            build_id=build_id,
            expected=expected_backend,
            actual=backend_type,
        )
    if expected_build_id is not None and build_id != expected_build_id:
        raise PackageError(
            "shader_target",
            f"buildId mismatch: expected {expected_build_id!r}, got {build_id!r}",
            target=target,
            backend_type=backend_type,
            build_id=build_id,
            expected=expected_build_id,
            actual=build_id,
        )

    # Parse any provided NVSH bundles once in deterministic sorted path order
    parsed_bundles: dict[str, Any] = {}
    if bundle_bytes_by_path is not None:
        if not isinstance(bundle_bytes_by_path, dict):
            raise PackageError("shader_artifact", "bundle_bytes_by_path must be a mapping of relPath -> bytes")
        validated_bpaths: list[str] = []
        for bpath in bundle_bytes_by_path:
            validated_bpaths.append(validate_rel_path(bpath, "bundlePath", error_code="shader_artifact"))
        for bpath in sorted(validated_bpaths, key=_utf8_key):
            bdata = bundle_bytes_by_path[bpath]
            if not isinstance(bdata, (bytes, bytearray)):
                raise PackageError("shader_artifact", f"bundle {bpath!r} payload must be bytes", path=bpath)
            if spec.nvsh_version == 1:
                parsed_bundles[bpath] = parse_nvsh_v1(bdata, verify_checksums=True, validate_payloads=True, reject_uncompiled=True)
            else:
                if metal_versions is None:
                    from .metal import read_versions
                    metal_versions = read_versions()
                parsed_bundles[bpath] = parse_nvsh_v2(bdata, min_ios=metal_versions[0], msl_version=metal_versions[1])

    # 4. shader_stage: validate stages, keys, reflections, and optional NVSH bindings
    stages_by_key: dict[str, dict[str, Any]] = {}
    for idx, st in enumerate(root["stages"]):
        f = f"stages[{idx}]"
        _check_exact_keys(st, _STAGE_KEYS, f, code="shader_schema")
        vkey = validate_hex64(st["variantKey"], f"{f}.variantKey", error_code="shader_schema")
        stage = validate_utf8_name(st["stage"], f"{f}.stage", error_code="shader_schema")
        if stage not in ("vertex", "fragment"):
            raise PackageError("shader_stage", f"invalid stage {stage!r}", field=f"{f}.stage", key=vkey)
        ep = validate_utf8_name(st["entryPoint"], f"{f}.entryPoint", error_code="shader_stage")
        if len(ep.encode("utf-8")) > MAX_ENTRY_POINT_BYTES:
            raise PackageError("shader_stage", f"entryPoint exceeds {MAX_ENTRY_POINT_BYTES} UTF-8 bytes", field=f"{f}.entryPoint", key=vkey)
        orient = validate_utf8_name(st["outputOrientation"], f"{f}.outputOrientation", error_code="shader_schema")
        if orient not in VALID_ORIENTATIONS:
            raise PackageError("shader_target", f"invalid outputOrientation {orient!r}", field=f"{f}.outputOrientation", key=vkey)
        if stage == "fragment" and orient != "Direct":
            raise PackageError("shader_stage", "fragment stage must use Direct outputOrientation", field=f"{f}.outputOrientation", key=vkey)
        if spec.is_essl and ep != "main":
            raise PackageError("shader_stage", f"ESSL entryPoint must be 'main', got {ep!r}", field=f"{f}.entryPoint", key=vkey)

        bpath = _validate_stage_bundle_path(
            st["bundlePath"], target=target, backend_type=backend_type, field=f"{f}.bundlePath", key=vkey
        )
        nvsh_ver = validate_u32(st["nvshVersion"], f"{f}.nvshVersion", error_code="shader_schema")
        if nvsh_ver != spec.nvsh_version:
            raise PackageError(
                "shader_target",
                f"nvshVersion {nvsh_ver} disagrees with target ({target},{backend_type}) expected {spec.nvsh_version}",
                field=f"{f}.nvshVersion",
                key=vkey,
                expected=spec.nvsh_version,
                actual=nvsh_ver,
            )

        payload_sha = validate_hex64(st["payloadSha256"], f"{f}.payloadSha256", error_code="shader_stage")
        layout_sha = validate_hex64(st["layoutSha256"], f"{f}.layoutSha256", error_code="shader_stage")
        refl_sha = validate_hex64(st["reflectionSha256"], f"{f}.reflectionSha256", error_code="shader_stage")
        validate_stage_request(st["request"], field=f"{f}.request")
        validate_reflection_v2(st["reflection"], stage=stage, target=target, backend_type=backend_type, field=f"{f}.reflection")

        calc_layout = hash_v2(st["reflection"]["layout"])
        if calc_layout != layout_sha:
            raise PackageError("shader_stage", "layoutSha256 mismatch", field=f"{f}.layoutSha256", key=vkey, expected=calc_layout, actual=layout_sha)
        calc_refl = hash_v2(st["reflection"])
        if calc_refl != refl_sha:
            raise PackageError("shader_stage", "reflectionSha256 mismatch", field=f"{f}.reflectionSha256", key=vkey, expected=calc_refl, actual=refl_sha)
        calc_vkey = compute_stage_variant_key(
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
                raise PackageError(
                    "shader_target",
                    f"NVSH bundle backend {bundle.bundle_backend!r} disagrees with expected {spec.nvsh_backend!r}",
                    path=bpath,
                    key=vkey,
                )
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

    # 5. shader_program: validate programs, recompute merged layout/mapping/programKey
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
            vs_st["reflection"],
            fs_st["reflection"],
            target=target,
            backend_type=backend_type,
        )
        # JSON booleans and integers compare equal in Python. Compare their wire forms instead.
        if canonical_v2(pr["inputs"]) != canonical_v2(exp_inputs):
            raise PackageError("shader_program", f"program {pk!r} inputs disagree with VS reflection", field=f"{f}.inputs", key=pk)
        if canonical_v2(pr["materialLayout"]) != canonical_v2(exp_mat):
            raise PackageError("shader_program", f"program {pk!r} materialLayout disagrees with merged stages", field=f"{f}.materialLayout", key=pk)
        if canonical_v2(pr["mapping"]) != canonical_v2(exp_mapping) or msha != exp_msha:
            raise PackageError(
                "shader_program",
                f"program {pk!r} mapping or mappingSha256 disagrees with merged stages",
                field=f"{f}.mapping",
                key=pk,
                expected=exp_msha,
                actual=msha,
            )
        calc_pk = hash_v2([
            "program", 2, target, backend_type, vs_key, fs_key,
            vs_st["payloadSha256"], fs_st["payloadSha256"],
            vs_st["reflectionSha256"], fs_st["reflectionSha256"],
            exp_inputs, exp_mat, exp_msha, pr["linkOptions"],
        ])
        if calc_pk != pk:
            raise PackageError("shader_program", "programKey mismatch", field=f"{f}.programKey", key=pk, expected=calc_pk, actual=pk)
        programs_by_key[pk] = pr
    _check_strictly_sorted(root["programs"], lambda p: _utf8_key(p["programKey"]), "programs", code="shader_schema")

    # 6. shader_pipeline: validate pipelines and fixed states against program inputs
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
            "graphics", 2, prog_key,
            pl["vertexLayout"], pl["primitive"], pl["depthStencil"],
            pl["colorTargets"], pl["sampleCount"],
        ])
        if calc_plk != plk:
            raise PackageError("shader_pipeline", "pipelineKey mismatch", field=f"{f}.pipelineKey", key=plk, expected=calc_plk, actual=plk)
        pipelines_by_key[plk] = pl
    _check_strictly_sorted(root["pipelines"], lambda p: _utf8_key(p["pipelineKey"]), "pipelines", code="shader_schema")

    # 7. shader_coverage: uses, reachability closure, tiers, builtinPipelines, requiredVariants, totalVariants
    for idx, u in enumerate(root["uses"]):
        _validate_use_row(u, idx)
    _check_strictly_sorted(root["uses"], _use_sort_key, "uses", code="shader_schema")

    if require_builtin and not any(u[0] == "builtin" for u in root["uses"]):
        raise PackageError("shader_coverage", "formal graphics manifest missing builtin uses")

    exp_tiers, exp_builtins, exp_required, exp_total = _derive_indices(
        stages_by_key=stages_by_key,
        programs_by_key=programs_by_key,
        pipelines_by_key=pipelines_by_key,
        uses=root["uses"],
    )
    if root["tiers"] != exp_tiers:
        raise PackageError("shader_coverage", "tiers index disagrees with uses", field="tiers", expected=exp_tiers, actual=root["tiers"])
    if root["builtinPipelines"] != exp_builtins:
        raise PackageError("shader_coverage", "builtinPipelines disagrees with uses", field="builtinPipelines", expected=exp_builtins, actual=root["builtinPipelines"])
    if root["requiredVariants"] != exp_required:
        raise PackageError("shader_coverage", "requiredVariants disagrees with bootstrap/scene tiers", field="requiredVariants", expected=exp_required, actual=root["requiredVariants"])
    if total_variants != exp_total:
        raise PackageError("shader_coverage", "totalVariants disagrees with stages length", field="totalVariants", expected=exp_total, actual=total_variants)

    if bundle_bytes_by_path is not None:
        referenced_bundles = {st["bundlePath"] for st in root["stages"]}
        extra_bundles = sorted(set(parsed_bundles.keys()) - referenced_bundles)
        if extra_bundles:
            raise PackageError(
                "shader_coverage",
                f"unreferenced NVSH bundle(s) mounted: {extra_bundles!r}",
                path=extra_bundles[0],
            )
        expected_by_bundle: dict[str, set[str]] = {}
        for st in root["stages"]:
            expected_by_bundle.setdefault(st["bundlePath"], set()).add(st["variantKey"])
        for bpath in sorted(parsed_bundles, key=_utf8_key):
            bundle = parsed_bundles[bpath]
            variants = set(bundle) if spec.nvsh_version == 2 else {e.variant_key for e in bundle.entries}
            extra_variants = sorted(variants - expected_by_bundle.get(bpath, set()))
            if extra_variants:
                raise PackageError(
                    "shader_coverage",
                    f"NVSH bundle {bpath!r} contains unreferenced variantKey {extra_variants[0]!r}",
                    path=bpath,
                    key=extra_variants[0],
                )

    return root


# ---------------------------------------------------------------------------
# Unified Builtin + Project Compilation Entry (Live Toolchain -> NVSH v1 + Prewarm v2)
# ---------------------------------------------------------------------------

def _stage_sources(inputs: dict, frozen: dict[str, str]) -> tuple[list, list]:
    """Build stage inputs from the bytes normalized for compilation, never a later disk read."""
    main_path = inputs["source"]
    dep_hashes = inputs["depDigests"]
    dependencies = []
    for path, sha in sorted(dep_hashes.items()):
        previous = frozen.setdefault(path, sha)
        if previous != sha:
            raise PackageError("shader_artifact", "source changed between shader stages",
                               path=path, expected=previous, actual=sha)
        if path != main_path:
            dependencies.append([path, sha])
    return [main_path, dep_hashes[main_path]], dependencies


def _publish_pair(root: Path, directory: Path, bundle_name: str, bundle: bytes, manifest: bytes) -> None:
    """Stage both outputs before replacing either. Roll back the bundle on manifest failure."""
    validate_rel_path(bundle_name, "bundleName", error_code="shader_artifact")
    if "/" in bundle_name or not bundle_name.endswith(".nvsh") or len(bundle_name) <= 5:
        raise PackageError("shader_artifact", f"bundle_name must be a flat <name>.nvsh filename, got {bundle_name!r}")
    root_path = Path(root)
    if root_path.is_symlink():
        raise PackageError("shader_artifact", "package output root must not be a symlink")
    root_resolved = root_path.resolve()
    dir_path = Path(directory)
    if not dir_path.resolve().is_relative_to(root_resolved):
        raise PackageError("shader_artifact", "shader output directory escapes package root")
    cur = dir_path
    while True:
        if cur.is_symlink() or (cur.exists() and not cur.is_dir()):
            raise PackageError("shader_artifact", "shader output directory component is a symlink or non-directory", path=cur.name)
        if cur == root_path or cur.resolve() == root_resolved or cur.parent == cur:
            break
        cur = cur.parent
    dir_path.mkdir(parents=True, exist_ok=True)
    binary = dir_path / bundle_name
    index = dir_path / "pso_prewarm.json"
    for dest in (binary, index):
        if dest.is_symlink() or (dest.exists() and not dest.is_file()):
            raise PackageError("shader_artifact", "expected a regular output file", path=dest.name)
    with TemporaryDirectory(prefix=".shader-", dir=dir_path) as work:
        staged = Path(work)
        new_binary = staged / "bundle"
        new_index = staged / "manifest"
        previous = staged / "previous"
        new_binary.write_bytes(bundle)
        new_index.write_bytes(manifest)
        if binary.exists():
            copyfile(binary, previous)
        new_binary.replace(binary)
        try:
            new_index.replace(index)
        except OSError:
            if previous.exists():
                previous.replace(binary)
            else:
                binary.unlink()
            raise


def compile_unified_v2_package(
    *,
    output_dir: Path,
    target: str,
    backend_type: str,
    build_id: str,
    builtin_specs: list[dict[str, Any]],
    builtin_root: Path,
    project_specs: list[dict[str, Any]] = (),
    project_root: Path | None = None,
    tools=None,
    bundle_name: str = "shaders.nvsh",
    require_builtin: bool = True,
) -> dict[str, Any]:
    """Compile builtin and project stages for one explicit device profile."""
    from .compiler import Compiler, _link
    from .reflection import reflect_to_v2, validate_stage_varying_interface
    from .request import Request
    from .toolchain import Toolchain

    spec = resolve_target_spec(target, backend_type)
    validate_pass_specs_list(list(builtin_specs), source="builtin")
    validate_pass_specs_list(list(project_specs), source="project")
    _check_build_id(build_id)
    validate_rel_path(bundle_name, "bundleName", error_code="shader_artifact")
    if not bundle_name.endswith(".nvsh") or len(bundle_name) <= 5 or "/" in bundle_name:
        raise PackageError("shader_artifact", f"bundle_name must be a flat <name>.nvsh filename, got {bundle_name!r}")

    active_tools = tools or Toolchain()
    target_compiler = None
    metal_versions = None
    if spec.payload_format == "Dxil":
        from .dxil import DxilCompiler
        target_compiler = DxilCompiler(active_tools)
    elif spec.nvsh_version == 2:
        from .metal import MetalCompiler
        target_compiler = MetalCompiler(active_tools)
        metal_versions = (target_compiler.min_ios, target_compiler.msl_version)
    raw_out = Path(output_dir)
    if raw_out.is_symlink():
        raise PackageError("shader_artifact", "output_dir must not be a symlink")
    out_root = raw_out.resolve()
    rel_bundle_path = f"shaders/{target}/{backend_type}/{bundle_name}"
    target_dir = out_root / "shaders" / target / backend_type

    stages_by_key: dict[str, dict[str, Any]] = {}
    payloads_by_key: dict[str, bytes] = {}
    products_by_key: dict[str, Any] = {}
    programs_by_key: dict[str, dict[str, Any]] = {}
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    uses: list[list] = []

    compilers_by_root: dict[Path, Compiler] = {}
    frozen_by_root: dict[Path, dict[str, str]] = {}
    compiled_stages: dict[tuple[Path, Request], dict[str, Any]] = {}

    def _dedup_defines(pairs: list[list[str]]) -> list[list[str]]:
        dedup: dict[str, str] = {}
        for k, v in pairs:
            if k in dedup and dedup[k] != v:
                raise PackageError("shader_schema", f"conflicting duplicate define {k!r}")
            dedup[k] = v
        return [[k, dedup[k]] for k in sorted(dedup, key=_utf8_key)]

    groups = [("builtin", list(builtin_specs), builtin_root)]
    if project_specs:
        if project_root is None:
            raise PackageError("shader_artifact", "project_root is required when project_specs is non-empty")
        groups.append(("project", list(project_specs), project_root))

    verified_links: set[tuple[str, str]] = set()
    with TemporaryDirectory(prefix="nova-v2-work-") as work_tmp:
        work_tmp_path = Path(work_tmp)
        link_tmp_path = work_tmp_path / "link"
        link_tmp_path.mkdir()

        def _get_compiler(src_root: Path) -> Compiler:
            resolved = src_root.resolve()
            if resolved not in compilers_by_root:
                compilers_by_root[resolved] = Compiler(work_tmp_path / f"root_{len(compilers_by_root)}", resolved, active_tools)
            return compilers_by_root[resolved]

        def _compile_stage(
            src_root: Path,
            shader_id: str,
            rel_src: str,
            src_entry: str,
            stage: str,
            defines: list[list[str]],
            orientation: str,
        ) -> dict[str, Any]:
            comp = _get_compiler(src_root)
            canon_defs = _dedup_defines(defines)
            surface = "fbo" if (stage == "vertex" and orientation == "OffscreenFbo") else "direct"
            profiles = ("spirv13", "glsl_es300") if spec.is_essl else ("spirv13",)
            def_strs = tuple(f"{k}={v}" for k, v in canon_defs)
            req = Request(shader_id, rel_src, src_entry, stage, def_strs, profiles, surface)
            cache_key = (comp.root, req)
            if cache_key in compiled_stages:
                return compiled_stages[cache_key]
            # v2 links only the pair explicitly named in this Pass. Do not
            # auto-link legacy retained peers by matching shaderId and options.
            prod, = comp.build([req], replace=True)

            inputs = prod.reflection["request"]
            source_tuple, dep_tuples = _stage_sources(inputs, frozen_by_root.setdefault(comp.root, {}))
            frontend = inputs["frontend"]
            v2_req = {
                "shaderId": shader_id,
                "source": source_tuple,
                "sourceEntry": src_entry,
                "dependencies": dep_tuples,
                "defines": canon_defs,
                "tools": active_tools.v2_tools(frontend, include_es=spec.is_essl),
                "options": active_tools.v2_options(frontend, stage, orientation, is_essl=spec.is_essl),
            }
            v2_refl = reflect_to_v2(prod.reflection, target=target, backend_type=backend_type)
            payload = prod.es if spec.is_essl else prod.spirv
            entry_point = "main" if spec.is_essl else src_entry
            if target_compiler is not None:
                with TemporaryDirectory(dir=work_tmp_path) as scratch:
                    payload, entry_point, extra_tools, extra_options = target_compiler.compile_stage(
                        spirv=prod.spirv, stage=stage, source_entry=src_entry, reflection=v2_refl, directory=Path(scratch))
                v2_req["tools"] = sorted(v2_req["tools"] + extra_tools)
                v2_req["options"].extend(extra_options)
                if metal_versions is not None:
                    codec = Path(__file__).with_name("metal_bundle.py").read_text(encoding="utf-8")
                    v2_req["tools"].append(["nova-metal-bundle", "2", digest(codec.encode())])
                    v2_req["tools"].sort()
            stage_rec = build_stage_record(
                target=target,
                backend_type=backend_type,
                stage=stage,
                entry_point=entry_point,
                output_orientation=orientation,
                bundle_path=rel_bundle_path,
                payload=payload,
                request=v2_req,
                reflection=v2_refl,
            )
            vk = stage_rec["variantKey"]
            if vk in stages_by_key:
                if stages_by_key[vk] != stage_rec or payloads_by_key[vk] != payload:
                    raise PackageError("shader_stage", f"stage variantKey {vk!r} collision with differing payload/reflection", key=vk)
            else:
                stages_by_key[vk] = stage_rec
                payloads_by_key[vk] = payload
                products_by_key[vk] = prod
            compiled_stages[cache_key] = stage_rec
            return stage_rec

        for source_kind, spec_list, src_root in groups:
            for pspec in spec_list:
                v_sid, v_path, v_entry = pspec["vertex"]
                f_sid, f_path, f_entry = pspec["fragment"]
                base_defs = _dedup_defines([[k, v] for k, v in pspec["defines"]])

                for k in pspec["slotCounts"]:
                    fs_defs = list(base_defs)
                    if k > 0:
                        fs_defs.append(["NOVA_TEXTURE_SLOTS", str(k)])
                    fs_stage = _compile_stage(src_root, f_sid, f_path, f_entry, "fragment", fs_defs, "Direct")
                    for orient in pspec["orientations"]:
                        vs_stage = _compile_stage(src_root, v_sid, v_path, v_entry, "vertex", base_defs, orient)
                        pair_id = (vs_stage["variantKey"], fs_stage["variantKey"])
                        if pair_id not in verified_links:
                            vs_prod = products_by_key[pair_id[0]]
                            fs_prod = products_by_key[pair_id[1]]
                            validate_stage_varying_interface(vs_prod.reflection, fs_prod.reflection)
                            if spec.is_essl:
                                _link(active_tools, link_tmp_path, vs_prod, fs_prod)
                            verified_links.add(pair_id)
                        prog = build_program_record(vs_stage, fs_stage, target=target, backend_type=backend_type)
                        programs_by_key[prog["programKey"]] = prog
                        pipe = build_pipeline_record(prog, pspec["state"])
                        pipelines_by_key[pipe["pipelineKey"]] = pipe
                        for tier, scene_id in pspec["usage"]:
                            uses.append([source_kind, pspec["materialId"], pspec["passId"], scene_id, tier, k, pipe["pipelineKey"]])

    sorted_stage_keys = sorted(stages_by_key, key=_utf8_key)
    if metal_versions is not None:
        nvsh_bytes = serialize_nvsh_v2([stages_by_key[vk] for vk in sorted_stage_keys], payloads_by_key,
                                       min_ios=metal_versions[0], msl_version=metal_versions[1])
    else:
        nvsh_entries = [
            build_nvsh_entry_from_stage(stages_by_key[vk], payloads_by_key[vk], target=target, backend_type=backend_type)
            for vk in sorted_stage_keys
        ]
        nvsh_bytes = serialize_nvsh_v1(spec.nvsh_backend, nvsh_entries)

    manifest_obj, manifest_bytes = assemble_prewarm_v2(
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages=[stages_by_key[vk] for vk in sorted_stage_keys],
        programs=list(programs_by_key.values()),
        pipelines=list(pipelines_by_key.values()),
        uses=uses,
        require_builtin=require_builtin,
    )
    # Cross-validate manifest + NVSH bundle together
    validate_prewarm_v2(
        manifest_bytes,
        expected_target=target,
        expected_backend=backend_type,
        expected_build_id=build_id,
        bundle_bytes_by_path={rel_bundle_path: nvsh_bytes},
        metal_versions=metal_versions,
        require_builtin=require_builtin,
    )

    _publish_pair(out_root, target_dir, bundle_name, nvsh_bytes, manifest_bytes)

    return {
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "manifestPath": f"shaders/{target}/{backend_type}/pso_prewarm.json",
        "manifestSha256": digest(manifest_bytes),
        "manifestBytes": len(manifest_bytes),
        "bundlePath": rel_bundle_path,
        "bundleSha256": digest(nvsh_bytes),
        "bundleBytes": len(nvsh_bytes),
        "stageCount": len(manifest_obj["stages"]),
        "programCount": len(manifest_obj["programs"]),
        "pipelineCount": len(manifest_obj["pipelines"]),
        "useCount": len(manifest_obj["uses"]),
        "manifest": manifest_obj,
    }
