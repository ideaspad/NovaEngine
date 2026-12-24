"""NVSH v2 structural vectors only. Libraries here are not iPhoneOS executables."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import struct
import sys
import time
import unittest

from nova_shader.metal_bundle import (
    METAL_STAGE_LIMITS,
    MIN_IOS_BASELINE,
    MIN_MSL_BASELINE,
    metal_bindings,
    parse_nvsh_v2,
    serialize_nvsh_v2,
    validate_device_library,
)
from nova_shader.request import ROOT, ShaderError

sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.prewarm_metal import ShaderPackageError, verify_nvsh_v2_bytes


LOCK = dict(min_ios=15 << 16, msl_version=2 << 16 | 4 << 8)
PREWARM_LOCK = dict(expected_min_ios=15 << 16, expected_msl=2 << 16 | 4 << 8)


def library_fixture(
    *,
    min_ios: int = 15 << 16,
    msl_version: int = 2 << 16 | 4 << 8,
    platform_byte: int = 0x82,
    file_type: int = 0,
    functions: list[tuple[str | None, int | None]] | None = None,
):
    """Minimal MTLB envelope for structural validation (HOST-ONLY; never executable on iPhone)."""
    ios_maj, ios_min, ios_pat = min_ios >> 16, (min_ios >> 8) & 0xFF, min_ios & 0xFF
    msl_maj, msl_min = msl_version >> 16, (msl_version >> 8) & 0xFF
    if functions is None:
        functions = [("vertexMain", 0), ("fragmentMain", 1)]

    records = bytearray()
    for fname, ftype in functions:
        body = bytearray()
        if fname is not None:
            raw_name = fname.encode("utf-8") + b"\x00"
            body.extend(struct.pack("<4sH", b"NAME", len(raw_name)))
            body.extend(raw_name)
        if ftype is not None:
            body.extend(struct.pack("<4sHB", b"TYPE", 1, ftype))
        body.extend(struct.pack("<4s5H", b"VERS", 8, 2, 4, msl_maj, msl_min))
        body.extend(b"ENDT")
        records.extend(struct.pack("<I", 4 + len(body)))
        records.extend(body)

    func_list_offset = 88
    func_list_bytes = len(records)
    module_offset = func_list_offset + 4 + func_list_bytes
    module_bytes = b"\x00\x00\x00\x00"
    total_size = module_offset + len(module_bytes)
    data = bytearray(total_size)
    struct.pack_into("<4s3HBBHBBQQQ", data, 0, b"MTLB", 1, 2, 6, file_type, platform_byte,
                     ios_maj, ios_min, ios_pat, total_size, func_list_offset, func_list_bytes)
    struct.pack_into("<QQ", data, 72, module_offset, len(module_bytes))
    struct.pack_into("<I", data, func_list_offset, len(functions))
    data[func_list_offset + 4:func_list_offset + 4 + func_list_bytes] = records
    data[module_offset:total_size] = module_bytes
    return bytes(data)


def fixture(blob=None):
    if blob is None:
        blob = library_fixture()
    stages = []
    for i, name in enumerate(("vertex", "fragment")):
        binding = 2 if i == 0 else 0
        stages.append(dict(
            variantKey=f"{i + 1:064x}", nvshVersion=2, stage=name, outputOrientation="Direct",
            layoutSha256="22" * 32, reflectionSha256="33" * 32, payloadSha256=sha256(blob).hexdigest(),
            entryPoint=name + "Main", reflection=dict(layout=dict(resources=[[1, 0, "buffer", 32, []]]),
                                                       metalBindings=[[1, 0, 0, "buffer", binding]])))
    return stages, {st["variantKey"]: blob for st in stages}


def compute_and_graphics_fixture(blob=None):
    if blob is None:
        blob = library_fixture(functions=[("nova_vertex", 0), ("nova_fragment", 1), ("nova_compute", 2)])
    blob_sha = sha256(blob).hexdigest()
    vs_res = [[0, 0, "buffer", 64, []], [0, 1, "storage_buffer_ro", 64, []]]
    fs_res = [[0, 0, "texture", 0, []], [0, 1, "sampler", 0, []]]
    cs_res = [
        [0, 0, "buffer", 80, []],
        [0, 1, "storage_buffer_ro", 64, []],
        [0, 2, "storage_buffer_rw", 64, []],
        [0, 3, "storage_texture_rw", 0, []],
        [0, 4, "sampler", 0, []],
    ]
    stages = [
        dict(
            variantKey="11" * 32, nvshVersion=2, stage="vertex", outputOrientation="Direct",
            layoutSha256="21" * 32, reflectionSha256="31" * 32, payloadSha256=blob_sha,
            entryPoint="nova_vertex",
            reflection=dict(layout=dict(resources=vs_res), metalBindings=metal_bindings(vs_res, "vertex")),
        ),
        dict(
            variantKey="22" * 32, nvshVersion=2, stage="fragment", outputOrientation="Direct",
            layoutSha256="22" * 32, reflectionSha256="32" * 32, payloadSha256=blob_sha,
            entryPoint="nova_fragment",
            reflection=dict(layout=dict(resources=fs_res), metalBindings=metal_bindings(fs_res, "fragment")),
        ),
        dict(
            variantKey="33" * 32, nvshVersion=2, stage="compute", outputOrientation="Direct",
            layoutSha256="23" * 32, reflectionSha256="33" * 32, payloadSha256=blob_sha,
            entryPoint="nova_compute",
            reflection=dict(layout=dict(resources=cs_res), metalBindings=metal_bindings(cs_res, "compute")),
        ),
    ]
    return stages, {st["variantKey"]: blob for st in stages}


class MetalBundleTests(unittest.TestCase):
    def test_shared_library_and_exact_replay(self):
        stages, data = fixture()
        raw = serialize_nvsh_v2(stages, data, **LOCK)
        self.assertEqual(raw, serialize_nvsh_v2(stages[::-1], data, **LOCK))
        self.assertEqual(struct.unpack_from("<I", raw, 28)[0], 1)
        self.assertEqual(raw.count(next(iter(data.values()))), 1)
        result = parse_nvsh_v2(raw, **LOCK)
        for st in stages:
            record = result[st["variantKey"]]
            self.assertEqual(record["metalBindings"], st["reflection"]["metalBindings"])
            self.assertEqual(record["entryPoint"], st["entryPoint"])
        verified = verify_nvsh_v2_bytes(raw, **PREWARM_LOCK)
        self.assertEqual(len(verified["entries"]), 2)
        with self.assertRaisesRegex(ShaderError, "target version"):
            parse_nvsh_v2(raw, min_ios=16 << 16, msl_version=LOCK["msl_version"])

    def test_compute_and_graphics_named_mtlb_roundtrip(self):
        stages, data = compute_and_graphics_fixture()
        raw = serialize_nvsh_v2(stages, data, **LOCK)
        parsed = parse_nvsh_v2(raw, **LOCK)
        verified = verify_nvsh_v2_bytes(raw, **PREWARM_LOCK)
        self.assertEqual(parsed["33" * 32]["stage"], "compute")
        self.assertEqual(parsed["33" * 32]["entryPoint"], "nova_compute")
        self.assertEqual(parsed["33" * 32]["metalBindings"], [
            [0, 0, 0, "buffer", 0],
            [0, 1, 0, "buffer", 1],
            [0, 2, 0, "buffer", 2],
            [0, 3, 0, "texture", 0],
            [0, 4, 0, "sampler", 0],
        ])
        self.assertEqual(verified["entriesByKey"]["33" * 32]["stage"], "compute")
        self.assertEqual(verified["entriesByKey"]["33" * 32]["metalBindings"], parsed["33" * 32]["metalBindings"])
        self.assertEqual(verified["entriesByKey"]["11" * 32]["metalBindings"], [
            [0, 0, 0, "buffer", 2], [0, 1, 0, "buffer", 3],
        ])

    def test_adr0031_ios15_msl24_version_lock_boundaries_and_rejections(self):
        # Exact minimum baseline accepted
        self.assertEqual(MIN_IOS_BASELINE, 0x000F0000)
        self.assertEqual(MIN_MSL_BASELINE, 0x00020400)
        blob_15_24 = library_fixture(min_ios=MIN_IOS_BASELINE, msl_version=MIN_MSL_BASELINE)
        validate_device_library(blob_15_24, MIN_IOS_BASELINE, MIN_MSL_BASELINE)
        # Newer iOS + MSL 3.0 accepted when locked explicitly
        ios_17_1 = (17 << 16) | (1 << 8)
        msl_3_0 = 3 << 16
        blob_17_30 = library_fixture(min_ios=ios_17_1, msl_version=msl_3_0)
        raw_17 = serialize_nvsh_v2(*fixture(blob_17_30), min_ios=ios_17_1, msl_version=msl_3_0)
        self.assertEqual(len(parse_nvsh_v2(raw_17, min_ios=ios_17_1, msl_version=msl_3_0)), 2)
        self.assertEqual(len(verify_nvsh_v2_bytes(raw_17, expected_min_ios=ios_17_1, expected_msl=msl_3_0)["entries"]), 2)

        # Reject iOS 13/14 and MSL 2.3 / patched MSL across both bundle and prewarm validators
        raw_15 = serialize_nvsh_v2(*fixture(blob_15_24), **LOCK)
        for bad_ios, bad_msl in (
            (13 << 16, MIN_MSL_BASELINE),
            (14 << 16 | 8 << 8, MIN_MSL_BASELINE),
            (MIN_IOS_BASELINE, 2 << 16 | 3 << 8),
            (MIN_IOS_BASELINE, MIN_MSL_BASELINE | 1),
        ):
            with self.subTest(bad_ios=hex(bad_ios), bad_msl=hex(bad_msl)):
                bad_blob = library_fixture(min_ios=bad_ios, msl_version=bad_msl)
                with self.assertRaises(ShaderError) as err:
                    validate_device_library(bad_blob, bad_ios, bad_msl)
                self.assertEqual(err.exception.code, "shader_target")
                with self.assertRaises(ShaderError):
                    serialize_nvsh_v2(*fixture(bad_blob), min_ios=bad_ios, msl_version=bad_msl)
                with self.assertRaises(ShaderPackageError) as perr:
                    verify_nvsh_v2_bytes(raw_15, expected_min_ios=bad_ios, expected_msl=bad_msl)
                self.assertEqual(perr.exception.code, "shader_target")

    def test_simulator_and_named_mtlb_entry_stage_rejections(self):
        # Simulator MTLB (0x87), macOS (0x81), 32-bit iOS (0x02), dynamic lib (file_type=2)
        for label, kwargs in (
            ("simulator", dict(platform_byte=0x87)),
            ("macos", dict(platform_byte=0x81)),
            ("32bit_ios", dict(platform_byte=0x02)),
            ("dynamic_lib", dict(file_type=2)),
        ):
            with self.subTest(label=label):
                bad_blob = library_fixture(**kwargs)
                with self.assertRaises(ShaderError) as err:
                    validate_device_library(bad_blob, **LOCK)
                self.assertEqual(err.exception.code, "shader_target")

        # Duplicate function NAME in MTLB rejected
        dup_blob = library_fixture(functions=[("nova_compute", 2), ("nova_compute", 2)])
        with self.assertRaises(ShaderError):
            validate_device_library(dup_blob, **LOCK)

        # Missing entryPoint in named MTLB rejected
        missing_blob = library_fixture(functions=[("nova_vertex", 0), ("nova_fragment", 1)])
        stages, data = compute_and_graphics_fixture(missing_blob)
        with self.assertRaisesRegex(ShaderError, "missing"):
            serialize_nvsh_v2(stages, data, **LOCK)

        # Stage TYPE mismatch (compute stage pointing at TYPE=1 fragment function) rejected
        wrong_type_blob = library_fixture(functions=[("nova_vertex", 0), ("nova_fragment", 1), ("nova_compute", 1)])
        stages_wt, data_wt = compute_and_graphics_fixture(wrong_type_blob)
        with self.assertRaisesRegex(ShaderError, "function type"):
            serialize_nvsh_v2(stages_wt, data_wt, **LOCK)

        # Also test re-sealed wire bundle with TYPE mismatch is rejected by parse_nvsh_v2 AND verify_nvsh_v2_bytes
        good_stages, good_data = compute_and_graphics_fixture()
        good_raw = serialize_nvsh_v2(good_stages, good_data, **LOCK)
        # Replace good MTLB payload with wrong_type_blob (same length!) and re-seal library digest + bundle checksum
        good_blob = next(iter(good_data.values()))
        self.assertEqual(len(good_blob), len(wrong_type_blob))
        bad_raw = bytearray(good_raw)
        lib_off = len(bad_raw) - len(good_blob)
        bad_raw[lib_off:] = wrong_type_blob
        # Library table starts at 88 + 3 * 128 = 472
        bad_raw[472:504] = sha256(wrong_type_blob).digest()
        bad_raw[56:88] = bytes(32)
        bad_raw[56:88] = sha256(bad_raw).digest()
        with self.assertRaises(ShaderError):
            parse_nvsh_v2(bytes(bad_raw), **LOCK)
        with self.assertRaises(ShaderPackageError):
            verify_nvsh_v2_bytes(bytes(bad_raw), **PREWARM_LOCK)

        # Compute stage with OffscreenFbo orientation rejected
        bad_orient = deepcopy(good_stages)
        bad_orient[2]["outputOrientation"] = "OffscreenFbo"
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(bad_orient, good_data, **LOCK)

    def test_stage_slot_boundaries_and_oob_conflicts(self):
        # Vertex: max 29 buffers (indices 2..30), 8 textures (0..7), 16 samplers (0..15)
        vs_max_bufs = [[i // 16, i % 16, "buffer"] for i in range(29)]
        mb_vs = metal_bindings(vs_max_bufs, "vertex")
        self.assertEqual((mb_vs[0][4], mb_vs[-1][4]), (2, 30))
        with self.assertRaisesRegex(ShaderError, "exceeds stage limit"):
            metal_bindings([[i // 16, i % 16, "buffer"] for i in range(30)], "vertex")

        # Compute: max 31 buffers (indices 0..30), 8 textures (0..7), 16 samplers (0..15)
        cs_max_bufs = [[i // 16, i % 16, "storage_buffer_rw"] for i in range(METAL_STAGE_LIMITS["buffer"])]
        mb_cs = metal_bindings(cs_max_bufs, "compute")
        self.assertEqual((mb_cs[0][4], mb_cs[-1][4]), (0, 30))
        with self.assertRaisesRegex(ShaderError, "exceeds stage limit"):
            metal_bindings([[i // 16, i % 16, "storage_buffer_rw"] for i in range(32)], "compute")

        cs_max_tex = [[0, i, "storage_texture_rw"] for i in range(METAL_STAGE_LIMITS["texture"])]
        self.assertEqual(metal_bindings(cs_max_tex, "compute")[-1][4], 7)
        with self.assertRaisesRegex(ShaderError, "exceeds stage limit"):
            metal_bindings([[0, i, "storage_texture_rw"] for i in range(9)], "compute")

        cs_max_samp = [[0, i, "sampler"] for i in range(METAL_STAGE_LIMITS["sampler"])]
        self.assertEqual(metal_bindings(cs_max_samp, "compute")[-1][4], 15)
        with self.assertRaisesRegex(ShaderError, "exceeds stage limit"):
            metal_bindings([[i // 16, i % 16, "sampler"] for i in range(17)], "compute")

        # Boundary logical slot (group=3, binding=15) accepted; (4,0) and (0,16) rejected
        self.assertEqual(metal_bindings([[3, 15, "storage_buffer_rw"]], "compute"), [[3, 15, 0, "buffer", 0]])
        for bad_slot in ([4, 0, "storage_buffer_rw"], [0, 16, "storage_buffer_rw"], [-1, 0, "buffer"]):
            with self.assertRaises(ShaderError):
                metal_bindings([bad_slot], "compute")

        # Writable storage forbidden in vertex/fragment stages; RO storage allowed
        self.assertEqual(metal_bindings([[0, 0, "storage_buffer_ro"]], "vertex"), [[0, 0, 0, "buffer", 2]])
        for stage in ("vertex", "fragment"):
            for rw_kind in ("storage_buffer_rw", "storage_texture_rw"):
                with self.subTest(stage=stage, kind=rw_kind), self.assertRaisesRegex(ShaderError, "compute"):
                    metal_bindings([[0, 0, rw_kind]], stage)

        # Duplicate / unordered slots rejected
        with self.assertRaises(ShaderError):
            metal_bindings([[0, 1, "buffer"], [0, 1, "storage_buffer_rw"]], "compute")
        with self.assertRaises(ShaderError):
            metal_bindings([[1, 0, "buffer"], [0, 1, "buffer"]], "compute")

    def test_rehashed_invalid_ranges_targets_and_bindings(self):
        raw = serialize_nvsh_v2(*fixture(), **LOCK)
        for offset in (4, 12, 13, 14, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52,
                       88 + 98, 88 + 100, 88 + 104, 88 + 112, 88 + 120, 216 + 97,
                       344, 344 + 32, 344 + 36, 344 + 40, 344 + 44,
                       392 + 8, 392 + 12, 392 + 16, len(raw) - 1):
            damaged = bytearray(raw)
            damaged[offset] ^= 1
            damaged[56:88] = bytes(32)
            damaged[56:88] = sha256(damaged).digest()
            with self.subTest(offset=offset), self.assertRaises(ShaderError):
                parse_nvsh_v2(damaged, **LOCK)
        with self.assertRaises(ShaderError):
            parse_nvsh_v2(raw[:-1], **LOCK)

    def test_reject_rehashed_metal_target(self):
        raw = serialize_nvsh_v2(*fixture(), **LOCK)
        vers = library_fixture().index(b"VERS", 92)
        for index in (0, 11, 12, 14, 15, 16, 24, 32, 72, 80, 88, 92, 96, 100, 106, 108, 110,
                      vers, vers + 4, vers + 10, vers + 12, vers + 14):
            blob = bytearray(library_fixture())
            blob[index] ^= 5 if index == 11 else 128
            with self.subTest(index=index), self.assertRaises(ShaderError):
                serialize_nvsh_v2(*fixture(bytes(blob)), **LOCK)
            bad = bytearray(raw)
            bad[-len(blob):] = blob
            bad[344:376] = sha256(blob).digest()
            bad[56:88] = bytes(32)
            bad[56:88] = sha256(bad).digest()
            with self.subTest(index=index), self.assertRaises(ShaderError):
                parse_nvsh_v2(bad, **LOCK)

    def test_missing_function_tags_in_resealed_library(self):
        # Even an unreferenced malformed record must fail. Include the former VERS-only vector.
        for record in ((None, None), (None, 2), ("untyped", None)):
            for records in ([record], [("vertexMain", 0), ("fragmentMain", 1), record]):
                with self.subTest(records=records), self.assertRaisesRegex(ShaderError, "NAME or TYPE"):
                    validate_device_library(library_fixture(functions=records), **LOCK)
        raw = serialize_nvsh_v2(*compute_and_graphics_fixture(), **LOCK)
        lib = struct.unpack_from("<I", raw, 32)[0]
        start = struct.unpack_from("<I", raw, 52)[0]
        for tag in (b"NAME", b"TYPE"):
            bad = bytearray(raw)
            bad[bad.rindex(tag, start)] = ord("Z")
            bad[lib:lib + 32] = sha256(bad[start:]).digest()
            bad[56:88] = bytes(32)
            bad[56:88] = sha256(bad).digest()
            with self.subTest(tag=tag), self.assertRaisesRegex(ShaderError, "NAME or TYPE"):
                parse_nvsh_v2(bytes(bad), **LOCK)
            with self.subTest(tag=tag), self.assertRaises(ShaderPackageError):
                verify_nvsh_v2_bytes(bytes(bad), **PREWARM_LOCK)

    def test_reject_wrong_bindings_and_conflicting_entry(self):
        stages, data = fixture()
        bad = deepcopy(stages)
        bad[0]["reflection"]["metalBindings"][0][4] = 1
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(bad, data, **LOCK)
        stages[1]["entryPoint"] = stages[0]["entryPoint"]
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(stages, data, **LOCK)

    def test_recovery_after_failure_and_bundle_roundtrip_timing(self):
        # Failure -> Recovery -> Deterministic Replay + Perf measurement
        sim_blob = library_fixture(platform_byte=0x87, functions=[("nova_vertex", 0), ("nova_fragment", 1), ("nova_compute", 2)])
        bad_stages, bad_data = compute_and_graphics_fixture(sim_blob)
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(bad_stages, bad_data, **LOCK)
        # Fix to real 64-bit iPhoneOS MTLB and verify deterministic serialization & fast decode
        good_stages, good_data = compute_and_graphics_fixture()
        t0 = time.perf_counter()
        raw_a = serialize_nvsh_v2(good_stages, good_data, **LOCK)
        raw_b = serialize_nvsh_v2(good_stages[::-1], good_data, **LOCK)
        parsed = parse_nvsh_v2(raw_a, **LOCK)
        verified = verify_nvsh_v2_bytes(raw_a, **PREWARM_LOCK)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        self.assertEqual(raw_a, raw_b)
        self.assertEqual(len(parsed), 3)
        self.assertEqual(len(verified["entries"]), 3)
        self.assertLess(elapsed_ms, 500.0)


class PackageV2HardeningTests(unittest.TestCase):
    """Hardening regressions for nova_shader.package_v2 vs SHADER_PACKAGE.md & C++ reader limits."""

    def _expect(self, code, fn, *args, **kwargs):
        with self.assertRaises(ShaderError) as caught:
            fn(*args, **kwargs)
        self.assertEqual(caught.exception.code, code, str(caught.exception))
        return caught.exception

    def _base_request(self):
        return {
            "shaderId": "hardening.quad",
            "source": ["shaders/quad.slang", "11" * 32],
            "sourceEntry": "main",
            "dependencies": [],
            "defines": [],
            "tools": [["slangc", "2025", "22" * 32]],
            "options": [],
        }

    def _empty_refl(self):
        return {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}

    def _minimal_package(self):
        from nova_shader.package_v2 import (
            assemble_prewarm_v2,
            build_pipeline_record,
            build_program_record,
            build_stage_record,
        )

        bpath = "shaders/web/WebGL2/shaders.nvsh"
        req = self._base_request()
        refl = self._empty_refl()
        vs = build_stage_record(
            target="web", backend_type="WebGL2", stage="vertex", entry_point="main",
            output_orientation="Direct", bundle_path=bpath,
            payload=b"#version 300 es\nvoid main(){gl_Position=vec4(0.0);}\n",
            request=req, reflection=refl,
        )
        fs = build_stage_record(
            target="web", backend_type="WebGL2", stage="fragment", entry_point="main",
            output_orientation="Direct", bundle_path=bpath,
            payload=b"#version 300 es\nprecision highp float;out vec4 o;void main(){o=vec4(1.0);}\n",
            request=req, reflection=refl,
        )
        prog = build_program_record(vs, fs, target="web", backend_type="WebGL2")
        state = {
            "vertexLayout": {"buffers": [], "attributes": []},
            "primitive": ["TriangleList", "None", "CounterClockwise"],
            "depthStencil": ["Undefined", False, "Always", False],
            "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
            "sampleCount": 1,
        }
        pipe = build_pipeline_record(prog, state)
        use = ["builtin", "Runtime2D.QuadAlpha", "main", "", "bootstrap", 0, pipe["pipelineKey"]]
        manifest, raw = assemble_prewarm_v2(
            target="web", backend_type="WebGL2", build_id="hardening-build",
            stages=[vs, fs], programs=[prog], pipelines=[pipe], uses=[use],
        )
        return vs, fs, prog, pipe, use, manifest, raw

    def test_ubo_member_alignment_and_member_count_limit(self):
        from nova_shader.package_v2 import validate_reflection_v2

        def _ubo_refl(block_size, members):
            return {
                "layout": {"inputs": [], "resources": [[0, 0, "buffer", block_size, members]]},
                "blocks": [[0, 0, "U", False]],
                "pairs": [],
                "metalBindings": [],
            }

        # C++ shader_package.cpp IsMemberValid requires 4-byte alignment on offset/size/arrayStride/matrixStride.
        for label, block_size, member in (
            ("misaligned_offset", 16, ["a", "f32", 1, 1, 1, 4, 1, 0, 0, False]),
            ("misaligned_size", 16, ["a", "f32", 1, 1, 0, 5, 1, 0, 0, False]),
            ("misaligned_array_stride", 64, ["a", "f32", 4, 1, 0, 36, 2, 18, 0, False]),
            ("misaligned_matrix_stride", 64, ["m", "f32", 4, 2, 0, 36, 1, 0, 18, False]),
        ):
            with self.subTest(label=label):
                self._expect(
                    "shader_stage", validate_reflection_v2, _ubo_refl(block_size, [member]),
                    stage="vertex", target="web", backend_type="WebGL2",
                )

        # C++ ParseMembersArray caps UBO members at 256.
        too_many_members = [[f"m{i}", "f32", 1, 1, i * 4, 4, 1, 0, 0, False] for i in range(257)]
        self._expect(
            "shader_schema", validate_reflection_v2, _ubo_refl(257 * 4, too_many_members),
            stage="vertex", target="web", backend_type="WebGL2",
        )

    def test_request_and_reflection_table_limits_match_cpp_reader(self):
        from nova_shader.package_v2 import (
            merge_program_reflection,
            validate_reflection_v2,
            validate_stage_request,
        )

        # Request limits from shader_package.cpp: deps<=256, defines<=256, tools<=32, options<=64, args<=128.
        req_deps = self._base_request()
        req_deps["dependencies"] = [[f"inc/d{i:03d}.slang", "33" * 32] for i in range(257)]
        self._expect("shader_schema", validate_stage_request, req_deps)

        req_defs = self._base_request()
        req_defs["defines"] = [[f"D{i:03d}", "1"] for i in range(257)]
        self._expect("shader_schema", validate_stage_request, req_defs)

        req_tools = self._base_request()
        req_tools["tools"] = [[f"tool{i:02d}", "1.0", "22" * 32] for i in range(33)]
        self._expect("shader_schema", validate_stage_request, req_tools)

        req_opts = self._base_request()
        req_opts["options"] = [["slangc", ["-O1"]] for _ in range(65)]
        self._expect("shader_schema", validate_stage_request, req_opts)

        req_args = self._base_request()
        req_args["options"] = [["slangc", [f"-D{i}" for i in range(129)]]]
        self._expect("shader_schema", validate_stage_request, req_args)

        # C++ ParseStageReflectionPairs caps reflection.pairs at 64 (8 textures x 9 samplers = 72 valid pairs).
        tex_res = [[0, b, "texture", 0, []] for b in range(8)]
        smp_res = [[1, b, "sampler", 0, []] for b in range(9)]
        pairs_65 = [[0, t, 1, s, "", False] for t in range(8) for s in range(9)][:65]
        refl_65 = {
            "layout": {"inputs": [], "resources": tex_res + smp_res},
            "blocks": [],
            "pairs": pairs_65,
            "metalBindings": [],
        }
        self._expect(
            "shader_schema", validate_reflection_v2, refl_65,
            stage="fragment", target="android", backend_type="Vulkan",
        )

        # C++ ParseMappingPairsArray caps merged program.mapping.pairs at 64.
        vs_pairs = [[0, t, 1, s, "", False] for t in range(5) for s in range(8)]  # 40 pairs
        fs_pairs = [[0, t, 1, s, "", False] for t in range(5, 8) for s in range(9)]  # 27 distinct pairs -> 67 merged
        vs_refl = {
            "layout": {"inputs": [], "resources": [[0, b, "texture", 0, []] for b in range(5)] + [[1, b, "sampler", 0, []] for b in range(8)]},
            "blocks": [], "pairs": vs_pairs, "metalBindings": [],
        }
        fs_refl = {
            "layout": {"inputs": [], "resources": [[0, b, "texture", 0, []] for b in range(5, 8)] + [[1, b, "sampler", 0, []] for b in range(9)]},
            "blocks": [], "pairs": fs_pairs, "metalBindings": [],
        }
        self._expect(
            "shader_schema", merge_program_reflection, vs_refl, fs_refl,
            target="android", backend_type="Vulkan",
        )

    def test_prewarm_uses_and_derived_index_limits(self):
        from nova_shader.package_v2 import assemble_prewarm_v2, validate_prewarm_v2
        from nova_shader.request import canonical_v2

        vs, fs, prog, pipe, _, manifest, _ = self._minimal_package()

        # Unsorted / non-hex64 derived index must fail at shader_schema (matching C++ ParseSortedKeyArray).
        bad_tier = deepcopy(manifest)
        bad_tier["tiers"]["bootstrap"] = ["not-hex64"]
        self._expect("shader_schema", validate_prewarm_v2, canonical_v2(bad_tier))

        bad_req_order = deepcopy(manifest)
        bad_req_order["requiredVariants"] = list(reversed(bad_req_order["requiredVariants"]))
        self._expect("shader_schema", validate_prewarm_v2, canonical_v2(bad_req_order))

        # C++ ParseRootUses caps uses at 4096 * 4 = 16384.
        pkey = pipe["pipelineKey"]
        many_uses = [
            ["builtin", f"M{i:05d}", "p", "", "bootstrap", 0, pkey]
            for i in range(16385)
        ]
        self._expect(
            "shader_schema", assemble_prewarm_v2,
            target="web", backend_type="WebGL2", build_id="many-uses",
            stages=[vs, fs], programs=[prog], pipelines=[pipe], uses=many_uses,
        )

    def test_build_stage_record_and_validate_stage_inputs(self):
        from nova_shader.package_v2 import build_stage_record, validate_prewarm_v2
        from nova_shader.request import canonical_v2, hash_v2

        req = self._base_request()
        refl = self._empty_refl()
        vk_bpath = "shaders/android/Vulkan/shaders.nvsh"
        vk_payload = struct.pack("<5I", 0x07230203, 0x00010300, 0, 1, 0)

        # Invalid / oversized entryPoint on non-ESSL target rejected by build_stage_record.
        for bad_ep in ("", "bad\x00ep", 123, "a" * 128):
            with self.subTest(bad_ep=bad_ep):
                self._expect(
                    "shader_stage", build_stage_record,
                    target="android", backend_type="Vulkan", stage="vertex",
                    entry_point=bad_ep, output_orientation="Direct",
                    bundle_path=vk_bpath, payload=vk_payload, request=req, reflection=refl,
                )

        # Empty or non-bytes payload rejected by build_stage_record with PackageError (not TypeError).
        for bad_payload in (b"", "not-bytes"):
            with self.subTest(bad_payload=bad_payload):
                self._expect(
                    "shader_stage", build_stage_record,
                    target="android", backend_type="Vulkan", stage="vertex",
                    entry_point="main", output_orientation="Direct",
                    bundle_path=vk_bpath, payload=bad_payload, request=req, reflection=refl,
                )

        # Wrong target prefix, nested subdir, and empty-stem '.nvsh' rejected in build_stage_record & validate_prewarm_v2.
        for bad_bp in (
            "shaders/web/WebGL2/shaders.nvsh",
            "shaders/android/Vulkan/sub/shaders.nvsh",
            "shaders/android/Vulkan/.nvsh",
        ):
            with self.subTest(bad_bp=bad_bp):
                self._expect(
                    "shader_target", build_stage_record,
                    target="android", backend_type="Vulkan", stage="vertex",
                    entry_point="main", output_orientation="Direct",
                    bundle_path=bad_bp, payload=vk_payload, request=req, reflection=refl,
                )

        _, _, _, _, _, manifest, _ = self._minimal_package()
        for bad_bp in ("shaders/web/WebGL2/sub/shaders.nvsh", "shaders/web/WebGL2/.nvsh"):
            with self.subTest(validate_bp=bad_bp):
                bad_m = deepcopy(manifest)
                bad_m["stages"][0]["bundlePath"] = bad_bp
                self._expect("shader_target", validate_prewarm_v2, canonical_v2(bad_m))

        # validate_prewarm_v2 also enforces 127-byte entryPoint limit on Vulkan manifests.
        vk_m = deepcopy(manifest)
        vk_m["target"] = "android"
        vk_m["backendType"] = "Vulkan"
        vk_m["diskCacheHeader"]["backendType"] = "Vulkan"
        long_ep = "e" * 128
        for st in vk_m["stages"]:
            st["bundlePath"] = vk_bpath
        vk_m["stages"][0]["entryPoint"] = long_ep
        vk_m["stages"][0]["variantKey"] = hash_v2([
            "stage", 2, "android", "Vulkan", 1, vk_m["stages"][0]["stage"], long_ep,
            vk_m["stages"][0]["outputOrientation"], vk_m["stages"][0]["request"],
            vk_m["stages"][0]["layoutSha256"],
        ])
        self._expect("shader_stage", validate_prewarm_v2, canonical_v2(vk_m))

    def test_validate_reflection_and_pass_specs_reject_unknown_stage_and_source(self):
        from nova_shader.package_v2 import (
            validate_pass_specs_list,
            validate_prewarm_v2,
            validate_reflection_v2,
        )
        from nova_shader.request import canonical_v2

        refl = self._empty_refl()
        for bad_stage in ("compute", "bogus", 123):
            with self.subTest(bad_stage=bad_stage):
                self._expect(
                    "shader_stage", validate_reflection_v2, refl,
                    stage=bad_stage, target="android", backend_type="Vulkan",
                )

        self._expect("shader_schema", validate_pass_specs_list, [], source="bogus")

        # Non-string diskCacheHeader.backendType fails at schema phase (shader_schema), not shader_target.
        _, _, _, _, _, manifest, _ = self._minimal_package()
        bad_hdr = deepcopy(manifest)
        bad_hdr["diskCacheHeader"]["backendType"] = 123
        self._expect("shader_schema", validate_prewarm_v2, canonical_v2(bad_hdr))

    def test_bool_as_int_collisions_and_malformed_inputs_in_assemble_and_merge(self):
        from nova_shader.package_v2 import (
            assemble_prewarm_v2,
            build_program_record,
            merge_program_reflection,
            validate_fixed_state,
        )

        vs, fs, prog, pipe, use, _, _ = self._minimal_package()

        # Bool-as-int in uses must never be silently swallowed by Python tuple dedup (False == 0).
        bool_use = list(use)
        bool_use[5] = False
        self._expect(
            "shader_schema", assemble_prewarm_v2,
            target="web", backend_type="WebGL2", build_id="bool-use",
            stages=[vs, fs], programs=[prog], pipelines=[pipe], uses=[bool_use, use],
        )

        # Duplicate stage differing only by bool vs int (nvshVersion: True vs 1) must be caught as conflict.
        vs_bool = deepcopy(vs)
        vs_bool["nvshVersion"] = True
        self._expect(
            "shader_stage", assemble_prewarm_v2,
            target="web", backend_type="WebGL2", build_id="bool-stage",
            stages=[vs_bool, vs, fs], programs=[prog], pipelines=[pipe], uses=[use],
        )

        # merge_program_reflection must reject bool vs int mismatch on shared UBO member.
        vs_ubo = {
            "layout": {"inputs": [], "resources": [[0, 0, "buffer", 16, [["v", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]]},
            "blocks": [[0, 0, "U", False]], "pairs": [], "metalBindings": [],
        }
        fs_ubo = deepcopy(vs_ubo)
        fs_ubo["layout"]["resources"][0][4][0][9] = 0  # int 0 instead of bool False
        self._expect(
            "shader_program", merge_program_reflection, vs_ubo, fs_ubo,
            target="web", backend_type="WebGL2",
        )

        # validate_fixed_state must reject bool-as-int in vs_inputs.
        state = {
            "vertexLayout": {
                "buffers": [[0, 4, False]],
                "attributes": [[0, 0, "Float32", 0]],
            },
            "primitive": ["TriangleList", "None", "CounterClockwise"],
            "depthStencil": ["Undefined", False, "Always", False],
            "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
            "sampleCount": 1,
        }
        self._expect("shader_schema", validate_fixed_state, state, vs_inputs=[[0, "f32", True]])

        # build_program_record rejects string link_options="" instead of coercing via list("").
        self._expect(
            "shader_schema", build_program_record, vs, fs,
            target="web", backend_type="WebGL2", link_options="",
        )

    def test_validate_prewarm_bundle_map_type_and_deterministic_order(self):
        from nova_shader.package_v2 import validate_prewarm_v2

        _, _, _, _, _, _, raw = self._minimal_package()
        self._expect("shader_artifact", validate_prewarm_v2, raw, bundle_bytes_by_path=[])
        self._expect(
            "shader_artifact", validate_prewarm_v2, raw,
            bundle_bytes_by_path={"shaders/web/WebGL2/shaders.nvsh": "not-bytes"},
        )

        # Deterministic error regardless of dict insertion order in bundle_bytes_by_path.
        map_a = {
            "shaders/web/WebGL2/z.nvsh": b"not-nvsh",
            "shaders/web/WebGL2/a.nvsh": "not-bytes",
        }
        map_b = {
            "shaders/web/WebGL2/a.nvsh": "not-bytes",
            "shaders/web/WebGL2/z.nvsh": b"not-nvsh",
        }
        err_a = self._expect("shader_artifact", validate_prewarm_v2, raw, bundle_bytes_by_path=map_a)
        err_b = self._expect("shader_artifact", validate_prewarm_v2, raw, bundle_bytes_by_path=map_b)
        self.assertEqual(str(err_a), str(err_b))

    def test_publish_pair_rejects_bad_bundle_name_and_symlinked_dirs(self):
        import os
        import tempfile
        from tempfile import TemporaryDirectory
        from unittest.mock import patch
        from nova_shader.package_v2 import _publish_pair

        temp_base = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-r7-shader-backends" / "pkg"
        temp_base.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(dir=temp_base) as work:
            root = Path(work).resolve()
            dest = root / "shaders" / "web" / "WebGL2"
            for bad_name in ("../escape.nvsh", "pso_prewarm.json", ".nvsh", "sub/a.nvsh"):
                with self.subTest(bad_name=bad_name):
                    self._expect("shader_artifact", _publish_pair, root, dest, bad_name, b"bundle", b"manifest")
            with patch.object(Path, "is_symlink", lambda p: p == dest):
                self._expect("shader_artifact", _publish_pair, root, dest, "shaders.nvsh", b"bundle", b"manifest")

