"""Reproducible positive and negative NVSH v1 + pso_prewarm.json v2 package samples.

Generates deterministic, self-verified handoff fixtures for G07 (ShaderRuntime /
PipelineCache) and G12 (ProjectBuilder) covering docs/architecture/SHADER_PACKAGE.md
§1-§6 without depending on host-local paths or external compiler binaries.
"""
from __future__ import annotations

import copy
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import tempfile
from typing import Any

from .nvsh import (
    BACKEND_ENUM,
    NVSH_MAGIC,
    build_nvsh_entry_from_stage,
    parse_nvsh_v1,
    resolve_target_spec,
    serialize_nvsh_v1,
)
from .package_v2 import (
    PackageError,
    _check_build_id,
    assemble_prewarm_v2,
    build_pipeline_record,
    build_program_record,
    build_stage_record,
    merge_program_reflection,
    validate_pass_specs_list,
    validate_prewarm_v2,
    validate_project_config_no_legacy,
)
from .request import ShaderError, canonical_v2, digest, hash_v2, validate_rel_path

SAMPLE_BUILD_ID = "nova-g06-sample-v2-20261217"

# Exact cross-implementation test vector SHA-256 digests from SHADER_PACKAGE.md §6.
EXPECTED_DUAL_SAMPLER_MAPPING_SHA256 = "3ffc3487868a0d16ce8ac70637982751aa7af263aebdef2dbfbe5dccae409fc5"
EXPECTED_EMPTY_MAPPING_SHA256 = "a16b51a2a4563ccc94897ae8fbd38dc1be4175aecbf75746b0335bcee8771132"

_FAKE_TOOL_SHA_SLANG = "11" * 32
_FAKE_TOOL_SHA_VAL = "22" * 32
_FAKE_TOOL_SHA_CROSS = "33" * 32
_FAKE_TOOL_SHA_GLSLANG = "44" * 32


def _make_valid_dxil(tag: str) -> bytes:
    """Structural DXBC test vector, never a signed device program."""
    tag_bytes = tag.encode("utf-8")
    bitcode = b"BC\xc0\xde" + tag_bytes
    profile = 0x10060 if tag.split(":")[2].endswith(".v") else 0x60
    part_payload = struct.pack("<II4sIII", profile, 6 + (len(bitcode) + 3) // 4,
                               b"DXIL", 0x100, 16, len(bitcode)) + bitcode + bytes(-len(bitcode) % 4)
    # DXBC header (32B): magic(4) + digest(16) + version=1(4) + totalSize(4) + partCount=1(4)
    # Followed by partOffsets[1] (4B) + part header ("DXIL", partSize) (8B) + part_payload
    part_offset = 36
    total_size = part_offset + 8 + len(part_payload)
    digest16 = sha256(b"DXIL:" + tag_bytes).digest()[:16]
    buf = bytearray()
    buf.extend(struct.pack("<I", 0x43425844))  # "DXBC"
    buf.extend(digest16)
    buf.extend(struct.pack("<III", 1, total_size, 1))
    buf.extend(struct.pack("<I", part_offset))
    buf.extend(b"DXIL")
    buf.extend(struct.pack("<I", len(part_payload)))
    buf.extend(part_payload)
    return bytes(buf)


def _make_valid_spirv13(tag: str) -> bytes:
    """Construct a minimal, deterministic, header-valid SPIR-V 1.3 binary module (OpCapability Shader + OpMemoryModel + OpNop)."""
    tag_bytes = tag.encode("utf-8")
    pad_len = (4 - (len(tag_bytes) % 4)) % 4
    padded = tag_bytes + (b"\x00" * pad_len)
    if not padded or padded[-1] != 0:
        padded += b"\x00\x00\x00\x00"
    str_words = len(padded) // 4
    # SPIR-V 1.3 header: magic, version 0x00010300, generator 0, bound 2, schema 0
    words = [
        0x07230203,
        0x00010300,
        0x00000000,
        0x00000002,
        0x00000000,
        # OpCapability (17), wordCount=2, Shader (1)
        (2 << 16) | 17,
        1,
        # OpMemoryModel (14), wordCount=3, Logical (0), GLSL450 (1)
        (3 << 16) | 14,
        0,
        1,
        # OpString (7), wordCount=2+str_words, resultId=1, literal string
        ((2 + str_words) << 16) | 7,
        1,
    ]
    out = bytearray(struct.pack(f"<{len(words)}I", *words))
    out.extend(padded)
    return bytes(out)


def _make_valid_essl300_vs(
    *,
    orientation: str,
    inputs: list[list],
    has_ubo: bool = True,
    ubo_name: str = "NovaBlock_1_0",
) -> bytes:
    lines = [
        "#version 300 es",
        "precision highp float;",
        "precision highp int;",
    ]
    if has_ubo:
        lines.append(f"layout(std140) uniform {ubo_name} {{ vec4 viewport; }} novaUbo;")
    type_by = {
        ("f32", 1): "float", ("f32", 2): "vec2", ("f32", 3): "vec3", ("f32", 4): "vec4",
        ("u32", 1): "uint", ("u32", 2): "uvec2", ("u32", 3): "uvec3", ("u32", 4): "uvec4",
    }
    for loc, scalar, comps in inputs:
        lines.append(f"layout(location = {loc}) in {type_by[(scalar, comps)]} novaA{loc};")
    lines.append("out vec4 novaV0;")
    lines.append("void main() {")
    lines.append("    gl_Position = vec4(0.0, 0.0, 0.5, 1.0);")
    lines.append("    gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;")
    if orientation == "OffscreenFbo":
        lines.append("    gl_Position.y = -gl_Position.y;")
    lines.append("    novaV0 = vec4(1.0);")
    lines.append("}")
    return ("\n".join(lines) + "\n").encode("utf-8")


def _make_valid_essl300_fs(*, sampler_names: list[str], ubo_name: str | None = None, comment: str = "") -> bytes:
    lines = [
        "#version 300 es",
        "precision highp float;",
        "precision highp int;",
    ]
    if comment:
        lines.append(f"// {comment}")
    if ubo_name:
        lines.append(f"layout(std140) uniform {ubo_name} {{ vec4 params; }} novaUbo;")
    for sname in sampler_names:
        lines.append(f"uniform highp sampler2D {sname};")
    lines.append("in vec4 novaV0;")
    lines.append("layout(location = 0) out vec4 novaOut0;")
    lines.append("void main() {")
    if sampler_names:
        expr = " + ".join(f"texture({s}, novaV0.xy)" for s in sampler_names)
        lines.append(f"    novaOut0 = ({expr}) * novaV0;")
    else:
        lines.append("    novaOut0 = novaV0;")
    lines.append("}")
    return ("\n".join(lines) + "\n").encode("utf-8")


def _sample_tools(is_essl: bool) -> list[list[str]]:
    rows = [
        ["slangc", "2026.24", _FAKE_TOOL_SHA_SLANG],
        ["spirv-cross", "vulkan-sdk-1.4.363.0", _FAKE_TOOL_SHA_CROSS],
        ["spirv-val", "SPIRV-Tools v2026.4", _FAKE_TOOL_SHA_VAL],
    ]
    if is_essl:
        rows.append(["glslangValidator", "11:16.6.0", _FAKE_TOOL_SHA_GLSLANG])
    rows.sort(key=lambda r: r[0].encode("utf-8"))
    return rows


