"""DXIL shape and optional Windows SDK signed-binary tests."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from nova_shader.dxil import DxilCompiler, verify_signature
from nova_shader.nvsh import validate_payload_for_target
from nova_shader.request import ShaderError
from nova_shader.samples import _make_valid_dxil


class DxilTests(unittest.TestCase):
    def test_structure_and_wrong_stage(self):
        blob = _make_valid_dxil("windows:D3D12:quad2d.v:Direct")

        def validate(data, stage="vertex"):
            validate_payload_for_target(target_backend="D3D12", payload_format="Dxil", stage=stage,
                                        payload=data, entry_point="vertexMain")

        validate(blob)
        with self.assertRaises(ShaderError):
            validate(blob, "fragment")
        for pos in (0, 20, 24, 28, 32, 36, 40, 45, 48, 52, 57, 60, 64, 68):
            with self.subTest(pos=pos), self.assertRaises(ShaderError):
                bad = bytearray(blob)
                bad[pos] ^= 0x80
                validate(bytes(bad))
        with self.assertRaises(ShaderError):
            validate(blob[:4] + bytes(16) + blob[20:])

    def test_missing_dxc_does_not_fall_back(self):
        with patch.dict(os.environ, {"NOVA_DXC": ""}), self.assertRaisesRegex(ShaderError, "NOVA_DXC"):
            DxilCompiler(None)

    @unittest.skipUnless(os.name == "nt" and os.environ.get("NOVA_DXC"), "requires a locked Windows SDK")
    def test_external_signature(self):
        dxc = Path(os.environ["NOVA_DXC"])
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            (work / "stage.hlsl").write_text("float4 main(float4 p:POSITION):SV_Position{return p;}", "ascii")
            subprocess.run([dxc, "-T", "vs_6_0", "-E", "main", "-Fo", "stage.dxil", "stage.hlsl"],
                           cwd=work, capture_output=True, check=True)
            blob = (work / "stage.dxil").read_bytes()
            verify_signature(blob, dxc.parent)
            altered = bytearray(blob)
            altered[4] ^= 1
            with self.assertRaisesRegex(ShaderError, "signature mismatch"):
                verify_signature(bytes(altered), dxc.parent)
            self.assertEqual((work / "stage.dxil").read_bytes(), blob)


class ShaderBackendToolchainHardeningTests(unittest.TestCase):
    def test_toolchain_discover_ignores_cwd_and_relative_path_entries(self):
        from nova_shader.toolchain import Toolchain, _which_safe, discover_toolchain

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cwd_dir = root / "cwd_trap"
            cwd_dir.mkdir()
            exe = "slangc.exe" if os.name == "nt" else "slangc"
            trap = cwd_dir / exe
            trap.write_bytes(b"malicious")
            if os.name != "nt":
                trap.chmod(0o755)
            prev_cwd = os.getcwd()
            try:
                os.chdir(cwd_dir)
                # Empty / relative PATH must never pick up binary from CWD
                with patch.dict(os.environ, {
                    "PATH": f".{os.pathsep}relative_bin{os.pathsep}",
                    "NOVA_SLANGC": "",
                    "SLANG_DIR": "",
                    "NOVA_TOOLCHAIN_ROOT": "",
                    "NOVA_SHADER_SDK": "",
                    "NOVA_VULKAN_SDK": "",
                    "VULKAN_SDK": "",
                }, clear=False):
                    self.assertIsNone(_which_safe("slangc"))
                    probe = discover_toolchain()
                    self.assertFalse(probe["available"])
                    self.assertIsNone(probe["paths"]["slangc"])
            finally:
                os.chdir(prev_cwd)

        # NUL bytes in explicit args or env must never crash discover_toolchain
        with patch.dict(os.environ, {"VULKAN_SDK": "", "NOVA_SLANGC": "", "NOVA_TOOLCHAIN_ROOT": "", "PATH": ""}):
            probe = Toolchain.probe(sdk="bad\x00sdk", slang="bad\x00slang", toolchain_root="bad\x00tr")
            self.assertFalse(probe["available"])

    def test_toolchain_run_arg_validation_timeout_stderr_and_version_parsing(self):
        from nova_shader.toolchain import Toolchain

        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            tools = Toolchain.__new__(Toolchain)
            tools.sdk_dir = work
            tools.paths = {
                "slangc": work / "slangc.exe",
                "spirv-val": work / "spirv-val.exe",
                "spirv-cross": work / "spirv-cross.exe",
                "glslangValidator": work / "glslangValidator.exe",
            }
            # Reject unknown tool
            with self.assertRaisesRegex(ShaderError, "unknown tool"):
                tools.run("nosuchtool", [], work, "a.slang")
            # Reject invalid timeouts (bool, zero, negative, NaN)
            for bad_timeout in (True, False, 0, -1, float("nan"), float("inf")):
                with self.subTest(timeout=bad_timeout), self.assertRaisesRegex(ShaderError, "timeout"):
                    tools.run("slangc", [], work, "a.slang", timeout=bad_timeout)
            # Reject NUL / newline / non-string args
            for bad_arg in ("bad\x00arg", "bad\narg", "bad\rarg", 123):
                with self.subTest(arg=bad_arg), self.assertRaises(ShaderError) as ctx:
                    tools.run("slangc", [bad_arg], work, "a.slang")
                self.assertEqual(ctx.exception.code, "toolchain")

            # Timeout captures stderr and sanitizes paths
            timeout_exc = subprocess.TimeoutExpired(
                [str(tools.paths["slangc"])], 45, output=b"", stderr=f"stuck in {work}".encode("utf-8")
            )
            with patch("nova_shader.toolchain.subprocess.run", side_effect=timeout_exc):
                with self.assertRaises(ShaderError) as ctx:
                    tools.run("slangc", ["-v"], work, "a.slang")
                self.assertEqual(ctx.exception.code, "toolchain")
                self.assertIn("timed out", str(ctx.exception))
                self.assertNotIn(work.as_posix(), str(ctx.exception))

            # Non-zero exit captures BOTH stderr and stdout, or exit code when empty
            with patch("nova_shader.toolchain.subprocess.run",
                       return_value=subprocess.CompletedProcess(["x"], 2, b"", b"stderr fatal detail")):
                with self.assertRaises(ShaderError) as ctx:
                    tools.run("spirv-val", ["m.spv"], work, "a.slang")
                self.assertEqual(ctx.exception.code, "validation")
                self.assertIn("stderr fatal detail", str(ctx.exception))
            with patch("nova_shader.toolchain.subprocess.run",
                       return_value=subprocess.CompletedProcess(["x"], 7, b"", b"")):
                with self.assertRaisesRegex(ShaderError, "exit code 7"):
                    tools.run("spirv-val", ["m.spv"], work, "a.slang")

            # Stderr warning does not corrupt valid JSON stdout on exit 0
            with patch("nova_shader.toolchain.subprocess.run",
                       return_value=subprocess.CompletedProcess(["x"], 0, b'{"entryPoints":[]}', b"warning: noisy")):
                out = tools.run("spirv-cross", ["m.spv", "--reflect"], work, "a.slang")
                self.assertEqual(out, '{"entryPoints":[]}')

            # Odd/empty version strings fail closed
            for odd in ("", "   \n  ", " Timestamp: 2026-01-01", "v1\x1b[31mred", "x" * 300):
                with self.subTest(odd=odd), self.assertRaises(ShaderError) as ctx:
                    tools._parse_version("slangc", odd)
                self.assertEqual(ctx.exception.code, "toolchain")
            self.assertEqual(tools._parse_version("spirv-cross", "rev-123 Timestamp: 2026\n"), "rev-123")

    def test_toolchain_compile_fails_closed_on_missing_spv_and_malformed_reflect_json(self):
        from nova_shader.request import Normalized
        from nova_shader.toolchain import Toolchain

        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            tools = Toolchain.__new__(Toolchain)
            tools.sdk_dir = work
            tools.paths = {
                "slangc": work / "slangc.exe",
                "spirv-val": work / "spirv-val.exe",
                "spirv-cross": work / "spirv-cross.exe",
                "glslangValidator": work / "glslangValidator.exe",
            }
            norm = Normalized(
                "s", "v",
                {"source": "a.slang", "entry": "vsMain", "stage": "vertex", "frontend": "slang",
                 "defines": {}, "profiles": ["spirv13"], "surface": "direct"},
                {"a.slang": b"void vsMain() {}"},
            )
            # Missing module.spv despite rc=0
            with patch.object(tools, "run", return_value=""):
                with self.assertRaises(ShaderError) as ctx:
                    tools.compile(norm, work)
                self.assertEqual(ctx.exception.code, "compile")

            # Malformed reflection JSON raises ShaderError("reflection") instead of JSONDecodeError/KeyError
            spv = bytes.fromhex("0302230700030100") + b"\x00" * 12
            for bad_json in ("not json {", '{"entryPoints": "bad"}', '{"entryPoints": [{"name": 1, "mode": "vert"}]}', "{}"):
                def fake_run(tool, args, folder, source, _bad=bad_json):
                    if tool == "slangc":
                        (folder / "module.spv").write_bytes(spv)
                        return ""
                    if tool == "spirv-cross":
                        return _bad
                    return ""

                with self.subTest(bad_json=bad_json), patch.object(tools, "run", side_effect=fake_run):
                    with self.assertRaises(ShaderError) as ctx:
                        tools.compile(norm, work)
                    self.assertEqual(ctx.exception.code, "reflection")

    def test_dxil_fail_closed_bad_env_args_stage_reflection_and_null_tools(self):
        from nova_shader.dxil import _verify_dump

        # Relative or whitespace or control-char NOVA_DXC fails closed with ShaderError("toolchain")
        for bad_dxc in ("dxc.exe", "   ", "bad\ndxc.exe"):
            with self.subTest(bad_dxc=bad_dxc), patch.dict(os.environ, {"NOVA_DXC": bad_dxc}):
                with self.assertRaises(ShaderError) as ctx:
                    DxilCompiler(None)
                self.assertEqual(ctx.exception.code, "toolchain")
        with patch.object(os.environ, "get", side_effect=lambda k, d="": "bad\x00dxc.exe" if k == "NOVA_DXC" else d):
            with self.assertRaises(ShaderError) as ctx:
                DxilCompiler(None)
            self.assertEqual(ctx.exception.code, "toolchain")

        # _run with tools=None must sanitize host paths without AttributeError and capture stderr/exit code
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            comp = DxilCompiler.__new__(DxilCompiler)
            comp.tools = None
            comp.dxc = work / "dxc.exe"
            comp.directory = work
            with patch("nova_shader.dxil.subprocess.run",
                       return_value=subprocess.CompletedProcess(["dxc"], 1, b"", f"err in {work}/stage.hlsl".encode())):
                with self.assertRaises(ShaderError) as ctx:
                    comp._run(["stage.hlsl"], work)
                self.assertEqual(ctx.exception.code, "compile")
                self.assertNotIn(work.as_posix(), str(ctx.exception))
            with patch("nova_shader.dxil.subprocess.run", side_effect=subprocess.TimeoutExpired(["dxc"], 45)):
                with self.assertRaisesRegex(ShaderError, "TimeoutExpired"):
                    comp._run(["stage.hlsl"], work)
            with self.assertRaises(ShaderError):
                comp._run(["bad\x00arg"], work)
            # Bad stage / non-SPIR-V / missing tools fail closed with ShaderError
            with self.assertRaises(ShaderError) as ctx:
                comp.compile_stage(spirv=bytes.fromhex("0302230700030100") + b"\x00" * 12,
                                   stage="geometry", source_entry="main", reflection={}, directory=work)
            self.assertEqual(ctx.exception.code, "shader_stage")
            with self.assertRaises(ShaderError) as ctx:
                comp.compile_stage(spirv=b"not-spirv", stage="vertex", source_entry="main",
                                   reflection={}, directory=work)
            self.assertEqual(ctx.exception.code, "shader_stage")

        # Malformed reflection in _verify_dump fails closed with ShaderError, not KeyError/TypeError
        for bad_refl in ({}, {"layout": {}}, {"layout": {"inputs": [], "resources": [[0, 0, "unknown_kind", 0, []]]}}):
            with self.subTest(bad_refl=bad_refl), self.assertRaises(ShaderError):
                _verify_dump("define void @main()\n; Resource Bindings:\n; foo cb0 1\n;\n;\n", "main", "fragment", bad_refl)

    def test_metal_hardening_path_injection_args_and_malformed_inputs(self):
        from nova_shader.metal import MetalCompiler

        with patch.dict(os.environ, {"NOVA_IOS_MIN_VERSION": "15.0", "NOVA_MSL_VERSION": "2.4"}):
            comp = MetalCompiler(None)
            with tempfile.TemporaryDirectory() as td:
                work = Path(td)
                # Relative, empty, or control-char NOVA_XCRUN fails closed
                for bad_xcrun in ("./xcrun", "sub/xcrun", "", "xcrun\nbad"):
                    with self.subTest(bad_xcrun=bad_xcrun), patch.dict(os.environ, {"NOVA_XCRUN": bad_xcrun}):
                        with self.assertRaises(ShaderError) as ctx:
                            comp._discover(work)
                        self.assertEqual(ctx.exception.code, "toolchain")
                with patch.object(os.environ, "get", side_effect=lambda k, d="": "xcrun\x00bad" if k == "NOVA_XCRUN" else d):
                    with self.assertRaises(ShaderError) as ctx:
                        comp._discover(work)
                    self.assertEqual(ctx.exception.code, "toolchain")

                # Empty args and control-char args in _run fail closed
                comp._xcrun = work / "xcrun"
                with self.assertRaises(ShaderError):
                    comp._run([], work)
                with self.assertRaises(ShaderError):
                    comp._run(["metal", "bad\x00arg"], work)
                # Non-zero exit with empty stderr/stdout reports exit code and never leaks folder path
                with patch("nova_shader.metal.subprocess.run",
                           return_value=subprocess.CompletedProcess(["xcrun"], 9, b"", b"")):
                    with self.assertRaisesRegex(ShaderError, "exit code 9"):
                        comp._run(["metal", "-v"], work)
                # Malformed reflection fails closed before invoking xcrun
                with self.assertRaises(ShaderError):
                    comp.compile_stage(spirv=b"spirv", stage="vertex", source_entry="vsMain",
                                       reflection={}, directory=work)
                # Non-string stage/entry/spirv in translate_stage fail closed with ShaderError
                with self.assertRaises(ShaderError):
                    comp.translate_stage(spirv=None, stage="vertex", source_entry="vsMain", reflection={})
                with self.assertRaises(ShaderError):
                    comp.translate_stage(spirv=bytes.fromhex("0302230700030100") + b"\x00" * 12,
                                         stage="vertex", source_entry=None, reflection={})

    def test_catalog_and_request_validation_cycles_depth_and_traversal(self):
        from nova_shader.catalog import catalog, validate_catalog
        from nova_shader.request import MAX_INCLUDE_DEPTH, Request, closure, normalize

        # Built-in catalog validates cleanly with unique (shader_id, variant) pairs
        norms = validate_catalog(catalog())
        self.assertEqual(len(norms), len(catalog()))

        # Duplicate catalog entry rejected
        items = catalog()
        with self.assertRaises(ShaderError) as ctx:
            validate_catalog([items[0], items[0]])
        self.assertEqual(ctx.exception.code, "duplicate")

        # Empty / invalid catalog type rejected
        for bad_cat in ([], "not-a-list", ["not-a-request"]):
            with self.subTest(bad_cat=bad_cat), self.assertRaises(ShaderError) as ctx:
                validate_catalog(bad_cat)
            self.assertEqual(ctx.exception.code, "catalog")

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "ok.slang").write_text("void main() {}\n", encoding="utf-8")
            (root / "-flag.slang").write_text("void main() {}\n", encoding="utf-8")

            # Leading-dash filename (CLI flag injection) rejected
            with self.assertRaises(ShaderError) as ctx:
                normalize(Request("ok", "-flag.slang", "main", "vertex"), root)
            self.assertEqual(ctx.exception.code, "path")

            # Traversal, empty source, NUL source, dot shader_id, bare string defines/profiles rejected
            for bad_req, code in (
                (Request("ok", "", "main", "vertex"), "path"),
                (Request("ok", ".", "main", "vertex"), "path"),
                (Request("ok", "ok.slang\x00", "main", "vertex"), "path"),
                (Request("ok", "../escape.slang", "main", "vertex"), "path"),
                (Request("a/./b", "ok.slang", "main", "vertex"), "id"),
                (Request("a/", "ok.slang", "main", "vertex"), "id"),
                (Request("ok", "ok.slang", "main", "geometry"), "stage"),
                (Request("ok", "ok.slang", "main", "vertex", defines="AB"), "define"),
                (Request("ok", "ok.slang", "main", "vertex", profiles="spirv13"), "profile"),
            ):
                with self.subTest(bad_req=bad_req), self.assertRaises(ShaderError) as ctx:
                    normalize(bad_req, root)
                self.assertEqual(ctx.exception.code, code)

            # Deep include chain exceeding MAX_INCLUDE_DEPTH fails closed with ShaderError("include")
            for i in range(MAX_INCLUDE_DEPTH + 2):
                nxt = f'#include "f{i + 1}.slang"\n' if i < MAX_INCLUDE_DEPTH + 1 else "void main() {}\n"
                (root / f"f{i}.slang").write_text(nxt, encoding="utf-8")
            with self.assertRaises(ShaderError) as ctx:
                closure(root, "f0.slang")
            self.assertEqual(ctx.exception.code, "include")
            self.assertIn("depth", str(ctx.exception))

            # Include cycle fails closed with ShaderError("cycle")
            (root / "c0.slang").write_text('#include "c1.slang"\n', encoding="utf-8")
            (root / "c1.slang").write_text('#include "c0.slang"\n', encoding="utf-8")
            with self.assertRaises(ShaderError) as ctx:
                closure(root, "c0.slang")
            self.assertEqual(ctx.exception.code, "cycle")

    def test_fragments_reserved_ids_duplicates_and_direct_input_validation(self):
        from nova_shader.fragments import (
            FRAGMENT_VERSION,
            FragmentInput,
            merge_shader_fragments,
            validate_module_fragment,
        )

        def valid_compute_pass(**overrides):
            base = {
                "materialId": "Demo.Vfx",
                "passId": "sim",
                "compute": ["Demo.Vfx.CS", "sim.slang", "computeMain"],
                "defines": [],
                "workgroupSize": [64, 1, 1],
                "sharedMemoryBytes": 0,
                "requiredCapabilities": ["Compute"],
                "drawMode": "DirectInstanced",
                "usage": [["bootstrap", ""]],
            }
            base.update(overrides)
            return base

        with tempfile.TemporaryDirectory() as td:
            base = Path(td)
            # Reserved moduleId ("builtin", "project") rejected
            for reserved in ("builtin", "project"):
                doc = {"fragmentVersion": FRAGMENT_VERSION, "moduleId": reserved,
                       "graphicsPasses": [], "computePasses": []}
                with self.assertRaises(ShaderError):
                    validate_module_fragment(doc, base_dir=base)

            # Duplicate compute capability rejected
            doc_dup_cap = {"fragmentVersion": FRAGMENT_VERSION, "moduleId": "demo.mod",
                           "graphicsPasses": [],
                           "computePasses": [valid_compute_pass(requiredCapabilities=["Compute", "Compute"])]}
            with self.assertRaisesRegex(ShaderError, "duplicate compute capability"):
                validate_module_fragment(doc_dup_cap, base_dir=base)

            # Duplicate compute usage rejected
            doc_dup_use = {"fragmentVersion": FRAGMENT_VERSION, "moduleId": "demo.mod",
                           "graphicsPasses": [],
                           "computePasses": [valid_compute_pass(usage=[["bootstrap", ""], ["bootstrap", ""]])]}
            with self.assertRaisesRegex(ShaderError, "duplicate compute usage"):
                validate_module_fragment(doc_dup_use, base_dir=base)

            # Invalid compute entry identifier or leading-dash path rejected
            doc_bad_entry = {"fragmentVersion": FRAGMENT_VERSION, "moduleId": "demo.mod",
                             "graphicsPasses": [],
                             "computePasses": [valid_compute_pass(compute=["Demo.CS", "sim.slang", "bad entry!"])]}
            with self.assertRaises(ShaderError):
                validate_module_fragment(doc_bad_entry, base_dir=base)

            # Direct FragmentInput with unvalidated bad compute pass cannot bypass merge_shader_fragments
            bad_frag = FragmentInput(
                module_id="demo.bypass",
                source="project",
                source_root=base,
                graphics_passes=(),
                compute_passes=(valid_compute_pass(materialId="Runtime2D.Hijack"),),
            )
            with self.assertRaises(ShaderError):
                merge_shader_fragments(builtin_specs=[], builtin_root=base, fragments=[bad_frag])
