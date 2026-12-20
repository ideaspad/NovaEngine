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
