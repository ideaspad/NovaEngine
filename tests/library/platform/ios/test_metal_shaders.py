"""Unit, negative, tamper, restore, and live-repo tests for check_metal_shaders.py.

HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED:
  Verifies static MSL 2.4 / Apple3 shader, backend, and release IPA layout rules
  against synthetic fixtures and the live repository without claiming macOS,
  Xcode 27, or physical iOS device execution.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[3]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import check_metal_shaders as cms


class MetalShaderVerifierTests(unittest.TestCase):
    def setUp(self) -> None:
        self.shader_text = (REPO_ROOT / cms.REL_SHADER).read_text(encoding="utf-8")
        self.backend_text = (REPO_ROOT / cms.REL_BACKEND).read_text(encoding="utf-8")
        self.pipeline_text = (REPO_ROOT / cms.REL_PIPELINE).read_text(encoding="utf-8")

    # ------------------------------------------------------------------
    # Live repository scan
    # ------------------------------------------------------------------

    def test_live_repo_scan_passes_with_zero_findings(self) -> None:
        report = cms.run_audit(REPO_ROOT)
        self.assertEqual(report["status"], "PASS", report["findings"])
        self.assertEqual(report["verdict"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(report["scope"], "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED")
        self.assertFalse(report["macOsExecuted"])
        self.assertFalse(report["iosDeviceExecuted"])
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["shader"]["vertexEntry"], "vs")
        self.assertEqual(report["shader"]["fragmentEntry"], "ps")
        self.assertEqual(report["shader"]["fragmentBindings"], [{"kind": "texture", "index": 0}])
        self.assertEqual(len(report["shader"]["vertexAttributes"]), 4)
        self.assertEqual(report["backend"]["hooksFound"], 9)

    def test_cli_text_and_json_modes(self) -> None:
        proc_txt = subprocess.run(
            [sys.executable, "-B", str(HERE / "check_metal_shaders.py"), "--repo-root", str(REPO_ROOT)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc_txt.returncode, 0, proc_txt.stderr)
        self.assertIn("NOVA_IOS_METAL_SHADERS PASS", proc_txt.stdout)
        self.assertIn("MAC-HANDOFF-REQUIRED", proc_txt.stdout)

        proc_json = subprocess.run(
            [sys.executable, "-B", str(HERE / "check_metal_shaders.py"), "--repo-root", str(REPO_ROOT), "--json"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc_json.returncode, 0, proc_json.stderr)
        parsed = json.loads(proc_json.stdout)
        self.assertEqual(parsed["status"], "PASS")
        self.assertEqual(parsed["findingCount"], 0)
        self.assertFalse(parsed["macOsExecuted"])
        self.assertFalse(parsed["iosDeviceExecuted"])

    # ------------------------------------------------------------------
    # Shader attribute, entry, NDC, and binding parity negatives
    # ------------------------------------------------------------------

    def test_rejects_missing_or_mismatched_vertex_attribute(self) -> None:
        mutated = self.shader_text.replace("float4 bounds [[attribute(3)]];", "float2 bounds [[attribute(3)]];")
        findings, _ = cms.audit_quad_metal_shader(mutated, pipeline_text=self.pipeline_text)
        codes = {f.code for f in findings}
        self.assertIn("VERTEX_ATTRIBUTE_TYPE_MISMATCH", codes)

        missing = self.shader_text.replace("float4 bounds [[attribute(3)]];", "")
        findings2, _ = cms.audit_quad_metal_shader(missing, pipeline_text=self.pipeline_text)
        self.assertIn("MISSING_VERTEX_ATTRIBUTE", {f.code for f in findings2})

    def test_rejects_extra_vertex_buffer_binding(self) -> None:
        mutated = self.shader_text.replace(
            "vertex QuadVaryings vs(QuadVertex in [[stage_in]])",
            "vertex QuadVaryings vs(QuadVertex in [[stage_in]], constant float4& u [[buffer(0)]])",
        )
        findings, _ = cms.audit_quad_metal_shader(mutated, pipeline_text=self.pipeline_text)
        self.assertIn("UNEXPECTED_VERTEX_BINDING", {f.code for f in findings})

    def test_rejects_wrong_fragment_texture_slot_or_added_sampler(self) -> None:
        wrong_slot = self.shader_text.replace("[[texture(0)]]", "[[texture(1)]]")
        findings, _ = cms.audit_quad_metal_shader(wrong_slot, pipeline_text=self.pipeline_text)
        self.assertIn("FRAGMENT_BINDING_MISMATCH", {f.code for f in findings})

        with_sampler = self.shader_text.replace(
            "texture2d<float, access::sample> uTexture [[texture(0)]])",
            "texture2d<float, access::sample> uTexture [[texture(0)]], sampler s [[sampler(0)]])",
        )
        findings2, _ = cms.audit_quad_metal_shader(with_sampler, pipeline_text=self.pipeline_text)
        self.assertIn("FRAGMENT_BINDING_MISMATCH", {f.code for f in findings2})

    def test_rejects_ndc_y_flip(self) -> None:
        flipped = self.shader_text.replace(
            "out.position = float4(in.clipXY, 0.0f, 1.0f);",
            "out.position = float4(in.clipXY.x, -in.clipXY.y, 0.0f, 1.0f);",
        )
        findings, _ = cms.audit_quad_metal_shader(flipped, pipeline_text=self.pipeline_text)
        codes = {f.code for f in findings}
        self.assertIn("NDC_Y_FLIP", codes)
        self.assertIn("NDC_POSITION_MISMATCH", codes)

    def test_rejects_pipeline_attribute_or_binding_drift(self) -> None:
        bad_pipe = self.pipeline_text.replace("{3, 0, rhi::VertexFormat::Float32x4,", "{3, 0, rhi::VertexFormat::Float32x2,")
        findings, _ = cms.audit_quad_metal_shader(self.shader_text, pipeline_text=bad_pipe)
        self.assertIn("PIPELINE_ATTRIBUTE_PARITY_MISMATCH", {f.code for f in findings})

        bad_remap = self.pipeline_text.replace("{0u, 0u, 0u, 2u, 0u}", "{0u, 0u, 0u, 2u, 1u}")
        findings2, _ = cms.audit_quad_metal_shader(self.shader_text, pipeline_text=bad_remap)
        self.assertIn("PIPELINE_METAL_REMAP_MISMATCH", {f.code for f in findings2})

    # ------------------------------------------------------------------
    # Forbidden MSL 3.x / Apple4+ features on iOS 15 + Apple3 floor
    # ------------------------------------------------------------------

    def test_rejects_forbidden_msl3_and_apple4_shader_features(self) -> None:
        cases = [
            ("mesh void myMesh() {}", "MSL3_MESH_OBJECT_STAGE"),
            ("bfloat4 x = bfloat4(0.0);", "MSL3_BFLOAT"),
            ("primitive_acceleration_structure accel;", "MSL3_RAYTRACING"),
            ("float4 c [[raster_order_group(0)]];", "APPLE4_RASTER_ORDER_GROUP"),
            ("float x = simd_sum(1.0f);", "APPLE4_SIMDGROUP"),
            ("float3 b [[barycentric_coord]];", "APPLE7_BARYCENTRIC"),
            ("imageblock<float4> blk;", "APPLE4_IMAGEBLOCK_TILE"),
            ("gl_Position = float4(0.0);", "NON_METAL_SHADER_SYNTAX"),
        ]
        for snippet, expected_code in cases:
            with self.subTest(expected_code=expected_code):
                mutated = self.shader_text + "\n// test\n" + snippet + "\n"
                findings, _ = cms.audit_quad_metal_shader(mutated)
                self.assertIn(expected_code, {f.code for f in findings})

    def test_comments_do_not_trigger_false_positives_in_shader(self) -> None:
        commented = self.shader_text + "\n// Note: mesh, bfloat, raster_order_group, gl_Position are forbidden.\n"
        findings, _ = cms.audit_quad_metal_shader(commented, pipeline_text=self.pipeline_text)
        self.assertEqual(findings, [])

    # ------------------------------------------------------------------
    # metal.mm backend contract & forbidden API negatives
    # ------------------------------------------------------------------

    def test_rejects_non_bgra8_and_framebuffer_only_no(self) -> None:
        wrong_fmt = self.backend_text.replace(
            "layer.pixelFormat = MTLPixelFormatBGRA8Unorm;",
            "layer.pixelFormat = MTLPixelFormatRGBA8Unorm;",
        )
        findings, _ = cms.audit_metal_backend(wrong_fmt)
        self.assertIn("FORBIDDEN_LAYER_NON_BGRA8", {f.code for f in findings})

        fb_no = self.backend_text.replace("layer.framebufferOnly = YES;", "layer.framebufferOnly = NO;")
        findings2, _ = cms.audit_metal_backend(fb_no)
        codes = {f.code for f in findings2}
        self.assertIn("FORBIDDEN_FRAMEBUFFER_ONLY_NO", codes)
        self.assertIn("MISSING_FRAMEBUFFER_ONLY_YES", codes)

    def test_rejects_direct_or_unsynchronized_readback_and_restores(self) -> None:
        for old, new, code in (
            ("Readback(source,", "Readback(image.texture,", "DIRECT_DRAWABLE_READBACK"),
            ("source = backend.capture.texture", "source = image.texture", "INVALID_CAPTURE_ORDER"),
            ("!host->device->IsComplete(ticket)", "false", "INVALID_CAPTURE_ORDER"),
            ("ticket != host->device->LastSubmittedToken()", "false", "INVALID_CAPTURE_ORDER"),
            ("ReleaseMetalCapture(backend)", "Status::Ok", "MISSING_CAPTURE_RESET"),
        ):
            with self.subTest(old=old):
                mutated = self.backend_text.replace(old, new)
                findings, _ = cms.audit_metal_backend(mutated)
                self.assertIn(code, {f.code for f in findings})
                self.assertEqual(cms.audit_metal_backend(self.backend_text)[0], [])

    def test_rejects_opengles_moltenvk_runtime_compile_and_metal3_apis(self) -> None:
        cases = [
            ("#import <OpenGLES/ES3/gl.h>\n", "FORBIDDEN_OPENGLES"),
            ("EAGLContext* ctx = nil;\n", "FORBIDDEN_OPENGLES"),
            ("void* p = (void*)&vkCreateInstance;\n", "FORBIDDEN_MOLTENVK"),
            ("id lib = [dev newLibraryWithSource:src options:nil error:nil];\n", "FORBIDDEN_RUNTIME_MSL_COMPILE"),
            ("bool ok = [dev supportsFamily:MTLGPUFamilyApple4];\n", "FORBIDDEN_APPLE4_PLUS_FAMILY"),
            ("MTLMeshRenderPipelineDescriptor* d = nil;\n", "FORBIDDEN_METAL3_IOS16_API"),
            ("#include <vector>\n", "STL_HEADER_FORBIDDEN"),
            ("std::vector<int> v;\n", "STL_SYMBOL_FORBIDDEN"),
        ]
        for snippet, expected_code in cases:
            with self.subTest(expected_code=expected_code):
                mutated = self.backend_text + "\n" + snippet
                findings, _ = cms.audit_metal_backend(mutated)
                self.assertIn(expected_code, {f.code for f in findings})

    def test_rejects_missing_iphoneos_guard_or_hook(self) -> None:
        no_guard = self.backend_text.replace("#if !TARGET_OS_IOS || TARGET_OS_SIMULATOR", "#if 0")
        findings, _ = cms.audit_metal_backend(no_guard)
        self.assertIn("MISSING_IPHONEOS_GUARD", {f.code for f in findings})

        no_hook = self.backend_text.replace("bool PollShutdown(", "bool DrainLater(")
        findings2, _ = cms.audit_metal_backend(no_hook)
        self.assertIn("MISSING_BACKEND_HOOK", {f.code for f in findings2})

    # ------------------------------------------------------------------
    # Release .ipa / .app layout checks (no raw .metal/.air bundling + restore)
    # ------------------------------------------------------------------

    def test_ipa_layout_accepts_clean_bundle_and_rejects_raw_metal_and_restores(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_metal_ipa_test_") as tmp:
            tmp_dir = Path(tmp)
            clean_ipa = tmp_dir / "clean.ipa"
            with zipfile.ZipFile(clean_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/NovaGame", b"\xcf\xfa\xed\xfe" + b"\x00" * 64)
                zf.writestr("Payload/NovaGame.app/Info.plist", b"<plist/>")
                zf.writestr("Payload/NovaGame.app/default.metallib", b"MTLB\x00\x00\x00\x00")
                zf.writestr("Payload/NovaGame.app/p/delivery.json", b"{}")
                zf.writestr("Payload/NovaGame.app/q/delivery.json", b"{}")

            findings_ok, meta_ok = cms.audit_ipa_layout(str(clean_ipa))
            self.assertEqual(findings_ok, [])
            self.assertEqual(meta_ok["entriesChecked"], 5)

            # Tamper: add raw quad_metal.metal inside IPA -> rejected.
            bad_metal_ipa = tmp_dir / "raw_metal.ipa"
            with zipfile.ZipFile(bad_metal_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/NovaGame", b"\xcf\xfa\xed\xfe")
                zf.writestr("Payload/NovaGame.app/quad_metal.metal", self.shader_text.encode("ascii"))
            findings_metal, _ = cms.audit_ipa_layout(str(bad_metal_ipa))
            self.assertIn("RAW_SHADER_IN_RELEASE_IPA", {f.code for f in findings_metal})

            # Tamper: add raw .air intermediate -> rejected.
            bad_air_ipa = tmp_dir / "raw_air.ipa"
            with zipfile.ZipFile(bad_air_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/quad_metal.air", b"BC\xc0\xde")
            findings_air, _ = cms.audit_ipa_layout(str(bad_air_ipa))
            self.assertIn("RAW_SHADER_IN_RELEASE_IPA", {f.code for f in findings_air})

            # Tamper: invalid .metallib magic -> rejected.
            bad_lib_ipa = tmp_dir / "bad_metallib.ipa"
            with zipfile.ZipFile(bad_lib_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/default.metallib", b"FAKE_NOT_MTLB")
            findings_lib, _ = cms.audit_ipa_layout(str(bad_lib_ipa))
            self.assertIn("INVALID_METALLIB_IN_IPA", {f.code for f in findings_lib})

            # Tamper: MoltenVK dylib inside IPA -> rejected.
            bad_mvk_ipa = tmp_dir / "moltenvk.ipa"
            with zipfile.ZipFile(bad_mvk_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/Frameworks/libMoltenVK.dylib", b"\xcf\xfa\xed\xfe")
            findings_mvk, _ = cms.audit_ipa_layout(str(bad_mvk_ipa))
            self.assertIn("FORBIDDEN_BACKEND_IN_IPA", {f.code for f in findings_mvk})

            # Restore check: full run_audit with clean IPA passes.
            report_restored = cms.run_audit(REPO_ROOT, ipa_path_raw=str(clean_ipa))
            self.assertEqual(report_restored["status"], "PASS")
            self.assertEqual(report_restored["ipaLayout"]["entriesChecked"], 5)

    def test_app_directory_layout_and_restore(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_metal_app_test_") as tmp:
            app_dir = Path(tmp) / "NovaGame.app"
            app_dir.mkdir()
            (app_dir / "NovaGame").write_bytes(b"\xcf\xfa\xed\xfe")
            (app_dir / "Info.plist").write_bytes(b"<plist/>")

            findings_ok, _ = cms.audit_ipa_layout(str(app_dir))
            self.assertEqual(findings_ok, [])

            raw_shader = app_dir / "quad_metal.metal"
            raw_shader.write_text(self.shader_text, encoding="ascii")
            findings_bad, _ = cms.audit_ipa_layout(str(app_dir))
            self.assertIn("RAW_SHADER_IN_RELEASE_IPA", {f.code for f in findings_bad})

            raw_shader.unlink()
            findings_restored, _ = cms.audit_ipa_layout(str(app_dir))
            self.assertEqual(findings_restored, [])

    # ------------------------------------------------------------------
    # Build layout & path safety guards (drive-relative + NTFS junction / symlink)
    # ------------------------------------------------------------------

    def test_build_layout_rejects_raw_metal_in_csproj_or_cmake(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_metal_build_test_") as tmp:
            fake_root = Path(tmp) / "repo"
            for rel in (cms.REL_SHADER, cms.REL_BACKEND, cms.REL_PIPELINE, cms.REL_CMAKE,
                        cms.REL_CSPROJ, cms.REL_BUILDER, cms.REL_VERIFY_IPA):
                dst = fake_root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO_ROOT / rel, dst)

            self.assertEqual(cms.run_audit(fake_root)["status"], "PASS")

            # Mutate NovaIos.csproj to bundle raw .metal -> rejected.
            csproj = fake_root / cms.REL_CSPROJ
            orig_csproj = csproj.read_text(encoding="utf-8")
            csproj.write_text(
                orig_csproj.replace("</Project>", '<ItemGroup><BundleResource Include="quad_metal.metal" /></ItemGroup></Project>'),
                encoding="utf-8",
            )
            rep = cms.run_audit(fake_root)
            self.assertEqual(rep["status"], "FAIL")
            self.assertIn("CSPROJ_BUNDLES_RAW_METAL", {f["code"] for f in rep["findings"]})

            # Restore -> passes again.
            csproj.write_text(orig_csproj, encoding="utf-8")
            self.assertEqual(cms.run_audit(fake_root)["status"], "PASS")

    def test_rejects_drive_relative_paths_and_reparse_junctions(self) -> None:
        with self.assertRaises(ValueError):
            cms.run_audit("C:relative_repo")
        findings, _ = cms.audit_ipa_layout("C:relative.ipa")
        self.assertIn("UNSAFE_IPA_PATH", {f.code for f in findings})

        if os.name == "nt":
            with tempfile.TemporaryDirectory(prefix="nova_metal_junc_") as tmp:
                tmp_dir = Path(tmp)
                target = tmp_dir / "real_app"
                target.mkdir()
                (target / "Info.plist").write_bytes(b"<plist/>")
                junction = tmp_dir / "linked_app"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction), str(target)],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    j_findings, _ = cms.audit_ipa_layout(str(junction))
                    self.assertIn("UNSAFE_IPA_PATH", {f.code for f in j_findings})


if __name__ == "__main__":
    unittest.main()
