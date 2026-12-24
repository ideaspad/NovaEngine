"""N00 / N03-M03 / N03-M05 Metal translation, target locks, compute kernels, and failure paths."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from nova_shader.cross import Cross
from nova_shader.metal import MetalCompiler, read_versions
from nova_shader.metal_bundle import validate_device_library
from nova_shader.reflection import (
    APPLE3_MAX_THREADGROUP_MEMORY_BYTES,
    APPLE3_MAX_THREADS_PER_THREADGROUP,
    reflect,
    reflect_to_unified,
    validate_metal_compute_limits,
)
from nova_shader.request import ROOT, Request, ShaderError, digest, normalize
from nova_shader.toolchain import Toolchain
from test_metal_bundle import library_fixture

LOCK = {"NOVA_IOS_MIN_VERSION": "15.0", "NOVA_MSL_VERSION": "2.4"}


@patch.dict(os.environ, LOCK)
class MetalDriverTests(unittest.TestCase):
    def test_version_fields_and_adr0031_floor(self):
        self.assertEqual(read_versions(), (0x000F0000, 0x00020400))
        os.environ["NOVA_IOS_MIN_VERSION"] = "17.1.5"
        self.assertEqual(read_versions()[0], 0x00110105)
        for key in LOCK:
            for version in ("", " 1.0", "0.1", "65536.0", "1.256", "1.0.256", "2.01", "2.0.beta", "1.0\n"):
                with self.subTest(key=key, version=version), patch.dict(os.environ, {key: version}):
                    with self.assertRaises(ShaderError):
                        read_versions()
        # ADR-0031: reject iOS < 15.0 (iOS 13/14) and MSL < 2.4 or non-zero patch
        for key, bad_ver in (
            ("NOVA_IOS_MIN_VERSION", "13.0"),
            ("NOVA_IOS_MIN_VERSION", "14.9.9"),
            ("NOVA_MSL_VERSION", "2.3"),
            ("NOVA_MSL_VERSION", "2.0"),
            ("NOVA_MSL_VERSION", "2.4.1"),
        ):
            with self.subTest(key=key, bad_ver=bad_ver), patch.dict(os.environ, {key: bad_ver}):
                with self.assertRaises(ShaderError) as err:
                    read_versions()
                self.assertEqual(err.exception.code, "shader_target")

    def test_wrong_stage_or_profile_never_calls_xcode(self):
        compiler = MetalCompiler(None)
        for stage, entry in (("geometry", "main"), ("fragment", ""), ("vertex", "vertexMain"), ("compute", "computeMain")):
            with self.assertRaises(ShaderError):
                compiler.translate_stage(spirv=b"bad", stage=stage, source_entry=entry, reflection={})

    def drive(self, fault, *, stage="vertex", target_entry=None, reflection=None, mtlb=None):
        # Test-only driver doubles exercise command construction and rejection.
        # Neither these bytes nor these tool identities are device evidence.
        compiler = MetalCompiler(None)
        expected_entry = target_entry or ("nova_" + stage)
        refl = reflection if reflection is not None else {"metalBindings": []}
        if mtlb is None:
            kind = {"vertex": 0, "fragment": 1, "compute": 2}[stage]
            mtlb = library_fixture(functions=[(expected_entry, kind)])
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            tool = root / "metal"
            tool.write_bytes(b"test metal")
            invocations = []

            def invoke(argv, *, cwd, **kwargs):
                self.assertEqual(argv[1:3], ["--sdk", "iphoneos"])
                args = argv[3:]
                invocations.append(args)
                if fault == "timeout":
                    raise subprocess.TimeoutExpired(argv, 120)
                if args == ["--find", "metal"]:
                    output = str(tool)
                elif "-o" not in args:
                    output = "fixture version"
                elif fault == "error":
                    return subprocess.CompletedProcess(argv, 1, b"", b"compiler error")
                elif "-c" in args:
                    output = ""
                    self.assertEqual(kwargs["input"], b"source")
                    if fault != "air":
                        (cwd / "stage.air").write_bytes(b"fixture-air")
                else:
                    output = ""
                    self.assertEqual((cwd / "stage.air").read_bytes(), b"fixture-air")
                    if fault != "missing":
                        if fault == "magic":
                            blob = b"bad magic"
                        elif fault == "simulator":
                            blob = library_fixture(platform_byte=0x87)
                        elif fault == "wrong_type":
                            blob = library_fixture(functions=[(expected_entry, 0 if stage == "compute" else 2)])
                        elif fault == "missing_entry":
                            blob = library_fixture(functions=[("other_func", 0)])
                        else:
                            blob = mtlb
                        (cwd / "stage.metallib").write_bytes(blob)
                return subprocess.CompletedProcess(argv, 0, output.encode(), b"")

            with (patch.object(compiler, "translate_stage", return_value=(b"source", expected_entry)),
                  patch("nova_shader.metal.shutil.which", return_value=None if fault == "xcrun" else str(tool)),
                  patch("nova_shader.metal.subprocess.run", side_effect=invoke)):
                result = compiler.compile_stage(
                    spirv=b"spirv", stage=stage, source_entry=stage + "Main",
                    reflection=refl, directory=root, target_entry=target_entry,
                )
            self.assertIsNone(fault)
            payload, entry, tools, options = result
            self.assertEqual((payload, entry), (mtlb, expected_entry))
            self.assertEqual(invocations[-2:], [
                ["metal", "-std=ios-metal2.4", "-mios-version-min=15.0", "-c", "-x", "metal", "-", "-o", "stage.air"],
                ["metal", "-mios-version-min=15.0", "stage.air", "-o", "stage.metallib"],
            ])
            self.assertIn(["xcrun", ["--sdk", "iphoneos", "metal", "-mios-version-min=15.0"]], options)
            self.assertNotIn(str(root), repr((tools, options)))
            receipt = json.loads(next(root.glob("metal-*.json")).read_bytes())
            self.assertEqual(receipt["library"], digest(payload))
            for name in ("spirv", "air", "msl"):
                self.assertIn(receipt[name], repr(options))
            self.assertNotIn(digest(payload), repr(options))
            return options

    def test_driver_records_device_compiler_and_intermediates(self):
        self.drive(None)
        cs_mtlb = library_fixture(functions=[("nova_cs_age", 2)])
        cs_opts = self.drive(
            None, stage="compute", target_entry="nova_cs_age",
            reflection={"metalBindings": [[0, 0, 0, "buffer", 0]], "workgroupSize": [64, 1, 1]},
            mtlb=cs_mtlb,
        )
        self.assertIn("[64,1,1]", cs_opts[0][1])

    def test_driver_fails_closed(self):
        for fault in ("xcrun", "timeout", "error", "air", "missing", "magic", "simulator", "wrong_type", "missing_entry"):
            with self.subTest(fault=fault), self.assertRaises(ShaderError):
                self.drive(fault, stage="compute" if fault in ("wrong_type", "missing_entry") else "vertex")

    def test_metal_compute_reflection_threadgroup_and_conflict_bounds(self):
        # Apple3 boundary: 512 threads, 16384 B threadgroup memory
        self.assertEqual(
            validate_metal_compute_limits([64, 8, 1], APPLE3_MAX_THREADGROUP_MEMORY_BYTES,
                                          max_threads_per_threadgroup=APPLE3_MAX_THREADS_PER_THREADGROUP,
                                          max_threadgroup_memory_bytes=APPLE3_MAX_THREADGROUP_MEMORY_BYTES),
            [64, 8, 1],
        )
        with self.assertRaises(ShaderError):
            validate_metal_compute_limits([513, 1, 1], 0,
                                          max_threads_per_threadgroup=APPLE3_MAX_THREADS_PER_THREADGROUP)
        with self.assertRaises(ShaderError):
            validate_metal_compute_limits([64, 1, 1], APPLE3_MAX_THREADGROUP_MEMORY_BYTES + 1,
                                          max_threadgroup_memory_bytes=APPLE3_MAX_THREADGROUP_MEMORY_BYTES)

        # StorageTexture sets StorageTexture capability without falsely setting StorageBuffer;
        # physicalSlot aligns with Metal argument table index.
        legacy = {
            "stage": "compute",
            "request": {"source": "stex.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "workgroupSize": [8, 8, 1],
            "sharedMemoryBytes": 0,
            "groups": [
                {"group": 0, "entries": [
                    {"binding": 0, "name": "outTex", "type": "StorageTexture", "count": 1, "visibility": 4},
                    {"binding": 1, "name": "inTex", "type": "SampledTexture", "count": 1, "visibility": 4},
                ]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        uni = reflect_to_unified(legacy, target="ios", backend_type="Metal")
        self.assertEqual(uni["requiredCapabilities"], ["Compute", "StorageTexture"])
        self.assertEqual(uni["metalBindings"], [[0, 0, 0, "texture", 0], [0, 1, 0, "texture", 1]])
        self.assertEqual([b["physicalSlot"] for b in uni["bindings"]], [0, 1])

        # Duplicate (group, binding) rejected in reflect_to_unified
        dup = {
            **legacy,
            "groups": [
                {"group": 0, "entries": [
                    {"binding": 0, "name": "a", "type": "StorageTexture", "count": 1, "visibility": 4},
                    {"binding": 0, "name": "b", "type": "SampledTexture", "count": 1, "visibility": 4},
                ]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        with self.assertRaisesRegex(ShaderError, "duplicate"):
            reflect_to_unified(dup, target="ios", backend_type="Metal")

        # Writable storage rejected in vertex/fragment reflection
        bad_vs = {
            "stage": "vertex",
            "request": {"source": "bad_vs.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "groups": [
                {"group": 0, "entries": [
                    {"binding": 0, "name": "rwBuf", "type": "StorageBuffer", "count": 1,
                     "visibility": 1, "blockSize": 16, "elementStride": 16, "alignment": 16,
                     "members": [{"name": "x", "type": "uint", "offset": 0, "size": 4,
                                  "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}]},
                ]},
                {"group": 1, "entries": []}, {"group": 2, "entries": []}, {"group": 3, "entries": []},
            ],
        }
        with self.assertRaisesRegex(ShaderError, "compute"):
            reflect_to_unified(bad_vs, target="ios", backend_type="Metal")

    @unittest.skipUnless(sys.platform == "darwin", "requires Xcode Metal (MAC-HANDOFF-REQUIRED)")
    def test_linked_device_and_simulator_targets(self):
        if subprocess.run(["xcrun", "--sdk", "iphoneos", "metal", "--version"], capture_output=True).returncode:
            self.skipTest("iPhoneOS Metal toolchain unavailable")
        source = b"#include <metal_stdlib>\nvertex metal::float4 nova_vertex() {return metal::float4(0);}"
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            # Supply MSL directly so the Apple compiler and linker are tested even without Slang.
            for ios, msl in (("15.0", "2.4"), ("16.0", "3.0")):
                with self.subTest(ios=ios, msl=msl), patch.dict(
                        os.environ, NOVA_IOS_MIN_VERSION=ios, NOVA_MSL_VERSION=msl):
                    compiler = MetalCompiler(None)
                    with patch.object(compiler, "translate_stage", return_value=(source, "nova_vertex")):
                        args = dict(spirv=b"input", stage="vertex", source_entry="vertexMain",
                                    reflection={"metalBindings": []}, directory=folder)
                        result = compiler.compile_stage(**args)
                        self.assertEqual(result, compiler.compile_stage(**args))
                        payload = result[0]
                    validate_device_library(payload, *read_versions())
                    with self.assertRaises(ShaderError):
                        validate_device_library(payload, 17 << 16, compiler.msl_version)
                    with self.assertRaises(ShaderError):
                        validate_device_library(payload, compiler.min_ios, 2 << 16 | 3 << 8)
            (folder / "sim.metal").write_bytes(source)
            subprocess.run(["xcrun", "--sdk", "iphonesimulator", "metal", "-std=ios-metal2.4",
                            "-mios-simulator-version-min=15.0", "sim.metal", "-o", "sim.metallib"],
                           cwd=folder, check=True, capture_output=True)
            with self.assertRaises(ShaderError):
                validate_device_library((folder / "sim.metallib").read_bytes(), *read_versions())


@unittest.skipUnless(Toolchain.probe()["available"], "requires Slang and SPIRV-Cross")
class MetalTranslationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tools = Toolchain()

    @patch.dict(os.environ, LOCK)
    def test_real_builtin_stages_and_reserved_indices(self):
        compiler = MetalCompiler(self.tools)
        source = ROOT / "engine/runtime_2d/shaders"
        for name, slots in (("mesh2d_vert", 1), ("quad2d_inst", 4)):
            for stage in ("vertex", "fragment"):
                with self.subTest(name=name, stage=stage), tempfile.TemporaryDirectory() as work:
                    entry = stage + "Main"
                    req = Request("test." + name, name + ".slang", entry, stage, profiles=("spirv13",))
                    spirv, _ = self.tools.compile(normalize(req, source), Path(work))
                    rows = [[1, 0, 0, "buffer", 2]] if stage == "vertex" else [
                        [0, i + offset, 0, kind, i]
                        for kind, offset in (("texture", 0), ("sampler", slots)) for i in range(slots)]
                    args = dict(spirv=spirv, stage=stage, source_entry=entry, reflection={"metalBindings": rows})
                    msl, actual = compiler.translate_stage(**args)
                    self.assertEqual(actual, "nova_" + stage)
                    self.assertEqual((msl, actual), compiler.translate_stage(**args))
                    for _, _, _, kind, index in rows:
                        self.assertIn(f"[[{kind}({index})]]".encode(), msl)
                    with self.assertRaises(ShaderError):
                        compiler.translate_stage(**dict(args, source_entry="wrong"))
                    rows[0][-1] = 0 if stage == "vertex" else 1
                    with self.assertRaises(ShaderError):
                        compiler.translate_stage(**args)

    @patch.dict(os.environ, LOCK)
    def test_real_compute_kernels_slang_to_msl24_and_reflection(self):
        compiler = MetalCompiler(self.tools)
        # 1. Simple compute fixture (tools/shader_compiler/fixtures/compute.slang)
        with tempfile.TemporaryDirectory() as work:
            req = normalize(Request("test.cs", "tools/shader_compiler/fixtures/compute.slang",
                                    "computeMain", "compute", profiles=("spirv13",)), ROOT)
            spirv, raw = self.tools.compile(req, Path(work))
            with Cross(self.tools.dll, spirv, req) as cross:
                legacy = reflect(req, raw, cross)
                legacy["request"] = req.spec
            uni = reflect_to_unified(legacy, target="ios", backend_type="Metal")
            self.assertEqual(uni["workgroupSize"], [8, 1, 1])
            self.assertEqual(uni["metalBindings"], [[3, 3, 0, "buffer", 0]])
            self.assertEqual(uni["bindings"][0]["physicalSlot"], 0)
            msl, target = compiler.translate_stage(
                spirv=spirv, stage="compute", source_entry="computeMain", reflection=uni,
            )
            self.assertEqual(target, "nova_compute")
            self.assertIn(b"kernel void nova_compute(", msl)
            self.assertIn(b"[[buffer(0)]]", msl)
            # Determinism
            self.assertEqual((msl, target), compiler.translate_stage(
                spirv=spirv, stage="compute", source_entry="computeMain", reflection=uni,
            ))
            # Failure: mismatched workgroupSize rejected
            bad_wg = dict(uni, workgroupSize=[64, 1, 1])
            with self.assertRaisesRegex(ShaderError, "workgroupSize"):
                compiler.translate_stage(spirv=spirv, stage="compute", source_entry="computeMain", reflection=bad_wg)
            # Failure: storage RO/RW access mismatch rejected
            bad_access = {
                **uni,
                "layout": {"inputs": [], "resources": [[3, 3, "storage_buffer_ro", 4, uni["layout"]["resources"][0][4]]]},
            }
            with self.assertRaisesRegex(ShaderError, "storage access"):
                compiler.translate_stage(spirv=spirv, stage="compute", source_entry="computeMain", reflection=bad_access)

        # 2. All 8 real production P19/P24 particle compute kernels
        kernels = (
            ("cs_age_and_mark", [64, 1, 1], 4),
            ("cs_prefix_scan_local", [64, 1, 1], 5),
            ("cs_prefix_scan_blocks", [64, 1, 1], 2),
            ("cs_prefix_add_back", [64, 1, 1], 3),
            ("cs_stable_compact", [64, 1, 1], 6),
            ("cs_normal_emit", [64, 1, 1], 5),
            ("cs_write_indirect_args", [1, 1, 1], 4),
            ("cs_write_drain_summary", [1, 1, 1], 3),
        )
        t0 = time.perf_counter()
        for entry, expected_wg, expected_bufs in kernels:
            with self.subTest(kernel=entry), tempfile.TemporaryDirectory() as work:
                req = normalize(Request(
                    "vfx." + entry,
                    "engine/vfx/compute/shaders/particle_compute_kernels.slang",
                    entry, "compute", profiles=("spirv13",),
                ), ROOT)
                spirv, raw = self.tools.compile(req, Path(work))
                with Cross(self.tools.dll, spirv, req) as cross:
                    legacy = reflect(req, raw, cross)
                    legacy["request"] = req.spec
                uni = reflect_to_unified(legacy, target="ios", backend_type="Metal")
                self.assertEqual(uni["workgroupSize"], expected_wg)
                self.assertEqual(len(uni["metalBindings"]), expected_bufs)
                self.assertEqual([row[4] for row in uni["metalBindings"]], list(range(expected_bufs)))
                self.assertEqual(uni["requiredCapabilities"], ["Compute", "StorageBuffer"])
                msl, target = compiler.translate_stage(
                    spirv=spirv, stage="compute", source_entry=entry, reflection=uni,
                    target_entry="nova_" + entry,
                )
                self.assertEqual(target, "nova_" + entry)
                self.assertIn(f"kernel void nova_{entry}(".encode(), msl)
                for i in range(expected_bufs):
                    self.assertIn(f"[[buffer({i})]]".encode(), msl)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        self.assertLess(elapsed_ms, 120000.0)

    @patch.dict(os.environ, LOCK)
    def test_real_vs_readonly_storage_buffer_and_recovery_from_invalid_compute_shader(self):
        compiler = MetalCompiler(self.tools)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            # 1. Vertex stage consuming UBO + ReadOnlyStorageBuffer (P18 particle draw consumer)
            vs_src = (
                "struct Frame { float4 vp; };\n"
                "struct VsIn { float2 pos : POSITION; uint particleIdx : TEXCOORD0; };\n"
                "[[vk::binding(0, 0)]] ConstantBuffer<Frame> uFrame;\n"
                "[[vk::binding(1, 0)]] StructuredBuffer<float4> bParticles;\n"
                "[shader(\"vertex\")]\n"
                "float4 vertexMain(VsIn input) : SV_Position {\n"
                "    return bParticles[input.particleIdx] + float4(input.pos, 0.0, 0.0) + uFrame.vp;\n"
                "}\n"
            )
            (root / "vs_ro.slang").write_text(vs_src, encoding="utf-8")
            req_vs = normalize(Request("test.vs_ro", "vs_ro.slang", "vertexMain", "vertex", profiles=("spirv13",)), root)
            spirv_vs, raw_vs = self.tools.compile(req_vs, root / "build_vs")
            with Cross(self.tools.dll, spirv_vs, req_vs) as cross:
                leg_vs = reflect(req_vs, raw_vs, cross)
                leg_vs["request"] = req_vs.spec
            uni_vs = reflect_to_unified(leg_vs, target="ios", backend_type="Metal")
            self.assertEqual(uni_vs["metalBindings"], [[0, 0, 0, "buffer", 2], [0, 1, 0, "buffer", 3]])
            msl_vs, target_vs = compiler.translate_stage(
                spirv=spirv_vs, stage="vertex", source_entry="vertexMain", reflection=uni_vs,
            )
            self.assertEqual(target_vs, "nova_vertex")
            self.assertIn(b"[[buffer(2)]]", msl_vs)
            self.assertIn(b"[[buffer(3)]]", msl_vs)

            # 2. Failure -> Recovery: start with bad workgroup > 1024, then fix and recompile deterministically
            bad_cs = (
                "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> outBuf;\n"
                "[shader(\"compute\")]\n"
                "[numthreads(64, 32, 1)]\n"
                "void badMain(uint3 id : SV_DispatchThreadID) { outBuf[id.x] = id.x; }\n"
            )
            (root / "recover.slang").write_text(bad_cs, encoding="utf-8")
            req_bad = normalize(Request("test.rec", "recover.slang", "badMain", "compute", profiles=("spirv13",)), root)
            (root / "build_bad").mkdir()
            spirv_bad, raw_bad = self.tools.compile(req_bad, root / "build_bad")
            with self.assertRaisesRegex(ShaderError, "workgroupSize"):
                with Cross(self.tools.dll, spirv_bad, req_bad) as cross:
                    reflect(req_bad, raw_bad, cross)
            with self.assertRaisesRegex(ShaderError, "threadgroup"):
                compiler.translate_stage(
                    spirv=spirv_bad, stage="compute", source_entry="badMain",
                    reflection={"metalBindings": [[0, 0, 0, "buffer", 0]]},
                )

            # Recover: fix numthreads to (64, 1, 1) and add RO+RW buffers + storage texture
            good_cs = (
                "[[vk::binding(0, 0)]] StructuredBuffer<uint> inBuf;\n"
                "[[vk::binding(1, 0)]] RWStructuredBuffer<uint> outBuf;\n"
                "[[vk::binding(2, 0)]] RWTexture2D<float4> outTex;\n"
                "[shader(\"compute\")]\n"
                "[numthreads(64, 1, 1)]\n"
                "void goodMain(uint3 id : SV_DispatchThreadID) {\n"
                "    outBuf[id.x] = inBuf[id.x] + 1u;\n"
                "    outTex[id.xy] = float4(1.0, 0.0, 0.0, 1.0);\n"
                "}\n"
            )
            (root / "recover.slang").write_text(good_cs, encoding="utf-8")
            req_good = normalize(Request("test.rec", "recover.slang", "goodMain", "compute", profiles=("spirv13",)), root)
            (root / "build_good").mkdir()
            spirv_good, raw_good = self.tools.compile(req_good, root / "build_good")
            with Cross(self.tools.dll, spirv_good, req_good) as cross:
                leg_good = reflect(req_good, raw_good, cross)
                leg_good["request"] = req_good.spec
            uni_good = reflect_to_unified(leg_good, target="ios", backend_type="Metal")
            self.assertEqual(uni_good["workgroupSize"], [64, 1, 1])
            self.assertEqual(uni_good["requiredCapabilities"], ["Compute", "StorageBuffer", "StorageTexture"])
            self.assertEqual(uni_good["metalBindings"], [
                [0, 0, 0, "buffer", 0], [0, 1, 0, "buffer", 1], [0, 2, 0, "texture", 0],
            ])
            msl_1, t1 = compiler.translate_stage(
                spirv=spirv_good, stage="compute", source_entry="goodMain", reflection=uni_good,
            )
            msl_2, t2 = compiler.translate_stage(
                spirv=spirv_good, stage="compute", source_entry="goodMain", reflection=uni_good,
            )
            self.assertEqual((msl_1, t1), (msl_2, t2))
            self.assertIn(b"kernel void nova_compute(", msl_1)
            self.assertIn(b"[[buffer(0)]]", msl_1)
            self.assertIn(b"[[buffer(1)]]", msl_1)
            self.assertIn(b"[[texture(0)]]", msl_1)


class _FakeCrossForReflect:
    """Minimal pure-Python Cross stand-in for synthetic reflection tests."""
    def __init__(self, size_map=None):
        self._size_map = size_map or {}

    def compiler(self):
        return object()

    def sizes(self, _compiler, type_key, length):
        if type_key in self._size_map:
            vals = self._size_map[type_key]
            if len(vals) != length:
                raise AssertionError(f"size_map mismatch for {type_key}")
            return iter(vals)
        return iter([16] * length)


def _valid_raw_reflect(stage="vertex"):
    mode = {"vertex": "vert", "fragment": "frag", "compute": "comp"}[stage]
    entry = {"name": "main", "mode": mode}
    if stage == "compute":
        entry["workgroup_size"] = [8, 8, 1]
    return {
        "entryPoints": [entry],
        "types": {
            "_10": {
                "name": "Params",
                "members": [
                    {"name": "mvp", "type": "vec4", "offset": 0},
                ],
            },
        },
        "ubos": [
            {"type": "_10", "name": "uParams", "block_size": 16, "set": 0, "binding": 0},
        ],
        "inputs": [{"type": "vec4", "name": "inPos", "location": 0}] if stage == "vertex" else [],
        "outputs": [],
    }


def _valid_legacy_reflect(stage="vertex"):
    return {
        "stage": stage,
        "request": {"source": "synthetic.slang"},
        "pushConstants": [],
        "vertexLayout": {
            "attributes": [{"location": 0, "type": "vec4"}] if stage == "vertex" else [],
            "buffers": [],
        },
        "groups": [
            {"group": 0, "entries": [
                {
                    "binding": 0, "name": "Params", "type": "UniformBuffer", "count": 1,
                    "visibility": 1 if stage == "vertex" else 2, "blockSize": 16,
                    "members": [
                        {"name": "color", "type": "vec4", "offset": 0, "size": 16,
                         "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False},
                    ],
                },
            ]},
            {"group": 1, "entries": []},
            {"group": 2, "entries": []},
            {"group": 3, "entries": []},
        ],
        "combinedSamplerPairs": [],
        "backendBindingRemap": {
            "uniformBlocks": [{"group": 0, "binding": 0, "block": "NovaBlock_0_0", "uniformBlock": 0}],
            "combinedSamplers": [],
        },
    }


def _make_mock_cdll():
    import ctypes as ct

    class _Fn:
        def __init__(self, impl=None):
            self.argtypes = None
            self.restype = None
            self._impl = impl or (lambda *args: 0)

        def __call__(self, *args):
            return self._impl(*args)

    class _MockLib:
        def __init__(self):
            self.destroy_calls = []
            self.last_error = b"mock error"
            self.create_status = 0
            self.create_handle = 0x1234
            self.compile_bytes = b"#version 300 es\nvoid main() {}\n"
            self.res_list = None
            self.res_count = 0
            self.pair_list = None
            self.pair_count = 0

            def _create(out_ctx):
                if self.create_handle is not None:
                    out_ctx._obj.value = self.create_handle
                return self.create_status

            def _destroy(ctx):
                self.destroy_calls.append(ctx.value if isinstance(ctx, ct.c_void_p) else ctx)

            def _get_res(_res, _kind, out_ptr, out_cnt):
                if self.res_list is not None:
                    ct.cast(ct.byref(out_ptr._obj), ct.POINTER(ct.c_void_p))[0] = ct.addressof(self.res_list)
                out_cnt._obj.value = self.res_count
                return 0

            def _get_pairs(_comp, out_ptr, out_cnt):
                if self.pair_list is not None:
                    ct.cast(ct.byref(out_ptr._obj), ct.POINTER(ct.c_void_p))[0] = ct.addressof(self.pair_list)
                out_cnt._obj.value = self.pair_count
                return 0

            def _compile(_comp, out_str):
                out_str._obj.value = self.compile_bytes
                return 0

            self.spvc_context_create = _Fn(_create)
            self.spvc_context_destroy = _Fn(_destroy)
            self.spvc_context_get_last_error_string = _Fn(lambda _ctx: self.last_error)
            self.spvc_context_parse_spirv = _Fn(lambda _c, _w, _n, out: (setattr(out._obj, "value", 0x10), 0)[1])
            self.spvc_context_create_compiler = _Fn(lambda _c, _b, _i, _m, out: (setattr(out._obj, "value", 0x20), 0)[1])
            self.spvc_compiler_create_compiler_options = _Fn(lambda _c, out: (setattr(out._obj, "value", 0x30), 0)[1])
            self.spvc_compiler_options_set_uint = _Fn()
            self.spvc_compiler_options_set_bool = _Fn()
            self.spvc_compiler_install_compiler_options = _Fn()
            self.spvc_compiler_get_type_handle = _Fn(lambda _c, _id: 0x40)
            self.spvc_compiler_get_declared_struct_member_size = _Fn(lambda _c, _h, _i, out: (setattr(out._obj, "value", 16), 0)[1])
            self.spvc_compiler_create_shader_resources = _Fn(lambda _c, out: (setattr(out._obj, "value", 0x50), 0)[1])
            self.spvc_resources_get_resource_list_for_type = _Fn(_get_res)
            self.spvc_compiler_build_combined_image_samplers = _Fn()
            self.spvc_compiler_get_combined_image_samplers = _Fn(_get_pairs)
            self.spvc_compiler_get_decoration = _Fn(lambda _c, _r, _d: 0)
            self.spvc_compiler_set_name = _Fn()
            self.spvc_compiler_compile = _Fn(_compile)

    return _MockLib()


class ReflectionHardeningTests(unittest.TestCase):
    def _req(self, stage="vertex"):
        from types import SimpleNamespace
        return SimpleNamespace(
            stage=stage,
            source="synthetic.slang",
            spec={"entry": "main", "surface": "screen", "stage": stage},
        )

    def test_reflect_malformed_json_and_missing_keys_fail_closed(self):
        cross = _FakeCrossForReflect()
        req = self._req("vertex")
        bad_payloads = [
            None,
            [],
            "not-a-dict",
            {},  # missing entryPoints
            {"entryPoints": []},
            {"entryPoints": "main"},
            {"entryPoints": ["not-a-dict"]},
            {**_valid_raw_reflect(), "types": []},
            {**_valid_raw_reflect(), "ubos": {}},
            {**_valid_raw_reflect(), "ubos": ["not-a-dict"]},
            {**_valid_raw_reflect(), "ubos": [{"name": "u", "type": "_10", "block_size": 16}]},
            {**_valid_raw_reflect(), "ubos": [{"set": 0, "binding": 0, "type": "_10", "block_size": 16}]},
            {**_valid_raw_reflect(), "ubos": [{"set": 0, "binding": 0, "name": "u", "type": "_10"}]},
            {**_valid_raw_reflect(), "ubos": [{"set": 0, "binding": 0, "name": "u", "type": "_missing", "block_size": 16}]},
            {**_valid_raw_reflect(), "types": {"_10": "not-a-dict"}},
            {**_valid_raw_reflect(), "types": {"_10": {"name": "P", "members": "not-a-list"}}},
            {**_valid_raw_reflect(), "types": {"_10": {"name": "P", "members": [{"name": "a", "type": "vec4"}]}}},
            {**_valid_raw_reflect(), "inputs": "not-a-list"},
            {**_valid_raw_reflect(), "outputs": "not-a-list"},
            {**_valid_raw_reflect(), "outputs": [{"location": 0}]},  # missing type
            {**_valid_raw_reflect(), "push_constants": {}},
            {**_valid_raw_reflect(), "push_constants": [{"name": "pc", "type": "_empty"}],
             "types": {**_valid_raw_reflect()["types"], "_empty": {"name": "Empty", "members": []}}},
        ]
        for idx, payload in enumerate(bad_payloads):
            with self.subTest(idx=idx):
                with self.assertRaises(ShaderError):
                    reflect(req, payload, cross)

        # Compute spec constant flags non-list
        bad_comp = _valid_raw_reflect("compute")
        bad_comp["entryPoints"][0]["workgroup_size_is_spec_constant_id"] = True
        with self.assertRaises(ShaderError):
            reflect(self._req("compute"), bad_comp, cross)

        # Unknown stage
        bad_stage_req = self._req("vertex")
        bad_stage_req.stage = "geometry"
        with self.assertRaises(ShaderError):
            reflect(bad_stage_req, _valid_raw_reflect(), cross)

    def test_reflect_rejects_bool_as_int_and_bad_types(self):
        cross = _FakeCrossForReflect()
        req = self._req("vertex")
        cases = [
            ("bool_set", {**_valid_raw_reflect(), "ubos": [
                {"type": "_10", "name": "u", "block_size": 16, "set": True, "binding": 0}]}),
            ("bool_binding", {**_valid_raw_reflect(), "ubos": [
                {"type": "_10", "name": "u", "block_size": 16, "set": 0, "binding": False}]}),
            ("float_set", {**_valid_raw_reflect(), "ubos": [
                {"type": "_10", "name": "u", "block_size": 16, "set": 0.5, "binding": 0}]}),
            ("bool_block_size", {**_valid_raw_reflect(), "ubos": [
                {"type": "_10", "name": "u", "block_size": True, "set": 0, "binding": 0}]}),
            ("bool_offset", {**_valid_raw_reflect(), "types": {
                "_10": {"name": "P", "members": [{"name": "a", "type": "vec4", "offset": False}]}}}),
            ("bool_array_stride", {**_valid_raw_reflect(), "types": {
                "_10": {"name": "P", "members": [{"name": "a", "type": "vec4", "offset": 0, "array_stride": True}]}}}),
            ("str_row_major", {**_valid_raw_reflect(), "types": {
                "_10": {"name": "P", "members": [{"name": "a", "type": "vec4", "offset": 0, "row_major": "false"}]}}}),
            ("str_readonly", {**_valid_raw_reflect(), "ssbos": [
                {"type": "_10", "name": "s", "block_size": 16, "set": 1, "binding": 0, "readonly": "true"}]}),
            ("bool_output_loc", {**_valid_raw_reflect(), "outputs": [
                {"type": "vec4", "name": "o", "location": True}]}),
            ("bool_member_array", {**_valid_raw_reflect(), "types": {
                "_10": {"name": "P", "members": [{"name": "a", "type": "vec4", "offset": 0, "array": [True]}]}}}),
        ]
        for label, payload in cases:
            with self.subTest(label=label):
                with self.assertRaises(ShaderError):
                    reflect(req, payload, cross)

    def test_reflect_descriptor_array_bounds_and_literal_flags(self):
        cross = _FakeCrossForReflect()
        req = self._req("fragment")
        cases = [
            ("missing_literal_flag", {"array": [4]}),
            ("non_list_literal_flag", {"array": [2], "array_size_is_literal": True}),
            ("non_bool_literal_flag", {"array": [2], "array_size_is_literal": [1]}),
            ("wrong_len_literal_flag", {"array": [2], "array_size_is_literal": [True, True]}),
            ("false_literal_flag", {"array": [2], "array_size_is_literal": [False]}),
            ("bool_dim", {"array": [True], "array_size_is_literal": [True]}),
            ("non_list_array", {"array": 2, "array_size_is_literal": [True]}),
            ("zero_dim", {"array": [0], "array_size_is_literal": [True]}),
            ("over_limit_dim", {"array": [17], "array_size_is_literal": [True]}),
        ]
        for label, extra in cases:
            raw = _valid_raw_reflect("fragment")
            raw["separate_images"] = [
                {"type": "sampler2D", "name": "tex", "set": 1, "binding": 0, **extra},
            ]
            with self.subTest(label=label):
                with self.assertRaises(ShaderError):
                    reflect(req, raw, cross)

    def test_reflect_binding_collisions_and_out_of_range_slots(self):
        cross = _FakeCrossForReflect()
        req = self._req("vertex")
        # Same (set, binding) different kind
        raw_diff = _valid_raw_reflect("vertex")
        raw_diff["separate_images"] = [{"type": "texture2D", "name": "tex", "set": 0, "binding": 0}]
        with self.assertRaises(ShaderError):
            reflect(req, raw_diff, cross)
        # Same (set, binding) same kind
        raw_same = _valid_raw_reflect("vertex")
        raw_same["ubos"].append({"type": "_10", "name": "u2", "block_size": 16, "set": 0, "binding": 0})
        with self.assertRaises(ShaderError):
            reflect(req, raw_same, cross)
        # Out-of-range stageInterface output location & duplicate output location
        for bad_outputs in (
            [{"type": "vec4", "location": 16}],
            [{"type": "vec4", "location": -1}],
            [{"type": "vec4", "location": 0}, {"type": "vec2", "location": 0}],
        ):
            raw_out = {**_valid_raw_reflect("vertex"), "outputs": bad_outputs}
            with self.subTest(bad_outputs=bad_outputs):
                with self.assertRaises(ShaderError):
                    reflect(req, raw_out, cross)

    def test_reflect_struct_member_size_offset_overflow_and_bounds(self):
        req = self._req("vertex")
        cases = [
            ("ubo_zero_block", 0, 0, 16),
            ("ubo_u32_overflow_block", 0x100000000, 0, 16),
            ("member_exceeds_block", 16, 8, 16),
            ("member_offset_size_u32_overflow", 0xFFFFFFFF, 0xFFFFFFF0, 32),
            ("negative_offset", 32, -4, 16),
        ]
        for label, block_size, offset, size in cases:
            raw = _valid_raw_reflect("vertex")
            raw["ubos"][0]["block_size"] = block_size
            raw["types"]["_10"]["members"][0]["offset"] = offset
            with self.subTest(label=label):
                with self.assertRaises(ShaderError):
                    reflect(req, raw, _FakeCrossForReflect({"_10": [size]}))

    def test_reflect_deterministic_ordering(self):
        cross = _FakeCrossForReflect({"_10": [16], "_20": [16], "_30": [16]})
        req = self._req("vertex")
        raw_a = {
            "entryPoints": [{"name": "main", "mode": "vert"}],
            "types": {
                "_10": {"name": "A", "members": [{"name": "a", "type": "vec4", "offset": 0}]},
                "_20": {"name": "P0", "members": [{"name": "x", "type": "vec4", "offset": 0}]},
                "_30": {"name": "P1", "members": [{"name": "y", "type": "vec4", "offset": 16}]},
            },
            "ubos": [
                {"type": "_10", "name": "u1", "block_size": 16, "set": 1, "binding": 2},
                {"type": "_10", "name": "u0", "block_size": 16, "set": 0, "binding": 0},
            ],
            "push_constants": [
                {"name": "pcB", "type": "_30"},
                {"name": "pcA", "type": "_20"},
            ],
            "inputs": [
                {"type": "vec2", "location": 2},
                {"type": "vec4", "location": 0},
            ],
            "outputs": [
                {"type": "vec2", "location": 3},
                {"type": "vec4", "location": 1},
            ],
        }
        raw_b = {
            **raw_a,
            "ubos": list(reversed(raw_a["ubos"])),
            "push_constants": list(reversed(raw_a["push_constants"])),
            "inputs": list(reversed(raw_a["inputs"])),
            "outputs": list(reversed(raw_a["outputs"])),
        }
        res_a = reflect(req, raw_a, cross)
        res_b = reflect(req, raw_b, cross)
        self.assertEqual(res_a, res_b)
        self.assertEqual(res_a["layoutSha256"], res_b["layoutSha256"])

    def test_attributes_rejects_malformed_and_bool_locations(self):
        from nova_shader.reflection import attributes

        bad_inputs = [
            None,
            "not-a-list",
            ["not-a-dict"],
            [{"location": 0}],  # missing type
            [{"location": 0, "type": ["vec4"]}],  # unhashable type
            [{"location": True, "type": "vec4"}],
            [{"location": False, "type": "vec4"}],
            [{"location": 1.5, "type": "vec4"}],
            [{"location": "0", "type": "vec4"}],
            [{"location": -1, "type": "vec4"}],
            [{"location": 16, "type": "vec4"}],
        ]
        for idx, bad in enumerate(bad_inputs):
            with self.subTest(idx=idx, bad=bad):
                with self.assertRaises(ShaderError):
                    attributes(bad, "synthetic.vert")

    def test_flatten_v2_members_overflow_overlap_duplicates_and_bad_types(self):
        from nova_shader.reflection import _flatten_v2_members

        cases = [
            ("non_list", "bad"),
            ("non_dict_member", ["bad"]),
            ("missing_offset", [{"name": "a", "type": "vec4", "size": 16}]),
            ("unhashable_type", [{"name": "a", "type": ["vec4"], "offset": 0, "size": 16}]),
            ("bool_offset", [{"name": "a", "type": "vec4", "offset": False, "size": 16}]),
            ("bool_size", [{"name": "a", "type": "vec4", "offset": 0, "size": True}]),
            ("str_row_major", [{"name": "m", "type": "mat4", "offset": 0, "size": 64, "matrixStride": 16, "rowMajor": "false"}]),
            ("zero_size", [{"name": "a", "type": "vec4", "offset": 0, "size": 0}]),
            ("undersized_vec4", [{"name": "a", "type": "vec4", "offset": 0, "size": 8}]),
            ("u32_offset_size_overflow", [{"name": "a", "type": "vec4", "offset": 0xFFFFFFF8, "size": 16}]),
            ("prim_array_count_overflow", [{"name": "a", "type": "vec4", "offset": 0, "size": 16,
                                            "array": [0x10000, 0x10000], "arrayStride": 16}]),
            ("struct_array_offset_overflow", [{"name": "s", "type": "S", "offset": 0xFFFFFFF0, "size": 32,
                                               "array": [2], "arrayStride": 32,
                                               "members": [{"name": "x", "type": "vec4", "offset": 0, "size": 16}]}]),
            ("small_array_stride", [{"name": "a", "type": "vec4", "offset": 0, "size": 32,
                                     "array": [2], "arrayStride": 8}]),
            ("small_matrix_stride", [{"name": "m", "type": "mat4", "offset": 0, "size": 64,
                                      "matrixStride": 8, "rowMajor": False}]),
            ("duplicate_names", [
                {"name": "x", "type": "vec4", "offset": 0, "size": 16},
                {"name": "x", "type": "vec4", "offset": 16, "size": 16},
            ]),
            ("overlapping_members", [
                {"name": "a", "type": "vec4", "offset": 0, "size": 16},
                {"name": "b", "type": "vec4", "offset": 8, "size": 16},
            ]),
            ("non_list_nested", [{"name": "s", "type": "S", "offset": 0, "size": 16, "members": True}]),
        ]
        for label, members_list in cases:
            with self.subTest(label=label):
                with self.assertRaises(ShaderError):
                    _flatten_v2_members(members_list, source="synthetic.slang")

    def test_reflect_to_v2_and_unified_slot_collisions_bounds_and_malformed(self):
        from nova_shader.reflection import reflect_to_v2

        # 1. reflect_to_v2 duplicate (group, binding) same & different kind
        dup_diff = _valid_legacy_reflect("fragment")
        dup_diff["groups"][0]["entries"].append(
            {"binding": 0, "name": "tex", "type": "SampledTexture", "count": 1, "visibility": 2}
        )
        with self.assertRaises(ShaderError):
            reflect_to_v2(dup_diff, target="android", backend_type="Vulkan")

        # 2. reflect_to_v2 out-of-range group & binding
        oob_grp = _valid_legacy_reflect("fragment")
        oob_grp["groups"].append({"group": 4, "entries": [
            {"binding": 0, "name": "tex", "type": "SampledTexture", "count": 1, "visibility": 2}
        ]})
        with self.assertRaises(ShaderError):
            reflect_to_v2(oob_grp, target="android", backend_type="Vulkan")

        oob_bnd = _valid_legacy_reflect("fragment")
        oob_bnd["groups"][1]["entries"].append(
            {"binding": 16, "name": "tex", "type": "SampledTexture", "count": 1, "visibility": 2}
        )
        with self.assertRaises(ShaderError):
            reflect_to_v2(oob_bnd, target="android", backend_type="Vulkan")

        # 3. bool-as-int in count/group/binding/location & UBO member exceeding blockSize & missing ESSL remap
        for fn in (reflect_to_v2, reflect_to_unified):
            # count=True silently bypassed `!= 1`
            bool_cnt = _valid_legacy_reflect("vertex")
            bool_cnt["groups"][0]["entries"][0]["count"] = True
            with self.subTest(fn=fn.__name__, case="bool_count"):
                with self.assertRaises(ShaderError):
                    fn(bool_cnt, target="android", backend_type="Vulkan")

            # group=True
            bool_grp = _valid_legacy_reflect("vertex")
            bool_grp["groups"][0]["group"] = True
            with self.subTest(fn=fn.__name__, case="bool_group"):
                with self.assertRaises(ShaderError):
                    fn(bool_grp, target="android", backend_type="Vulkan")

            # vertex input location=16 / duplicate / bool
            for bad_attrs in (
                [{"location": 16, "type": "vec4"}],
                [{"location": True, "type": "vec4"}],
                [{"location": 0, "type": "vec4"}, {"location": 0, "type": "vec2"}],
            ):
                bad_vs = _valid_legacy_reflect("vertex")
                bad_vs["vertexLayout"]["attributes"] = bad_attrs
                with self.subTest(fn=fn.__name__, case=f"attrs_{bad_attrs}"):
                    with self.assertRaises(ShaderError):
                        fn(bad_vs, target="android", backend_type="Vulkan")

            # UBO member exceeds blockSize
            oob_ubo = _valid_legacy_reflect("vertex")
            oob_ubo["groups"][0]["entries"][0]["blockSize"] = 8
            with self.subTest(fn=fn.__name__, case="member_exceeds_blockSize"):
                with self.assertRaises(ShaderError):
                    fn(oob_ubo, target="android", backend_type="Vulkan")

            # Missing ESSL uniformBlock remap entry must raise ShaderError, not KeyError
            no_remap = _valid_legacy_reflect("vertex")
            no_remap["backendBindingRemap"] = {"uniformBlocks": [], "combinedSamplers": []}
            with self.subTest(fn=fn.__name__, case="missing_essl_block_remap"):
                with self.assertRaises(ShaderError):
                    fn(no_remap, target="web", backend_type="WebGL2")

            # Dangling or conflicting combined sampler pairs
            dangling_pair = _valid_legacy_reflect("fragment")
            dangling_pair["combinedSamplerPairs"] = [{"image": [2, 0], "sampler": [2, 1]}]
            with self.subTest(fn=fn.__name__, case="dangling_pair"):
                with self.assertRaises(ShaderError):
                    fn(dangling_pair, target="android", backend_type="Vulkan")

            conflict_pair = _valid_legacy_reflect("fragment")
            conflict_pair["groups"][2]["entries"] = [
                {"binding": 0, "name": "tex", "type": "SampledTexture", "count": 1, "visibility": 2},
                {"binding": 1, "name": "smp", "type": "Sampler", "count": 1, "visibility": 2},
            ]
            conflict_pair["backendBindingRemap"]["combinedSamplers"] = [
                {"image": [2, 0], "sampler": [2, 1], "uniform": "uA"},
                {"image": [2, 0], "sampler": [2, 1], "uniform": "uB"},
            ]
            with self.subTest(fn=fn.__name__, case="conflicting_pair_name"):
                with self.assertRaises(ShaderError):
                    fn(conflict_pair, target="web", backend_type="WebGL2")

            # Malformed top-level
            for bad_top in (None, {}, {"stage": "vertex", "groups": "bad"}):
                with self.subTest(fn=fn.__name__, case=f"bad_top_{type(bad_top).__name__}"):
                    with self.assertRaises(ShaderError):
                        fn(bad_top, target="android", backend_type="Vulkan")

    def test_cross_stage_collisions_and_varying_interface_validation(self):
        from nova_shader.reflection import summarize_program_resources, validate_stage_varying_interface

        # Malformed stageInterface / bool / OOB / duplicate varying locations
        bad_pairs = [
            (None, {}),
            ({"stageInterface": "bad"}, {"stageInterface": {"inputs": [], "outputs": []}}),
            ({"stageInterface": {"outputs": [{"location": True, "type": "vec4"}]}},
             {"stageInterface": {"inputs": [{"location": 1, "type": "vec4"}]}}),
            ({"stageInterface": {"outputs": [{"location": 16, "type": "vec4"}]}},
             {"stageInterface": {"inputs": [{"location": 16, "type": "vec4"}]}}),
            ({"stageInterface": {"outputs": [{"location": 0, "type": "vec4"}, {"location": 0, "type": "vec2"}]}},
             {"stageInterface": {"inputs": [{"location": 0, "type": "vec2"}]}}),
        ]
        for idx, (vs_r, fs_r) in enumerate(bad_pairs):
            with self.subTest(idx=idx):
                with self.assertRaises(ShaderError):
                    validate_stage_varying_interface(vs_r, fs_r)

        # Cross-stage binding slot collision (VS has UniformBuffer at (0,0), FS has SampledTexture at (0,0))
        vs_leg = _valid_legacy_reflect("vertex")
        vs_leg["stageInterface"] = {"inputs": [], "outputs": [{"location": 0, "type": "vec4"}]}
        fs_compat = _valid_legacy_reflect("fragment")
        fs_compat["stageInterface"] = {"inputs": [{"location": 0, "type": "vec4"}], "outputs": []}
        validate_stage_varying_interface(vs_leg, fs_compat)  # compatible shared UBO allowed

        fs_collide = _valid_legacy_reflect("fragment")
        fs_collide["stageInterface"] = {"inputs": [{"location": 0, "type": "vec4"}], "outputs": []}
        fs_collide["groups"][0]["entries"] = [
            {"binding": 0, "name": "tex", "type": "SampledTexture", "count": 1, "visibility": 2},
        ]
        with self.assertRaises(ShaderError):
            validate_stage_varying_interface(vs_leg, fs_collide)

        # summarize_program_resources rejects cross-stage slot collision (different kind at (0,0))
        vs_v2 = {
            "layout": {"inputs": [], "resources": [[0, 0, "buffer", 16, []]]},
            "blocks": [[0, 0, "U", False]], "pairs": [], "metalBindings": [],
        }
        fs_v2_collide = {
            "layout": {"inputs": [], "resources": [[0, 0, "texture", 0, []]]},
            "blocks": [], "pairs": [], "metalBindings": [],
        }
        with self.assertRaises(ShaderError):
            summarize_program_resources(vs_v2, fs_v2_collide)

    def test_cross_ctypes_error_decode_and_context_lifecycle(self):
        import ctypes as ct

        mock_lib = _make_mock_cdll()
        req = self._req("vertex")
        valid_spv = b"\x03\x02\x23\x07" + b"\x00" * 16

        with patch("nova_shader.cross.ct.CDLL", return_value=mock_lib):
            # 1. Non-UTF-8 error string from spvc_context_get_last_error_string -> ShaderError, not UnicodeDecodeError
            mock_lib.last_error = b"invalid \xff\xfe token"
            with Cross("fake.dll", valid_spv, req) as cross:
                with self.assertRaises(ShaderError) as err:
                    cross.check(-1)
                self.assertEqual(err.exception.code, "cross")
                self.assertIn("\ufffd", str(err.exception))

            # 2. Non-UTF-8 output from spvc_compiler_compile -> ShaderError, not UnicodeDecodeError
            mock_lib.compile_bytes = b"#version 300 es\n// \xff\xfe\nvoid main(){}\n"
            with Cross("fake.dll", valid_spv, req) as cross:
                with self.assertRaises(ShaderError) as err:
                    cross.emit(cross.compiler(), False)
                self.assertEqual(err.exception.code, "cross")

            # 3. Context create failure (ctx remains NULL) must NOT call spvc_context_destroy
            mock_lib.destroy_calls.clear()
            mock_lib.create_status = -1
            mock_lib.create_handle = None
            cross_fail = Cross("fake.dll", valid_spv, req)
            with self.assertRaises(ShaderError):
                cross_fail.__enter__()
            cross_fail.__exit__(None, None, None)
            self.assertEqual(mock_lib.destroy_calls, [])

            # 4. Context create returning 0 with NULL handle must fail closed
            mock_lib.create_status = 0
            mock_lib.create_handle = None
            with self.assertRaises(ShaderError):
                with Cross("fake.dll", valid_spv, req):
                    pass

            # 5. Double __exit__ destroys context at most once
            mock_lib.destroy_calls.clear()
            mock_lib.create_status = 0
            mock_lib.create_handle = 0x5678
            c_once = Cross("fake.dll", valid_spv, req)
            c_once.__enter__()
            c_once.__exit__(None, None, None)
            c_once.__exit__(None, None, None)
            self.assertEqual(mock_lib.destroy_calls, [0x5678])

    def test_cross_ctypes_count_bounds_null_pointers_and_null_names(self):
        import ctypes as ct
        from nova_shader.cross import Resource, UBO

        mock_lib = _make_mock_cdll()
        req = self._req("vertex")
        valid_spv = b"\x03\x02\x23\x07" + b"\x00" * 16

        with patch("nova_shader.cross.ct.CDLL", return_value=mock_lib):
            with Cross("fake.dll", valid_spv, req) as cross:
                comp = cross.compiler()

                # 1. Excessive resource count -> ShaderError without OOM
                mock_lib.res_list = None
                mock_lib.res_count = 100000
                with self.assertRaises(ShaderError):
                    cross.resources(ct.c_void_p(0x50), UBO)

                # 2. NULL resource pointer with non-zero count -> ShaderError, not ValueError
                mock_lib.res_list = None
                mock_lib.res_count = 2
                with self.assertRaises(ShaderError):
                    cross.resources(ct.c_void_p(0x50), UBO)

                # 3. Zero count with NULL pointer -> []
                mock_lib.res_list = None
                mock_lib.res_count = 0
                self.assertEqual(cross.resources(ct.c_void_p(0x50), UBO), [])

                # 4. Excessive combined pair count & NULL pairs with non-zero count -> ShaderError
                mock_lib.pair_list = None
                mock_lib.pair_count = 100000
                with self.assertRaises(ShaderError):
                    cross.combined_pairs(comp)
                mock_lib.pair_count = 1
                with self.assertRaises(ShaderError):
                    cross.combined_pairs(comp)

                # 5. NULL Resource.name normalized to b"" without mutating C buffer
                c_arr = (Resource * 1)(Resource(1, 2, 3, None))
                mock_lib.res_list = c_arr
                mock_lib.res_count = 1
                items = cross.resources(ct.c_void_p(0x50), UBO)
                self.assertEqual(len(items), 1)
                self.assertEqual(items[0].name, b"")
                self.assertIsNone(c_arr[0].name)

                # 6. sizes() validates type_key and length
                for bad_key, bad_len in (
                    ("_notanint", 1),
                    ("-1", 1),
                    ("_4294967296", 1),
                    (123, 1),
                    ("_10", -1),
                    ("_10", True),
                    ("_10", 100000),
                ):
                    with self.subTest(bad_key=bad_key, bad_len=bad_len):
                        with self.assertRaises(ShaderError):
                            list(cross.sizes(comp, bad_key, bad_len))


if __name__ == "__main__":
    unittest.main()
