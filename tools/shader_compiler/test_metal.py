"""N00 Metal translation, target locks and iPhoneOS driver failure paths."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from nova_shader.metal import MetalCompiler, read_versions
from nova_shader.metal_bundle import validate_device_library
from nova_shader.request import ROOT, Request, ShaderError, digest, normalize
from nova_shader.toolchain import Toolchain
from test_metal_bundle import library_fixture

LOCK = {"NOVA_IOS_MIN_VERSION": "15.0", "NOVA_MSL_VERSION": "2.4"}


@patch.dict(os.environ, LOCK)
class MetalDriverTests(unittest.TestCase):
    def test_version_fields(self):
        self.assertEqual(read_versions(), (0x000F0000, 0x00020400))
        os.environ["NOVA_IOS_MIN_VERSION"] = "17.1.5"
        self.assertEqual(read_versions()[0], 0x00110105)
        for key in LOCK:
            for version in ("", " 1.0", "0.1", "65536.0", "1.256", "1.0.256", "2.01", "2.0.beta", "1.0\n"):
                with self.subTest(key=key, version=version), patch.dict(os.environ, {key: version}):
                    with self.assertRaises(ShaderError):
                        read_versions()
        os.environ["NOVA_MSL_VERSION"] = "2.4.1"
        with self.assertRaises(ShaderError):
            read_versions()

    def test_wrong_stage_or_profile_never_calls_xcode(self):
        compiler = MetalCompiler(None)
        for stage, entry in (("compute", "main"), ("fragment", ""), ("vertex", "vertexMain")):
            with self.assertRaises(ShaderError):
                compiler.translate_stage(spirv=b"bad", stage=stage, source_entry=entry, reflection={})

    def drive(self, fault):
        # Test-only driver doubles exercise command construction and rejection.
        # Neither these bytes nor these tool identities are device evidence.
        compiler = MetalCompiler(None)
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
                        (cwd / "stage.metallib").write_bytes(b"bad magic" if fault == "magic" else library_fixture())
                return subprocess.CompletedProcess(argv, 0, output.encode(), b"")

            with (patch.object(compiler, "translate_stage", return_value=(b"source", "nova_vertex")),
                  patch("nova_shader.metal.shutil.which", return_value=None if fault == "xcrun" else str(tool)),
                  patch("nova_shader.metal.subprocess.run", side_effect=invoke)):
                result = compiler.compile_stage(spirv=b"spirv", stage="vertex", source_entry="vertexMain",
                                                reflection={"metalBindings": []}, directory=root)
            self.assertIsNone(fault)
            payload, entry, tools, options = result
            self.assertEqual((payload, entry), (library_fixture(), "nova_vertex"))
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

    def test_driver_records_device_compiler_and_intermediates(self):
        self.drive(None)

    def test_driver_fails_closed(self):
        for fault in ("xcrun", "timeout", "error", "air", "missing", "magic"):
            with self.subTest(fault=fault), self.assertRaises(ShaderError):
                self.drive(fault)

    @unittest.skipUnless(sys.platform == "darwin", "requires Xcode Metal")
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
    @patch.dict(os.environ, LOCK)
    def test_real_builtin_stages_and_reserved_indices(self):
        tools = Toolchain()
        compiler = MetalCompiler(tools)
        source = ROOT / "engine/runtime_2d/shaders"
        for name, slots in (("mesh2d_vert", 1), ("quad2d_inst", 4)):
            for stage in ("vertex", "fragment"):
                with self.subTest(name=name, stage=stage), tempfile.TemporaryDirectory() as work:
                    entry = stage + "Main"
                    req = Request("test." + name, name + ".slang", entry, stage, profiles=("spirv13",))
                    spirv, _ = tools.compile(normalize(req, source), Path(work))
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


if __name__ == "__main__":
    unittest.main()
