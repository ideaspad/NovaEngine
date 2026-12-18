"""N00 Metal translation, target locks and iPhoneOS driver failure paths."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from nova_shader.metal import MetalCompiler, read_versions
from nova_shader.request import ROOT, Request, ShaderError, digest, normalize
from nova_shader.toolchain import Toolchain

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
                    return subprocess.CompletedProcess(argv, 1, "", "compiler error")
                elif "-c" in args:
                    output = ""
                    self.assertEqual((cwd / "stage.metal").read_bytes(), b"source")
                    if fault != "air":
                        (cwd / "stage.air").write_bytes(b"fixture-air")
                else:
                    output = ""
                    self.assertEqual((cwd / "stage.air").read_bytes(), b"fixture-air")
                    if fault != "missing":
                        (cwd / "stage.metallib").write_bytes(b"bad magic" if fault == "magic" else b"MTLB-test")
                return subprocess.CompletedProcess(argv, 0, output, "")

            with (patch.object(compiler, "translate_stage", return_value=(b"source", "nova_vertex")),
                  patch("nova_shader.metal.shutil.which", return_value=None if fault == "xcrun" else str(tool)),
                  patch("nova_shader.metal.subprocess.run", side_effect=invoke)):
                result = compiler.compile_stage(spirv=b"spirv", stage="vertex", source_entry="vertexMain",
                                                reflection={"metalBindings": []}, directory=root)
            self.assertIsNone(fault)
            payload, entry, tools, options = result
            self.assertEqual((payload, entry), (b"MTLB-test", "nova_vertex"))
            self.assertEqual(invocations[-2:], [
                ["metal", "-std=metal2.4", "-mios-version-min=15.0", "-c", "stage.metal", "-o", "stage.air"],
                ["metal", "stage.air", "-o", "stage.metallib"],
            ])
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
