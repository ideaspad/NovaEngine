"""P08 acceptance and rejection tests: reflection, unified v3 container, module fragments, and TD-019."""
from __future__ import annotations

from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from tempfile import TemporaryDirectory
import unittest

sys.dont_write_bytecode = True

REPO_ROOT = Path(__file__).resolve().parents[3]
SHADER_COMPILER_DIR = REPO_ROOT / "tools" / "shader_compiler"
RUNTIME2D_SHADERS_DIR = REPO_ROOT / "engine" / "runtime_2d" / "shaders"
P00_SHADER_FIXTURE = REPO_ROOT / "tests" / "presentation" / "contracts" / "fixtures" / "shader_layouts_and_mismatch.json"

if str(SHADER_COMPILER_DIR) not in sys.path:
    sys.path.insert(0, str(SHADER_COMPILER_DIR))

from nova_shader.container import (
    ComputeSectionContribution,
    UNIFIED_SCHEMA_VERSION,
    assemble_unified_v3,
    build_compute_pipeline_record_v3,
    build_pipeline_record_v3,
    build_program_record_v3,
    build_stage_record_v3,
    emit_unified_v3_container,
    merge_compute_reflection,
    validate_reflection_v3,
    validate_unified_v3,
)
from nova_shader.fragments import (
    FragmentInput,
    compile_unified_v3_package,
    load_module_fragment,
    merge_shader_fragments,
    validate_module_fragment,
)
from nova_shader.metal_bundle import metal_bindings, parse_nvsh_v2, serialize_nvsh_v2, validate_device_library
from nova_shader.nvsh import (
    NvshStageEntry,
    NvshUniformRemap,
    parse_nvsh_v1,
    serialize_nvsh_v1,
    validate_payload_for_target,
)
from nova_shader.package_v2 import (
    PackageError,
    merge_program_reflection,
    validate_fixed_state,
    validate_prewarm_v2,
    validate_project_config_no_legacy,
)
from nova_shader.reflection import (
    reflect_to_unified,
    summarize_program_resources,
    validate_compute_graphics_shared_layout,
    validate_vertex_layout_against_inputs,
)
from nova_shader.request import ShaderError, canonical_v2, digest, hash_v2, parse_strict_json
from nova_shader.samples import (
    EXPECTED_DUAL_SAMPLER_MAPPING_SHA256,
    EXPECTED_EMPTY_MAPPING_SHA256,
    _make_valid_dxil,
    _make_valid_essl300_fs,
    _make_valid_essl300_vs,
    _make_valid_spirv13,
    build_positive_sample_package,
)
from nova_shader.toolchain import Toolchain, discover_toolchain

_SDK_PROBE = Toolchain.probe()
_P08_TMP_ROOT = Path(os.environ.get("NOVA_P08_TEMP") or (Path(tempfile.gettempdir()) / "nova-swarm-p08"))


def _make_valid_dxil_stage(tag: str, stage: str) -> bytes:
    """Structural DXBC/DXIL vector for vertex/fragment/compute stages."""
    tag_bytes = tag.encode("utf-8")
    bitcode = b"BC\xc0\xde" + tag_bytes
    profile_hi = {"vertex": 1, "fragment": 0, "compute": 5}[stage]
    profile = (profile_hi << 16) | 0x60
    part_payload = struct.pack(
        "<II4sIII", profile, 6 + (len(bitcode) + 3) // 4,
        b"DXIL", 0x100, 16, len(bitcode),
    ) + bitcode + bytes(-len(bitcode) % 4)
    part_offset = 36
    total_size = part_offset + 8 + len(part_payload)
    digest16 = sha256(b"DXIL:" + tag_bytes).digest()[:16]
    buf = bytearray()
    buf.extend(struct.pack("<I", 0x43425844))
    buf.extend(digest16)
    buf.extend(struct.pack("<III", 1, total_size, 1))
    buf.extend(struct.pack("<I", part_offset))
    buf.extend(b"DXIL")
    buf.extend(struct.pack("<I", len(part_payload)))
    buf.extend(part_payload)
    return bytes(buf)


def _make_valid_mtlb(entry: str, stage: str, min_ios: int = 0x000F0000, msl_version: int = 0x00020400) -> bytes:
    """Minimal structural iPhoneOS arm64 MTLB test fixture matching metal_bundle.validate_device_library."""
    vers_payload = struct.pack("<HHHH", 2, 4, msl_version >> 16, (msl_version >> 8) & 0xFF)
    name = entry.encode("utf-8") + b"\x00"
    kind = {"vertex": 0, "fragment": 1, "compute": 2}[stage]
    func_body = (struct.pack("<4sH", b"NAME", len(name)) + name + struct.pack("<4sHB", b"TYPE", 1, kind)
                 + b"VERS" + struct.pack("<H", len(vers_payload)) + vers_payload + b"ENDT")
    func_entry = struct.pack("<I", 4 + len(func_body)) + func_body
    fn_list_start = 88
    fn_list_len = len(func_entry)
    modules_off = fn_list_start + 4 + fn_list_len
    module_bytes = b"\x00" * 16
    total_size = modules_off + len(module_bytes)
    hdr = bytearray(88)
    hdr[0:6] = b"MTLB\x01\x00"
    hdr[10:12] = b"\x00\x82"
    struct.pack_into(
        "<HBBQQQ", hdr, 12,
        min_ios >> 16, (min_ios >> 8) & 0xFF, min_ios & 0xFF,
        total_size, fn_list_start, fn_list_len,
    )
    struct.pack_into("<QQ", hdr, 72, modules_off, len(module_bytes))
    return bytes(hdr) + struct.pack("<I", 1) + func_entry + module_bytes


def _sample_v3_request(shader_id: str, rel_src: str, entry: str, *, defines=(), is_essl: bool = False) -> dict:
    tools = [
        ["nova-shader", "3", "aa" * 32],
        ["slangc", "2026.24", "11" * 32],
        ["spirv-cross", "1.4.363", "22" * 32],
        ["spirv-val", "2026.4", "33" * 32],
    ]
    if is_essl:
        tools.append(["glslangValidator", "16.6", "44" * 32])
    tools.sort(key=lambda r: r[0].encode("utf-8"))
    return {
        "shaderId": shader_id,
        "source": [rel_src, digest(f"src:{rel_src}".encode("utf-8"))],
        "sourceEntry": entry,
        "dependencies": [],
        "defines": sorted(([k, v] for k, v in defines), key=lambda d: d[0].encode("utf-8")),
        "tools": tools,
        "options": [["slangc", ["-target", "spirv", "-profile", "spirv_1_3"]]],
    }


def _particle_state_members() -> list:
    """Compact SoA particle state header + slot members (particle-compute.md §3)."""
    return [
        ["activeCount", "u32", 1, 1, 0, 4, 1, 0, 0, False],
        ["capacity", "u32", 1, 1, 4, 4, 1, 0, 0, False],
        ["positionXY", "f32", 2, 1, 64, 8, 1, 0, 0, False],
        ["velocityXY", "f32", 2, 1, 72, 8, 1, 0, 0, False],
    ]


def _viewport_ubo_resource() -> list:
    return [1, 0, "buffer", 32, [
        ["viewport", "f32", 4, 1, 0, 16, 1, 0, 0, False],
        ["viewportY", "f32", 4, 1, 16, 16, 1, 0, 0, False],
    ]]


def _analytic_ubo_resource() -> list:
    return [1, 1, "buffer", 128, [
        ["stepSeedEmitterLo", "u32", 4, 1, 0, 16, 1, 0, 0, False],
        ["emitterHiCurveRows", "u32", 4, 1, 16, 16, 1, 0, 0, False],
        ["stepAccelOrbit", "f32", 4, 1, 32, 16, 1, 0, 0, False],
        ["simToViewportRow0", "f32", 4, 1, 48, 16, 1, 0, 0, False],
        ["simToViewportRow1", "f32", 4, 1, 64, 16, 1, 0, 0, False],
        ["curveCountsHeight", "u32", 4, 1, 80, 16, 1, 0, 0, False],
        ["sizeCurveMeta", "u32", 4, 1, 96, 16, 1, 0, 0, False],
        ["outputTint", "f32", 4, 1, 112, 16, 1, 0, 0, False],
    ]]


