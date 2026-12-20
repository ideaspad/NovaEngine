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


if __name__ == "__main__":
    unittest.main()