def _sample_options(stage: str, orientation: str, is_essl: bool) -> list[list]:
    opts: list[list] = [
        ["slangc", ["-target", "spirv", "-profile", "spirv_1_3",
                    "-matrix-layout-column-major", "-fvk-use-entrypoint-name", "-O1"]],
        ["spirv-val", ["--target-env", "vulkan1.1"]],
    ]
    if is_essl:
        cross = ["--es", "--version", "300"]
        if stage == "vertex":
            cross.append("--fixup-clipspace")
            if orientation == "OffscreenFbo":
                cross.append("--flip-vert-y")
        opts.append(["spirv-cross", cross])
        opts.append(["glslangValidator", ["-S", "vert" if stage == "vertex" else "frag"]])
    return opts


def _make_request(
    shader_id: str,
    rel_src: str,
    src_entry: str,
    stage: str,
    orientation: str,
    is_essl: bool,
    *,
    defines: list[list[str]] = (),
    deps: list[str] = (),
) -> dict[str, Any]:
    src_sha = digest(f"source:{rel_src}".encode("utf-8"))
    dep_rows = sorted(([d, digest(f"dep:{d}".encode("utf-8"))] for d in deps), key=lambda r: r[0].encode("utf-8"))
    def_rows = sorted(([k, v] for k, v in defines), key=lambda r: r[0].encode("utf-8"))
    return {
        "shaderId": shader_id,
        "source": [rel_src, src_sha],
        "sourceEntry": src_entry,
        "dependencies": dep_rows,
        "defines": def_rows,
        "tools": _sample_tools(is_essl),
        "options": _sample_options(stage, orientation, is_essl),
    }


# Shared fixed states matching Runtime2D 48B instance & 20B mesh layouts and SHADER_PACKAGE.md §1.1.
QUAD_48B_VERTEX_LAYOUT = {
    "buffers": [[0, 48, True]],
    "attributes": [
        [0, 0, "Float32x4", 0],
        [1, 0, "Float32x2", 16],
        [2, 0, "Unorm8x4", 24],
        [3, 0, "Uint32", 28],
        [4, 0, "Float32x4", 32],
    ],
}

MESH_20B_VERTEX_LAYOUT = {
    "buffers": [[0, 20, False]],
    "attributes": [
        [0, 0, "Float32x2", 0],
        [1, 0, "Unorm8x4", 8],
        [2, 0, "Float32x2", 12],
    ],
}

QUAD_VS_INPUTS = [[0, "f32", 4], [1, "f32", 2], [2, "f32", 4], [3, "u32", 1], [4, "f32", 4]]
MESH_VS_INPUTS = [[0, "f32", 2], [1, "f32", 4], [2, "f32", 2]]