def _build_synthetic_v3_package(
    *,
    target: str,
    backend_type: str,
    build_id: str = "p08-unified-v3",
    include_compute: bool = True,
    include_indirect: bool = False,
    output_dir: Path | None = None,
    compute_hooks=(),
) -> dict:
    """Build a complete unified v3 container covering base, extended, analytic, TD-019 project, and optional compute."""
    is_essl = (target, backend_type) in (("web", "WebGL2"), ("android", "GLES3"))
    is_dxil = (target, backend_type) == ("windows", "D3D12")
    is_metal = (target, backend_type) == ("ios", "Metal")
    bundle_path = f"shaders/{target}/{backend_type}/shaders.nvsh"
    min_ios, msl_ver = 0x000F0000, 0x00020400

    def _payload(tag: str, stage: str, inputs=(), sampler_names=(), orient="Direct", has_ubo=True) -> bytes | None:
        if is_metal:
            return None  # _add_stage builds the library with the actual entry point.
        if is_dxil:
            return _make_valid_dxil_stage(tag, stage)
        if is_essl:
            if stage == "vertex":
                return _make_valid_essl300_vs(orientation=orient, inputs=inputs, has_ubo=has_ubo)
            return _make_valid_essl300_fs(sampler_names=list(sampler_names), comment=tag)
        return _make_valid_spirv13(tag)

    def _with_metal(refl: dict, stage: str) -> dict:
        if is_metal:
            refl = deepcopy(refl)
            refl["metalBindings"] = metal_bindings(refl["layout"]["resources"], stage)
        return refl

    stages: dict[str, dict] = {}
    payloads: dict[str, bytes] = {}
    programs: dict[str, dict] = {}
    pipelines: dict[str, dict] = {}
    uses: list[list] = []
    compute_pipelines: dict[str, dict] = {}
    compute_uses: list[list] = []

    def _add_stage(sid, rel_src, entry, stage, orient, refl, pay, defines=()):
        if is_essl:
            ep = "main"
        elif is_metal:
            ep = f"nova_{sid.replace('.', '_')}_{orient}"
            pay = _make_valid_mtlb(ep, stage, min_ios, msl_ver)
        else:
            ep = entry
        rec = build_stage_record_v3(
            target=target,
            backend_type=backend_type,
            stage=stage,
            entry_point=ep,
            output_orientation=orient,
            bundle_path=bundle_path,
            payload=pay,
            request=_sample_v3_request(sid, rel_src, entry, defines=defines, is_essl=is_essl),
            reflection=_with_metal(refl, stage),
        )
        stages[rec["variantKey"]] = rec
        payloads[rec["variantKey"]] = pay
        return rec

    # 1. Base Quad 48B (Screen + Alpha + Stencil, Direct & OffscreenFbo)
    quad_inputs = [[0, "f32", 4], [1, "f32", 2], [2, "f32", 4], [3, "u32", 1], [4, "f32", 4]]
    quad_vlayout = {
        "buffers": [[0, 48, True]],
        "attributes": [
            [0, 0, "Float32x4", 0], [1, 0, "Float32x2", 16], [2, 0, "Unorm8x4", 24],
            [3, 0, "Uint32", 28], [4, 0, "Float32x4", 32],
        ],
    }
    quad_vs_refl = {
        "layout": {"inputs": quad_inputs, "resources": [_viewport_ubo_resource()]},
        "blocks": [[1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False]],
        "pairs": [],
        "metalBindings": [],
    }
    quad_fs_refl = {
        "layout": {"inputs": [], "resources": [[0, 0, "texture", 0, []], [0, 1, "sampler", 0, []]]},
        "blocks": [],
        "pairs": [[0, 0, 0, 1, "novaTex_0_0_0_1" if is_essl else "", False]],
        "metalBindings": [],
    }
    quad_fs = _add_stage(
        "Runtime2D.quad.fragment", "quad2d_inst.slang", "fragmentMain", "fragment", "Direct",
        quad_fs_refl, _payload("quad_fs", "fragment", sampler_names=["novaTex_0_0_0_1"]),
        defines=[["NOVA_TEXTURE_SLOTS", "1"]],
    )
    for orient in ("Direct", "OffscreenFbo"):
        quad_vs = _add_stage(
            "Runtime2D.quad.vertex", "quad2d_inst.slang", "vertexMain", "vertex", orient,
            quad_vs_refl, _payload(f"quad_vs_{orient}", "vertex", inputs=quad_inputs, orient=orient),
        )
        prog = build_program_record_v3(quad_vs, quad_fs, target=target, backend_type=backend_type)
        programs[prog["programKey"]] = prog
        for mat_id, pass_id, ds, blend in (
            ("Runtime2D.QuadAlpha", "main", ["Undefined", False, "Always", False],
             ["RGBA8Unorm", 15, True, ["SrcAlpha", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]),
            ("Runtime2D.QuadScreen", "main", ["Undefined", False, "Always", False],
             ["RGBA8Unorm", 15, True, ["One", "OneMinusSrcColor", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]),
            ("Runtime2D.QuadStencilMask", "stencil", ["D24UnormS8Uint", False, "Always", True],
             ["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]),
        ):
            state = {
                "vertexLayout": quad_vlayout,
                "primitive": ["TriangleList", "None", "CounterClockwise"],
                "depthStencil": ds,
                "colorTargets": [blend],
                "sampleCount": 1,
            }
            pipe = build_pipeline_record_v3(prog, state)
            pipelines[pipe["pipelineKey"]] = pipe
            uses.append(["builtin", mat_id, pass_id, "", "bootstrap", 1, pipe["pipelineKey"]])

    # 2. Extended TD-019 project hero.fx (pma.inline 48B+4B & pma.page 48B+4B+group3 param page)
    hero_inputs = [*quad_inputs, [5, "u32", 1]]
    hero_vlayout = {
        "buffers": [[0, 48, True], [1, 4, True]],
        "attributes": [*quad_vlayout["attributes"], [5, 1, "Uint32", 0]],
    }
    hero_vs_refl = {
        "layout": {"inputs": hero_inputs, "resources": [_viewport_ubo_resource()]},
        "blocks": [[1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False]],
        "pairs": [],
        "metalBindings": [],
    }
    hero_vs = _add_stage(
        "hero.page.v", "shaders/hero.slang", "vertexMain", "vertex", "Direct",
        hero_vs_refl, _payload("hero_vs", "vertex", inputs=hero_inputs),
    )
    flash_ubo = [2, 0, "buffer", 16, [["flashTint", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]
    hero_fs_res = [
        [0, 0, "texture", 0, []], [0, 1, "texture", 0, []],
        [0, 2, "sampler", 0, []], [0, 3, "sampler", 0, []],
        flash_ubo,
        [2, 1, "texture", 0, []], [2, 2, "sampler", 0, []],
        [3, 0, "texture", 0, []], [3, 1, "sampler", 0, []],
    ]
    hero_fs_pairs = [
        [0, 0, 0, 2, "novaTex_0_0_0_2" if is_essl else "", False],
        [0, 1, 0, 3, "novaTex_0_1_0_3" if is_essl else "", False],
        [2, 1, 2, 2, "novaTex_2_1_2_2" if is_essl else "", False],
        [3, 0, 3, 1, "novaTex_3_0_3_1" if is_essl else "", False],
    ]
    hero_fs_refl = {
        "layout": {"inputs": [], "resources": hero_fs_res},
        "blocks": [[2, 0, "NovaBlock_2_0" if is_essl else "materialParams", False]],
        "pairs": hero_fs_pairs,
        "metalBindings": [],
    }
    hero_fs = _add_stage(
        "hero.page.f", "shaders/hero.slang", "fragmentMain", "fragment", "Direct",
        hero_fs_refl, _payload("hero_fs", "fragment", sampler_names=[p[4] for p in hero_fs_pairs]),
        defines=[["NOVA_TEXTURE_SLOTS", "2"]],
    )
    hero_prog = build_program_record_v3(hero_vs, hero_fs, target=target, backend_type=backend_type)
    programs[hero_prog["programKey"]] = hero_prog
    hero_pipe = build_pipeline_record_v3(hero_prog, {
        "vertexLayout": hero_vlayout,
        "primitive": ["TriangleList", "None", "CounterClockwise"],
        "depthStencil": ["Undefined", False, "Always", False],
        "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
        "sampleCount": 1,
    })
    pipelines[hero_pipe["pipelineKey"]] = hero_pipe
    uses.append(["project", "hero.fx", "pma.page", "battle", "scene", 2, hero_pipe["pipelineKey"]])

    # 3. Analytic Particle dual-stream 20B geom + 64B birth + 128B UBO + VS R32Float curve texture
    an_inputs = [
        [0, "f32", 2], [1, "f32", 4], [2, "f32", 2],
        [3, "f32", 4], [4, "f32", 4], [5, "f32", 4],
        [6, "u32", 1], [7, "u32", 1], [8, "u32", 1], [9, "u32", 1],
    ]
    an_vlayout = {
        "buffers": [[0, 20, False], [1, 64, True]],
        "attributes": [
            [0, 0, "Float32x2", 0], [1, 0, "Unorm8x4", 8], [2, 0, "Float32x2", 12],
            [3, 1, "Float32x4", 0], [4, 1, "Float32x4", 16], [5, 1, "Float32x4", 32],
            [6, 1, "Uint32", 48], [7, 1, "Uint32", 52], [8, 1, "Uint32", 56], [9, 1, "Uint32", 60],
        ],
    }
    an_vs_refl = {
        "layout": {
            "inputs": an_inputs,
            "resources": [
                _viewport_ubo_resource(),
                _analytic_ubo_resource(),
                [1, 2, "texture", 0, []],
                [1, 3, "sampler", 0, []],
            ],
        },
        "blocks": [
            [1, 0, "NovaBlock_1_0" if is_essl else "frameParams", False],
            [1, 1, "NovaBlock_1_1" if is_essl else "analyticParams", False],
        ],
        "pairs": [[1, 2, 1, 3, "novaTex_1_2_1_3" if is_essl else "", False]],
        "metalBindings": [],
    }
    an_vs = _add_stage(
        "vfx.analytic.v", "engine/vfx/analytic/analytic.slang", "vertexMain", "vertex", "Direct",
        an_vs_refl, _payload("an_vs", "vertex", inputs=an_inputs),
    )
    an_prog = build_program_record_v3(an_vs, quad_fs, target=target, backend_type=backend_type)
    programs[an_prog["programKey"]] = an_prog
    an_pipe = build_pipeline_record_v3(an_prog, {
        "vertexLayout": an_vlayout,
        "primitive": ["TriangleList", "None", "CounterClockwise"],
        "depthStencil": ["Undefined", False, "Always", False],
        "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
        "sampleCount": 1,
    })
    pipelines[an_pipe["pipelineKey"]] = an_pipe
    uses.append(["project", "vfx.analytic.quad", "main", "battle", "scene", 1, an_pipe["pipelineKey"]])

    # 4. Optional Compute Particle + paired VS storage_buffer_ro consumer (only on compute-capable targets)
    paired_gfx_key = ""
    if include_compute and not is_essl:
        state_members = _particle_state_members()
        comp_vs_inputs = [[0, "f32", 2], [1, "f32", 4], [2, "f32", 2]]
        comp_vs_vlayout = {
            "buffers": [[0, 20, False]],
            "attributes": [[0, 0, "Float32x2", 0], [1, 0, "Unorm8x4", 8], [2, 0, "Float32x2", 12]],
        }
        comp_vs_refl = {
            "layout": {
                "inputs": comp_vs_inputs,
                "resources": [
                    [0, 2, "storage_buffer_ro", 7744, state_members],
                    _viewport_ubo_resource(),
                ],
            },
            "blocks": [[1, 0, "frameParams", False]],
            "pairs": [],
            "metalBindings": [],
        }
        comp_vs = _add_stage(
            "vfx.compute.draw.v", "engine/vfx/compute/particle_draw.slang", "vertexMain", "vertex", "Direct",
            comp_vs_refl, _payload("comp_vs", "vertex", inputs=comp_vs_inputs),
        )
        comp_prog = build_program_record_v3(comp_vs, quad_fs, target=target, backend_type=backend_type)
        programs[comp_prog["programKey"]] = comp_prog
        comp_gfx_pipe = build_pipeline_record_v3(comp_prog, {
            "vertexLayout": comp_vs_vlayout,
            "primitive": ["TriangleList", "None", "CounterClockwise"],
            "depthStencil": ["Undefined", False, "Always", False],
            "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
            "sampleCount": 1,
        })
        pipelines[comp_gfx_pipe["pipelineKey"]] = comp_gfx_pipe
        paired_gfx_key = comp_gfx_pipe["pipelineKey"]
        uses.append(["project", "vfx.compute.draw", "main", "battle", "scene", 1, paired_gfx_key])

        cs_refl = {
            "layout": {
                "inputs": [],
                "resources": [
                    [0, 2, "storage_buffer_rw", 7744, state_members],
                    _analytic_ubo_resource(),
                ],
            },
            "blocks": [[1, 1, "analyticParams", False]],
            "pairs": [],
            "metalBindings": [],
        }
        cs_stage = _add_stage(
            "vfx.compute.step.cs", "engine/vfx/compute/particle_step.slang", "computeMain", "compute", "Direct",
            cs_refl, _payload("vfx_step_cs", "compute"),
        )
        caps = ["Compute", "StorageBuffer"]
        draw_mode = "DirectInstanced"
        if include_indirect:
            caps.append("IndirectIndexed")
            draw_mode = "IndirectIndexed"
        cpipe = build_compute_pipeline_record_v3(
            cs_stage,
            target=target,
            backend_type=backend_type,
            workgroup_size=[64, 1, 1],
            shared_memory_bytes=256,
            required_capabilities=caps,
        )
        compute_pipelines[cpipe["computePipelineKey"]] = cpipe
        compute_uses.append([
            "project", "vfx.compute.sim", "step", "battle", "scene",
            draw_mode, paired_gfx_key, cpipe["computePipelineKey"],
        ])

    return emit_unified_v3_container(
        output_dir=output_dir,
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages_by_key=stages,
        payloads_by_key=payloads,
        programs_by_key=programs,
        pipelines_by_key=pipelines,
        uses=uses,
        compute_pipelines_by_key=compute_pipelines,
        compute_uses=compute_uses,
        compute_hooks=compute_hooks,
        metal_versions=(min_ios, msl_ver) if is_metal else None,
    )


class P08ContractsAndReflectionTests(unittest.TestCase):
    def test_p00_frozen_layouts_and_all_mismatch_vectors(self):
        doc = json.loads(P00_SHADER_FIXTURE.read_text(encoding="utf-8"))
        valid = doc["validLayouts"]

        # 1. Verify all 4 frozen vertex/instance/dual-stream layouts pass reflection validation
        for name in ("quad2d_instance_48b", "mesh2d_vertex_20b", "hero_fx_pma_inline_48b_plus_4b", "analytic_particle_20b_plus_64b"):
            spec = valid[name]
            vlayout = {
                "buffers": [[b["slot"], b["strideBytes"], b["perInstance"]] for b in spec["buffers"]],
                "attributes": [[a["location"], a["slot"], a["format"], a["offset"]] for a in spec["attributes"]],
            }
            vs_inputs = [[a["location"], a["scalar"], a["components"]] for a in spec["attributes"]]
            summary = validate_vertex_layout_against_inputs(vlayout, vs_inputs)
            self.assertEqual(summary["bufferCount"], len(spec["buffers"]))
            self.assertEqual(summary["attributeCount"], len(spec["attributes"]))

        # 2. Verify exact SHADER_PACKAGE.md §6 SHA-256 vectors from P00 fixture
        dual = doc["canonicalShaderMappingVectors"]["dualSamplerSingleTexture"]
        vs_empty = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        fs_dual = {
            "layout": {"inputs": [], "resources": dual["fsResources"]},
            "blocks": [],
            "pairs": dual["fsPairs"],
            "metalBindings": [],
        }
        _, _, mapping, sha = merge_program_reflection(vs_empty, fs_dual, target="web", backend_type="WebGL2")
        self.assertEqual(mapping, dual["canonicalMapping"])
        self.assertEqual(sha, dual["expectedMappingSha256"])
        self.assertEqual(sha, EXPECTED_DUAL_SAMPLER_MAPPING_SHA256)

        _, _, empty_map, empty_sha = merge_program_reflection(vs_empty, vs_empty, target="web", backend_type="WebGL2")
        self.assertEqual(empty_map, doc["canonicalShaderMappingVectors"]["emptyMapping"]["canonicalMapping"])
        self.assertEqual(empty_sha, EXPECTED_EMPTY_MAPPING_SHA256)

        # 3. Verify P00 mismatchedLayoutRejectionVectors
        an = valid["analytic_particle_20b_plus_64b"]
        an_vlayout = {
            "buffers": [[b["slot"], b["strideBytes"], b["perInstance"]] for b in an["buffers"]],
            "attributes": [[a["location"], a["slot"], a["format"], a["offset"]] for a in an["attributes"]],
        }
        an_inputs = [[a["location"], a["scalar"], a["components"]] for a in an["attributes"]]

        # 3a. quad_inline_attr5_on_analytic_particle
        bad_attr5 = deepcopy(an_vlayout)
        bad_attr5["attributes"][5] = [5, 1, "Uint32", 0]
        with self.assertRaises(ShaderError) as exc:
            validate_vertex_layout_against_inputs(bad_attr5, an_inputs)
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # 3b. analytic_loc6_float_instead_of_uint32
        bad_loc6 = deepcopy(an_vlayout)
        bad_loc6["attributes"][6] = [6, 1, "Float32", 48]
        with self.assertRaises(ShaderError) as exc:
            validate_vertex_layout_against_inputs(bad_loc6, an_inputs)
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # 3c. analytic_stride_short_by_1_byte
        bad_stride = deepcopy(an_vlayout)
        bad_stride["buffers"][1][1] = 63
        with self.assertRaises(ShaderError) as exc:
            validate_vertex_layout_against_inputs(bad_stride, an_inputs)
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # 3d. fixed_ubo_reflected_12b_instead_of_16b
        vs_ubo16 = {
            "layout": {"inputs": [], "resources": [[2, 0, "buffer", 16, [["flashTint", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]]},
            "blocks": [[2, 0, "NovaBlock_2_0", False]], "pairs": [], "metalBindings": [],
        }
        fs_ubo12 = {
            "layout": {"inputs": [], "resources": [[2, 0, "buffer", 12, [["flashTint", "f32", 3, 1, 0, 12, 1, 0, 0, False]]]]},
            "blocks": [[2, 0, "NovaBlock_2_0", False]], "pairs": [], "metalBindings": [],
        }
        with self.assertRaises(ShaderError) as exc:
            merge_program_reflection(vs_ubo16, fs_ubo12, target="web", backend_type="WebGL2")
        self.assertEqual(exc.exception.code, "shader_program")

        # 3e. compute_storage_layout_write_read_stride_mismatch
        c_bind = {
            "access": "storage_read_write", "elementStride": 64, "minByteSize": 7744,
            "members": _particle_state_members(),
        }
        g_bind_bad = {
            "access": "storage_read", "elementStride": 48, "minByteSize": 7744,
            "members": _particle_state_members(),
        }
        with self.assertRaises(ShaderError) as exc:
            validate_compute_graphics_shared_layout(c_bind, g_bind_bad)
        self.assertEqual(exc.exception.code, "shader_program")

        # Same byteSize/stride but differing member offset/type MUST also reject (material.md §3)
        bad_members = deepcopy(_particle_state_members())
        bad_members[2][1] = "u32"
        g_bind_bad_member = {
            "access": "storage_read", "elementStride": 64, "minByteSize": 7744,
            "members": bad_members,
        }
        with self.assertRaises(ShaderError) as exc:
            validate_compute_graphics_shared_layout(c_bind, g_bind_bad_member)
        self.assertEqual(exc.exception.code, "shader_program")

        # Exact match succeeds
        g_bind_ok = {
            "access": "storage_read", "elementStride": 64, "minByteSize": 7744,
            "visibleRange": [0, 7744], "members": _particle_state_members(),
        }
        validate_compute_graphics_shared_layout({**c_bind, "visibleRange": [0, 7744]}, g_bind_ok)

    def test_overlap_alignment_stencil_and_compute_reflection_rejections(self):
        # Overlapping vertex attributes in same slot rejected
        overlap_layout = {
            "buffers": [[0, 16, False]],
            "attributes": [[0, 0, "Float32x2", 0], [1, 0, "Float32x2", 4]],
        }
        with self.assertRaises(ShaderError) as exc:
            validate_vertex_layout_against_inputs(overlap_layout, [[0, "f32", 2], [1, "f32", 2]])
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # Misaligned Float32 attribute offset rejected in fixed state
        bad_align_state = {
            "vertexLayout": {"buffers": [[0, 16, False]], "attributes": [[0, 0, "Float32", 2]]},
            "primitive": ["TriangleList", "None", "CounterClockwise"],
            "depthStencil": ["Undefined", False, "Always", False],
            "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
            "sampleCount": 1,
        }
        with self.assertRaises(ShaderError) as exc:
            validate_fixed_state(bad_align_state, vs_inputs=[[0, "f32", 1]])
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # Stencil enabled with D32Float (no stencil channel) rejected; D24UnormS8Uint accepted
        stencil_bad = deepcopy(bad_align_state)
        stencil_bad["vertexLayout"] = {"buffers": [[0, 4, False]], "attributes": [[0, 0, "Float32", 0]]}
        stencil_bad["depthStencil"] = ["D32Float", False, "Always", True]
        with self.assertRaises(ShaderError) as exc:
            validate_fixed_state(stencil_bad, vs_inputs=[[0, "f32", 1]])
        self.assertEqual(exc.exception.code, "shader_pipeline")
        stencil_bad["depthStencil"] = ["D24UnormS8Uint", False, "Always", True]
        validate_fixed_state(stencil_bad, vs_inputs=[[0, "f32", 1]])

        # Compute reflect_to_unified works on Vulkan/D3D12 and rejects WebGL2/GLES3 or zero workgroup
        legacy_cs = {
            "stage": "compute",
            "request": {"source": "step.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "workgroupSize": [64, 1, 1],
            "sharedMemoryBytes": 256,
            "groups": [
                {"group": 0, "entries": [{
                    "binding": 0, "name": "statePage", "type": "StorageBuffer", "count": 1,
                    "visibility": 4, "blockSize": 7744, "elementStride": 64, "alignment": 16,
                    "members": [{"name": "activeCount", "type": "uint", "offset": 0, "size": 4,
                                 "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}],
                }]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        vk_cs = reflect_to_unified(legacy_cs, target="android", backend_type="Vulkan")
        self.assertEqual(vk_cs["workgroupSize"], [64, 1, 1])
        self.assertEqual(vk_cs["requiredCapabilities"], ["Compute", "StorageBuffer"])
        self.assertEqual(vk_cs["layout"]["resources"][0][2], "storage_buffer_rw")

        with self.assertRaises(ShaderError) as exc:
            reflect_to_unified(legacy_cs, target="web", backend_type="WebGL2")
        self.assertEqual(exc.exception.code, "shader_target")

        bad_wg = deepcopy(legacy_cs)
        bad_wg["workgroupSize"] = [0, 1, 1]
        with self.assertRaises(ShaderError) as exc:
            reflect_to_unified(bad_wg, target="android", backend_type="Vulkan")
        self.assertEqual(exc.exception.code, "shader_stage")

        # Program resource summary accounts for VS curve texture + FS source/mask/param page units
        vs_r = {"layout": {"inputs": [[0, "f32", 2], [6, "u32", 1]], "resources": []},
                "blocks": [[1, 0, "vp", False], [1, 1, "an", False]],
                "pairs": [[1, 2, 1, 3, "", False]]}
        fs_r = {"layout": {"inputs": [], "resources": []},
                "blocks": [[2, 0, "mat", False]],
                "pairs": [[0, 0, 0, 2, "", False], [2, 1, 2, 2, "", False], [3, 0, 3, 1, "", False]]}
        summary = summarize_program_resources(vs_r, fs_r, static_curve_reads=24)
        self.assertEqual(summary["vsTextureUnits"], 1)
        self.assertEqual(summary["fsTextureUnits"], 3)
        self.assertEqual(summary["totalTextureUnits"], 4)
        self.assertEqual(summary["integerVertexInputCount"], 1)
        self.assertEqual(summary["staticCurveReadsUpperBound"], 24)

    def test_metal_compute_and_storage_reflection_bindings_roundtrip(self):
        legacy_metal_cs = {
            "stage": "compute",
            "request": {"source": "step_metal.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "workgroupSize": [64, 1, 1],
            "sharedMemoryBytes": 0,
            "groups": [
                {"group": 0, "entries": [
                    {
                        "binding": 0, "name": "simParams", "type": "UniformBuffer", "count": 1,
                        "visibility": 4, "blockSize": 16,
                        "members": [{"name": "dt", "type": "float", "offset": 0, "size": 4,
                                     "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}],
                    },
                    {
                        "binding": 1, "name": "statePage", "type": "StorageBuffer", "count": 1,
                        "visibility": 4, "blockSize": 64, "elementStride": 64, "alignment": 16,
                        "members": [{"name": "activeCount", "type": "uint", "offset": 0, "size": 4,
                                     "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}],
                    },
                    {
                        "binding": 2, "name": "fieldTex", "type": "StorageTexture", "count": 1,
                        "visibility": 4, "resourceType": "texture2d",
                    },
                    {
                        "binding": 3, "name": "linSamp", "type": "Sampler", "count": 1,
                        "visibility": 4, "resourceType": "sampler",
                    },
                ]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        metal_cs = reflect_to_unified(legacy_metal_cs, target="ios", backend_type="Metal")
        expected_cs_mb = [
            [0, 0, 0, "buffer", 0],
            [0, 1, 0, "buffer", 1],
            [0, 2, 0, "texture", 0],
            [0, 3, 0, "sampler", 0],
        ]
        self.assertEqual(metal_cs["metalBindings"], expected_cs_mb)
        v3_cs_refl = {
            "layout": metal_cs["layout"],
            "blocks": metal_cs["blocks"],
            "pairs": metal_cs["pairs"],
            "metalBindings": metal_cs["metalBindings"],
        }
        validate_reflection_v3(v3_cs_refl, stage="compute", target="ios", backend_type="Metal")
        pay = _make_valid_mtlb("nova_metal_cs", "compute")
        cs_st = build_stage_record_v3(
            target="ios", backend_type="Metal", stage="compute",
            entry_point="nova_metal_cs", output_orientation="Direct",
            bundle_path="shaders/ios_Metal.nvsh", payload=pay,
            request=_sample_v3_request("p08.metal.cs", "step_metal.slang", "nova_metal_cs"),
            reflection=v3_cs_refl,
        )
        nvsh_raw = serialize_nvsh_v2(
            [cs_st], {cs_st["variantKey"]: pay},
            min_ios=0x000F0000, msl_version=0x00020400,
        )
        parsed = parse_nvsh_v2(nvsh_raw, min_ios=0x000F0000, msl_version=0x00020400)
        self.assertEqual(parsed[cs_st["variantKey"]]["stage"], "compute")
        self.assertEqual(parsed[cs_st["variantKey"]]["metalBindings"], expected_cs_mb)

        # Metal vertex stage with ReadOnlyStorageBuffer starts Metal buffer indices at 2
        legacy_metal_vs = {
            "stage": "vertex",
            "request": {"source": "draw_metal.slang"},
            "pushConstants": [],
            "vertexLayout": {
                "attributes": [{"location": 0, "bufferSlot": 0, "type": "vec2", "format": "Float32x2", "offset": 0, "byteSize": 8}],
                "buffers": [{"slot": 0, "stride": 8, "perInstance": False}],
            },
            "groups": [
                {"group": 0, "entries": [
                    {
                        "binding": 0, "name": "viewProj", "type": "UniformBuffer", "count": 1,
                        "visibility": 1, "blockSize": 64,
                        "members": [{"name": "mvp", "type": "mat4", "offset": 0, "size": 64,
                                     "array": [], "arrayStride": 0, "matrixStride": 16, "rowMajor": False}],
                    },
                    {
                        "binding": 1, "name": "particlesRo", "type": "ReadOnlyStorageBuffer", "count": 1,
                        "visibility": 1, "blockSize": 64, "elementStride": 64, "alignment": 16,
                        "members": [{"name": "pos", "type": "vec4", "offset": 0, "size": 16,
                                     "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}],
                    },
                ]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        metal_vs = reflect_to_unified(legacy_metal_vs, target="ios", backend_type="Metal")
        self.assertEqual(metal_vs["metalBindings"], [[0, 0, 0, "buffer", 2], [0, 1, 0, "buffer", 3]])
        validate_reflection_v3(
            {k: metal_vs[k] for k in ("layout", "blocks", "pairs", "metalBindings")},
            stage="vertex", target="ios", backend_type="Metal",
        )

    def test_vertex_layout_p02_parity_stride_alignment_and_unused_slot(self):
        def _state_with_vlayout(vlayout):
            return {
                "vertexLayout": vlayout,
                "primitive": ["TriangleList", "None", "CounterClockwise"],
                "depthStencil": ["Undefined", False, "Always", False],
                "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
                "sampleCount": 1,
            }

        bad_cases = [
            # Non-4B stride
            ({"buffers": [[0, 6, False]], "attributes": [[0, 0, "Uint32", 0]]}, [[0, "u32", 1]]),
            # Stride > 4096
            ({"buffers": [[0, 4100, False]], "attributes": [[0, 0, "Uint32", 0]]}, [[0, "u32", 1]]),
            # Misaligned Uint32 (requires 4B)
            ({"buffers": [[0, 8, False]], "attributes": [[0, 0, "Uint32", 2]]}, [[0, "u32", 1]]),
            # Misaligned Unorm8x4 (requires 4B per P02 shader_package.cpp)
            ({"buffers": [[0, 8, False]], "attributes": [[0, 0, "Unorm8x4", 2]]}, [[0, "f32", 4]]),
            # Misaligned Uint8x4 (requires 4B per P02 shader_package.cpp)
            ({"buffers": [[0, 8, False]], "attributes": [[0, 0, "Uint8x4", 2]]}, [[0, "u32", 4]]),
            # Misaligned Uint16x2 (requires 2B)
            ({"buffers": [[0, 8, False]], "attributes": [[0, 0, "Uint16x2", 1]]}, [[0, "u32", 2]]),
            # Unused vertex buffer slot (slot 1 declared without attributes)
            ({"buffers": [[0, 8, False], [1, 4, True]], "attributes": [[0, 0, "Float32x2", 0]]}, [[0, "f32", 2]]),
            # Unused single vertex buffer slot when VS has zero inputs
            ({"buffers": [[0, 16, False]], "attributes": []}, []),
        ]
        for vlayout, vs_inputs in bad_cases:
            with self.assertRaises(ShaderError) as exc1:
                validate_vertex_layout_against_inputs(vlayout, vs_inputs)
            self.assertEqual(exc1.exception.code, "shader_pipeline", f"reflection accepted bad layout: {vlayout}")
            with self.assertRaises(PackageError) as exc2:
                validate_fixed_state(_state_with_vlayout(vlayout), vs_inputs=vs_inputs)
            self.assertEqual(exc2.exception.code, "shader_pipeline", f"package_v2 accepted bad layout: {vlayout}")

        # Positive parity checks: Uint16x2 at 2B offset and Unorm8x4 at 4B offset with 4B-aligned stride
        good_u16 = {"buffers": [[0, 8, False]], "attributes": [[0, 0, "Uint16x2", 2]]}
        validate_vertex_layout_against_inputs(good_u16, [[0, "u32", 2]])
        validate_fixed_state(_state_with_vlayout(good_u16), vs_inputs=[[0, "u32", 2]])

        good_u8 = {"buffers": [[0, 8, False]], "attributes": [[0, 0, "Unorm8x4", 4]]}
        validate_vertex_layout_against_inputs(good_u8, [[0, "f32", 4]])
        validate_fixed_state(_state_with_vlayout(good_u8), vs_inputs=[[0, "f32", 4]])


class P08UnifiedContainerTests(unittest.TestCase):
    def test_unified_v3_all_five_targets_and_cross_target_isolation(self):
        web = _build_synthetic_v3_package(target="web", backend_type="WebGL2")
        gles3 = _build_synthetic_v3_package(target="android", backend_type="GLES3")
        vk = _build_synthetic_v3_package(target="android", backend_type="Vulkan", include_compute=True)
        dx = _build_synthetic_v3_package(target="windows", backend_type="D3D12", include_compute=True, include_indirect=True)
        metal = _build_synthetic_v3_package(target="ios", backend_type="Metal", include_compute=True)

        # WebGL2 & GLES3 have empty compute sections and disjoint keys
        self.assertEqual(web["computePipelineCount"], 0)
        self.assertEqual(web["computeUseCount"], 0)
        self.assertEqual(gles3["computePipelineCount"], 0)
        self.assertEqual(gles3["computeUseCount"], 0)
        web_vks = {s["variantKey"] for s in web["manifest"]["stages"]}
        gles3_vks = {s["variantKey"] for s in gles3["manifest"]["stages"]}
        self.assertEqual(web_vks & gles3_vks, set())

        # Vulkan, D3D12, Metal have unified graphics + compute stages inside ONE container & NVSH bundle
        for pkg in (vk, dx, metal):
            self.assertEqual(pkg["schemaVersion"], 3)
            self.assertEqual(pkg["computePipelineCount"], 1)
            self.assertEqual(pkg["computeUseCount"], 1)
            cs_key = pkg["manifest"]["computePipelines"][0]["cs"]
            self.assertIn(cs_key, pkg["manifest"]["requiredVariants"])

        vk_bundle = parse_nvsh_v1(vk["bundleRaw"])
        self.assertIn("compute", {e.stage for e in vk_bundle.entries})
        dx_bundle = parse_nvsh_v1(dx["bundleRaw"])
        self.assertIn("compute", {e.stage for e in dx_bundle.entries})
        metal_parsed = parse_nvsh_v2(metal["bundleRaw"], min_ios=0x000F0000, msl_version=0x00020400)
        self.assertIn("compute", {v["stage"] for v in metal_parsed.values()})

        # Cross-target rejection: web/WebGL2 presented to android/GLES3
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(
                web["manifestRaw"],
                expected_target="android",
                expected_backend="GLES3",
                bundle_bytes_by_path={web["bundlePath"]: web["bundleRaw"]},
            )
        self.assertEqual(exc.exception.code, "shader_target")

        # Cross-generation rejection: v2 manifest fed to v3 reader AND v3 manifest fed to v2 reader
        v2_pkg = build_positive_sample_package(target="web", backend_type="WebGL2")
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(v2_pkg["manifestBytes"])
        self.assertEqual(exc.exception.code, "shader_schema")
        with self.assertRaises(PackageError) as exc:
            validate_prewarm_v2(web["manifestRaw"])
        self.assertEqual(exc.exception.code, "shader_schema")

    def test_unified_v3_compute_and_security_rejections(self):
        vk = _build_synthetic_v3_package(target="android", backend_type="Vulkan", include_compute=True)
        base = deepcopy(vk["manifest"])

        # 1. Writable storage_buffer_rw in vertex stage rejected
        bad_vs_rw = deepcopy(base["stages"][0]["reflection"])
        bad_vs_rw["layout"]["resources"].append([3, 0, "storage_buffer_rw", 64, _particle_state_members()[:1]])
        with self.assertRaises(PackageError) as exc:
            validate_reflection_v3(bad_vs_rw, stage="vertex", target="android", backend_type="Vulkan")
        self.assertEqual(exc.exception.code, "shader_stage")

        # 2. Storage resource on WebGL2 rejected
        bad_essl_ssbo = deepcopy(bad_vs_rw)
        bad_essl_ssbo["layout"]["resources"][-1][2] = "storage_buffer_ro"
        with self.assertRaises(PackageError) as exc:
            validate_reflection_v3(bad_essl_ssbo, stage="vertex", target="web", backend_type="WebGL2")
        self.assertEqual(exc.exception.code, "shader_target")

        # 3. IndirectIndexed drawMode without IndirectIndexed capability rejected
        bad_ind = deepcopy(base)
        bad_ind["computeUses"][0][5] = "IndirectIndexed"
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(canonical_v2(bad_ind))
        self.assertEqual(exc.exception.code, "shader_pipeline")

        # 4. Tampered outputLayoutSha256 rejected
        bad_osha = deepcopy(base)
        bad_osha["computePipelines"][0]["outputLayoutSha256"] = "ff" * 32
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(canonical_v2(bad_osha))
        self.assertEqual(exc.exception.code, "shader_program")

        # 5. Paired compute/graphics storage layout member mismatch rejected
        bad_pair = deepcopy(base)
        cs_key = bad_pair["computePipelines"][0]["cs"]
        paired_gfx_key = bad_pair["computeUses"][0][6]
        gfx_pipe = next(p for p in bad_pair["pipelines"] if p["pipelineKey"] == paired_gfx_key)
        gfx_prog = next(p for p in bad_pair["programs"] if p["programKey"] == gfx_pipe["programKey"])
        vs_stage = next(s for s in bad_pair["stages"] if s["variantKey"] == gfx_prog["vs"])
        # Mutate VS storage_buffer_ro byteSize (7744 -> 7760) and rebuild all valid hashes up to manifest
        mut_vs_refl = deepcopy(vs_stage["reflection"])
        for res in mut_vs_refl["layout"]["resources"]:
            if res[2] == "storage_buffer_ro":
                res[3] = 7760
        new_vs = build_stage_record_v3(
            target="android", backend_type="Vulkan", stage="vertex",
            entry_point=vs_stage["entryPoint"], output_orientation="Direct",
            bundle_path=vs_stage["bundlePath"], payload=b"\x03\x02\x23\x07" + b"\x00" * 16,
            request=vs_stage["request"], reflection=mut_vs_refl,
        )
        fs_stage = next(s for s in bad_pair["stages"] if s["variantKey"] == gfx_prog["fs"])
        new_prog = build_program_record_v3(new_vs, fs_stage, target="android", backend_type="Vulkan")
        new_pipe = build_pipeline_record_v3(new_prog, {
            k: gfx_pipe[k] for k in ("vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount")
        })
        new_stages = [new_vs if s["variantKey"] == vs_stage["variantKey"] else s for s in bad_pair["stages"]]
        new_progs = [new_prog if p["programKey"] == gfx_prog["programKey"] else p for p in bad_pair["programs"]]
        new_pipes = [new_pipe if p["pipelineKey"] == paired_gfx_key else p for p in bad_pair["pipelines"]]
        new_uses = [[*u[:6], new_pipe["pipelineKey"]] if u[6] == paired_gfx_key else u for u in bad_pair["uses"]]
        new_cuses = [[*cu[:6], new_pipe["pipelineKey"], cu[7]] for cu in bad_pair["computeUses"]]
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="android", backend_type="Vulkan", build_id=bad_pair["buildId"],
                stages=new_stages, programs=new_progs, pipelines=new_pipes, uses=new_uses,
                compute_pipelines=bad_pair["computePipelines"], compute_uses=new_cuses,
            )
        self.assertEqual(exc.exception.code, "shader_program")

    def test_extensible_compute_section_hook_for_p18(self):
        def _p18_hook(target, backend_type, bundle_path, _stages, _pipes):
            cs_refl = {
                "layout": {
                    "inputs": [],
                    "resources": [[0, 0, "storage_buffer_rw", 64, _particle_state_members()[:2]]],
                },
                "blocks": [],
                "pairs": [],
                "metalBindings": [],
            }
            pay = _make_valid_spirv13("p18_hook_cs")
            cs_st = build_stage_record_v3(
                target=target, backend_type=backend_type, stage="compute",
                entry_point="sentinelMain", output_orientation="Direct",
                bundle_path=bundle_path, payload=pay,
                request=_sample_v3_request("p18.sentinel.cs", "engine/vfx/compute/sentinel.slang", "sentinelMain"),
                reflection=cs_refl,
            )
            cpipe = build_compute_pipeline_record_v3(
                cs_st, target=target, backend_type=backend_type,
                workgroup_size=[64, 1, 1], shared_memory_bytes=0,
                required_capabilities=["Compute", "StorageBuffer"],
            )
            return ComputeSectionContribution(
                stages=(cs_st,),
                payloads_by_key={cs_st["variantKey"]: pay},
                compute_pipelines=(cpipe,),
                compute_uses=(["project", "p18.sentinel", "dispatch65", "test", "scene",
                               "DirectInstanced", "", cpipe["computePipelineKey"]],),
            )

        vk_with_hook = _build_synthetic_v3_package(
            target="android", backend_type="Vulkan", include_compute=False, compute_hooks=(_p18_hook,),
        )
        self.assertEqual(vk_with_hook["computePipelineCount"], 1)
        self.assertEqual(vk_with_hook["computeUseCount"], 1)

        with self.assertRaises(PackageError) as exc:
            _build_synthetic_v3_package(
                target="web", backend_type="WebGL2", include_compute=False, compute_hooks=(_p18_hook,),
            )
        self.assertEqual(exc.exception.code, "shader_target")


class P08ModuleFragmentTests(unittest.TestCase):
    def setUp(self):
        _P08_TMP_ROOT.mkdir(parents=True, exist_ok=True)
        self.tmp = Path(self.enterContext(TemporaryDirectory(dir=_P08_TMP_ROOT)))

    def test_builtin_and_presentation_manifests_validate_and_cli_check(self):
        res = subprocess.run(
            [sys.executable, "-B", str(RUNTIME2D_SHADERS_DIR / "compile_shaders.py"), "--validate-manifests"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        summary = json.loads(res.stdout)
        self.assertTrue(summary["ok"])
        self.assertEqual(summary["builtinPasses"], 10)
        self.assertEqual(summary["fragments"], ["runtime2d.presentation"])
        self.assertEqual(summary["totalGraphicsPasses"], 16)

        # CLI validate-unified on emitted container written out-of-tree
        pkg_dir = self.tmp / "cli_v3"
        pkg = _build_synthetic_v3_package(target="android", backend_type="Vulkan", output_dir=pkg_dir)
        val_res = subprocess.run(
            [
                sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"),
                "validate-unified",
                "--manifest", str(pkg_dir / pkg["manifestPath"]),
                "--package-root", str(pkg_dir),
                "--expected-target", "android",
                "--expected-backend", "Vulkan",
                "--expected-build-id", pkg["buildId"],
            ],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(val_res.returncode, 0, val_res.stderr)
        vout = json.loads(val_res.stdout)
        self.assertEqual(vout["schemaVersion"], 3)
        self.assertEqual(vout["computePipelines"], 1)
        self.assertEqual(vout["computeUses"], 1)

    def test_fragment_merge_conflict_and_policy_rejections(self):
        builtin_doc = json.loads((RUNTIME2D_SHADERS_DIR / "builtin_shader_passes.json").read_text(encoding="utf-8"))
        builtin_specs = builtin_doc["shaderPasses"]
        pres_frag = load_module_fragment(
            RUNTIME2D_SHADERS_DIR / "presentation_shader_passes.json",
            default_source="builtin", allow_builtin_source=True,
        )

        p17_doc = {
            "fragmentVersion": 1,
            "moduleId": "vfx.analytic",
            "graphicsPasses": [{
                "materialId": "vfx.analytic.quad",
                "passId": "main",
                "purpose": "analytic_particle",
                "staticCurveReads": 24,
                "vertex": ["vfx.analytic.quad.v", "analytic_quad.slang", "vertexMain"],
                "fragment": ["vfx.analytic.quad.f", "analytic_quad.slang", "fragmentMain"],
                "defines": [],
                "slotCounts": [1],
                "orientations": ["Direct", "OffscreenFbo"],
                "usage": [["scene", "battle"]],
                "state": {
                    "vertexLayout": {
                        "buffers": [[0, 20, False], [1, 64, True]],
                        "attributes": [
                            [0, 0, "Float32x2", 0], [1, 0, "Unorm8x4", 8], [2, 0, "Float32x2", 12],
                            [3, 1, "Float32x4", 0], [4, 1, "Float32x4", 16], [5, 1, "Float32x4", 32],
                            [6, 1, "Uint32", 48], [7, 1, "Uint32", 52], [8, 1, "Uint32", 56], [9, 1, "Uint32", 60],
                        ],
                    },
                    "primitive": ["TriangleList", "None", "CounterClockwise"],
                    "depthStencil": ["Undefined", False, "Always", False],
                    "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
                    "sampleCount": 1,
                },
            }],
            "computePasses": [],
        }
        p19_doc = {
            "fragmentVersion": 1,
            "moduleId": "vfx.compute",
            "graphicsPasses": [],
            "computePasses": [{
                "materialId": "vfx.compute.sim",
                "passId": "step",
                "compute": ["vfx.compute.step.cs", "particle_step.slang", "computeMain"],
                "defines": [],
                "workgroupSize": [64, 1, 1],
                "sharedMemoryBytes": 0,
                "requiredCapabilities": ["Compute", "StorageBuffer"],
                "drawMode": "DirectInstanced",
                "pairedGraphics": None,
                "usage": [["scene", "battle"]],
                "targetPolicy": "compute_capable_only",
            }],
        }
        p17_frag = validate_module_fragment(p17_doc, base_dir=self.tmp / "p17")
        p19_frag = validate_module_fragment(p19_doc, base_dir=self.tmp / "p19")

        merged = merge_shader_fragments(
            builtin_specs=builtin_specs,
            builtin_root=RUNTIME2D_SHADERS_DIR,
            fragments=[pres_frag, p17_frag, p19_frag],
        )
        self.assertEqual(len(merged.graphics_items), 17)
        self.assertEqual(len(merged.compute_items), 1)

        # Duplicate moduleId rejected
        with self.assertRaises(PackageError) as exc:
            merge_shader_fragments(
                builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
                fragments=[p17_frag, p17_frag],
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        # Duplicate (materialId, passId) across different modules rejected
        dup_pass = deepcopy(p17_doc)
        dup_pass["moduleId"] = "vfx.analytic.clone"
        dup_frag = validate_module_fragment(dup_pass, base_dir=self.tmp / "p17_clone")
        with self.assertRaises(PackageError) as exc:
            merge_shader_fragments(
                builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
                fragments=[p17_frag, dup_frag],
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        # Conflicting shaderId bound to different file rejected
        conflict_sid = deepcopy(p17_doc)
        conflict_sid["moduleId"] = "vfx.other"
        conflict_sid["graphicsPasses"][0]["materialId"] = "vfx.other.quad"
        conflict_sid["graphicsPasses"][0]["vertex"][1] = "different.slang"
        conflict_frag = validate_module_fragment(conflict_sid, base_dir=self.tmp / "p17_other")
        with self.assertRaises(PackageError) as exc:
            merge_shader_fragments(
                builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
                fragments=[p17_frag, conflict_frag],
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        # Non-builtin fragment hijacking Runtime2D. prefix rejected
        hijack = deepcopy(p17_doc)
        hijack["graphicsPasses"][0]["materialId"] = "Runtime2D.Hijack"
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(hijack, base_dir=self.tmp / "hijack")
        self.assertEqual(exc.exception.code, "shader_schema")

        # Path escape in sourceRoot rejected
        escape = deepcopy(p17_doc)
        escape["sourceRoot"] = "../escape"
        with self.assertRaises(ShaderError) as exc:
            validate_module_fragment(escape, base_dir=self.tmp / "escape")
        self.assertEqual(exc.exception.code, "shader_artifact")

        # ForceGpu (targetPolicy="required") compute fragment rejected on WebGL2/GLES3
        req_cmp = deepcopy(p19_doc)
        req_cmp["computePasses"][0]["targetPolicy"] = "required"
        req_frag = validate_module_fragment(req_cmp, base_dir=self.tmp / "p19_req")
        with self.assertRaises(PackageError) as exc:
            compile_unified_v3_package(
                output_dir=None, target="web", backend_type="WebGL2", build_id="p08-force-gpu",
                builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
                fragments=[req_frag], stage_compiler=lambda *a: None,
            )
        self.assertEqual(exc.exception.code, "shader_target")

        # TD-019: legacy shaderVariants rejected
        with self.assertRaises(PackageError) as exc:
            validate_project_config_no_legacy({"shaderVariants": [{"variantKey": "old"}]})
        self.assertEqual(exc.exception.code, "shader_schema")


class P08Round678HardeningTests(unittest.TestCase):
    """Covers Round 6 (NVSH v1/v2 & container v3), Round 7 (reflection/package_v2/fragments/toolchain),
    and Round 8 (shader CLI & compile_shaders.py) fail-closed hardening."""

    def setUp(self):
        _P08_TMP_ROOT.mkdir(parents=True, exist_ok=True)
        self.tmp = Path(self.enterContext(TemporaryDirectory(dir=_P08_TMP_ROOT)))

    def test_r6_nvsh_v1_v2_and_container_v3_hardening(self):
        # 1. build_stage_record_v3: oversized entryPoint (>127B), non-bytes payload, bad fragment orientation, ESSL entry!=main
        empty_refl = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        base_req = _sample_v3_request("r6.stage", "quad.slang", "fragmentMain")
        with self.assertRaises(PackageError) as exc:
            build_stage_record_v3(
                target="android", backend_type="Vulkan", stage="fragment",
                entry_point="e" * 128, output_orientation="Direct",
                bundle_path="shaders/android/Vulkan/shaders.nvsh",
                payload=_make_valid_spirv13("r6_long_ep"), request=base_req, reflection=empty_refl,
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        with self.assertRaises(PackageError) as exc:
            build_stage_record_v3(
                target="android", backend_type="Vulkan", stage="fragment",
                entry_point="fragmentMain", output_orientation="Direct",
                bundle_path="shaders/android/Vulkan/shaders.nvsh",
                payload="not-bytes", request=base_req, reflection=empty_refl,  # type: ignore[arg-type]
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        with self.assertRaises(PackageError) as exc:
            build_stage_record_v3(
                target="android", backend_type="Vulkan", stage="fragment",
                entry_point="fragmentMain", output_orientation="OffscreenFbo",
                bundle_path="shaders/android/Vulkan/shaders.nvsh",
                payload=_make_valid_spirv13("r6_bad_orient"), request=base_req, reflection=empty_refl,
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        with self.assertRaises(PackageError) as exc:
            build_stage_record_v3(
                target="web", backend_type="WebGL2", stage="fragment",
                entry_point="fragmentMain", output_orientation="Direct",
                bundle_path="shaders/web/WebGL2/shaders.nvsh",
                payload=_make_valid_essl300_fs(sampler_names=[]),
                request=_sample_v3_request("r6.essl", "quad.slang", "fragmentMain", is_essl=True),
                reflection=empty_refl,
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        # 2. assemble_unified_v3 & validate_unified_v3: malformed tables, conflicting duplicates, bool slotCount, non-dict bundles
        vk = _build_synthetic_v3_package(target="android", backend_type="Vulkan", include_compute=True)
        m = deepcopy(vk["manifest"])
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="android", backend_type="Vulkan", build_id="r6-bad-stage",
                stages=["not-a-dict"], programs=[], pipelines=[], uses=[],  # type: ignore[list-item]
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        bad_uses = deepcopy(m["uses"])
        bad_uses[0][5] = True  # bool is not int slotCount
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="android", backend_type="Vulkan", build_id="r6-bool-k",
                stages=m["stages"], programs=m["programs"], pipelines=m["pipelines"],
                uses=bad_uses, compute_pipelines=m["computePipelines"], compute_uses=m["computeUses"],
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        bad_cuses = deepcopy(m["computeUses"])
        bad_cuses[0] = bad_cuses[0][:7]  # must be 8-tuple
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="android", backend_type="Vulkan", build_id="r6-bad-cuse",
                stages=m["stages"], programs=m["programs"], pipelines=m["pipelines"],
                uses=m["uses"], compute_pipelines=m["computePipelines"], compute_uses=bad_cuses,
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(vk["manifestRaw"], bundle_bytes_by_path=["not-a-dict"])  # type: ignore[arg-type]
        self.assertEqual(exc.exception.code, "shader_artifact")

        # 3. emit_unified_v3_container: mismatched map keys & non-directory collision at output_dir/shaders
        bad_stages_map = {"00" * 32: m["stages"][0]}
        with self.assertRaises(PackageError) as exc:
            emit_unified_v3_container(
                output_dir=None, target="android", backend_type="Vulkan", build_id="r6-map-key",
                stages_by_key=bad_stages_map, payloads_by_key={"00" * 32: _make_valid_spirv13("x")},
                programs_by_key={p["programKey"]: p for p in m["programs"]},
                pipelines_by_key={p["pipelineKey"]: p for p in m["pipelines"]},
                uses=m["uses"],
            )
        self.assertEqual(exc.exception.code, "shader_stage")

        blocker_dir = self.tmp / "out_file_blocker"
        blocker_dir.mkdir()
        (blocker_dir / "shaders").write_text("file-blocking-dir", encoding="utf-8")
        with self.assertRaises(PackageError) as exc:
            _build_synthetic_v3_package(target="android", backend_type="Vulkan", output_dir=blocker_dir)
        self.assertEqual(exc.exception.code, "shader_artifact")

        # 4. NVSH v1 payload & container rejections (ESSL #extension/layout(binding)/NUL/SPIR-V, DXIL wrong stage/zero sig, Vulkan remaps)
        with self.assertRaises(ShaderError):
            validate_payload_for_target(
                target_backend="WebGL2", payload_format="Spirv13", stage="fragment",
                payload=_make_valid_spirv13("cross"), entry_point="main",
            )
        with self.assertRaises(ShaderError):
            validate_payload_for_target(
                target_backend="WebGL2", payload_format="GlslEs300", stage="compute",
                payload=b"#version 300 es\nvoid main() {}\n", entry_point="main",
            )
        for bad_essl in (
            b"#version 300 es\n#extension GL_EXT_shader_io_blocks : require\nvoid main(){}\n",
            b"#version 300 es\nlayout(binding = 0) uniform sampler2D t;\nvoid main(){}\n",
            b"#version 300 es\nvoid main(){}\x00\n",
            _make_valid_spirv13("spirv_as_essl"),
        ):
            with self.assertRaises(ShaderError):
                validate_payload_for_target(
                    target_backend="WebGL2", payload_format="GlslEs300", stage="fragment",
                    payload=bad_essl, entry_point="main",
                )

        # DXIL vertex stage rejected when validated as fragment; zeroed DXBC signature rejected
        vs_dxil = _make_valid_dxil_stage("r6_dxil", "vertex")
        with self.assertRaises(ShaderError):
            validate_payload_for_target(
                target_backend="D3D12", payload_format="Dxil", stage="fragment",
                payload=vs_dxil, entry_point="fragmentMain",
            )
        zero_sig_dxil = bytearray(vs_dxil)
        zero_sig_dxil[4:20] = b"\x00" * 16
        with self.assertRaises(ShaderError):
            validate_payload_for_target(
                target_backend="D3D12", payload_format="Dxil", stage="vertex",
                payload=bytes(zero_sig_dxil), entry_point="vertexMain",
            )

        # Empty D3D12 NVSH v1 bundle rejected; Vulkan NVSH v1 with ESSL uniform remap rejected
        with self.assertRaises(ShaderError):
            serialize_nvsh_v1("D3D12", [])
        spv = _make_valid_spirv13("vk_remap")
        bad_vk_entry = NvshStageEntry(
            shader_id="r6.vk", variant_key="11" * 32, entry_point="vertexMain", stage="vertex",
            target_backend="Vulkan", payload_format="Spirv13", surface_kind="Direct",
            compiled=True, fixup_clipspace=False, flip_vert_y=False,
            sampler_slot_count=0, uniform_block_count=1, vertex_attribute_count=0,
            payload=spv, payload_sha256=digest(spv), reflection_sha256="22" * 32, layout_sha256="33" * 32,
            uniform_blocks=(NvshUniformRemap(1, 0, 0, "NovaBlock_1_0"),),
        )
        with self.assertRaises(ShaderError):
            serialize_nvsh_v1("Vulkan", [bad_vk_entry])

        # 5. Metal NVSH v2: simulator platform byte (0x87 vs 0x82) and all-zero variantKey rejected
        mtlb = bytearray(_make_valid_mtlb("nova_sim_test", "vertex"))
        mtlb[11] = 0x87  # iOS simulator platform byte forbidden in device library
        with self.assertRaises(ShaderError) as exc:
            validate_device_library(bytes(mtlb), min_ios=0x000F0000, msl_version=0x00020400)
        self.assertEqual(exc.exception.code, "shader_target")
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(
                [{"variantKey": "00" * 32, "stage": "vertex", "entryPoint": "nova_z", "outputOrientation": "Direct",
                  "payloadSha256": "11" * 32, "layoutSha256": "22" * 32, "reflectionSha256": "33" * 32,
                  "reflection": {"metalBindings": []}}],
                {"00" * 32: _make_valid_mtlb("nova_z", "vertex")},
                min_ios=0x000F0000, msl_version=0x00020400,
            )

    def test_r7_reflection_package_v2_fragments_and_toolchain_hardening(self):
        # 1. Strict JSON rejects NaN/Infinity and non-canonical formatting when required
        for bad_json in (b'{"a": NaN}', b'{"a": Infinity}', b'{"a": -Infinity}', b'{"b":1,"a":2}'):
            with self.assertRaises(ShaderError):
                parse_strict_json(bad_json, require_canonical=True, error_code="shader_schema")

        # 2. Reflection hardening: duplicate vertex input location, workgroup invocations > limit, bad arrayStride
        dup_loc_refl = {
            "stage": "vertex",
            "request": {"source": "dup.slang"},
            "pushConstants": [],
            "vertexLayout": {
                "attributes": [
                    {"location": 0, "bufferSlot": 0, "type": "vec2", "format": "Float32x2", "offset": 0, "byteSize": 8},
                    {"location": 0, "bufferSlot": 0, "type": "vec2", "format": "Float32x2", "offset": 8, "byteSize": 8},
                ],
                "buffers": [{"slot": 0, "stride": 16, "perInstance": False}],
            },
            "groups": [{"group": g, "entries": []} for g in range(4)],
        }
        with self.assertRaises(ShaderError) as exc:
            reflect_to_unified(dup_loc_refl, target="android", backend_type="Vulkan")
        self.assertEqual(exc.exception.code, "shader_stage")

        big_wg_cs = {
            "stage": "compute",
            "request": {"source": "bigwg.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "workgroupSize": [1024, 2, 1],  # 2048 > MAX_WORKGROUP_INVOCATIONS (1024)
            "sharedMemoryBytes": 0,
            "groups": [{"group": g, "entries": []} for g in range(4)],
        }
        with self.assertRaises(ShaderError) as exc:
            reflect_to_unified(big_wg_cs, target="android", backend_type="Vulkan")
        self.assertEqual(exc.exception.code, "shader_stage")

        # 3. Package v2 / v3 hardening: buildId > 63B, bad bundlePath prefix, invalid slot count
        web = _build_synthetic_v3_package(target="web", backend_type="WebGL2")
        m = deepcopy(web["manifest"])
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="web", backend_type="WebGL2", build_id="b" * 64,
                stages=m["stages"], programs=m["programs"], pipelines=m["pipelines"], uses=m["uses"],
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        bad_bp = deepcopy(m)
        bad_bp["stages"][0]["bundlePath"] = "shaders/android/Vulkan/shaders.nvsh"
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(canonical_v2(bad_bp))
        self.assertEqual(exc.exception.code, "shader_target")

        bad_slot = deepcopy(m["uses"])
        bad_slot[0][5] = 3  # invalid slotCount (must be 0,1,2,4,8)
        with self.assertRaises(PackageError) as exc:
            assemble_unified_v3(
                target="web", backend_type="WebGL2", build_id="r7-bad-slot",
                stages=m["stages"], programs=m["programs"], pipelines=m["pipelines"], uses=bad_slot,
            )
        self.assertIn(exc.exception.code, ("shader_schema", "shader_coverage"))
        bad_slot_manifest = deepcopy(m)
        bad_slot_manifest["uses"][0][5] = 3
        with self.assertRaises(PackageError) as exc:
            validate_unified_v3(canonical_v2(bad_slot_manifest))
        self.assertEqual(exc.exception.code, "shader_schema")

        # 4. Fragment hardening: reserved moduleId, unauthorized builtin source, leading '-' compute path,
        #    duplicate capabilities, IndirectIndexed without capability, non-FragmentInput in merge
        base_cmp = {
            "fragmentVersion": 1,
            "moduleId": "r7.compute.mod",
            "graphicsPasses": [],
            "computePasses": [{
                "materialId": "r7.sim",
                "passId": "step",
                "compute": ["r7.sim.cs", "step.slang", "computeMain"],
                "defines": [],
                "workgroupSize": [64, 1, 1],
                "sharedMemoryBytes": 0,
                "requiredCapabilities": ["Compute", "StorageBuffer"],
                "drawMode": "DirectInstanced",
                "pairedGraphics": None,
                "usage": [["scene", "arena"]],
                "targetPolicy": "compute_capable_only",
            }],
        }
        for reserved_id in ("builtin", "project"):
            bad = deepcopy(base_cmp)
            bad["moduleId"] = reserved_id
            with self.assertRaises(PackageError) as exc:
                validate_module_fragment(bad, base_dir=self.tmp)
            self.assertEqual(exc.exception.code, "shader_schema")

        unauth_builtin = deepcopy(base_cmp)
        unauth_builtin["source"] = "builtin"
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(unauth_builtin, base_dir=self.tmp, allow_builtin_source=False)
        self.assertEqual(exc.exception.code, "shader_schema")

        dash_path = deepcopy(base_cmp)
        dash_path["computePasses"][0]["compute"][1] = "-evil.slang"
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(dash_path, base_dir=self.tmp)
        self.assertEqual(exc.exception.code, "shader_artifact")

        dup_caps = deepcopy(base_cmp)
        dup_caps["computePasses"][0]["requiredCapabilities"] = ["Compute", "Compute"]
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(dup_caps, base_dir=self.tmp)
        self.assertEqual(exc.exception.code, "shader_schema")

        bad_ind = deepcopy(base_cmp)
        bad_ind["computePasses"][0]["drawMode"] = "IndirectIndexed"
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(bad_ind, base_dir=self.tmp)
        self.assertEqual(exc.exception.code, "shader_pipeline")

        bad_shmem = deepcopy(base_cmp)
        bad_shmem["computePasses"][0]["sharedMemoryBytes"] = 65537
        with self.assertRaises(PackageError) as exc:
            validate_module_fragment(bad_shmem, base_dir=self.tmp)
        self.assertEqual(exc.exception.code, "shader_pipeline")

        builtin_specs = json.loads(
            (RUNTIME2D_SHADERS_DIR / "builtin_shader_passes.json").read_text(encoding="utf-8")
        )["shaderPasses"]
        with self.assertRaises(PackageError) as exc:
            merge_shader_fragments(
                builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
                fragments=["not-a-fragment-input"],  # type: ignore[list-item]
            )
        self.assertEqual(exc.exception.code, "shader_schema")

        # 5. Toolchain discovery hardening: ignores relative PATH entries & control chars; honest probe structure
        saved_env = {
            k: os.environ.get(k)
            for k in ("PATH", "NOVA_SHADER_SDK", "NOVA_VULKAN_SDK", "VULKAN_SDK",
                      "NOVA_SLANGC", "SLANG_DIR", "NOVA_TOOLCHAIN_ROOT")
        }
        try:
            for k in saved_env:
                os.environ.pop(k, None)
            os.environ["PATH"] = f".{os.pathsep}relative/bin{os.pathsep}bad\x1fdir"
            os.environ["NOVA_SLANGC"] = "bad\x07path"
            info = discover_toolchain(sdk="bad\x00sdk")
            self.assertFalse(info["available"])
            self.assertTrue(len(info["missing"]) >= 4)
            with self.assertRaises(ShaderError) as exc:
                Toolchain()
            self.assertEqual(exc.exception.code, "toolchain")
        finally:
            for k, v in saved_env.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

    def test_r8_cli_compile_and_compile_shaders_hardening(self):
        # 1. compile.py probe exits 0 and emits valid structured JSON
        probe_res = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"), "probe"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(probe_res.returncode, 0, probe_res.stderr)
        probe_doc = json.loads(probe_res.stdout)
        self.assertIn("available", probe_doc)
        self.assertIn("missing", probe_doc)
        self.assertIn("resolved", probe_doc)

        # 2. compile.py export-samples writes reproducible samples out-of-tree & rejects file-as-output
        samples_dir = self.tmp / "samples_out"
        exp_res = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"),
             "--output", str(samples_dir), "export-samples", "--build-id", "r8-cli-samples"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(exp_res.returncode, 0, exp_res.stderr)
        exp_doc = json.loads(exp_res.stdout)
        self.assertEqual(exp_doc["buildId"], "r8-cli-samples")

        file_blocker = self.tmp / "not_a_dir.txt"
        file_blocker.write_text("x", encoding="utf-8")
        bad_out_res = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"),
             "--output", str(file_blocker), "export-samples"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(bad_out_res.returncode, 0)

        # 3. compile.py validate-unified rejects target mismatch, non-canonical JSON, and tampered NVSH
        pkg_dir = self.tmp / "cli_v3_r8"
        pkg = _build_synthetic_v3_package(target="android", backend_type="Vulkan", output_dir=pkg_dir)
        manifest_file = pkg_dir / pkg["manifestPath"]
        bundle_file = pkg_dir / pkg["bundlePath"]

        wrong_target = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"), "validate-unified",
             "--manifest", str(manifest_file), "--package-root", str(pkg_dir),
             "--expected-target", "web", "--expected-backend", "WebGL2"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(wrong_target.returncode, 0)

        pretty_manifest = self.tmp / "pretty_v3.json"
        pretty_manifest.write_text(json.dumps(pkg["manifest"], indent=2), encoding="utf-8")
        non_canon = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"), "validate-unified",
             "--manifest", str(pretty_manifest)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(non_canon.returncode, 0)

        # Tamper last byte of NVSH bundle -> validate-unified with --package-root MUST fail!
        raw_bundle = bytearray(bundle_file.read_bytes())
        raw_bundle[-1] ^= 0x01
        bundle_file.write_bytes(bytes(raw_bundle))
        tampered = subprocess.run(
            [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"), "validate-unified",
             "--manifest", str(manifest_file), "--package-root", str(pkg_dir)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(tampered.returncode, 0)

        # 4. compile.py build-unified rejects bad --bundle-name before touching toolchain
        for bad_bn in ("sub/shaders.nvsh", "shaders.bin", ".nvsh"):
            bad_bn_res = subprocess.run(
                [sys.executable, "-B", str(SHADER_COMPILER_DIR / "compile.py"),
                 "--output", str(self.tmp / "bad_bn_out"),
                 "build-unified", "--target", "web", "--backend", "WebGL2", "--build-id", "r8-bn",
                 "--builtin-passes", str(RUNTIME2D_SHADERS_DIR / "builtin_shader_passes.json"),
                 "--builtin-root", str(RUNTIME2D_SHADERS_DIR),
                 "--bundle-name", bad_bn],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(bad_bn_res.returncode, 0)

        # 5. compile_shaders.py --validate-manifests rejects hijacked fragment & sanitizes host paths
        bad_frag = self.tmp / "hijack_frag.json"
        bad_frag.write_text(json.dumps({
            "fragmentVersion": 1,
            "moduleId": "r8.hijack",
            "graphicsPasses": [{
                "materialId": "Runtime2D.Hijack",
                "passId": "main",
                "vertex": ["r8.v", "quad2d_inst.slang", "vertexMain"],
                "fragment": ["r8.f", "quad2d_inst.slang", "fragmentMain"],
                "defines": [],
                "slotCounts": [1],
                "orientations": ["Direct"],
                "usage": [["bootstrap", ""]],
                "state": {
                    "vertexLayout": {"buffers": [[0, 8, False]], "attributes": [[0, 0, "Float32x2", 0]]},
                    "primitive": ["TriangleList", "None", "CounterClockwise"],
                    "depthStencil": ["Undefined", False, "Always", False],
                    "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
                    "sampleCount": 1,
                },
            }],
            "computePasses": [],
        }), encoding="utf-8")
        hijack_res = subprocess.run(
            [sys.executable, "-B", str(RUNTIME2D_SHADERS_DIR / "compile_shaders.py"),
             "--validate-manifests", "--fragment", str(bad_frag)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(hijack_res.returncode, 0)
        self.assertNotIn(str(REPO_ROOT), hijack_res.stderr)

        # 6. Direct R8 compile_shaders.py formatting/sanitization guards (zero __pycache__ via sys.dont_write_bytecode)
        import importlib.util
        spec = importlib.util.spec_from_file_location("nova_r2d_compile_shaders_r8", RUNTIME2D_SHADERS_DIR / "compile_shaders.py")
        self.assertIsNotNone(spec)
        assert spec is not None and spec.loader is not None
        cs_mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cs_mod)
        with self.assertRaises(ValueError):
            cs_mod.format_spirv_array("123bad", b"\x00\x00\x00\x00")
        with self.assertRaises(ValueError):
            cs_mod.format_spirv_array("kGood", b"\x00\x00\x00")  # not 4B aligned
        with self.assertRaises(ValueError):
            cs_mod.format_glsl_literal("kGood", "void main() { /* )NOVA_GLSL */ }")
        with self.assertRaises(ValueError):
            cs_mod.sanitize_glsl_es300("#version 300 es\x00", "fragment")
        cleaned = cs_mod.sanitize_glsl_es300(
            "#version 300 es\nlayout(binding = 0, std140) uniform U { vec4 v; };\nvoid main(){}\n", "vertex"
        )
        self.assertNotIn("binding", cleaned)
        self.assertIn("layout(std140)", cleaned)


@unittest.skipUnless(_SDK_PROBE["available"], f"External shader SDK missing on host: {_SDK_PROBE['missing']}")
class P08LiveSdkUnifiedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tools = Toolchain()

    def setUp(self):
        _P08_TMP_ROOT.mkdir(parents=True, exist_ok=True)
        self.tmp = Path(self.enterContext(TemporaryDirectory(dir=_P08_TMP_ROOT)))

    def test_live_slang_unified_builtin_presentation_and_module_fragments(self):
        # Create a real external P19 compute shader + TD-019 project shader in temp dir
        mod_dir = self.tmp / "p19_compute"
        mod_dir.mkdir()
        (mod_dir / "sentinel65.slang").write_text(
            "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> outBuf;\n"
            "[shader(\"compute\")]\n"
            "[numthreads(64, 1, 1)]\n"
            "void computeMain(uint3 tid : SV_DispatchThreadID) {\n"
            "    if (tid.x < 65u) { outBuf[tid.x] = tid.x + 1u; }\n"
            "}\n",
            encoding="utf-8",
        )
        p19_frag_path = mod_dir / "fragment.json"
        p19_frag_path.write_text(json.dumps({
            "fragmentVersion": 1,
            "moduleId": "p19.sentinel",
            "graphicsPasses": [],
            "computePasses": [{
                "materialId": "vfx.compute.sentinel",
                "passId": "step65",
                "compute": ["vfx.compute.sentinel.cs", "sentinel65.slang", "computeMain"],
                "defines": [],
                "workgroupSize": [64, 1, 1],
                "sharedMemoryBytes": 0,
                "requiredCapabilities": ["Compute", "StorageBuffer"],
                "drawMode": "DirectInstanced",
                "pairedGraphics": None,
                "usage": [["scene", "battle"]],
                "targetPolicy": "compute_capable_only",
            }],
        }), encoding="utf-8")

        proj_dir = self.tmp / "td019_project"
        proj_dir.mkdir()
        (proj_dir / "hero_tint.slang").write_text(
            "[[vk::binding(0, 1)]] ConstantBuffer<float4> vp;\n"
            "[[vk::binding(0, 2)]] ConstantBuffer<float4> tintColor;\n"
            "struct VOut { float4 pos : SV_Position; float4 col : TEXCOORD0; };\n"
            "VOut vertexMain(float2 p : TEXCOORD0) {\n"
            "    VOut o; o.pos = float4(p + vp.xy, 0.5, 1.0); o.col = tintColor; return o;\n"
            "}\n"
            "float4 fragmentMain(VOut v) : SV_Target { return v.col * tintColor; }\n",
            encoding="utf-8",
        )
        project_passes = [{
            "materialId": "td019.hero",
            "passId": "solid",
            "vertex": ["td019.hero.v", "hero_tint.slang", "vertexMain"],
            "fragment": ["td019.hero.f", "hero_tint.slang", "fragmentMain"],
            "defines": [],
            "slotCounts": [0],
            "orientations": ["Direct", "OffscreenFbo"],
            "usage": [["scene", "battle"]],
            "state": {
                "vertexLayout": {"buffers": [[0, 8, False]], "attributes": [[0, 0, "Float32x2", 0]]},
                "primitive": ["TriangleList", "None", "CounterClockwise"],
                "depthStencil": ["Undefined", False, "Always", False],
                "colorTargets": [["RGBA8Unorm", 15, True, ["One", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
                "sampleCount": 1,
            },
        }]

        builtin_specs = json.loads(
            (RUNTIME2D_SHADERS_DIR / "builtin_shader_passes.json").read_text(encoding="utf-8")
        )["shaderPasses"]
        pres_frag = load_module_fragment(
            RUNTIME2D_SHADERS_DIR / "presentation_shader_passes.json",
            default_source="builtin", allow_builtin_source=True,
        )
        p19_frag = load_module_fragment(p19_frag_path, default_source="project", allow_builtin_source=False)

        # 1. WebGL2: compiles all 16 builtin+presentation + TD-019 project passes; excludes compute_capable_only cleanly!
        out_web_a = self.tmp / "web_a"
        out_web_b = self.tmp / "web_b"
        web_a = compile_unified_v3_package(
            output_dir=out_web_a, target="web", backend_type="WebGL2", build_id="p08-live-web",
            builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
            fragments=[pres_frag, p19_frag],
            project_specs=project_passes, project_root=proj_dir,
            tools=self.tools,
        )
        web_b = compile_unified_v3_package(
            output_dir=out_web_b, target="web", backend_type="WebGL2", build_id="p08-live-web",
            builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
            fragments=[pres_frag, p19_frag],
            project_specs=project_passes, project_root=proj_dir,
            tools=self.tools,
        )
        self.assertEqual(web_a["manifestSha256"], web_b["manifestSha256"])
        self.assertEqual(web_a["bundleSha256"], web_b["bundleSha256"])
        self.assertEqual(web_a["computePipelineCount"], 0)
        self.assertEqual(web_a["computeUseCount"], 0)
        # Verify zero host path leakage
        self.assertNotIn(str(REPO_ROOT).encode("utf-8"), web_a["manifestRaw"])
        self.assertNotIn(str(self.tmp).encode("utf-8"), web_a["manifestRaw"])

        # 2. Android Vulkan: compiles ALL graphics + P19 live compute kernel into ONE unified NVSH + v3 manifest!
        out_vk = self.tmp / "vk"
        vk = compile_unified_v3_package(
            output_dir=out_vk, target="android", backend_type="Vulkan", build_id="p08-live-vk",
            builtin_specs=builtin_specs, builtin_root=RUNTIME2D_SHADERS_DIR,
            fragments=[pres_frag, p19_frag],
            project_specs=project_passes, project_root=proj_dir,
            tools=self.tools,
        )
        self.assertEqual(vk["computePipelineCount"], 1)
        self.assertEqual(vk["computeUseCount"], 1)
        vk_bundle = parse_nvsh_v1(vk["bundleRaw"])
        self.assertIn("compute", {e.stage for e in vk_bundle.entries})
        self.assertNotIn(str(REPO_ROOT).encode("utf-8"), vk["manifestRaw"])


if __name__ == "__main__":
    unittest.main()