STATE_ALPHA_QUAD = {
    "vertexLayout": QUAD_48B_VERTEX_LAYOUT,
    "primitive": ["TriangleList", "None", "CounterClockwise"],
    "depthStencil": ["Undefined", False, "Always", False],
    "colorTargets": [["RGBA8Unorm", 15, True, ["SrcAlpha", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
    "sampleCount": 1,
}

STATE_PREMUL_QUAD = {
    "vertexLayout": QUAD_48B_VERTEX_LAYOUT,
    "primitive": ["TriangleList", "None", "CounterClockwise"],
    "depthStencil": ["Undefined", False, "Always", False],
    "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
    "sampleCount": 1,
}

STATE_OPAQUE_QUAD = {
    "vertexLayout": QUAD_48B_VERTEX_LAYOUT,
    "primitive": ["TriangleList", "None", "CounterClockwise"],
    "depthStencil": ["Undefined", False, "Always", False],
    "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
    "sampleCount": 1,
}

STATE_ALPHA_MESH = {
    "vertexLayout": MESH_20B_VERTEX_LAYOUT,
    "primitive": ["TriangleList", "None", "CounterClockwise"],
    "depthStencil": ["Undefined", False, "Always", False],
    "colorTargets": [["RGBA8Unorm", 15, True, ["SrcAlpha", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
    "sampleCount": 1,
}

STATE_PREMUL_MESH = {
    "vertexLayout": MESH_20B_VERTEX_LAYOUT,
    "primitive": ["TriangleList", "None", "CounterClockwise"],
    "depthStencil": ["Undefined", False, "Always", False],
    "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
    "sampleCount": 1,
}

# Reference builtin & project shaderPasses declarations matching SHADER_PACKAGE.md §1.1.
SAMPLE_BUILTIN_PASSES: list[dict[str, Any]] = [
    {
        "materialId": "Runtime2D.QuadAlpha",
        "passId": "main",
        "vertex": ["quad2d.v", "quad2d_inst.slang", "vertexMain"],
        "fragment": ["quad2d.f", "quad2d_inst.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [4],
        "orientations": ["Direct", "OffscreenFbo"],
        "usage": [["bootstrap", ""]],
        "state": STATE_ALPHA_QUAD,
    },
    {
        "materialId": "Runtime2D.QuadPremul",
        "passId": "main",
        "vertex": ["quad2d.v", "quad2d_inst.slang", "vertexMain"],
        "fragment": ["quad2d.f", "quad2d_inst.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [4],
        "orientations": ["Direct", "OffscreenFbo"],
        "usage": [["bootstrap", ""]],
        "state": STATE_PREMUL_QUAD,
    },
    {
        "materialId": "Runtime2D.MeshAlpha",
        "passId": "main",
        "vertex": ["mesh2d.v", "mesh2d_vert.slang", "vertexMain"],
        "fragment": ["mesh2d.f", "mesh2d_vert.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [1],
        "orientations": ["Direct", "OffscreenFbo"],
        "usage": [["bootstrap", ""]],
        "state": STATE_ALPHA_MESH,
    },
    {
        "materialId": "Runtime2D.MeshPremul",
        "passId": "main",
        "vertex": ["mesh2d.v", "mesh2d_vert.slang", "vertexMain"],
        "fragment": ["mesh2d.f", "mesh2d_vert.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [1],
        "orientations": ["Direct", "OffscreenFbo"],
        "usage": [["bootstrap", ""]],
        "state": STATE_PREMUL_MESH,
    },
]

SAMPLE_PROJECT_PASSES: list[dict[str, Any]] = [
    # Exact SHADER_PACKAGE.md §1.1 handoff vector!
    {
        "materialId": "fx.tint",
        "passId": "alpha",
        "vertex": ["tint.v", "shaders/tint.slang", "vertexMain"],
        "fragment": ["tint.f", "shaders/tint.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [0],
        "orientations": ["Direct", "OffscreenFbo"],
        "usage": [["scene", "battle"]],
        "state": STATE_ALPHA_QUAD,
    },
    # Exact SHADER_PACKAGE.md §6 single-image dual-sampler cross-implementation vector!
    {
        "materialId": "fx.dual_sample",
        "passId": "edge",
        "vertex": ["dual.v", "shaders/dual_sample.slang", "vertexMain"],
        "fragment": ["dual.f", "shaders/dual_sample.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [0],
        "orientations": ["Direct"],
        "usage": [["scene", "battle"]],
        "state": STATE_ALPHA_QUAD,
    },
    # Exact SHADER_PACKAGE.md §6 empty-mapping cross-implementation vector!
    {
        "materialId": "fx.solid",
        "passId": "opaque",
        "vertex": ["solid.v", "shaders/solid.slang", "vertexMain"],
        "fragment": ["solid.f", "shaders/solid.slang", "fragmentMain"],
        "defines": [],
        "slotCounts": [0],
        "orientations": ["Direct"],
        "usage": [["optional", ""]],
        "state": STATE_OPAQUE_QUAD,
    },
    # K-downgrade slot candidates (1, 4, 8) with automatic NOVA_TEXTURE_SLOTS injection!
    {
        "materialId": "fx.multi_slot",
        "passId": "alpha",
        "vertex": ["quad2d.v", "shaders/multi_slot.slang", "vertexMain"],
        "fragment": ["multi_slot.f", "shaders/multi_slot.slang", "fragmentMain"],
        "defines": [["MODE", "FAST"]],
        "slotCounts": [1, 4, 8],
        "orientations": ["Direct"],
        "usage": [["scene", "arena"], ["optional", ""]],
        "state": STATE_ALPHA_QUAD,
    },
]


def _viewport_ubo_resource(group: int, binding: int) -> list:
    return [group, binding, "buffer", 16, [["viewport", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]


def _validate_bundle_filename(bundle_name: Any) -> str:
    validate_rel_path(bundle_name, "bundleName", error_code="shader_artifact")
    if "/" in bundle_name or not bundle_name.endswith(".nvsh") or len(bundle_name) <= 5:
        raise PackageError("shader_artifact", f"bundle_name must be a flat <name>.nvsh filename, got {bundle_name!r}")
    return bundle_name


def _validate_sample_output_root(output_dir: Any) -> Path:
    if not isinstance(output_dir, (str, os.PathLike)):
        raise PackageError("shader_artifact", "output_dir must be a path")
    raw = os.fspath(output_dir)
    if not isinstance(raw, str) or not raw.strip() or any(
        ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw
    ):
        raise PackageError("shader_artifact", "output_dir is empty or contains forbidden characters")
    out_path = Path(raw)
    if out_path.is_symlink():
        raise PackageError("shader_artifact", "sample output directory must not be a symlink")
    if out_path.exists() and not out_path.is_dir():
        raise PackageError("shader_artifact", "sample output path exists and is not a directory")
    out_path.mkdir(parents=True, exist_ok=True)
    if out_path.is_symlink():
        raise PackageError("shader_artifact", "sample output directory must not be a symlink")
    return out_path.resolve()


def _write_sample_bytes_safe(root: Path, rel_path: str, payload: bytes) -> Path:
    """Write payload inside root at validated rel_path, rejecting symlinks, traversal, and partial writes."""
    validate_rel_path(rel_path, "samplePath", error_code="shader_artifact")
    parts = rel_path.split("/")
    cur = root
    for seg in parts[:-1]:
        cur = cur / seg
        if cur.is_symlink():
            raise PackageError("shader_artifact", f"sample output traverses symlink: {rel_path!r}")
        if cur.exists() and not cur.is_dir():
            raise PackageError("shader_artifact", f"sample output parent is not a directory: {rel_path!r}")
        cur.mkdir(exist_ok=True)
    target = cur / parts[-1]
    if target.is_symlink():
        raise PackageError("shader_artifact", f"sample output target is a symlink: {rel_path!r}")
    if target.exists() and not target.is_file():
        raise PackageError("shader_artifact", f"sample output target is not a regular file: {rel_path!r}")
    resolved_parent = target.parent.resolve()
    if not resolved_parent.is_relative_to(root):
        raise PackageError("shader_artifact", f"sample output escapes root: {rel_path!r}")
    tmp_fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.", suffix=".tmp", dir=resolved_parent)
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(tmp_fd, "wb") as stream:
            stream.write(payload)
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return target


def build_positive_sample_package(
    *,
    target: str,
    backend_type: str,
    build_id: str = SAMPLE_BUILD_ID,
    bundle_name: str = "shaders.nvsh",
) -> dict[str, Any]:
    """Build one complete, self-verified NVSH v1 + pso_prewarm.json v2 positive package sample."""
    if not isinstance(target, str) or not isinstance(backend_type, str):
        raise PackageError("shader_target", "target and backend_type must be strings")
    _check_build_id(build_id)
    _validate_bundle_filename(bundle_name)
    spec = resolve_target_spec(target, backend_type)
    if spec.nvsh_version != 1:
        raise PackageError("shader_target", f"positive NVSH v1 sample cannot target ({target},{backend_type})")

    validate_pass_specs_list(SAMPLE_BUILTIN_PASSES, source="builtin")
    validate_pass_specs_list(SAMPLE_PROJECT_PASSES, source="project")

    is_essl = spec.is_essl
    is_dxil = spec.payload_format == "Dxil"
    rel_bundle_path = f"shaders/{target}/{backend_type}/{bundle_name}"
    stages_map: dict[str, dict[str, Any]] = {}
    payloads_map: dict[str, bytes] = {}
    programs_map: dict[str, dict[str, Any]] = {}
    pipelines_map: dict[str, dict[str, Any]] = {}
    uses: list[list] = []

    def _binary_payload(tag: str) -> bytes:
        return _make_valid_dxil(tag) if is_dxil else _make_valid_spirv13(tag)

    def add_stage(
        shader_id: str,
        rel_src: str,
        src_entry: str,
        stage: str,
        orientation: str,
        refl: dict[str, Any],
        payload: bytes,
        *,
        defines: list[list[str]] = (),
        deps: list[str] = (),
    ) -> dict[str, Any]:
        req = _make_request(shader_id, rel_src, src_entry, stage, orientation, is_essl, defines=defines, deps=deps)
        entry_point = "main" if is_essl else src_entry
        rec = build_stage_record(
            target=target,
            backend_type=backend_type,
            stage=stage,
            entry_point=entry_point,
            output_orientation=orientation,
            bundle_path=rel_bundle_path,
            payload=payload,
            request=req,
            reflection=refl,
        )
        vk = rec["variantKey"]
        stages_map[vk] = rec
        payloads_map[vk] = payload
        return rec

    def register_pair(vs_st, fs_st, state, source_kind, mat_id, pass_id, usage_rows, k):
        prog = build_program_record(vs_st, fs_st, target=target, backend_type=backend_type)
        programs_map[prog["programKey"]] = prog
        pipe = build_pipeline_record(prog, state)
        pipelines_map[pipe["pipelineKey"]] = pipe
        for tier, scene_id in usage_rows:
            uses.append([source_kind, mat_id, pass_id, scene_id, tier, k, pipe["pipelineKey"]])
        return prog, pipe

    # --- 1. Builtin Quad (K=4, shared program across QuadAlpha & QuadPremul) ---
    quad_vs_refl = {
        "layout": {"inputs": QUAD_VS_INPUTS, "resources": [_viewport_ubo_resource(1, 0)]},
        "blocks": [[1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False]],
        "pairs": [],
        "metalBindings": [],
    }
    quad_fs_res = [[0, i, "texture", 0, []] for i in range(4)] + [[0, 4 + i, "sampler", 0, []] for i in range(4)]
    quad_fs_pairs = [
        [0, i, 0, 4 + i, f"novaTex_0_{i}_0_{4 + i}" if is_essl else "", False]
        for i in range(4)
    ]
    quad_fs_refl = {
        "layout": {"inputs": [], "resources": quad_fs_res},
        "blocks": [],
        "pairs": quad_fs_pairs,
        "metalBindings": [],
    }
    quad_fs_payload = (
        _make_valid_essl300_fs(sampler_names=[p[4] for p in quad_fs_pairs], comment="quad2d_k4")
        if is_essl else _binary_payload(f"{target}:{backend_type}:quad2d.f:k4")
    )
    quad_fs = add_stage(
        "quad2d.f", "quad2d_inst.slang", "fragmentMain", "fragment", "Direct",
        quad_fs_refl, quad_fs_payload, defines=[["NOVA_TEXTURE_SLOTS", "4"]],
    )
    for orient in ("Direct", "OffscreenFbo"):
        vs_payload = (
            _make_valid_essl300_vs(orientation=orient, inputs=QUAD_VS_INPUTS, has_ubo=True, ubo_name="NovaBlock_1_0")
            if is_essl else _binary_payload(f"{target}:{backend_type}:quad2d.v:{orient}")
        )
        quad_vs = add_stage("quad2d.v", "quad2d_inst.slang", "vertexMain", "vertex", orient, quad_vs_refl, vs_payload)
        p_alpha, _ = register_pair(quad_vs, quad_fs, STATE_ALPHA_QUAD, "builtin", "Runtime2D.QuadAlpha", "main", [["bootstrap", ""]], 4)
        p_premul, _ = register_pair(quad_vs, quad_fs, STATE_PREMUL_QUAD, "builtin", "Runtime2D.QuadPremul", "main", [["bootstrap", ""]], 4)
        if p_alpha["programKey"] != p_premul["programKey"]:
            raise PackageError("shader_program", "QuadAlpha and QuadPremul must share one programKey")

    # --- 2. Builtin Mesh (K=1, 20B vertex layout, shared program across MeshAlpha & MeshPremul) ---
    mesh_vs_refl = {
        "layout": {"inputs": MESH_VS_INPUTS, "resources": [_viewport_ubo_resource(1, 0)]},
        "blocks": [[1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False]],
        "pairs": [],
        "metalBindings": [],
    }
    mesh_fs_refl = {
        "layout": {"inputs": [], "resources": [[0, 0, "texture", 0, []], [0, 1, "sampler", 0, []]]},
        "blocks": [],
        "pairs": [[0, 0, 0, 1, "novaTex_0_0_0_1" if is_essl else "", False]],
        "metalBindings": [],
    }
    mesh_fs_payload = (
        _make_valid_essl300_fs(sampler_names=["novaTex_0_0_0_1"], comment="mesh2d_k1")
        if is_essl else _binary_payload(f"{target}:{backend_type}:mesh2d.f:k1")
    )
    mesh_fs = add_stage(
        "mesh2d.f", "mesh2d_vert.slang", "fragmentMain", "fragment", "Direct",
        mesh_fs_refl, mesh_fs_payload, defines=[["NOVA_TEXTURE_SLOTS", "1"]],
    )
    for orient in ("Direct", "OffscreenFbo"):
        vs_payload = (
            _make_valid_essl300_vs(orientation=orient, inputs=MESH_VS_INPUTS, has_ubo=True, ubo_name="NovaBlock_1_0")
            if is_essl else _binary_payload(f"{target}:{backend_type}:mesh2d.v:{orient}")
        )
        mesh_vs = add_stage("mesh2d.v", "mesh2d_vert.slang", "vertexMain", "vertex", orient, mesh_vs_refl, vs_payload)
        register_pair(mesh_vs, mesh_fs, STATE_ALPHA_MESH, "builtin", "Runtime2D.MeshAlpha", "main", [["bootstrap", ""]], 1)
        register_pair(mesh_vs, mesh_fs, STATE_PREMUL_MESH, "builtin", "Runtime2D.MeshPremul", "main", [["bootstrap", ""]], 1)

    # --- 3. Project fx.tint / alpha (§1.1 handoff vector: 2 orientations VS + 1 shared FS -> 3 stages, 2 programs, 2 pipelines) ---
    tint_ubo = [2, 0, "buffer", 32, [
        ["tint", "f32", 4, 1, 0, 16, 1, 0, 0, False],
        ["params", "f32", 4, 1, 16, 16, 1, 0, 0, False],
    ]]
    tint_vs_refl = {
        "layout": {"inputs": QUAD_VS_INPUTS, "resources": [_viewport_ubo_resource(1, 0), tint_ubo]},
        "blocks": [
            [1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False],
            [2, 0, "NovaBlock_2_0" if is_essl else "tintParams", False],
        ],
        "pairs": [],
        "metalBindings": [],
    }
    tint_fs_refl = {
        "layout": {"inputs": [], "resources": [tint_ubo, [2, 1, "texture", 0, []], [2, 2, "sampler", 0, []]]},
        "blocks": [[2, 0, "NovaBlock_2_0" if is_essl else "tintParams", False]],
        "pairs": [[2, 1, 2, 2, "novaTex_2_1_2_2" if is_essl else "", False]],
        "metalBindings": [],
    }
    tint_fs_payload = (
        _make_valid_essl300_fs(sampler_names=["novaTex_2_1_2_2"], ubo_name="NovaBlock_2_0", comment="fx_tint")
        if is_essl else _binary_payload(f"{target}:{backend_type}:tint.f")
    )
    tint_fs = add_stage("tint.f", "shaders/tint.slang", "fragmentMain", "fragment", "Direct", tint_fs_refl, tint_fs_payload)
    for orient in ("Direct", "OffscreenFbo"):
        vs_payload = (
            _make_valid_essl300_vs(orientation=orient, inputs=QUAD_VS_INPUTS, has_ubo=True, ubo_name="NovaBlock_1_0")
            if is_essl else _binary_payload(f"{target}:{backend_type}:tint.v:{orient}")
        )
        tint_vs = add_stage("tint.v", "shaders/tint.slang", "vertexMain", "vertex", orient, tint_vs_refl, vs_payload)
        register_pair(tint_vs, tint_fs, STATE_ALPHA_QUAD, "project", "fx.tint", "alpha", [["scene", "battle"]], 0)

    # --- 4. Project fx.dual_sample / edge (§6 exact single-image dual-sampler vector!) ---
    dual_vs_refl = {
        "layout": {"inputs": QUAD_VS_INPUTS, "resources": []},
        "blocks": [],
        "pairs": [],
        "metalBindings": [],
    }
    dual_fs_refl = {
        "layout": {
            "inputs": [],
            "resources": [
                [2, 0, "texture", 0, []],
                [2, 1, "sampler", 0, []],
                [2, 2, "sampler", 0, []],
            ],
        },
        "blocks": [],
        "pairs": [
            [2, 0, 2, 1, "zNearest" if is_essl else "", False],
            [2, 0, 2, 2, "aLinear" if is_essl else "", False],
        ],
        "metalBindings": [],
    }
    dual_vs_payload = (
        _make_valid_essl300_vs(orientation="Direct", inputs=QUAD_VS_INPUTS, has_ubo=False)
        if is_essl else _binary_payload(f"{target}:{backend_type}:dual.v")
    )
    dual_fs_payload = (
        _make_valid_essl300_fs(sampler_names=["zNearest", "aLinear"], comment="dual_sampler_single_image")
        if is_essl else _binary_payload(f"{target}:{backend_type}:dual.f")
    )
    dual_vs = add_stage("dual.v", "shaders/dual_sample.slang", "vertexMain", "vertex", "Direct", dual_vs_refl, dual_vs_payload)
    dual_fs = add_stage("dual.f", "shaders/dual_sample.slang", "fragmentMain", "fragment", "Direct", dual_fs_refl, dual_fs_payload)
    dual_prog, _ = register_pair(dual_vs, dual_fs, STATE_ALPHA_QUAD, "project", "fx.dual_sample", "edge", [["scene", "battle"]], 0)
    if is_essl and dual_prog["mappingSha256"] != EXPECTED_DUAL_SAMPLER_MAPPING_SHA256:
        raise RuntimeError(
            f"dual-sampler mappingSha256 mismatch: {dual_prog['mappingSha256']} != {EXPECTED_DUAL_SAMPLER_MAPPING_SHA256}"
        )

    # --- 5. Project fx.solid / opaque (§6 exact empty-mapping vector!) ---
    solid_vs_refl = {"layout": {"inputs": QUAD_VS_INPUTS, "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
    solid_fs_refl = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
    solid_vs_payload = (
        _make_valid_essl300_vs(orientation="Direct", inputs=QUAD_VS_INPUTS, has_ubo=False)
        if is_essl else _binary_payload(f"{target}:{backend_type}:solid.v")
    )
    solid_fs_payload = (
        _make_valid_essl300_fs(sampler_names=[], comment="empty_mapping")
        if is_essl else _binary_payload(f"{target}:{backend_type}:solid.f")
    )
    solid_vs = add_stage("solid.v", "shaders/solid.slang", "vertexMain", "vertex", "Direct", solid_vs_refl, solid_vs_payload)
    solid_fs = add_stage("solid.f", "shaders/solid.slang", "fragmentMain", "fragment", "Direct", solid_fs_refl, solid_fs_payload)
    solid_prog, _ = register_pair(solid_vs, solid_fs, STATE_OPAQUE_QUAD, "project", "fx.solid", "opaque", [["optional", ""]], 0)
    if solid_prog["mappingSha256"] != EXPECTED_EMPTY_MAPPING_SHA256:
        raise RuntimeError(
            f"empty mappingSha256 mismatch: {solid_prog['mappingSha256']} != {EXPECTED_EMPTY_MAPPING_SHA256}"
        )

    # --- 6. Project fx.multi_slot / alpha (K in [1, 4, 8] downgrade candidates + scene/optional dedup) ---
    ms_vs_payload = (
        _make_valid_essl300_vs(orientation="Direct", inputs=QUAD_VS_INPUTS, has_ubo=True, ubo_name="NovaBlock_1_0")
        if is_essl else _binary_payload(f"{target}:{backend_type}:multi_slot.v")
    )
    ms_vs = add_stage(
        "multi_slot.v", "shaders/multi_slot.slang", "vertexMain", "vertex", "Direct",
        quad_vs_refl, ms_vs_payload, defines=[["MODE", "FAST"]],
    )
    for k in (1, 4, 8):
        fs_res = [[0, i, "texture", 0, []] for i in range(k)] + [[0, 8 + i, "sampler", 0, []] for i in range(k)]
        fs_pairs = [
            [0, i, 0, 8 + i, f"novaTex_0_{i}_0_{8 + i}" if is_essl else "", False]
            for i in range(k)
        ]
        fs_refl = {"layout": {"inputs": [], "resources": fs_res}, "blocks": [], "pairs": fs_pairs, "metalBindings": []}
        fs_payload = (
            _make_valid_essl300_fs(sampler_names=[p[4] for p in fs_pairs], comment=f"multi_slot_k{k}")
            if is_essl else _binary_payload(f"{target}:{backend_type}:multi_slot.f:k{k}")
        )
        ms_fs = add_stage(
            "multi_slot.f", "shaders/multi_slot.slang", "fragmentMain", "fragment", "Direct",
            fs_refl, fs_payload, defines=[["MODE", "FAST"], ["NOVA_TEXTURE_SLOTS", str(k)]],
        )
        register_pair(ms_vs, ms_fs, STATE_ALPHA_QUAD, "project", "fx.multi_slot", "alpha", [["scene", "arena"], ["optional", ""]], k)

    sorted_vkeys = sorted(stages_map, key=lambda s: s.encode("utf-8"))
    nvsh_entries = [
        build_nvsh_entry_from_stage(stages_map[vk], payloads_map[vk], target=target, backend_type=backend_type)
        for vk in sorted_vkeys
    ]
    nvsh_bytes = serialize_nvsh_v1(spec.nvsh_backend, nvsh_entries)

    manifest_obj, manifest_bytes = assemble_prewarm_v2(
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages=[stages_map[vk] for vk in sorted_vkeys],
        programs=list(programs_map.values()),
        pipelines=list(pipelines_map.values()),
        uses=uses,
        require_builtin=True,
    )

    # Full round-trip cross-verification
    validate_prewarm_v2(
        manifest_bytes,
        expected_target=target,
        expected_backend=backend_type,
        expected_build_id=build_id,
        bundle_bytes_by_path={rel_bundle_path: nvsh_bytes},
        require_builtin=True,
    )
    parsed_nvsh = parse_nvsh_v1(nvsh_bytes)
    if len(parsed_nvsh.entries) != len(sorted_vkeys):
        raise PackageError("shader_stage", "NVSH entry count mismatch after round-trip")

    return {
        "target": target,
        "backendType": backend_type,
        "buildId": build_id,
        "manifestRelPath": f"shaders/{target}/{backend_type}/pso_prewarm.json",
        "manifestBytes": manifest_bytes,
        "manifestSha256": digest(manifest_bytes),
        "bundleRelPath": rel_bundle_path,
        "bundleBytes": nvsh_bytes,
        "bundleSha256": digest(nvsh_bytes),
        "manifest": manifest_obj,
        "dualSamplerProgramKey": dual_prog["programKey"],
        "dualSamplerMappingSha256": dual_prog["mappingSha256"],
        "emptyMappingProgramKey": solid_prog["programKey"],
        "emptyMappingSha256": solid_prog["mappingSha256"],
    }


def build_negative_samples(web_pkg: dict[str, Any], gles3_pkg: dict[str, Any]) -> list[dict[str, Any]]:
    """Build reproducible negative package samples covering all SHADER_PACKAGE.md §5 codes + NVSH v1 bounds."""
    if not isinstance(web_pkg, dict) or not isinstance(gles3_pkg, dict):
        raise PackageError("shader_schema", "build_negative_samples expects positive sample package dicts")
    for req_key in ("manifest", "bundleRelPath", "bundleBytes", "manifestBytes", "dualSamplerProgramKey"):
        if req_key not in web_pkg:
            raise PackageError("shader_schema", f"web_pkg missing required key {req_key!r}")
    for req_key in ("manifestBytes", "bundleRelPath", "bundleBytes"):
        if req_key not in gles3_pkg:
            raise PackageError("shader_schema", f"gles3_pkg missing required key {req_key!r}")
    base_manifest = copy.deepcopy(web_pkg["manifest"])
    base_bundle_path = web_pkg["bundleRelPath"]
    base_bundle_bytes = web_pkg["bundleBytes"]
    cases: list[dict[str, Any]] = []

    def add_manifest_case(
        name: str,
        expected_code: str,
        raw_manifest: bytes,
        *,
        bundles: dict[str, bytes] | None = None,
        exp_target: str = "web",
        exp_backend: str = "WebGL2",
        description: str,
    ):
        cases.append({
            "name": name,
            "kind": "manifest_v2",
            "expectedCode": expected_code,
            "expectedTarget": exp_target,
            "expectedBackend": exp_backend,
            "manifestBytes": raw_manifest,
            "bundles": bundles,
            "description": description,
        })

    # 1. shader_artifact: missing referenced NVSH bundle
    add_manifest_case(
        "neg_shader_artifact_missing_bundle",
        "shader_artifact",
        web_pkg["manifestBytes"],
        bundles={},
        description="Manifest references NVSH bundle missing from package artifacts",
    )

    # 2. shader_stage: corrupted byte inside NVSH bundle (whole-bundle SHA-256 mismatch)
    corrupt_nvsh = bytearray(base_bundle_bytes)
    corrupt_nvsh[-1] ^= 0xFF
    add_manifest_case(
        "neg_shader_stage_corrupt_nvsh_checksum",
        "shader_stage",
        web_pkg["manifestBytes"],
        bundles={base_bundle_path: bytes(corrupt_nvsh)},
        description="1-bit flip in NVSH payload triggers bundle checksum failure",
    )

    # 3. shader_schema: legacy v1 prewarm manifest fed to v2 reader
    v1_manifest = canonical_v2({"schemaVersion": 1, "target": "web", "backendType": "WebGL2", "tiers": {}})
    add_manifest_case(
        "neg_shader_schema_v1_manifest",
        "shader_schema",
        v1_manifest,
        description="Legacy schemaVersion=1 prewarm manifest rejected by v2 reader",
    )

    # 4. shader_schema: non-canonical JSON (pretty-printed / trailing newline)
    add_manifest_case(
        "neg_shader_schema_non_canonical",
        "shader_schema",
        web_pkg["manifestBytes"] + b"\n",
        description="Non-canonical trailing LF rejected per SHADER_PACKAGE.md §1",
    )

    # 5. shader_schema: duplicate JSON key
    dup_json = b'{"schemaVersion":2,"schemaVersion":2}'
    add_manifest_case(
        "neg_shader_schema_duplicate_key",
        "shader_schema",
        dup_json,
        description="Duplicate JSON object key rejected",
    )

    # 6. shader_target: cross-profile swap (android/GLES3 presented as web/WebGL2)
    add_manifest_case(
        "neg_shader_target_cross_profile_swap",
        "shader_target",
        gles3_pkg["manifestBytes"],
        bundles={gles3_pkg["bundleRelPath"]: gles3_pkg["bundleBytes"]},
        exp_target="web",
        exp_backend="WebGL2",
        description="android/GLES3 manifest rejected when host expects web/WebGL2",
    )

    # 7. shader_target: ios/Metal declaring nvshVersion=1
    m_metal = copy.deepcopy(base_manifest)
    m_metal["target"] = "ios"
    m_metal["backendType"] = "Metal"
    m_metal["diskCacheHeader"]["backendType"] = "Metal"
    add_manifest_case(
        "neg_shader_target_metal_in_v1",
        "shader_target",
        canonical_v2(m_metal),
        exp_target="ios",
        exp_backend="Metal",
        description="ios/Metal stage claiming nvshVersion=1 rejected (must use NVSH v2)",
    )

    # 7b. shader_target: retired windows/Vulkan rejected (ADR-0026: Windows is D3D12 only!)
    m_win_vk = copy.deepcopy(base_manifest)
    m_win_vk["target"] = "windows"
    m_win_vk["backendType"] = "Vulkan"
    m_win_vk["diskCacheHeader"]["backendType"] = "Vulkan"
    add_manifest_case(
        "neg_shader_target_windows_vulkan_rejected",
        "shader_target",
        canonical_v2(m_win_vk),
        exp_target="windows",
        exp_backend="Vulkan",
        description="ADR-0026: windows/Vulkan rejected fail-closed (Windows uses D3D12/DXIL exclusively)",
    )

    # 8. shader_stage: fragment stage claiming OffscreenFbo orientation
    m_fs_fbo = copy.deepcopy(base_manifest)
    for st in m_fs_fbo["stages"]:
        if st["stage"] == "fragment":
            st["outputOrientation"] = "OffscreenFbo"
            break
    add_manifest_case(
        "neg_shader_stage_fs_offscreen",
        "shader_stage",
        canonical_v2(m_fs_fbo),
        description="Fragment stage with outputOrientation=OffscreenFbo rejected",
    )

    # 9. shader_stage: tampered payloadSha256 mismatching NVSH
    m_bad_sha = copy.deepcopy(base_manifest)
    m_bad_sha["stages"][0]["payloadSha256"] = "ab" * 32
    add_manifest_case(
        "neg_shader_stage_payload_sha_mismatch",
        "shader_stage",
        canonical_v2(m_bad_sha),
        bundles={base_bundle_path: base_bundle_bytes},
        description="Stage payloadSha256 disagrees with NVSH payload bytes",
    )

    # 10. shader_program: §6 exact negative vector — swap units 0 and 1 on single-image dual-sampler!
    m_swap = copy.deepcopy(base_manifest)
    for pr in m_swap["programs"]:
        if pr["programKey"] == web_pkg["dualSamplerProgramKey"]:
            pr["mapping"]["pairs"][0][4] = 1
            pr["mapping"]["pairs"][1][4] = 0
            pr["mappingSha256"] = hash_v2(pr["mapping"])
            break
    add_manifest_case(
        "neg_shader_program_swapped_dual_sampler_units",
        "shader_program",
        canonical_v2(m_swap),
        description="SHADER_PACKAGE.md §6 negative vector: swapped zNearest/aLinear units rejected on recompute",
    )

    # 11. shader_program: cross-stage binding conflict at (1,0)
    m_conflict = copy.deepcopy(base_manifest)
    dual_pr = next(p for p in m_conflict["programs"] if p["programKey"] == web_pkg["dualSamplerProgramKey"])
    fs_st = next(s for s in m_conflict["stages"] if s["variantKey"] == dual_pr["fs"])
    vs_st = next(s for s in m_conflict["stages"] if s["variantKey"] == dual_pr["vs"])
    # Add conflicting (2,0) buffer to VS while FS has (2,0) texture
    vs_st["reflection"]["layout"]["resources"] = [_viewport_ubo_resource(2, 0)]
    vs_st["reflection"]["blocks"] = [[2, 0, "NovaBlock_2_0", False]]
    vs_st["layoutSha256"] = hash_v2(vs_st["reflection"]["layout"])
    vs_st["reflectionSha256"] = hash_v2(vs_st["reflection"])
    old_vs = vs_st["variantKey"]
    new_vs = hash_v2([
        "stage", 2, "web", "WebGL2", 1, "vertex", "main", vs_st["outputOrientation"],
        vs_st["request"], vs_st["layoutSha256"],
    ])
    vs_st["variantKey"] = new_vs
    dual_pr["vs"] = new_vs
    m_conflict["stages"].sort(key=lambda s: s["variantKey"].encode("utf-8"))
    add_manifest_case(
        "neg_shader_program_cross_stage_conflict",
        "shader_program",
        canonical_v2(m_conflict),
        description="VS buffer vs FS texture at (2,0) rejected as cross-stage conflict",
    )

    # 12. shader_pipeline: Float32 vertex attribute fed into Uint32 flags input
    m_flags_f32 = copy.deepcopy(base_manifest)
    for pl in m_flags_f32["pipelines"]:
        for attr in pl["vertexLayout"]["attributes"]:
            if attr[0] == 3 and attr[2] == "Uint32":
                attr[2] = "Float32"
                break
        else:
            continue
        break
    add_manifest_case(
        "neg_shader_pipeline_flags_float_mismatch",
        "shader_pipeline",
        canonical_v2(m_flags_f32),
        description="Float32 vertex attribute mapped to u32 flags input rejected (prevents 16777232/16777233 precision loss)",
    )

    # 13. shader_pipeline: disabled blend with non-identity factors
    m_bad_blend = copy.deepcopy(base_manifest)
    for pl in m_bad_blend["pipelines"]:
        if pl["colorTargets"][0][2] is False:
            pl["colorTargets"][0][3] = ["SrcAlpha", "OneMinusSrcAlpha", "Add"]
            break
    add_manifest_case(
        "neg_shader_pipeline_disabled_blend_non_identity",
        "shader_pipeline",
        canonical_v2(m_bad_blend),
        description="Disabled colorTarget blend with non-['One','Zero','Add'] component rejected",
    )

    # 14. shader_coverage: requiredVariants missing one bootstrap/scene stage
    m_missing_req = copy.deepcopy(base_manifest)
    m_missing_req["requiredVariants"] = m_missing_req["requiredVariants"][1:]
    add_manifest_case(
        "neg_shader_coverage_missing_required_variant",
        "shader_coverage",
        canonical_v2(m_missing_req),
        description="requiredVariants missing a bootstrap/scene stage rejected",
    )

    # 15. shader_coverage: unreachable orphan pipeline/stage (remove last use referencing optional solid)
    m_orphan = copy.deepcopy(base_manifest)
    m_orphan["uses"] = [u for u in m_orphan["uses"] if u[1] != "fx.solid"]
    add_manifest_case(
        "neg_shader_coverage_unreachable_pipeline",
        "shader_coverage",
        canonical_v2(m_orphan),
        description="Unreachable pipeline not referenced by any use rejected",
    )

    # 16. Direct NVSH v1 wire negative: BackendType::Auto (0) in header
    auto_nvsh = bytearray(base_bundle_bytes)
    auto_nvsh[12] = BACKEND_ENUM["Auto"]
    auto_nvsh[56:88] = b"\x00" * 32
    auto_nvsh[56:88] = sha256(auto_nvsh).digest()
    cases.append({
        "name": "neg_nvsh_auto_backend",
        "kind": "nvsh_v1",
        "expectedCode": "shader_target",
        "nvshBytes": bytes(auto_nvsh),
        "description": "NVSH v1 header with BackendType::Auto (0) rejected fail-closed",
    })

    # 17. Direct NVSH v1 wire negative: NVSH version 2 fed to v1 parser
    v2_nvsh = bytearray(base_bundle_bytes)
    struct.pack_into("<H", v2_nvsh, 4, 2)
    v2_nvsh[56:88] = b"\x00" * 32
    v2_nvsh[56:88] = sha256(v2_nvsh).digest()
    cases.append({
        "name": "neg_nvsh_version_2_rejected_by_v1",
        "kind": "nvsh_v1",
        "expectedCode": "shader_target",
        "nvshBytes": bytes(v2_nvsh),
        "description": "NVSH version 2 header rejected fail-closed by v1 parser",
    })

    # Only alter k. The original named pipeline, program, stage and payload
    # remain valid and reachable, so ordinary key and table checks cannot help.
    wrong_slots = copy.deepcopy(base_manifest)
    for use in wrong_slots["uses"]:
        if use[1] == "Runtime2D.QuadAlpha":
            use[5] = 8
    add_manifest_case(
        "neg_shader_coverage_slot_count",
        "shader_coverage",
        canonical_v2(wrong_slots),
        description="An eight-slot use cannot reuse the four-slot fragment shader",
    )
    return cases


def verify_negative_samples(cases: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Execute and verify every negative sample fails with its exact expected error code."""
    if not isinstance(cases, (list, tuple)):
        raise PackageError("shader_schema", "negative sample cases must be a sequence")
    results = []
    for case in cases:
        try:
            if case["kind"] == "manifest_v2":
                validate_prewarm_v2(
                    case["manifestBytes"],
                    expected_target=case["expectedTarget"],
                    expected_backend=case["expectedBackend"],
                    bundle_bytes_by_path=case["bundles"],
                )
            elif case["kind"] == "nvsh_v1":
                parse_nvsh_v1(case["nvshBytes"])
            else:
                raise RuntimeError(f"unknown negative sample kind {case['kind']!r}")
        except ShaderError as exc:
            if exc.code != case["expectedCode"]:
                raise RuntimeError(
                    f"negative sample {case['name']}: expected {case['expectedCode']!r}, got {exc.code!r} ({exc})"
                ) from exc
            results.append({
                "name": case["name"],
                "kind": case["kind"],
                "expectedCode": case["expectedCode"],
                "actualCode": exc.code,
                "message": str(exc),
                "description": case["description"],
            })
        else:
            raise RuntimeError(f"negative sample {case['name']} was unexpectedly accepted!")

    # Also verify §1.1 legacy project config rejection & ESSL alias collision offline
    try:
        validate_project_config_no_legacy({"shaderVariants": [{"variantKey": "legacy"}]})
    except PackageError as exc:
        if exc.code != "shader_schema":
            raise RuntimeError(f"legacy project config check expected shader_schema, got {exc.code}")
        results.append({
            "name": "neg_shader_schema_legacy_project_fields",
            "kind": "project_config",
            "expectedCode": "shader_schema",
            "actualCode": exc.code,
            "message": str(exc),
            "description": "Non-empty legacy shaderVariants rejected with shader_schema",
        })
    else:
        raise RuntimeError("legacy shaderVariants unexpectedly accepted")

    try:
        vs_empty = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        fs_dup_name = {
            "layout": {"inputs": [], "resources": [
                [2, 0, "texture", 0, []], [2, 1, "sampler", 0, []], [2, 2, "sampler", 0, []],
            ]},
            "blocks": [],
            "pairs": [
                [2, 0, 2, 1, "dupTex", False],
                [2, 0, 2, 2, "dupTex", False],
            ],
            "metalBindings": [],
        }
        merge_program_reflection(vs_empty, fs_dup_name, target="web", backend_type="WebGL2")
    except PackageError as exc:
        if exc.code != "shader_program":
            raise RuntimeError(f"ESSL alias collision expected shader_program, got {exc.code}")
        results.append({
            "name": "neg_shader_program_essl_alias_collision",
            "kind": "program_merge",
            "expectedCode": "shader_program",
            "actualCode": exc.code,
            "message": str(exc),
            "description": "Two distinct combined sampler pairs sharing one ESSL uniform name rejected",
        })
    else:
        raise RuntimeError("ESSL alias collision unexpectedly accepted")

    return results


def export_handoff_samples(output_dir: Path, *, build_id: str = SAMPLE_BUILD_ID) -> dict[str, Any]:
    """Export all deterministic positive & negative samples + SHA-256 manifest to output_dir."""
    _check_build_id(build_id)
    out = _validate_sample_output_root(output_dir)

    targets = (
        ("web", "WebGL2"),
        ("android", "GLES3"),
        ("android", "Vulkan"),
        ("windows", "D3D12"),
    )
    positive_pkgs: dict[str, dict[str, Any]] = {}
    positive_summary: dict[str, dict[str, Any]] = {}

    for target, backend in targets:
        pkg = build_positive_sample_package(target=target, backend_type=backend, build_id=build_id)
        key = f"{target}/{backend}"
        positive_pkgs[key] = pkg

        _write_sample_bytes_safe(out, f"positive/{pkg['manifestRelPath']}", pkg["manifestBytes"])
        _write_sample_bytes_safe(out, f"positive/{pkg['bundleRelPath']}", pkg["bundleBytes"])

        positive_summary[key] = {
            "target": target,
            "backendType": backend,
            "buildId": build_id,
            "manifestPath": f"positive/{pkg['manifestRelPath']}",
            "manifestSha256": pkg["manifestSha256"],
            "manifestBytes": len(pkg["manifestBytes"]),
            "bundlePath": f"positive/{pkg['bundleRelPath']}",
            "bundleSha256": pkg["bundleSha256"],
            "bundleBytes": len(pkg["bundleBytes"]),
            "stages": len(pkg["manifest"]["stages"]),
            "programs": len(pkg["manifest"]["programs"]),
            "pipelines": len(pkg["manifest"]["pipelines"]),
            "uses": len(pkg["manifest"]["uses"]),
            "dualSamplerMappingSha256": pkg["dualSamplerMappingSha256"],
            "emptyMappingSha256": pkg["emptyMappingSha256"],
        }

    # Verify cross-profile isolation: web/WebGL2 and android/GLES3 share ZERO variantKeys!
    web_keys = {s["variantKey"] for s in positive_pkgs["web/WebGL2"]["manifest"]["stages"]}
    gles3_keys = {s["variantKey"] for s in positive_pkgs["android/GLES3"]["manifest"]["stages"]}
    and_vk_keys = {s["variantKey"] for s in positive_pkgs["android/Vulkan"]["manifest"]["stages"]}
    win_dx_keys = {s["variantKey"] for s in positive_pkgs["windows/D3D12"]["manifest"]["stages"]}
    if web_keys & gles3_keys:
        raise PackageError("shader_target", "web/WebGL2 and android/GLES3 produced overlapping variantKeys")
    if and_vk_keys & win_dx_keys:
        raise PackageError("shader_target", "android/Vulkan and windows/D3D12 produced overlapping variantKeys")

    neg_cases = build_negative_samples(positive_pkgs["web/WebGL2"], positive_pkgs["android/GLES3"])
    neg_results = verify_negative_samples(neg_cases)
    neg_summary: list[dict[str, Any]] = []

    for case in neg_cases:
        validate_rel_path(case["name"], "negativeSampleName", error_code="shader_artifact")
        if "/" in case["name"]:
            raise PackageError("shader_artifact", f"negative sample name must be flat: {case['name']!r}")
        entry: dict[str, Any] = {
            "name": case["name"],
            "kind": case["kind"],
            "expectedCode": case["expectedCode"],
            "description": case["description"],
        }
        if case["kind"] == "manifest_v2":
            manifest_rel = f"negative/{case['name']}/pso_prewarm.json"
            _write_sample_bytes_safe(out, manifest_rel, case["manifestBytes"])
            entry["manifestPath"] = manifest_rel
            entry["manifestSha256"] = digest(case["manifestBytes"])
            if case["bundles"]:
                b_entries = {}
                for rel_p, b_bytes in sorted(case["bundles"].items()):
                    validate_rel_path(rel_p, "negativeBundlePath", error_code="shader_artifact")
                    bundle_rel = f"negative/{case['name']}/{rel_p}"
                    _write_sample_bytes_safe(out, bundle_rel, b_bytes)
                    b_entries[rel_p] = {
                        "path": bundle_rel,
                        "sha256": digest(b_bytes),
                        "bytes": len(b_bytes),
                    }
                entry["bundles"] = b_entries
        else:
            nvsh_rel = f"negative/{case['name']}/bad.nvsh"
            _write_sample_bytes_safe(out, nvsh_rel, case["nvshBytes"])
            entry["nvshPath"] = nvsh_rel
            entry["nvshSha256"] = digest(case["nvshBytes"])
        neg_summary.append(entry)

    # Also export the unified builtin & project shaderPasses JSON schemas
    builtin_passes_bytes = canonical_v2({"shaderPasses": SAMPLE_BUILTIN_PASSES})
    project_passes_bytes = canonical_v2({"shaderPasses": SAMPLE_PROJECT_PASSES})
    _write_sample_bytes_safe(out, "schemas/builtin_shader_passes.json", builtin_passes_bytes)
    _write_sample_bytes_safe(out, "schemas/project_shader_passes.json", project_passes_bytes)

    summary = {
        "schemaVersion": 2,
        "buildId": build_id,
        "crossImplVectors": {
            "dualSamplerMappingSha256": EXPECTED_DUAL_SAMPLER_MAPPING_SHA256,
            "emptyMappingSha256": EXPECTED_EMPTY_MAPPING_SHA256,
        },
        "inputSchemas": {
            "builtinPassesPath": "schemas/builtin_shader_passes.json",
            "builtinPassesSha256": digest(builtin_passes_bytes),
            "projectPassesPath": "schemas/project_shader_passes.json",
            "projectPassesSha256": digest(project_passes_bytes),
        },
        "positive": positive_summary,
        "negative": neg_summary,
        "verifiedNegativeCount": len(neg_results),
    }
    summary_bytes = canonical_v2(summary)
    _write_sample_bytes_safe(out, "samples_manifest.json", summary_bytes)
    summary["samplesManifestSha256"] = digest(summary_bytes)
    return summary
