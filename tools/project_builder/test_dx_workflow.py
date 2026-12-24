"""C25 Developer Experience unit tests: init, doctor, fast check, and runtime/ui config schema."""
from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.dev_watch import (
    DevWatchSession,
    analyze_schema2_effect_python,
    capture_project_snapshot,
    diff_snapshots,
    format_watch_event,
    run_dev_watch,
    run_vfx_preflight,
    validate_ui_themes_json,
)
from nova_builder.doctor import format_doctor_report, run_doctor
from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import PipelineError, format_check_report, run_export_pipeline, run_project_check
from nova_builder.plugin_scaffold import (
    VFX_PRESETS,
    PluginScaffoldError,
    init_vfx_preset,
    scaffold_plugin,
    validate_plugin_id,
)
from nova_builder.profiles import (
    ResolveError,
    resolve_feature_profile,
    validate_runtime_config,
    validate_ui_config,
)
from nova_builder.scaffold import ScaffoldError, scaffold_project, validate_game_id
from nova_builder.shader_inspect import (
    BACKEND_AUTO,
    BACKEND_D3D12,
    BACKEND_VULKAN,
    BACKEND_WEBGL2,
    NVSH_BUNDLE_CHECKSUM_OFFSET,
    NVSH_HEADER_SIZE,
    NVSH_MAGIC,
    NVSH_V1_ENTRY_SIZE,
    NVSH_V1_SAMPLER_REMAP_SIZE,
    NVSH_V1_UNIFORM_REMAP_SIZE,
    NVSH_V1_VERSION,
    PAYLOAD_FMT_DXIL,
    PAYLOAD_FMT_GLSL_ES300,
    PAYLOAD_FMT_SPIRV13,
    STAGE_COMPUTE,
    STAGE_FRAGMENT,
    STAGE_VERTEX,
    SURFACE_DIRECT,
    ShaderInspectError,
    format_shader_inspect_report,
    inspect_shader_package_bytes,
    inspect_shader_package_file,
)

TEMPLATES_ROOT = REPO_ROOT / "templates"


def _run_cli(argv: list[str]) -> tuple[int, str, str]:
    stdout = io.StringIO()
    stderr = io.StringIO()
    with patch("sys.stdout", stdout), patch("sys.stderr", stderr):
        rc = nova_build.main(argv)
    return rc, stdout.getvalue(), stderr.getvalue()


class ScaffoldAndExportWorkflowTests(unittest.TestCase):
    def test_init_minimal_and_starter_2d_pass_check_and_export(self) -> None:
        for template in ("minimal", "starter-2d"):
            with self.subTest(template=template), tempfile.TemporaryDirectory(prefix="nova-dx-init-") as tmp:
                root = Path(tmp)
                proj_dir = root / f"game_{template.replace('-', '_')}"
                rc, out, err = _run_cli([
                    "init",
                    str(proj_dir),
                    "--name",
                    "star_hopper",
                    "--template",
                    template,
                    "--json",
                ])
                self.assertEqual(rc, 0, err)
                init_res = json.loads(out)
                self.assertTrue(init_res["ok"])
                self.assertEqual(init_res["gameId"], "star_hopper")
                self.assertEqual(init_res["projectName"], "StarHopper")
                self.assertEqual(init_res["template"], template)

                # Core files present in both templates.
                for rel in (
                    "nova.project.json",
                    "scripts/main.das",
                    "ui/hud.rml",
                    "ui/hud.rcss",
                    "locales/en.csv",
                    "locales/zh-CN.csv",
                    "locales/locale_graph.json",
                    "vfx/spark_burst.effect.json",
                    "README.md",
                ):
                    self.assertTrue((proj_dir / rel).is_file(), f"Missing scaffolded file {rel}")

                if template == "starter-2d":
                    for rel in ("ui/theme_tokens.rcss", "assets/player.png", "assets/atlas.json", "data/stage_01.json"):
                        self.assertTrue((proj_dir / rel).is_file(), f"Missing starter-2d file {rel}")
                    rcss_tokens = (proj_dir / "ui/theme_tokens.rcss").read_text(encoding="utf-8")
                    self.assertIn("--nova-accent", rcss_tokens)
                else:
                    rcss_tokens = (proj_dir / "ui/hud.rcss").read_text(encoding="utf-8")
                    self.assertIn("--nova-accent", rcss_tokens)

                # Verify README includes exact workflow commands.
                readme = (proj_dir / "README.md").read_text(encoding="utf-8")
                for needle in ("nova_build.py", "doctor", "check --project", "export --project", "validate --manifest"):
                    self.assertIn(needle, readme)

                # Verify fast preflight check passes with 0 errors and 0 warnings via CLI (--json).
                chk_rc, chk_out, chk_err = _run_cli(["check", "--project", str(proj_dir), "--json"])
                self.assertEqual(chk_rc, 0, f"check failed: {chk_out}\n{chk_err}")
                chk_res = json.loads(chk_out)
                self.assertTrue(chk_res["ok"], chk_res["diagnostics"])
                self.assertEqual(chk_res["errorCount"], 0)
                self.assertEqual(chk_res["warningCount"], 0)
                for cat in ("manifest", "paths", "script", "locales", "vfx"):
                    self.assertTrue(chk_res["checks"][cat]["ok"])

                # Verify human-readable check output works cleanly.
                chk_txt_rc, chk_txt_out, _ = _run_cli(["check", "--project", str(proj_dir)])
                self.assertEqual(chk_txt_rc, 0)
                self.assertIn("Result: PASS", chk_txt_out)

                # Verify scaffolded project exports cleanly to Web template and passes validate_manifest.
                dist_dir = root / f"dist_{template}"
                exp_res = run_export_pipeline(
                    project_dir=proj_dir,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=dist_dir,
                    templates_root=TEMPLATES_ROOT,
                )
                self.assertTrue(exp_res["ok"])
                manifest_path = dist_dir / "build-manifest.json"
                val = validate_manifest(manifest_path)
                self.assertTrue(val["ok"], val["errors"])
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                self.assertEqual(manifest["runtime"], {"workerThreads": "auto"})
                self.assertEqual(manifest["ui"], {"defaultTheme": "nova-dark"})

    def test_init_refuses_inside_engine_repo_per_adr0022(self) -> None:
        inside_dir = REPO_ROOT / "tmp_forbidden_external_game"
        rc, _, err = _run_cli(["init", str(inside_dir), "--name", "bad_location"])
        self.assertEqual(rc, 2)
        payload = json.loads(err)
        self.assertEqual(payload["code"], "inside_engine_repo")
        self.assertIn("ADR-0022", payload["message"])
        self.assertFalse(inside_dir.exists())

    def test_init_rejects_unsafe_game_ids(self) -> None:
        bad_ids = (
            "",
            "-leading_dash",
            "_leading_underscore",
            "com.has.dots",
            "has space",
            "path/sep",
            r"win\sep",
            "../escape",
            "con",
            "NUL",
            "com1",
            "x" * 48,
        )
        with tempfile.TemporaryDirectory(prefix="nova-dx-badid-") as tmp:
            for idx, bad in enumerate(bad_ids):
                with self.subTest(game_id=bad):
                    with self.assertRaises(ScaffoldError) as ctx:
                        validate_game_id(bad)
                    self.assertEqual(ctx.exception.code, "invalid_game_id")
                    out_dir = Path(tmp) / f"proj_{idx}"
                    rc, _, err = _run_cli(["init", str(out_dir), f"--name={bad}"])
                    self.assertEqual(rc, 2)
                    self.assertEqual(json.loads(err)["code"], "invalid_game_id")
                    self.assertFalse(out_dir.exists())

    def test_init_refuses_non_empty_dir_unless_force(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-nonempty-") as tmp:
            target = Path(tmp) / "existing_game"
            target.mkdir()
            sentinel = target / "existing.txt"
            sentinel.write_text("do not overwrite", encoding="utf-8")

            rc, _, err = _run_cli(["init", str(target), "--name", "demo_game"])
            self.assertEqual(rc, 2)
            self.assertEqual(json.loads(err)["code"], "non_empty_target_dir")
            self.assertFalse((target / "nova.project.json").exists())
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "do not overwrite")

            # Passing --force succeeds cleanly.
            rc_force, out_force, err_force = _run_cli([
                "init", str(target), "--name", "demo_game", "--template", "minimal", "--force",
            ])
            self.assertEqual(rc_force, 0, err_force)
            self.assertIn("Scaffolded NovaEngine 2D project", out_force)
            self.assertTrue((target / "nova.project.json").is_file())

    def test_init_rejects_file_as_target_dir(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-file-") as tmp:
            file_path = Path(tmp) / "not_a_dir"
            file_path.write_text("plain file", encoding="utf-8")
            with self.assertRaises(ScaffoldError) as ctx:
                scaffold_project(file_path, game_id="valid_game")
            self.assertEqual(ctx.exception.code, "target_not_directory")


class DoctorTests(unittest.TestCase):
    def test_doctor_cli_json_and_text_non_mutating(self) -> None:
        rc, out, err = _run_cli(["doctor", "--json"])
        self.assertEqual(rc, 0, err)
        report = json.loads(out)
        self.assertEqual(report["schemaVersion"], 1)
        self.assertTrue(report["ok"])
        check_ids = {c["id"] for c in report["checks"]}
        for expected_id in ("python", "cmake", "msvc", "clang", "emscripten", "slang", "dxc", "android_sdk", "android_ndk", "xcode"):
            self.assertIn(expected_id, check_ids)
        for target in ("web", "windows", "android", "ios", "headless"):
            self.assertIn(target, report["targets"])
            self.assertIn("templateReady", report["targets"][target])
            self.assertIn("compileReady", report["targets"][target])

        rc_txt, out_txt, err_txt = _run_cli(["doctor"])
        self.assertEqual(rc_txt, 0, err_txt)
        self.assertIn("Toolchain Checks:", out_txt)
        self.assertIn("Target Readiness:", out_txt)

    def test_doctor_mocked_windows_and_macos_and_android_readiness(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-doc-") as tmp:
            t = Path(tmp)
            sdk_dir = t / "android_sdk"
            (sdk_dir / "platforms").mkdir(parents=True)
            ndk_dir = sdk_dir / "ndk" / "26.3.11579264"
            (ndk_dir / "build" / "cmake").mkdir(parents=True)
            (ndk_dir / "build" / "cmake" / "android.toolchain.cmake").write_text("# mock\n", encoding="utf-8")

            win_tools = {
                "cmake": "C:/tools/cmake.exe",
                "ninja": "C:/tools/ninja.exe",
                "node": "C:/tools/node.exe",
                "cl": "C:/vs/cl.exe",
                "em++": "C:/emsdk/em++.bat",
                "slangc": "C:/slang/slangc.exe",
                "dxc": "C:/winsdk/dxc.exe",
            }
            report_win = run_doctor(
                env={"PATH": "", "ANDROID_SDK_ROOT": str(sdk_dir)},
                platform_name="win32",
                python_version=(3, 12, 4),
                which_fn=lambda name, _path: win_tools.get(name),
                probe_fn=lambda argv: (0, f"{Path(argv[0]).name} 1.0.0"),
            )
            self.assertTrue(report_win["ok"])
            self.assertTrue(report_win["targets"]["web"]["compileReady"])
            self.assertTrue(report_win["targets"]["windows"]["compileReady"])
            self.assertTrue(report_win["targets"]["android"]["compileReady"])
            self.assertTrue(report_win["targets"]["headless"]["compileReady"])
            self.assertFalse(report_win["targets"]["ios"]["compileReady"])
            self.assertFalse(report_win["targets"]["ios"]["hostCompileSupported"])
            self.assertIn("macOS", report_win["targets"]["ios"]["hints"][0])

            mac_tools = {
                "cmake": "/usr/local/bin/cmake",
                "clang++": "/usr/bin/clang++",
                "xcodebuild": "/usr/bin/xcodebuild",
                "xcrun": "/usr/bin/xcrun",
            }
            report_mac = run_doctor(
                env={"PATH": ""},
                platform_name="darwin",
                python_version=(3, 12, 1),
                which_fn=lambda name, _path: mac_tools.get(name),
                probe_fn=lambda argv: (0, "Xcode 27.0" if "xcodebuild" in argv[0] else "18.0"),
            )
            self.assertTrue(report_mac["targets"]["ios"]["compileReady"])
            self.assertFalse(report_mac["targets"]["windows"]["hostCompileSupported"])
            self.assertEqual(report_mac["targets"]["web"]["status"], "template_only")
            self.assertIn("emscripten", report_mac["targets"]["web"]["missing"])
            text_out = format_doctor_report(report_mac)
            self.assertIn("Xcode 27.0 (iPhoneOS SDK 18.0)", text_out)

            # Old Python (<3.11) fails core readiness.
            report_old_py = run_doctor(
                env={"PATH": ""},
                platform_name="linux",
                python_version=(3, 10, 9),
                which_fn=lambda _n, _p: None,
                probe_fn=lambda _a: (1, ""),
            )
            self.assertFalse(report_old_py["ok"])
            self.assertEqual(report_old_py["targets"]["web"]["status"], "missing_prereqs")


class FastCheckDiagnosticsTests(unittest.TestCase):
    def _scaffold(self, base: Path, template: str = "starter-2d") -> Path:
        proj = base / "proj"
        scaffold_project(proj, game_id="check_demo", template=template)
        return proj

    def test_check_reports_malformed_json_with_line_and_column(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-") as tmp:
            proj = self._scaffold(Path(tmp))
            (proj / "nova.project.json").write_text('{\n  "projectName": "Bad",\n  broken\n}\n', encoding="utf-8")
            res = run_project_check(proj)
            self.assertFalse(res["ok"])
            self.assertEqual(res["diagnostics"][0]["code"], "malformed_project_json")
            self.assertEqual(res["diagnostics"][0]["file"], "nova.project.json")
            self.assertEqual(res["diagnostics"][0]["line"], 3)
            self.assertIsNotNone(res["diagnostics"][0]["column"])

    def test_check_catches_bad_worker_threads_and_ui_theme_with_line(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-cfg-") as tmp:
            proj = self._scaffold(Path(tmp))
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["runtime"] = {"workerThreads": 16}
            cfg["ui"] = {"defaultTheme": "../escape"}
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")

            rc, out, _ = _run_cli(["check", "--project", str(proj), "--json"])
            self.assertEqual(rc, 1)
            res = json.loads(out)
            self.assertFalse(res["ok"])
            self.assertFalse(res["checks"]["manifest"]["ok"])
            codes = {d["code"]: d for d in res["diagnostics"]}
            self.assertIn("invalid_worker_threads", codes)
            self.assertIsInstance(codes["invalid_worker_threads"]["line"], int)
            self.assertIn("invalid_ui_theme", codes)
            self.assertIsInstance(codes["invalid_ui_theme"]["line"], int)

    def test_check_catches_script_syntax_errors_and_missing_on_step(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-das-") as tmp:
            proj = self._scaffold(Path(tmp))
            bad_das = (
                "options gen2\n"
                "require nova_runtime2d\n\n"
                "[export]\n"
                "def helper(var world : Runtime2DWorldCtx) {\n"
                "    let msg = \"unterminated\n"
                "    if (true) {\n"
                "}\n"
            )
            (proj / "scripts/main.das").write_text(bad_das, encoding="utf-8")
            res = run_project_check(proj)
            self.assertFalse(res["ok"])
            self.assertFalse(res["checks"]["script"]["ok"])
            by_code = {d["code"]: d for d in res["diagnostics"] if d["category"] == "script"}
            self.assertIn("unterminated_string_literal", by_code)
            self.assertEqual(by_code["unterminated_string_literal"]["file"], "scripts/main.das")
            self.assertEqual(by_code["unterminated_string_literal"]["line"], 6)
            self.assertIn("unclosed_delimiter", by_code)
            self.assertIn("missing_on_step_entry", by_code)
            formatted = format_check_report(res)
            self.assertIn("scripts/main.das:6:", formatted)

    def test_check_catches_locale_graph_cycle_and_duplicate_csv_key(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-loc-") as tmp:
            proj = self._scaffold(Path(tmp))
            graph_path = proj / "locales/locale_graph.json"
            graph = json.loads(graph_path.read_text(encoding="utf-8"))
            graph["fallbackEdges"].append({"from": "en", "to": "zh-CN"})
            graph_path.write_text(json.dumps(graph, indent=2) + "\n", encoding="utf-8")

            csv_path = proj / "locales/en.csv"
            csv_path.write_text(csv_path.read_text(encoding="utf-8") + "hud.title,Duplicate,,dup\n", encoding="utf-8")

            res = run_project_check(proj)
            self.assertFalse(res["ok"])
            self.assertFalse(res["checks"]["locales"]["ok"])
            codes = {d["code"]: d for d in res["diagnostics"] if d["category"] == "locales"}
            self.assertIn("duplicate_locale_key", codes)
            self.assertEqual(codes["duplicate_locale_key"]["file"], "locales/en.csv")
            self.assertGreater(codes["duplicate_locale_key"]["line"], 1)
            self.assertIn("invalid_locale_graph", codes)
            self.assertIn("cycle", codes["invalid_locale_graph"]["message"])

    def test_check_catches_schema2_and_schema1_vfx_errors(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-vfx-") as tmp:
            proj = self._scaffold(Path(tmp))
            # Corrupt Schema-2 VFX effect (bad assetGuid + dangling onDeath source).
            eff_path = proj / "vfx/spark_burst.effect.json"
            eff = json.loads(eff_path.read_text(encoding="utf-8"))
            eff["assetGuid"] = "NOT-HEX"
            eff["emitters"][0]["onDeath"] = {"source": 999, "count": 1}
            eff_path.write_text(json.dumps(eff, indent=2) + "\n", encoding="utf-8")

            # Also add a bad Schema-1 vfxJson emitter.
            (proj / "vfx/legacy.json").write_text(
                json.dumps({"schema": 1, "maxParticles": 16, "initialSizeMin": 4, "lifetimeMin": 0.5}, indent=2) + "\n",
                encoding="utf-8",
            )
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["vfxJson"] = "vfx/legacy.json"
            cfg["requiredProjectFiles"].append("vfx/legacy.json")
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")

            res = run_project_check(proj)
            self.assertFalse(res["ok"])
            self.assertFalse(res["checks"]["vfx"]["ok"])
            vfx_codes = {d["code"] for d in res["diagnostics"] if d["category"] == "vfx"}
            self.assertIn("invalid_effect_guid", vfx_codes)
            self.assertIn("dangling_on_death_source", vfx_codes)
            self.assertIn("missing_emitter_lifetime", vfx_codes)
            self.assertIn("invalid_emitter_size", vfx_codes)

    def test_check_catches_asset_path_traversal(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-chk-path-") as tmp:
            proj = self._scaffold(Path(tmp))
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["requiredProjectFiles"].append("../outside_secret.txt")
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")

            res = run_project_check(proj)
            self.assertFalse(res["ok"])
            self.assertFalse(res["checks"]["paths"]["ok"])
            path_diags = [d for d in res["diagnostics"] if d["category"] == "paths"]
            self.assertTrue(any(d["code"] == "path_traversal_rejected" for d in path_diags))


class RuntimeAndUiConfigSchemaTests(unittest.TestCase):
    def test_worker_threads_valid_and_invalid_values(self) -> None:
        for ok_val in (0, 1, 4, 8, "auto"):
            with self.subTest(workerThreads=ok_val):
                self.assertEqual(validate_runtime_config({"workerThreads": ok_val}), {"workerThreads": ok_val})
                resolved = resolve_feature_profile("web", "release-2d-web-source", {"runtime": {"workerThreads": ok_val}})
                self.assertEqual(resolved["runtimeConfig"], {"workerThreads": ok_val})

        for bad_val in (-1, 9, 128, True, False, 2.5, "fast", "", None, []):
            with self.subTest(bad_workerThreads=bad_val):
                with self.assertRaises(ResolveError) as ctx:
                    validate_runtime_config({"workerThreads": bad_val})
                self.assertEqual(ctx.exception.code, "invalid_worker_threads")
                with self.assertRaises(ResolveError) as ctx_prof:
                    resolve_feature_profile("web", "release-2d-web-source", {"runtime": {"workerThreads": bad_val}})
                self.assertEqual(ctx_prof.exception.code, "invalid_worker_threads")

        with self.assertRaises(ResolveError) as ctx_type:
            validate_runtime_config("not-a-dict")
        self.assertEqual(ctx_type.exception.code, "invalid_runtime_config")

    def test_ui_default_theme_valid_and_invalid_values(self) -> None:
        for ok_theme in ("nova-dark", "nova-light", "high_contrast.v2", "A1"):
            with self.subTest(defaultTheme=ok_theme):
                self.assertEqual(validate_ui_config({"defaultTheme": ok_theme}), {"defaultTheme": ok_theme})
                resolved = resolve_feature_profile("web", "release-2d-web-source", {"ui": {"defaultTheme": ok_theme}})
                self.assertEqual(resolved["uiConfig"], {"defaultTheme": ok_theme})

        for bad_theme in ("", " ", "../evil", "bad theme", "-leading", "a" * 65, 123, None):
            with self.subTest(bad_theme=bad_theme):
                with self.assertRaises(ResolveError) as ctx:
                    validate_ui_config({"defaultTheme": bad_theme})
                self.assertEqual(ctx.exception.code, "invalid_ui_theme")

    def test_pipeline_and_manifest_validate_runtime_and_ui_configs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-schema-") as tmp:
            root = Path(tmp)
            proj = root / "proj"
            scaffold_project(proj, game_id="schema_test", template="minimal")

            # Export with workerThreads=4 & ui.defaultTheme="nova-light".
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["runtime"] = {"workerThreads": 4}
            cfg["ui"] = {"defaultTheme": "nova-light"}
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")

            dist_a = root / "dist_a"
            res_a = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=dist_a, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(res_a["ok"])
            m_path = dist_a / "build-manifest.json"
            self.assertTrue(validate_manifest(m_path)["ok"])

            # Changing workerThreads changes buildId deterministically.
            cfg["runtime"] = {"workerThreads": 2}
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
            dist_b = root / "dist_b"
            res_b = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=dist_b, templates_root=TEMPLATES_ROOT,
            )
            self.assertNotEqual(res_a["buildId"], res_b["buildId"])

            # Tampering manifest runtime.workerThreads or ui.defaultTheme is rejected by validate_manifest.
            orig = m_path.read_bytes()
            tampered = json.loads(orig.decode("utf-8"))
            tampered["runtime"]["workerThreads"] = 99
            m_path.write_text(json.dumps(tampered, indent=2), encoding="utf-8")
            val_bad_rt = validate_manifest(m_path)
            self.assertFalse(val_bad_rt["ok"])
            self.assertTrue(any("RUNTIME_CONFIG_ERROR" in e for e in val_bad_rt["errors"]), val_bad_rt["errors"])

            tampered2 = json.loads(orig.decode("utf-8"))
            tampered2["ui"]["defaultTheme"] = "nova-dark"  # disagrees with bootstrap.pak ("nova-light")
            m_path.write_text(json.dumps(tampered2, indent=2), encoding="utf-8")
            val_bad_ui = validate_manifest(m_path)
            self.assertFalse(val_bad_ui["ok"])
            self.assertTrue(any("UI_CONFIG_ERROR" in e for e in val_bad_ui["errors"]), val_bad_ui["errors"])
            m_path.write_bytes(orig)

            # Invalid workerThreads rejected in Stage 1 of run_export_pipeline.
            cfg["runtime"] = {"workerThreads": -2}
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
            with self.assertRaises(PipelineError) as err:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=root / "dist_fail", templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err.exception.stage, "01_validate_config")
            self.assertEqual(err.exception.code, "invalid_worker_threads")


class UnifiedSdkCliTests(unittest.TestCase):
    def test_sdk_pack_verify_and_upgrade_check_via_nova_build_cli(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-sdk-") as tmp:
            root = Path(tmp)
            sdk_out = root / "nova_sdk_0_1_0"
            proj_dir = root / "consumer_game"
            scaffold_project(proj_dir, game_id="sdk_consumer", template="minimal")

            # 1. `nova_build.py sdk pack`
            rc_pack, out_pack, err_pack = _run_cli([
                "sdk", "pack",
                "--out", str(sdk_out),
                "--sdk-version", "0.1.0",
                "--channel", "stable",
            ])
            self.assertEqual(rc_pack, 0, err_pack)
            pack_res = json.loads(out_pack)
            self.assertTrue(pack_res["ok"])
            self.assertEqual(pack_res["sdkVersion"], "0.1.0")
            manifest_path = Path(pack_res["manifestPath"])
            self.assertTrue(manifest_path.is_file())
            # Ensure new dev_watch.py is included in packaged builderTools.
            sdk_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            builder_paths = {f["path"] for f in sdk_manifest["checksums"]["builderTools"]["files"]}
            self.assertIn("tools/project_builder/nova_builder/dev_watch.py", builder_paths)

            # 2. `nova_build.py sdk verify`
            rc_ver, out_ver, err_ver = _run_cli([
                "sdk", "verify",
                "--sdk-manifest", str(manifest_path),
            ])
            self.assertEqual(rc_ver, 0, err_ver)
            ver_res = json.loads(out_ver)
            self.assertTrue(ver_res["ok"], ver_res["errors"])
            self.assertGreater(ver_res["checkedFiles"], 0)

            # 3. `nova_build.py sdk upgrade-check` -> Compatible (rc=0) & strict-pin MigrationRequired (rc=3)
            rc_up, out_up, err_up = _run_cli([
                "sdk", "upgrade-check",
                "--sdk-manifest", str(manifest_path),
                "--project", str(proj_dir),
            ])
            self.assertEqual(rc_up, 0, err_up)
            up_res = json.loads(out_up)
            self.assertEqual(up_res["classification"], "Compatible")

            rc_pin, out_pin, _ = _run_cli([
                "sdk", "upgrade-check",
                "--sdk-manifest", str(manifest_path),
                "--project", str(proj_dir),
                "--strict-pin",
            ])
            self.assertEqual(rc_pin, 3)
            pin_res = json.loads(out_pin)
            self.assertEqual(pin_res["classification"], "MigrationRequired")
            self.assertTrue(any(s["code"] == "unpinned_sdk_version" for s in pin_res["migrationSteps"]))

            # 4. Breaking upgrade detection (retired target) -> rc=2
            cfg_path = proj_dir / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["target"] = "ohos"
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
            rc_brk, out_brk, _ = _run_cli([
                "sdk", "upgrade-check",
                "--sdk-manifest", str(manifest_path),
                "--project", str(proj_dir),
            ])
            self.assertEqual(rc_brk, 2)
            brk_res = json.loads(out_brk)
            self.assertEqual(brk_res["classification"], "BreakingUpgrade")
            self.assertTrue(any(b["code"] == "retired_target" for b in brk_res["breakingChanges"]))

            # 5. Tampering a staged SDK file fails `nova_build.py sdk verify` with rc=2
            staged_tool = sdk_out / "tools" / "project_builder" / "nova_build.py"
            staged_tool.write_text("# tampered\n", encoding="utf-8")
            rc_tamper, out_tamper, _ = _run_cli([
                "sdk", "verify",
                "--sdk-manifest", str(manifest_path),
            ])
            self.assertEqual(rc_tamper, 2)
            tamper_res = json.loads(out_tamper)
            self.assertFalse(tamper_res["ok"])
            self.assertTrue(any("DIGEST_MISMATCH" in e for e in tamper_res["errors"]))

    def test_sdk_pack_refuses_in_tree_destination(self) -> None:
        in_tree = REPO_ROOT / "tmp_forbidden_sdk_stage"
        rc, _, err = _run_cli(["sdk", "pack", "--out", str(in_tree)])
        self.assertEqual(rc, 2)
        payload = json.loads(err)
        self.assertEqual(payload["stage"], "sdk")
        self.assertEqual(payload["code"], "in_tree_destination_forbidden")
        self.assertFalse(in_tree.exists())


class DevWatchIncrementalTests(unittest.TestCase):
    def _scaffold(self, base: Path) -> Path:
        proj = base / "watch_game"
        scaffold_project(proj, game_id="watch_demo", template="starter-2d")
        return proj

    def test_dev_once_json_and_text_cli(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-dev-") as tmp:
            proj = self._scaffold(Path(tmp))

            rc, out, err = _run_cli(["dev", "--project", str(proj), "--once", "--json"])
            self.assertEqual(rc, 0, err)
            lines = [ln for ln in out.splitlines() if ln.strip()]
            self.assertEqual(len(lines), 1)
            ev = json.loads(lines[0])
            self.assertEqual(ev["event"], "initial_check")
            self.assertEqual(ev["cycle"], 1)
            self.assertTrue(ev["ok"])
            self.assertFalse(ev["incremental"])
            self.assertEqual(ev["errorCount"], 0)
            self.assertGreaterEqual(ev["trackedFiles"], 8)
            for dom in ("manifest", "paths", "script", "ui", "locales", "vfx"):
                self.assertTrue(ev["checks"][dom]["ok"])

            # Human-readable --once output
            rc_txt, out_txt, err_txt = _run_cli(["dev", "--project", str(proj), "--once"])
            self.assertEqual(rc_txt, 0, err_txt)
            self.assertIn("initial_check", out_txt)
            self.assertIn("PASS", out_txt)

            # Invalid --interval fails cleanly with rc=2
            rc_bad, _, err_bad = _run_cli(["dev", "--project", str(proj), "--interval", "0", "--once"])
            self.assertEqual(rc_bad, 2)
            self.assertEqual(json.loads(err_bad)["code"], "invalid_interval")

    def test_dev_change_detection_diffing_and_incremental_domain_revalidation(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-watch-inc-") as tmp:
            proj = self._scaffold(Path(tmp))

            # Snapshot diffing sanity check
            snap_a = capture_project_snapshot(proj)
            self.assertIn("nova.project.json", snap_a)
            self.assertIn("scripts/main.das", snap_a)
            self.assertIn("ui/hud.rcss", snap_a)
            self.assertIn("locales/en.csv", snap_a)
            self.assertIn("vfx/spark_burst.effect.json", snap_a)
            self.assertFalse(diff_snapshots(snap_a, capture_project_snapshot(proj, previous=snap_a)).has_changes)

            session = DevWatchSession(proj)
            ev1 = session.step()
            self.assertIsNotNone(ev1)
            assert ev1 is not None
            self.assertTrue(ev1["ok"])
            self.assertEqual(ev1["cycle"], 1)

            # No file edits -> step() returns None
            self.assertIsNone(session.step())

            # 1. Edit scripts/main.das to break syntax -> ONLY 'script' domain re-validated!
            das_path = proj / "scripts/main.das"
            orig_das = das_path.read_text(encoding="utf-8")
            das_path.write_text('options gen2\n[export]\ndef broken() {\n    let s = "unterminated\n}\n', encoding="utf-8")
            ev2 = session.step()
            self.assertIsNotNone(ev2)
            assert ev2 is not None
            self.assertEqual(ev2["event"], "change_check")
            self.assertEqual(ev2["cycle"], 2)
            self.assertTrue(ev2["incremental"])
            self.assertEqual(ev2["changes"]["modified"], ["scripts/main.das"])
            self.assertEqual(ev2["validatedDomains"], ["script"])
            self.assertEqual(ev2["skippedDomains"], ["manifest", "paths", "ui", "locales", "vfx"])
            self.assertFalse(ev2["ok"])
            self.assertFalse(ev2["checks"]["script"]["ok"])
            self.assertTrue(ev2["checks"]["vfx"]["ok"])

            # Restore script -> incremental pass returns ok=True
            das_path.write_text(orig_das, encoding="utf-8")
            ev3 = session.step()
            assert ev3 is not None
            self.assertTrue(ev3["ok"])
            self.assertTrue(ev3["incremental"])
            self.assertEqual(ev3["validatedDomains"], ["script"])

            # 2. Edit ui/hud.rcss with unbalanced brace -> ONLY 'ui' domain re-validated!
            rcss_path = proj / "ui/hud.rcss"
            orig_rcss = rcss_path.read_text(encoding="utf-8")
            rcss_path.write_text(orig_rcss + "\n#broken_rule {\n    color: #fff;\n", encoding="utf-8")
            ev4 = session.step()
            assert ev4 is not None
            self.assertTrue(ev4["incremental"])
            self.assertEqual(ev4["validatedDomains"], ["ui"])
            self.assertFalse(ev4["ok"])
            self.assertTrue(any(d["code"] == "unbalanced_rcss_braces" for d in ev4["diagnostics"]))
            rcss_path.write_text(orig_rcss, encoding="utf-8")
            ev5 = session.step()
            assert ev5 is not None
            self.assertTrue(ev5["ok"])

            # 3. Edit locales/en.csv with duplicate key -> ONLY 'locales' domain re-validated!
            csv_path = proj / "locales/en.csv"
            orig_csv = csv_path.read_text(encoding="utf-8")
            csv_path.write_text(orig_csv + "hud.title,Duplicate,,dup\n", encoding="utf-8")
            ev6 = session.step()
            assert ev6 is not None
            self.assertTrue(ev6["incremental"])
            self.assertEqual(ev6["validatedDomains"], ["locales"])
            self.assertFalse(ev6["ok"])
            self.assertTrue(any(d["code"] == "duplicate_locale_key" for d in ev6["diagnostics"]))
            csv_path.write_text(orig_csv, encoding="utf-8")
            ev7 = session.step()
            assert ev7 is not None
            self.assertTrue(ev7["ok"])

            # 4. Add a cyclic Schema-2 effect in vfx/ -> ONLY 'vfx' domain re-validated!
            cyclic_path = proj / "vfx/cycle_bad.effect.json"
            cyclic_eff = {
                "schema": 2,
                "assetGuid": "ab00000000000099",
                "clock": "visual",
                "stepHz": 60,
                "mode": "auto",
                "recovery": "continuous",
                "emitters": [
                    {
                        "emitterId": 10,
                        "space": "world",
                        "maxParticles": 8,
                        "onDeath": {"source": 20, "count": 1},
                        "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                    {
                        "emitterId": 20,
                        "space": "world",
                        "maxParticles": 8,
                        "onDeath": {"source": 10, "count": 1},
                        "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                ],
            }
            cyclic_path.write_text(json.dumps(cyclic_eff, indent=2) + "\n", encoding="utf-8")
            ev8 = session.step()
            assert ev8 is not None
            self.assertTrue(ev8["incremental"])
            self.assertEqual(ev8["changes"]["added"], ["vfx/cycle_bad.effect.json"])
            self.assertEqual(ev8["validatedDomains"], ["vfx"])
            self.assertFalse(ev8["ok"])
            self.assertTrue(any(d["code"] == "dependency_cycle" for d in ev8["diagnostics"]))

            # Remove cyclic effect -> detected in 'removed' and project passes again
            cyclic_path.unlink()
            ev9 = session.step()
            assert ev9 is not None
            self.assertEqual(ev9["changes"]["removed"], ["vfx/cycle_bad.effect.json"])
            self.assertTrue(ev9["ok"])

            # 5. Edit nova.project.json -> triggers full validation (incremental=False)
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["channel"] = "dev-watch"
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
            ev10 = session.step()
            assert ev10 is not None
            self.assertFalse(ev10["incremental"])
            self.assertEqual(ev10["validatedDomains"], ["manifest", "paths", "script", "ui", "locales", "vfx"])
            self.assertTrue(ev10["ok"])

    def test_dev_watch_loop_ndjson_and_clean_ctrl_c_exit(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-watch-loop-") as tmp:
            proj = self._scaffold(Path(tmp))
            sleep_calls = 0

            def _fake_sleep(_sec: float) -> None:
                nonlocal sleep_calls
                sleep_calls += 1
                if sleep_calls == 1:
                    # Trigger a real change between polls.
                    das = proj / "scripts/main.das"
                    das.write_text(das.read_text(encoding="utf-8") + "\n// watch touch\n", encoding="utf-8")
                else:
                    raise KeyboardInterrupt()

            stdout = io.StringIO()
            with patch("sys.stdout", stdout):
                rc = run_dev_watch(proj, interval=0.1, once=False, as_json=True, sleep_fn=_fake_sleep)
            self.assertEqual(rc, 0)
            events = [json.loads(line) for line in stdout.getvalue().splitlines() if line.strip()]
            self.assertEqual(len(events), 2)
            self.assertEqual(events[0]["event"], "initial_check")
            self.assertEqual(events[1]["event"], "change_check")
            self.assertEqual(events[1]["changes"]["modified"], ["scripts/main.das"])
            self.assertEqual(events[1]["changedDomains"], ["script"])
            self.assertIsInstance(events[1]["elapsedMs"], (int, float))
            self.assertGreaterEqual(events[1]["elapsedMs"], 0.0)
            self.assertIn("vfxPreflight", events[1])
            self.assertTrue(events[1]["incremental"])

    def test_dev_watch_incremental_ui_themes_json_valid_and_invalid_mutations(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-watch-themes-") as tmp:
            proj = self._scaffold(Path(tmp))
            themes_path = proj / "ui/themes.json"
            self.assertTrue(themes_path.is_file())
            orig_themes_text = themes_path.read_text(encoding="utf-8")

            session = DevWatchSession(proj)
            ev1 = session.step()
            assert ev1 is not None
            self.assertTrue(ev1["ok"])
            self.assertEqual(ev1["changedDomains"], ["manifest", "paths", "script", "ui", "locales", "vfx"])
            self.assertIsInstance(ev1["elapsedMs"], (int, float))
            self.assertTrue(ev1["uiThemes"]["present"])
            self.assertTrue(ev1["uiThemes"]["ok"])
            self.assertEqual(ev1["uiThemes"]["defaultTheme"], "nova-dark")
            self.assertIn("nova-dark", ev1["uiThemes"]["themeIds"])
            self.assertGreater(ev1["uiThemes"]["tokenCount"], 0)
            human1 = format_watch_event(ev1)
            self.assertIn("UI themes: PASS", human1)
            self.assertIn("VFX preflight: PASS", human1)

            # 1. Valid mutation: add a new theme with valid color/spacing/fontScale tokens.
            themes_doc = json.loads(orig_themes_text)
            themes_doc["themes"].append({
                "id": "sunset-v2",
                "verifyCriticalHitTargets": True,
                "tokens": [
                    {"name": "color.panel.bg", "kind": "color", "value": "#2A1B2EFF"},
                    {"name": "spacing.panel", "kind": "spacing", "value": 16},
                    {"name": "font.scale.body", "kind": "fontScale", "value": 1.1},
                ],
            })
            themes_doc["defaultTheme"] = "sunset-v2"
            themes_path.write_text(json.dumps(themes_doc, indent=2) + "\n", encoding="utf-8")

            ev2 = session.step()
            assert ev2 is not None
            self.assertTrue(ev2["ok"], ev2["diagnostics"])
            self.assertTrue(ev2["incremental"])
            self.assertEqual(ev2["changes"]["modified"], ["ui/themes.json"])
            self.assertEqual(ev2["changedDomains"], ["ui"])
            self.assertEqual(ev2["validatedDomains"], ["ui"])
            self.assertEqual(ev2["uiThemes"]["defaultTheme"], "sunset-v2")
            self.assertIn("sunset-v2", ev2["uiThemes"]["themeIds"])
            self.assertEqual(ev2["vfxPreflight"]["targeted"], [])
            human2 = format_watch_event(ev2)
            self.assertIn("Changed domains: ui", human2)
            self.assertIn("sunset-v2", human2)

            # 2. Invalid theme ID, unknown defaultTheme, duplicate theme ID, bad color hex & bad fontScale.
            bad_doc = {
                "schemaVersion": 1,
                "defaultTheme": "missing-theme",
                "themes": [
                    {
                        "id": "../bad-id",
                        "tokens": [
                            {"name": "color.accent", "kind": "color", "value": "not-a-hex"},
                            {"name": "font.scale.body", "kind": "fontScale", "value": -0.5},
                            {"name": "spacing.gap", "kind": "unknownKind", "value": 4},
                        ],
                    },
                    {
                        "id": "dup_theme",
                        "tokens": [{"name": "color.accent", "kind": "color", "value": "#112233FF"}],
                    },
                    {
                        "id": "dup_theme",
                        "tokens": [{"name": "color.accent", "kind": "color", "value": "#112233FF"}],
                    },
                ],
            }
            themes_path.write_text(json.dumps(bad_doc, indent=2) + "\n", encoding="utf-8")
            ev3 = session.step()
            assert ev3 is not None
            self.assertFalse(ev3["ok"])
            self.assertTrue(ev3["incremental"])
            self.assertEqual(ev3["changedDomains"], ["ui"])
            self.assertEqual(ev3["validatedDomains"], ["ui"])
            self.assertFalse(ev3["uiThemes"]["ok"])
            codes = {d["code"] for d in ev3["diagnostics"] if d["file"] == "ui/themes.json"}
            self.assertIn("invalid_ui_theme_id", codes)
            self.assertIn("duplicate_ui_theme_id", codes)
            self.assertIn("invalid_ui_theme_token", codes)
            self.assertIn("UI themes: FAIL", format_watch_event(ev3))

            # 3. Malformed JSON syntax in ui/themes.json reports exact line & column.
            themes_path.write_text('{\n  "schemaVersion": 1,\n  broken_json\n}\n', encoding="utf-8")
            ev4 = session.step()
            assert ev4 is not None
            self.assertFalse(ev4["ok"])
            self.assertEqual(ev4["changedDomains"], ["ui"])
            mal = [d for d in ev4["diagnostics"] if d["code"] == "malformed_ui_themes_json"]
            self.assertEqual(len(mal), 1)
            self.assertEqual(mal[0]["file"], "ui/themes.json")
            self.assertEqual(mal[0]["line"], 3)
            self.assertIsNotNone(mal[0]["column"])

            # 4. Restore valid ui/themes.json -> incremental pass.
            themes_path.write_text(orig_themes_text, encoding="utf-8")
            ev5 = session.step()
            assert ev5 is not None
            self.assertTrue(ev5["ok"])
            self.assertTrue(ev5["uiThemes"]["ok"])
            self.assertEqual(ev5["changedDomains"], ["ui"])

            # Direct helper sanity check for RGBA numeric color tokens.
            rgba_diags, rgba_sum = validate_ui_themes_json(
                "ui/themes.json",
                json.dumps({
                    "schemaVersion": 1,
                    "defaultTheme": "rgba_ok",
                    "themes": [{
                        "id": "rgba_ok",
                        "tokens": [{"name": "color.bg", "kind": "color", "r": 12, "g": 34, "b": 56, "a": 255}],
                    }],
                }).encode("utf-8"),
            )
            self.assertEqual(rgba_diags, [])
            self.assertTrue(rgba_sum["ok"])

    def test_dev_watch_targeted_vfx_preflight_valid_and_cycle_mutations(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-watch-vfx-pf-") as tmp:
            proj = self._scaffold(Path(tmp))
            spark_path = proj / "vfx/spark_burst.effect.json"
            orig_spark = spark_path.read_text(encoding="utf-8")

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                session = DevWatchSession(proj)
                ev1 = session.step()
                assert ev1 is not None
                self.assertTrue(ev1["ok"])
                self.assertEqual(ev1["vfxPreflight"]["effectCount"], 1)
                self.assertEqual(ev1["vfxPreflight"]["passedCount"], 1)
                self.assertEqual(ev1["vfxPreflight"]["cycleCount"], 0)
                self.assertEqual(ev1["vfxPreflight"]["targeted"], ["vfx/spark_burst.effect.json"])
                self.assertGreater(ev1["vfxPreflight"]["totals"]["emitterCount"], 0)
                self.assertGreater(ev1["vfxPreflight"]["totals"]["maxLiveSlots"], 0)

                # 1. Add a second valid Schema-2 effect -> ONLY the new effect is targeted!
                trail_path = proj / "vfx/comet_trail.effect.json"
                trail_doc = {
                    "schema": 2,
                    "assetGuid": "ab00000000000088",
                    "clock": "visual",
                    "stepHz": 60,
                    "mode": "auto",
                    "recovery": "continuous",
                    "emitters": [{
                        "emitterId": 5,
                        "space": "world",
                        "maxParticles": 40,
                        "bursts": [{"time": 0.0, "count": 20}],
                        "lifetime": 0.6,
                        "outputs": [{
                            "kind": "quad",
                            "order": 0,
                            "material": "ab00000000000105",
                            "texture": "ab00000000000205",
                        }],
                    }],
                }
                trail_path.write_text(json.dumps(trail_doc, indent=2) + "\n", encoding="utf-8")
                ev2 = session.step()
                assert ev2 is not None
                self.assertTrue(ev2["ok"], ev2["diagnostics"])
                self.assertTrue(ev2["incremental"])
                self.assertEqual(ev2["changedDomains"], ["vfx"])
                self.assertEqual(ev2["validatedDomains"], ["vfx"])
                self.assertEqual(ev2["vfxPreflight"]["targeted"], ["vfx/comet_trail.effect.json"])
                self.assertEqual(ev2["vfxPreflight"]["effectCount"], 2)
                self.assertEqual(ev2["vfxPreflight"]["passedCount"], 2)
                self.assertGreater(ev2["vfxPreflight"]["totals"]["maxLiveSlots"], ev1["vfxPreflight"]["totals"]["maxLiveSlots"])
                human2 = format_watch_event(ev2)
                self.assertIn("VFX preflight: PASS", human2)
                self.assertIn("targeted=vfx/comet_trail.effect.json", human2)

                # 2. Mutate vfx/spark_burst.effect.json to introduce a 2-node onDeath cycle.
                # Verify targeted preflight runs ONLY on vfx/spark_burst.effect.json and reports structured cycle diagnostics.
                cyclic_doc = {
                    "schema": 2,
                    "assetGuid": "ab00000000000011",
                    "clock": "visual",
                    "stepHz": 60,
                    "mode": "auto",
                    "recovery": "continuous",
                    "emitters": [
                        {
                            "emitterId": 100,
                            "space": "world",
                            "maxParticles": 16,
                            "onDeath": {"source": 200, "count": 1},
                            "lifetime": 0.5,
                            "outputs": [{
                                "kind": "quad",
                                "order": 0,
                                "material": "ab00000000000101",
                                "texture": "ab00000000000201",
                            }],
                        },
                        {
                            "emitterId": 200,
                            "space": "world",
                            "maxParticles": 16,
                            "onDeath": {"source": 100, "count": 1},
                            "lifetime": 0.5,
                            "outputs": [{
                                "kind": "quad",
                                "order": 0,
                                "material": "ab00000000000101",
                                "texture": "ab00000000000201",
                            }],
                        },
                    ],
                }
                spark_path.write_text(json.dumps(cyclic_doc, indent=2) + "\n", encoding="utf-8")
                ev3 = session.step()
                assert ev3 is not None
                self.assertFalse(ev3["ok"])
                self.assertTrue(ev3["incremental"])
                self.assertEqual(ev3["changedDomains"], ["vfx"])
                self.assertEqual(ev3["vfxPreflight"]["targeted"], ["vfx/spark_burst.effect.json"])
                self.assertFalse(ev3["vfxPreflight"]["ok"])
                self.assertEqual(ev3["vfxPreflight"]["passedCount"], 1)
                self.assertEqual(ev3["vfxPreflight"]["failedCount"], 1)
                self.assertEqual(ev3["vfxPreflight"]["cycleCount"], 1)
                cyc = ev3["vfxPreflight"]["cycleErrors"][0]
                self.assertEqual(cyc["path"], "vfx/spark_burst.effect.json")
                self.assertEqual(cyc["code"], "dependency_cycle")
                self.assertEqual(set(cyc["idChain"]), {100, 200})
                # Confirm flat diagnostic also carries idChain + emitterId + fieldPath.
                diag_cyc = [d for d in ev3["diagnostics"] if d["code"] == "dependency_cycle"][0]
                self.assertEqual(set(diag_cyc["idChain"]), {100, 200})
                self.assertIn("fieldPath", diag_cyc)
                human3 = format_watch_event(ev3)
                self.assertIn("VFX preflight: FAIL", human3)
                self.assertIn("cycles=1", human3)
                self.assertIn("targeted=vfx/spark_burst.effect.json", human3)

                # 3. Restore vfx/spark_burst.effect.json -> passes cleanly and cycleCount resets to 0.
                spark_path.write_text(orig_spark, encoding="utf-8")
                ev4 = session.step()
                assert ev4 is not None
                self.assertTrue(ev4["ok"])
                self.assertEqual(ev4["vfxPreflight"]["targeted"], ["vfx/spark_burst.effect.json"])
                self.assertEqual(ev4["vfxPreflight"]["cycleCount"], 0)
                self.assertEqual(ev4["vfxPreflight"]["passedCount"], 2)
                self.assertEqual(ev4["vfxPreflight"]["failedCount"], 0)


class VfxPreflightCliTests(unittest.TestCase):
    def _multi_node_effect(self) -> dict:
        return {
            "schema": 2,
            "assetGuid": "ab00000000000042",
            "clock": "visual",
            "stepHz": 120,
            "seed": 1337,
            "mode": "auto",
            "recovery": "continuous",
            "emitters": [
                # Group 0: 3-node valid cascade (depth 2): 10 -> 20 -> 30
                {
                    "emitterId": 10,
                    "space": "world",
                    "maxParticles": 32,
                    "bursts": [{"time": 0.0, "count": 16}],
                    "lifetime": 0.5,
                    "size": [10, 10],
                    "alpha": [[0, 0], [0.2, 1], [1, 0]],
                    "outputs": [{
                        "kind": "quad",
                        "order": 0,
                        "material": "ab00000000000101",
                        "texture": "ab00000000000201",
                    }],
                },
                {
                    "emitterId": 20,
                    "space": "world",
                    "maxParticles": 48,
                    "onDeath": {"source": 10, "count": 2},
                    "lifetime": 0.4,
                    "outputs": [{
                        "kind": "trail",
                        "order": 1,
                        "material": "ab00000000000102",
                        "texture": "ab00000000000202",
                        "history": {"capacity": 16, "spacing": 2.0, "lifetime": 0.25, "width": 4.0, "keepTail": True},
                    }],
                },
                {
                    "emitterId": 30,
                    "space": "world",
                    "maxParticles": 64,
                    "onDeath": {"source": 20, "count": 1},
                    "lifetime": 0.3,
                    "outputs": [{
                        "kind": "quad",
                        "order": 2,
                        "material": "ab00000000000103",
                        "texture": "ab00000000000203",
                    }],
                },
                # Group 1: Independent analytic-eligible burst emitter 40
                {
                    "emitterId": 40,
                    "space": "local",
                    "maxParticles": 20,
                    "bursts": [{"time": 0.0, "count": 10}],
                    "lifetime": 0.6,
                    "outputs": [{
                        "kind": "quad",
                        "order": 0,
                        "material": "ab00000000000104",
                        "texture": "ab00000000000204",
                    }],
                },
            ],
        }

    def test_vfx_preflight_valid_multi_node_and_budget_summary(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-ok-") as tmp:
            proj = Path(tmp) / "vfx_proj"
            scaffold_project(proj, game_id="vfx_demo", template="minimal")
            multi_path = proj / "vfx/cascade_burst.effect.json"
            multi_path.write_text(json.dumps(self._multi_node_effect(), indent=2) + "\n", encoding="utf-8")

            # Also test Schema-1 emitter inclusion
            s1_path = proj / "vfx/legacy_s1.json"
            s1_path.write_text(
                json.dumps({
                    "schema": 1,
                    "maxParticles": 24,
                    "lifetimeMin": 0.2,
                    "lifetimeMax": 0.8,
                    "initialSizeMin": [4, 4],
                    "initialSizeMax": [8, 8],
                    "textureKey": "particle",
                }, indent=2) + "\n",
                encoding="utf-8",
            )
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["vfxJson"] = "vfx/legacy_s1.json"
            cfg["requiredProjectFiles"].extend(["vfx/cascade_burst.effect.json", "vfx/legacy_s1.json"])
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc, out, err = _run_cli(["vfx-preflight", "--project", str(proj), "--json"])
            self.assertEqual(rc, 0, err)
            report = json.loads(out)
            self.assertTrue(report["ok"])
            self.assertEqual(report["analyzer"], "python_fallback")
            self.assertEqual(report["effectCount"], 3)
            self.assertEqual(report["passedCount"], 3)
            self.assertEqual(report["failedCount"], 0)

            by_path = {e["path"]: e for e in report["effects"]}
            multi = by_path["vfx/cascade_burst.effect.json"]
            self.assertTrue(multi["ok"])
            self.assertEqual(multi["emitterCount"], 4)
            self.assertEqual(multi["groupCount"], 2)
            self.assertEqual(multi["deathEdgeCount"], 2)
            self.assertEqual(multi["maxCascadeDepth"], 2)
            self.assertEqual(multi["totals"]["maxLiveSlots"], 32 + 48 + 64 + 20)
            self.assertEqual(multi["totals"]["maxHistoryPoints"], 48 * 16)
            self.assertEqual(multi["totals"]["maxCascadeBirthRequestsPerStep"], 32 * 2 + 48 * 1)
            self.assertEqual(multi["groups"][0]["semanticCandidates"], ["cpu", "compute"])
            self.assertEqual(multi["groups"][1]["semanticCandidates"], ["cpu", "analytic", "compute"])
            self.assertEqual(len(multi["recommendedPathsByTier"]), 4)

            s1 = by_path["vfx/legacy_s1.json"]
            self.assertTrue(s1["ok"])
            self.assertEqual(s1["schema"], 1)
            self.assertEqual(s1["totals"]["maxLiveSlots"], 24)

            # Single-effect CLI targeting + human-readable report
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_one, out_one, err_one = _run_cli([
                    "vfx-preflight", "--project", str(proj), "--effect", "vfx/cascade_burst.effect.json",
                ])
            self.assertEqual(rc_one, 0, err_one)
            self.assertIn("vfx/cascade_burst.effect.json", out_one)
            self.assertIn("Result: PASS", out_one)

    def test_vfx_preflight_rejects_cycles_self_ref_and_excess_cascade_depth(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-bad-") as tmp:
            proj = Path(tmp) / "vfx_bad"
            scaffold_project(proj, game_id="vfx_bad_demo", template="minimal")

            # 1. 2-node onDeath cycle (10 -> 20 -> 10)
            cycle_path = proj / "vfx/cycle.effect.json"
            cycle_doc = {
                "schema": 2,
                "assetGuid": "ab00000000000051",
                "clock": "visual",
                "stepHz": 60,
                "mode": "auto",
                "recovery": "continuous",
                "emitters": [
                    {
                        "emitterId": 10,
                        "space": "world",
                        "maxParticles": 16,
                        "onDeath": {"source": 20, "count": 1},
                        "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                    {
                        "emitterId": 20,
                        "space": "world",
                        "maxParticles": 16,
                        "onDeath": {"source": 10, "count": 1},
                        "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                ],
            }
            cycle_path.write_text(json.dumps(cycle_doc, indent=2) + "\n", encoding="utf-8")

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc, out, _ = _run_cli([
                    "vfx-preflight", "--project", str(proj), "--effect", "vfx/cycle.effect.json", "--json",
                ])
            self.assertEqual(rc, 1)
            rep = json.loads(out)
            self.assertFalse(rep["ok"])
            self.assertEqual(rep["failedCount"], 1)
            errs = rep["effects"][0]["errors"]
            cyc_errs = [e for e in errs if e["code"] == "dependency_cycle"]
            self.assertEqual(len(cyc_errs), 1)
            self.assertEqual(set(cyc_errs[0]["idChain"]), {10, 20})

            # 2. Self-reference rejection
            self_doc = {
                "schema": 2,
                "assetGuid": "ab00000000000052",
                "clock": "visual",
                "stepHz": 60,
                "mode": "auto",
                "recovery": "continuous",
                "emitters": [{
                    "emitterId": 7,
                    "space": "world",
                    "maxParticles": 8,
                    "onDeath": {"source": 7, "count": 1},
                    "lifetime": 0.5,
                    "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                }],
            }
            self_res = analyze_schema2_effect_python(json.dumps(self_doc).encode("utf-8"), "self.effect.json")
            self.assertFalse(self_res["ok"])
            self.assertTrue(any(e["code"] == "self_reference" for e in self_res["errors"]))

            # 3. Cascade depth 3 (exceeds NEF1 max depth 2): 1 -> 2 -> 3 -> 4
            deep_doc = {
                "schema": 2,
                "assetGuid": "ab00000000000053",
                "clock": "visual",
                "stepHz": 60,
                "mode": "auto",
                "recovery": "continuous",
                "emitters": [
                    {
                        "emitterId": 1, "space": "world", "maxParticles": 8,
                        "bursts": [{"time": 0, "count": 4}], "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                    {
                        "emitterId": 2, "space": "world", "maxParticles": 8,
                        "onDeath": {"source": 1, "count": 1}, "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                    {
                        "emitterId": 3, "space": "world", "maxParticles": 8,
                        "onDeath": {"source": 2, "count": 1}, "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                    {
                        "emitterId": 4, "space": "world", "maxParticles": 8,
                        "onDeath": {"source": 3, "count": 1}, "lifetime": 0.5,
                        "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}],
                    },
                ],
            }
            deep_res = analyze_schema2_effect_python(json.dumps(deep_doc).encode("utf-8"), "deep.effect.json")
            self.assertFalse(deep_res["ok"])
            self.assertTrue(any(e["code"] == "cascade_depth_exceeded" for e in deep_res["errors"]))

            # 4. Path traversal on --effect rejected with rc=2
            rc_trav, _, err_trav = _run_cli([
                "vfx-preflight", "--project", str(proj), "--effect", "../escape.effect.json", "--json",
            ])
            self.assertEqual(rc_trav, 2)
            self.assertEqual(json.loads(err_trav)["code"], "path_traversal_rejected")

    def test_vfx_preflight_uses_native_nef1_cook_cli_when_available(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-cli-") as tmp:
            root = Path(tmp)
            proj = root / "vfx_native"
            scaffold_project(proj, game_id="vfx_native_demo", template="minimal")
            fake_cli = root / "nova_vfx_cook_cli"
            fake_cli.write_text("#!/bin/sh\n", encoding="utf-8")

            canned_native = {
                "ok": True,
                "assetGuid": "ab00000000000010",
                "sourceSha256": "0" * 64,
                "stepHz": 120,
                "mode": "auto",
                "qualityTier": "high",
                "emitterCount": 1,
                "groupCount": 1,
                "outputCount": 1,
                "deathEdgeCount": 0,
                "totals": {
                    "maxLiveSlots": 16,
                    "maxHistoryPoints": 0,
                    "maxParentEventsPerStep": 0,
                    "maxCascadeBirthRequestsPerStep": 0,
                },
                "estimatedPeakMemoryBytes": {"cpu": 1024, "analytic": 512, "compute": 768, "planBody": 400},
                "groups": [],
                "recommendedPathsByTier": [],
                "warnings": [],
            }

            class _Proc:
                returncode = 0
                stdout = json.dumps(canned_native).encode("utf-8")
                stderr = b""

            with patch("nova_builder.dev_watch.subprocess.run", return_value=_Proc()) as mock_run:
                rep = run_vfx_preflight(proj, effect_compiler=fake_cli)
            self.assertTrue(rep["ok"])
            self.assertEqual(rep["analyzer"], "nef1_cook_cli")
            self.assertEqual(rep["effects"][0]["analyzer"], "nef1_cook_cli")
            self.assertEqual(rep["totals"]["maxLiveSlots"], 16)
            mock_run.assert_called_once()
            invoked_argv = mock_run.call_args[0][0]
            self.assertEqual(invoked_argv[1], "preflight")


class PluginInitCliTests(unittest.TestCase):
    def test_plugin_init_scaffolds_valid_c99_project_and_manifest(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-plug-") as tmp:
            out_dir = Path(tmp) / "my_physics_ext"
            rc, out, err = _run_cli([
                "plugin-init",
                str(out_dir),
                "--name",
                "physics_bridge",
                "--json",
            ])
            self.assertEqual(rc, 0, err)
            res = json.loads(out)
            self.assertTrue(res["ok"])
            self.assertEqual(res["pluginId"], "physics_bridge")
            self.assertEqual(res["displayName"], "PhysicsBridge")
            self.assertEqual(res["cmakeTarget"], "nova_plugin_physics_bridge")
            self.assertEqual(res["entrySymbol"], "nova_extension_get_entry")
            self.assertEqual(res["contractSymbol"], "nova_extension_get_contract")
            self.assertEqual(res["abi"], {"major": 1, "minMinor": 0, "maxMinor": 0})

            expected_files = ("CMakeLists.txt", "README.md", "plugin.manifest.json", "src/plugin_main.c")
            self.assertEqual(tuple(res["files"]), expected_files)
            for rel in expected_files:
                self.assertTrue((out_dir / rel).is_file(), f"Missing scaffolded plugin file {rel}")

            manifest = json.loads((out_dir / "plugin.manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["schemaVersion"], 1)
            self.assertEqual(manifest["pluginId"], "physics_bridge")
            self.assertEqual(manifest["entrySymbol"], "nova_extension_get_entry")
            self.assertEqual(manifest["contractSymbol"], "nova_extension_get_contract")
            self.assertEqual(manifest["abi"], {"major": 1, "minMinor": 0, "maxMinor": 0})
            self.assertTrue(manifest["hotUpgrade"]["supported"])
            self.assertEqual(manifest["hotUpgrade"]["stateExportHook"], "nova_plugin_export_state")
            self.assertEqual(manifest["hotUpgrade"]["stateImportHook"], "nova_plugin_import_state")
            self.assertEqual(manifest["build"]["standard"], "c99")
            self.assertEqual(manifest["build"]["stl"], "forbidden")
            self.assertEqual(manifest["build"]["cmakeTarget"], "nova_plugin_physics_bridge")
            self.assertEqual(manifest["build"]["sources"], ["src/plugin_main.c"])
            self.assertIn("transactional_upgrade", manifest["capabilities"]["requiredHost"])

            c_src = (out_dir / "src/plugin_main.c").read_text(encoding="utf-8")
            for symbol in (
                '#include "nova_extension_api.h"',
                '#include "nova_extension_loader.h"',
                "NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info)",
                "NOVA_EXTENSION_EXPORT int32_t nova_extension_get_contract(NovaPluginContract* out_contract)",
                "NOVA_EXTENSION_EXPORT int32_t nova_plugin_export_state(",
                "NOVA_EXTENSION_EXPORT int32_t nova_plugin_import_state(",
                "NovaPluginContract",
                "NOVA_EXT_ERR_ABI_MAJOR_MISMATCH",
                "NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED",
                "plugin_snapshot",
                "plugin_restore",
                "NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION",
            ):
                self.assertIn(symbol, c_src)
            for forbidden in ("<vector>", "<string>", "std::", "namespace "):
                self.assertNotIn(forbidden, c_src)

            cmake = (out_dir / "CMakeLists.txt").read_text(encoding="utf-8")
            for needle in ("LANGUAGES C", "C_STANDARD 99", "nova_plugin_physics_bridge", "src/plugin_main.c", "nova_extension_api.h"):
                self.assertIn(needle, cmake)

            readme = (out_dir / "README.md").read_text(encoding="utf-8")
            for needle in ("ADR-0022", "nova_extension_get_entry", "nova_extension_get_contract", "cmake -S . -B build"):
                self.assertIn(needle, readme)

    def test_plugin_init_refuses_inside_engine_repo_per_adr0022(self) -> None:
        inside_dir = REPO_ROOT / "tmp_forbidden_external_plugin"
        rc, _, err = _run_cli(["plugin-init", str(inside_dir), "--name", "bad_location"])
        self.assertEqual(rc, 2)
        payload = json.loads(err)
        self.assertEqual(payload["stage"], "plugin-init")
        self.assertEqual(payload["code"], "inside_engine_repo")
        self.assertIn("ADR-0022", payload["message"])
        self.assertFalse(inside_dir.exists())

    def test_plugin_init_rejects_unsafe_plugin_ids(self) -> None:
        bad_ids = (
            "",
            "-leading_dash",
            "_leading_underscore",
            "com.has.dots",
            "has space",
            "path/sep",
            r"win\sep",
            "../escape",
            "con",
            "NUL",
            "x" * 48,
        )
        with tempfile.TemporaryDirectory(prefix="nova-dx-plug-badid-") as tmp:
            for idx, bad in enumerate(bad_ids):
                with self.subTest(plugin_id=bad):
                    with self.assertRaises(PluginScaffoldError) as ctx:
                        validate_plugin_id(bad)
                    self.assertEqual(ctx.exception.code, "invalid_plugin_id")
                    out_dir = Path(tmp) / f"plug_{idx}"
                    rc, _, err = _run_cli(["plugin-init", str(out_dir), f"--name={bad}"])
                    self.assertEqual(rc, 2)
                    self.assertEqual(json.loads(err)["code"], "invalid_plugin_id")
                    self.assertFalse(out_dir.exists())

    def test_plugin_init_refuses_non_empty_dir_unless_force(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-plug-nonempty-") as tmp:
            target = Path(tmp) / "existing_plugin"
            target.mkdir()
            sentinel = target / "keep.txt"
            sentinel.write_text("do not overwrite", encoding="utf-8")

            rc, _, err = _run_cli(["plugin-init", str(target), "--name", "demo_plug"])
            self.assertEqual(rc, 2)
            self.assertEqual(json.loads(err)["code"], "non_empty_target_dir")
            self.assertFalse((target / "plugin.manifest.json").exists())
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "do not overwrite")

            rc_force, out_force, err_force = _run_cli([
                "plugin-init", str(target), "--name", "demo_plug", "--force",
            ])
            self.assertEqual(rc_force, 0, err_force)
            self.assertIn("Scaffolded NovaEngine C99 native plugin", out_force)
            self.assertTrue((target / "plugin.manifest.json").is_file())
            self.assertTrue((target / "src/plugin_main.c").is_file())

    def test_plugin_init_rejects_file_as_target_dir(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-plug-file-") as tmp:
            file_path = Path(tmp) / "not_a_dir"
            file_path.write_text("plain file", encoding="utf-8")
            with self.assertRaises(PluginScaffoldError) as ctx:
                scaffold_plugin(file_path, plugin_id="valid_plugin")
            self.assertEqual(ctx.exception.code, "target_not_directory")


class VfxInitCliTests(unittest.TestCase):
    def test_vfx_init_all_four_presets_pass_vfx_preflight(self) -> None:
        expected_meta = {
            "burst_sparks": ("c300000000000001", 2),
            "smoke_plume": ("c300000000000002", 2),
            "hit_flash": ("c300000000000003", 3),
            "weapon_trail": ("c300000000000004", 2),
        }
        self.assertEqual(set(VFX_PRESETS), set(expected_meta))

        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-init-") as tmp:
            root = Path(tmp)
            for preset in VFX_PRESETS:
                with self.subTest(preset=preset):
                    out_file = root / "effects" / f"{preset}.effect.json"
                    with patch("nova_builder.plugin_scaffold._resolve_optional_vfx_cli", return_value=None):
                        rc, out, err = _run_cli([
                            "vfx-init",
                            str(out_file),
                            "--preset",
                            preset,
                            "--json",
                        ])
                    self.assertEqual(rc, 0, err)
                    init_res = json.loads(out)
                    exp_guid, exp_emitters = expected_meta[preset]
                    self.assertTrue(init_res["ok"])
                    self.assertEqual(init_res["preset"], preset)
                    self.assertEqual(init_res["schema"], 2)
                    self.assertEqual(init_res["assetGuid"], exp_guid)
                    self.assertEqual(init_res["emitterCount"], exp_emitters)
                    self.assertEqual(init_res["generator"], "python_fallback")
                    self.assertTrue(out_file.is_file())

                    # Generated preset MUST immediately pass `nova_build.py vfx-preflight --json`.
                    with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                        pf_rc, pf_out, pf_err = _run_cli([
                            "vfx-preflight",
                            "--effect",
                            str(out_file),
                            "--json",
                        ])
                    self.assertEqual(pf_rc, 0, f"{preset} preflight failed: {pf_out}\n{pf_err}")
                    pf_res = json.loads(pf_out)
                    self.assertTrue(pf_res["ok"], pf_res)
                    self.assertEqual(pf_res["passedCount"], 1)
                    self.assertEqual(pf_res["failedCount"], 0)
                    self.assertEqual(pf_res["errorCount"], 0)
                    self.assertEqual(pf_res["effects"][0]["assetGuid"], exp_guid)
                    self.assertEqual(pf_res["effects"][0]["emitterCount"], exp_emitters)

    def test_vfx_init_rejects_invalid_preset_and_adr0022_and_existing_file(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-err-") as tmp:
            root = Path(tmp)
            # 1. Invalid preset refused cleanly with rc=2
            bad_out = root / "bad.effect.json"
            rc_bad, _, err_bad = _run_cli(["vfx-init", str(bad_out), "--preset", "plasma_nova"])
            self.assertEqual(rc_bad, 2)
            payload_bad = json.loads(err_bad)
            self.assertEqual(payload_bad["stage"], "vfx-init")
            self.assertEqual(payload_bad["code"], "invalid_vfx_preset")
            self.assertFalse(bad_out.exists())

            # 2. ADR-0022 inside-repo refusal
            inside_file = REPO_ROOT / "tmp_forbidden_preset.effect.json"
            rc_in, _, err_in = _run_cli(["vfx-init", str(inside_file), "--preset", "burst_sparks"])
            self.assertEqual(rc_in, 2)
            payload_in = json.loads(err_in)
            self.assertEqual(payload_in["code"], "inside_engine_repo")
            self.assertIn("ADR-0022", payload_in["message"])
            self.assertFalse(inside_file.exists())

            # 3. Existing file refused without --force, overwritten with --force
            existing = root / "sparks.effect.json"
            existing.write_text('{"sentinel": true}\n', encoding="utf-8")
            rc_ex, _, err_ex = _run_cli(["vfx-init", str(existing), "--preset", "burst_sparks"])
            self.assertEqual(rc_ex, 2)
            self.assertEqual(json.loads(err_ex)["code"], "target_file_exists")
            self.assertEqual(existing.read_text(encoding="utf-8"), '{"sentinel": true}\n')

            with patch("nova_builder.plugin_scaffold._resolve_optional_vfx_cli", return_value=None):
                rc_ov, out_ov, err_ov = _run_cli([
                    "vfx-init", str(existing), "--preset", "weapon_trail", "--force",
                ])
            self.assertEqual(rc_ov, 0, err_ov)
            self.assertIn("weapon_trail", out_ov)
            self.assertEqual(json.loads(existing.read_text(encoding="utf-8"))["assetGuid"], "c300000000000004")

            # 4. Existing directory target rejected
            as_dir = root / "is_a_dir"
            as_dir.mkdir()
            with self.assertRaises(PluginScaffoldError) as ctx_dir:
                init_vfx_preset(as_dir, preset="hit_flash")
            self.assertEqual(ctx_dir.exception.code, "target_is_directory")

    def test_vfx_init_delegates_to_native_nef1_cook_cli_when_available(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-vfx-cli-") as tmp:
            root = Path(tmp)
            fake_cli = root / "nova_vfx_cook_cli"
            fake_cli.write_text("#!/bin/sh\n", encoding="utf-8")
            out_file = root / "native_smoke.effect.json"

            canned_doc = {
                "schema": 2,
                "assetGuid": "c300000000000002",
                "clock": "visual",
                "stepHz": 60,
                "seed": 2002,
                "mode": "auto",
                "recovery": "continuous",
                "emitters": [{
                    "emitterId": 10,
                    "space": "world",
                    "maxParticles": 16,
                    "bursts": [{"time": 0, "count": 8}],
                    "lifetime": 1.0,
                    "outputs": [{
                        "kind": "quad",
                        "order": 0,
                        "material": "c300000000000102",
                        "texture": "c300000000000203",
                    }],
                }],
            }

            class _Proc:
                returncode = 0
                stdout = b'{"ok":true}\n'
                stderr = b""

            def _fake_run(argv: list[str], **_kwargs: object) -> _Proc:
                self.assertEqual(argv[1], "init-preset")
                self.assertEqual(argv[2], "smoke_plume")
                self.assertEqual(argv[3], "--out")
                Path(argv[4]).write_text(json.dumps(canned_doc, indent=2) + "\n", encoding="utf-8")
                return _Proc()

            with patch("nova_builder.plugin_scaffold.subprocess.run", side_effect=_fake_run) as mock_run:
                res = init_vfx_preset(out_file, preset="smoke_plume", effect_compiler=fake_cli)
            self.assertTrue(res["ok"])
            self.assertEqual(res["generator"], "nef1_cook_cli")
            self.assertEqual(res["assetGuid"], "c300000000000002")
            self.assertEqual(res["emitterCount"], 1)
            mock_run.assert_called_once()


def _make_spirv13_payload() -> bytes:
    # Minimal valid SPIR-V 1.3 header (magic, version=1.3, gen=0, bound=4, schema=0) + 1 word.
    return struct.pack("<6I", 0x07230203, 0x00010300, 0, 4, 0, 0x00010000)


def _make_dxil_payload(stage_bit: int) -> bytes:
    # Minimal valid DXBC container with a signed-shaped digest and DXIL program part.
    stage_kind = 1 if stage_bit == STAGE_VERTEX else (0 if stage_bit == STAGE_FRAGMENT else 5)
    profile = (stage_kind << 16) | 0x0060
    return struct.pack(
        "<4s16s5I4sIc4sIII4sIII4s",
        b"DXBC",
        b"\x22" * 16,
        1,
        85,
        2,
        40,
        49,
        b"TEST",
        1,
        b"x",
        b"DXIL",
        28,
        profile,
        7,
        b"DXIL",
        0x100,
        16,
        4,
        b"BC\xc0\xde",
    )


def _make_glsl_es300_payload(stage_bit: int) -> bytes:
    if stage_bit == STAGE_VERTEX:
        return b"#version 300 es\nprecision highp float;\nvoid main() { gl_Position = vec4(0.0); }\n"
    return b"#version 300 es\nprecision mediump float;\nout vec4 fragColor;\nvoid main() { fragColor = vec4(1.0); }\n"


def _reseal_nvsh(blob: bytearray) -> bytes:
    blob[NVSH_BUNDLE_CHECKSUM_OFFSET : NVSH_BUNDLE_CHECKSUM_OFFSET + 32] = bytes(32)
    blob[NVSH_BUNDLE_CHECKSUM_OFFSET : NVSH_BUNDLE_CHECKSUM_OFFSET + 32] = hashlib.sha256(blob).digest()
    return bytes(blob)


def _build_nvsh_v1_fixture(bundle_backend: int, variants: list[dict[str, object]]) -> bytes:
    """Pure test helper producing valid NVSH v1 wire bytes (including Auto & Compute)."""
    string_table = bytearray()

    def _add_str(text: str) -> tuple[int, int]:
        raw = text.encode("utf-8")
        off = len(string_table)
        string_table.extend(raw)
        string_table.append(0)
        return off, len(raw)

    entry_metas: list[dict[str, object]] = []
    uniform_metas: list[tuple[int, int, int, int, int]] = []
    sampler_metas: list[tuple[int, int, int, int, int, int, int]] = []
    payload_cursor = 0

    for v in variants:
        sid = str(v["shaderId"])
        vk = str(v["variantKey"])
        ep = str(v["entryPoint"])
        sid_off, sid_len = _add_str(sid)
        vk_off, vk_len = _add_str(vk)
        ep_off, ep_len = _add_str(ep)

        u_start = len(uniform_metas)
        u_list = list(v.get("uniformBlocks", ()))  # type: ignore[arg-type]
        for grp, bnd, bidx, bname in u_list:
            noff, nlen = _add_str(str(bname))
            uniform_metas.append((int(grp), int(bnd), int(bidx), noff, nlen))

        s_start = len(sampler_metas)
        s_list = list(v.get("combinedSamplers", ()))  # type: ignore[arg-type]
        for ig, ib, sg, sb, unit, uname in s_list:
            noff, nlen = _add_str(str(uname))
            sampler_metas.append((int(ig), int(ib), int(sg), int(sb), int(unit), noff, nlen))

        payload = bytes(v["payload"])  # type: ignore[arg-type]
        payload_cursor = (payload_cursor + 3) & ~3
        payload_rel_off = payload_cursor
        payload_cursor += len(payload)

        payload_sha = hashlib.sha256(payload).digest()
        layout_sha = bytes.fromhex(str(v.get("layoutSha256", "33" * 32)))
        refl_sha = bytes.fromhex(str(v.get("reflectionSha256", "44" * 32)))
        stage_bit = int(v["stageBit"])  # type: ignore[arg-type]
        t_backend = int(v["targetBackend"])  # type: ignore[arg-type]
        p_fmt = int(v["payloadFormat"])  # type: ignore[arg-type]
        surf = int(v.get("surfaceKind", SURFACE_DIRECT))  # type: ignore[arg-type]

        vh = hashlib.sha256()
        vh.update(b"NVSHVAR1")
        for s in (sid, vk, ep):
            sb = s.encode("utf-8")
            vh.update(struct.pack("<Q", len(sb)))
            if sb:
                vh.update(sb)
        vh.update(struct.pack("<IBBBB", stage_bit, t_backend, p_fmt, surf, 1))
        vh.update(layout_sha)
        vh.update(payload_sha)
        vhash64 = struct.unpack_from("<Q", vh.digest(), 0)[0] or 1

        entry_metas.append({
            "sid_off": sid_off, "sid_len": sid_len,
            "vk_off": vk_off, "vk_len": vk_len,
            "ep_off": ep_off, "ep_len": ep_len,
            "stage_bit": stage_bit, "target_backend": t_backend,
            "payload_format": p_fmt, "surface_kind": surf,
            "compiled": bool(v.get("compiled", True)),
            "sampler_slots": int(v.get("samplerSlotCount", len(s_list))),  # type: ignore[arg-type]
            "uniform_blocks": int(v.get("uniformBlockCount", len(u_list))),  # type: ignore[arg-type]
            "vertex_attrs": int(v.get("vertexAttributeCount", 0)),  # type: ignore[arg-type]
            "payload_rel_off": payload_rel_off,
            "payload": payload,
            "u_start": u_start, "u_len": len(u_list),
            "s_start": s_start, "s_len": len(s_list),
            "vhash64": vhash64,
            "payload_sha": payload_sha, "refl_sha": refl_sha, "layout_sha": layout_sha,
        })

    entry_off = NVSH_HEADER_SIZE
    uniform_off = entry_off + len(entry_metas) * NVSH_V1_ENTRY_SIZE
    sampler_off = uniform_off + len(uniform_metas) * NVSH_V1_UNIFORM_REMAP_SIZE
    string_off = sampler_off + len(sampler_metas) * NVSH_V1_SAMPLER_REMAP_SIZE
    payload_region_off = (string_off + len(string_table) + 3) & ~3
    total_size = payload_region_off + payload_cursor

    buf = bytearray(total_size)
    struct.pack_into(
        "<IHHIBxxx10I",
        buf,
        0,
        NVSH_MAGIC,
        NVSH_V1_VERSION,
        0,
        NVSH_HEADER_SIZE,
        bundle_backend,
        total_size,
        len(entry_metas),
        entry_off,
        len(uniform_metas),
        uniform_off,
        len(sampler_metas),
        sampler_off,
        string_off,
        len(string_table),
        payload_region_off,
    )
    for idx, m in enumerate(entry_metas):
        e_off = entry_off + idx * NVSH_V1_ENTRY_SIZE
        flags = 1 if m["compiled"] else 0
        abs_payload = payload_region_off + int(m["payload_rel_off"])  # type: ignore[arg-type]
        payload = bytes(m["payload"])  # type: ignore[arg-type]
        struct.pack_into(
            "<7I4BI4H7IQ",
            buf,
            e_off,
            m["sid_off"], m["sid_len"],
            m["vk_off"], m["vk_len"],
            m["ep_off"], m["ep_len"],
            m["stage_bit"],
            m["target_backend"], m["payload_format"], m["surface_kind"], 0,
            flags,
            m["sampler_slots"], m["uniform_blocks"], m["vertex_attrs"], 0,
            abs_payload, len(payload),
            m["u_start"], m["u_len"],
            m["s_start"], m["s_len"],
            0,
            m["vhash64"],
        )
        buf[e_off + 80 : e_off + 112] = bytes(m["payload_sha"])  # type: ignore[arg-type]
        buf[e_off + 112 : e_off + 144] = bytes(m["refl_sha"])  # type: ignore[arg-type]
        buf[e_off + 144 : e_off + 176] = bytes(m["layout_sha"])  # type: ignore[arg-type]
        buf[abs_payload : abs_payload + len(payload)] = payload

    for idx, um in enumerate(uniform_metas):
        struct.pack_into("<5I", buf, uniform_off + idx * NVSH_V1_UNIFORM_REMAP_SIZE, *um)
    for idx, sm in enumerate(sampler_metas):
        struct.pack_into("<7I", buf, sampler_off + idx * NVSH_V1_SAMPLER_REMAP_SIZE, *sm)
    buf[string_off : string_off + len(string_table)] = string_table
    return _reseal_nvsh(buf)


def _build_nvsh_v2_metal_fixture(*, include_compute: bool = True) -> bytes:
    """Build a valid RFC-0014 §6.1 NVSH v2 Metal bundle with VS/PS/(CS) stages and MTLB payload."""
    min_ios = 15 << 16  # 15.0.0
    msl_ver = (2 << 16) | (4 << 8)  # 2.4.0

    funcs = [(0, b"vsMain"), (1, b"fsMain")]
    if include_compute:
        funcs.append((2, b"csMain"))

    records = b"".join(
        struct.pack("<I4s5H4sH7s4sHB4s", 42, b"VERS", 8, 2, 4, 2, 4, b"NAME", 7, name + b"\x00", b"TYPE", 1, kind, b"ENDT")
        for kind, name in funcs
    )
    mtlb = bytearray(92) + records + bytes(4)
    struct.pack_into("<4s5HBBQQQ", mtlb, 0, b"MTLB", 1, 2, 6, 0x8200, 15, 0, 0, len(mtlb), 88, len(records))
    struct.pack_into("<QQI", mtlb, 72, 92 + len(records), 4, len(funcs))
    mtlb_bytes = bytes(mtlb)
    mtlb_sha = hashlib.sha256(mtlb_bytes).digest()

    # Stages: VS (1 buffer binding at slot 2), PS (1 texture@0 + 1 sampler@0), optional CS (1 buffer@0)
    stage_specs: list[tuple[bytes, int, bytes, list[tuple[int, int, int, int, int]]]] = [
        (b"\x11" * 32, STAGE_VERTEX, b"vsMain", [(0, 0, 0, 1, 2)]),
        (b"\x22" * 32, STAGE_FRAGMENT, b"fsMain", [(0, 0, 0, 2, 0), (0, 1, 0, 3, 0)]),
    ]
    if include_compute:
        stage_specs.append((b"\x33" * 32, STAGE_COMPUTE, b"csMain", [(0, 0, 0, 1, 0)]))

    stages = len(stage_specs)
    libraries = 1
    all_maps: list[tuple[int, int, int, int, int]] = []
    for _, _, _, bnds in stage_specs:
        all_maps.extend(bnds)
    mappings = len(all_maps)

    names_blob = b"".join(ep for _, _, ep, _ in stage_specs)
    lib_off = 88 + 128 * stages
    map_off = lib_off + 48 * libraries
    names_off = map_off + 20 * mappings
    payload_off = (names_off + len(names_blob) + 7) & ~7
    total_size = payload_off + len(mtlb_bytes)

    buf = bytearray(total_size)
    struct.pack_into(
        "<4sHHI4B10I",
        buf,
        0,
        b"NVSH",
        2,
        0,
        88,
        5,
        1,
        1,
        0,
        total_size,
        stages,
        88,
        libraries,
        lib_off,
        mappings,
        map_off,
        names_off,
        len(names_blob),
        payload_off,
    )
    name_cursor = names_off
    map_cursor = 0
    for idx, (key, stage_bit, ep_bytes, bnds) in enumerate(stage_specs):
        row_off = 88 + idx * 128
        struct.pack_into(
            "<32s32s32sBBH5IQ",
            buf,
            row_off,
            key,
            b"\xaa" * 32,
            b"\xbb" * 32,
            stage_bit,
            SURFACE_DIRECT,
            0,
            0,
            name_cursor,
            len(ep_bytes),
            map_cursor,
            len(bnds),
            0,
        )
        buf[name_cursor : name_cursor + len(ep_bytes)] = ep_bytes
        name_cursor += len(ep_bytes)
        map_cursor += len(bnds)

    struct.pack_into("<32s4I", buf, lib_off, mtlb_sha, payload_off, len(mtlb_bytes), min_ios, msl_ver)
    for idx, row in enumerate(all_maps):
        struct.pack_into("<5I", buf, map_off + idx * 20, *row)
    buf[payload_off : payload_off + len(mtlb_bytes)] = mtlb_bytes
    return _reseal_nvsh(buf)


class ShaderInspectCliTests(unittest.TestCase):
    def test_nvsh_v1_spirv_dxil_glsl_and_auto_bundles(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-nvsh-v1-") as tmp:
            root = Path(tmp)

            # 1. NVSH v1 Vulkan SPIR-V 1.3 (VS + PS + CS)
            spv_blob = _build_nvsh_v1_fixture(BACKEND_VULKAN, [
                {
                    "shaderId": "Sprite.VS", "variantKey": "vk_vs_01", "entryPoint": "vsMain",
                    "stageBit": STAGE_VERTEX, "targetBackend": BACKEND_VULKAN,
                    "payloadFormat": PAYLOAD_FMT_SPIRV13, "payload": _make_spirv13_payload(),
                    "uniformBlockCount": 1, "samplerSlotCount": 0, "vertexAttributeCount": 3,
                },
                {
                    "shaderId": "Sprite.PS", "variantKey": "vk_ps_01", "entryPoint": "psMain",
                    "stageBit": STAGE_FRAGMENT, "targetBackend": BACKEND_VULKAN,
                    "payloadFormat": PAYLOAD_FMT_SPIRV13, "payload": _make_spirv13_payload(),
                    "uniformBlockCount": 1, "samplerSlotCount": 2, "vertexAttributeCount": 0,
                },
                {
                    "shaderId": "Particles.CS", "variantKey": "vk_cs_01", "entryPoint": "csSimulate",
                    "stageBit": STAGE_COMPUTE, "targetBackend": BACKEND_VULKAN,
                    "payloadFormat": PAYLOAD_FMT_SPIRV13, "payload": _make_spirv13_payload(),
                    "uniformBlockCount": 2, "samplerSlotCount": 0, "vertexAttributeCount": 0,
                },
            ])
            spv_path = root / "vulkan_spirv.nvsh"
            spv_path.write_bytes(spv_blob)

            rc, out, err = _run_cli(["shader-inspect", str(spv_path), "--json"])
            self.assertEqual(rc, 0, err)
            res = json.loads(out)
            self.assertTrue(res["ok"])
            self.assertEqual(res["integrityStatus"], "ok")
            self.assertEqual(res["cppIntegrityStatus"], "Valid")
            self.assertEqual(res["formatVersion"], 1)
            self.assertEqual(res["bundleBackend"], "Vulkan")
            self.assertEqual(res["totalBytes"], len(spv_blob))
            self.assertEqual(res["fileSha256"], hashlib.sha256(spv_blob).hexdigest())
            self.assertEqual(res["stageMask"], ["VS", "PS", "CS"])
            self.assertEqual(res["stageMaskBits"], 7)
            self.assertEqual(res["payloadFormats"], ["Spirv13"])
            self.assertEqual(res["entryPoints"], ["vsMain", "psMain", "csSimulate"])
            self.assertEqual(res["variantCount"], 3)
            self.assertEqual(res["compiledVariantCount"], 3)
            self.assertEqual(res["uniformBlockCount"], 4)
            self.assertEqual(res["samplerBindingCount"], 2)
            self.assertEqual(res["totalBindingCount"], 6)
            self.assertEqual(res["vertexAttributeCount"], 3)

            # Human-readable output
            rc_txt, out_txt, err_txt = _run_cli(["shader-inspect", str(spv_path)])
            self.assertEqual(rc_txt, 0, err_txt)
            self.assertIn("OK (NVSH v1)", out_txt)
            self.assertIn("Backend: Vulkan", out_txt)
            self.assertIn("Stages: VS, PS, CS", out_txt)
            self.assertIn("Payload Formats: Spirv13", out_txt)
            self.assertIn("csSimulate [CS/Spirv13]", out_txt)

            # 2. NVSH v1 D3D12 DXIL (VS + PS + CS)
            dxil_blob = _build_nvsh_v1_fixture(BACKEND_D3D12, [
                {
                    "shaderId": "Dx.VS", "variantKey": "dx_vs", "entryPoint": "VSMain",
                    "stageBit": STAGE_VERTEX, "targetBackend": BACKEND_D3D12,
                    "payloadFormat": PAYLOAD_FMT_DXIL, "payload": _make_dxil_payload(STAGE_VERTEX),
                    "uniformBlockCount": 1, "vertexAttributeCount": 4,
                },
                {
                    "shaderId": "Dx.PS", "variantKey": "dx_ps", "entryPoint": "PSMain",
                    "stageBit": STAGE_FRAGMENT, "targetBackend": BACKEND_D3D12,
                    "payloadFormat": PAYLOAD_FMT_DXIL, "payload": _make_dxil_payload(STAGE_FRAGMENT),
                    "samplerSlotCount": 3,
                },
                {
                    "shaderId": "Dx.CS", "variantKey": "dx_cs", "entryPoint": "CSMain",
                    "stageBit": STAGE_COMPUTE, "targetBackend": BACKEND_D3D12,
                    "payloadFormat": PAYLOAD_FMT_DXIL, "payload": _make_dxil_payload(STAGE_COMPUTE),
                    "uniformBlockCount": 1,
                },
            ])
            dxil_path = root / "windows_dxil.nvsh"
            dxil_path.write_bytes(dxil_blob)
            rc_dx, out_dx, err_dx = _run_cli(["shader-inspect", str(dxil_path), "--json"])
            self.assertEqual(rc_dx, 0, err_dx)
            res_dx = json.loads(out_dx)
            self.assertTrue(res_dx["ok"])
            self.assertEqual(res_dx["integrityStatus"], "ok")
            self.assertEqual(res_dx["bundleBackend"], "D3D12")
            self.assertEqual(res_dx["stageMask"], ["VS", "PS", "CS"])
            self.assertEqual(res_dx["payloadFormats"], ["Dxil"])
            self.assertEqual(res_dx["entryPoints"], ["VSMain", "PSMain", "CSMain"])
            self.assertEqual(res_dx["totalBindingCount"], 5)

            # 3. NVSH v1 WebGL2 GLSL ES 3.00 with uniform & sampler remap tables
            glsl_blob = _build_nvsh_v1_fixture(BACKEND_WEBGL2, [
                {
                    "shaderId": "Gl.VS", "variantKey": "gl_vs", "entryPoint": "main",
                    "stageBit": STAGE_VERTEX, "targetBackend": BACKEND_WEBGL2,
                    "payloadFormat": PAYLOAD_FMT_GLSL_ES300, "payload": _make_glsl_es300_payload(STAGE_VERTEX),
                    "uniformBlocks": [(0, 0, 0, "FrameUBO")],
                    "vertexAttributeCount": 2,
                },
                {
                    "shaderId": "Gl.PS", "variantKey": "gl_ps", "entryPoint": "main",
                    "stageBit": STAGE_FRAGMENT, "targetBackend": BACKEND_WEBGL2,
                    "payloadFormat": PAYLOAD_FMT_GLSL_ES300, "payload": _make_glsl_es300_payload(STAGE_FRAGMENT),
                    "combinedSamplers": [(0, 0, 0, 1, 0, "uAlbedoTex")],
                },
            ])
            res_gl = inspect_shader_package_bytes(glsl_blob)
            self.assertTrue(res_gl["ok"])
            self.assertEqual(res_gl["bundleBackend"], "WebGL2")
            self.assertEqual(res_gl["stageMask"], ["VS", "PS"])
            self.assertEqual(res_gl["payloadFormats"], ["GlslEs300"])
            self.assertEqual(res_gl["entryPoints"], ["main"])
            self.assertEqual(len(res_gl["entryPointDetails"]), 2)
            self.assertEqual(res_gl["uniformBlockCount"], 1)
            self.assertEqual(res_gl["uniformRemapCount"], 1)
            self.assertEqual(res_gl["samplerBindingCount"], 1)
            self.assertEqual(res_gl["samplerRemapCount"], 1)
            self.assertEqual(res_gl["totalBindingCount"], 2)

            # 4. NVSH v1 Legacy Auto multi-backend bundle (SPIR-V + GLSL ES 3.00 + DXIL)
            auto_blob = _build_nvsh_v1_fixture(BACKEND_AUTO, [
                {
                    "shaderId": "Multi.VS", "variantKey": "k_shared", "entryPoint": "vsMain",
                    "stageBit": STAGE_VERTEX, "targetBackend": BACKEND_VULKAN,
                    "payloadFormat": PAYLOAD_FMT_SPIRV13, "payload": _make_spirv13_payload(),
                },
                {
                    "shaderId": "Multi.PS", "variantKey": "k_shared", "entryPoint": "main",
                    "stageBit": STAGE_FRAGMENT, "targetBackend": BACKEND_WEBGL2,
                    "payloadFormat": PAYLOAD_FMT_GLSL_ES300, "payload": _make_glsl_es300_payload(STAGE_FRAGMENT),
                },
                {
                    "shaderId": "Multi.CS", "variantKey": "k_cs", "entryPoint": "csMain",
                    "stageBit": STAGE_COMPUTE, "targetBackend": BACKEND_D3D12,
                    "payloadFormat": PAYLOAD_FMT_DXIL, "payload": _make_dxil_payload(STAGE_COMPUTE),
                },
            ])
            res_auto = inspect_shader_package_bytes(auto_blob)
            self.assertTrue(res_auto["ok"])
            self.assertEqual(res_auto["bundleBackend"], "Auto")
            self.assertEqual(res_auto["stageMask"], ["VS", "PS", "CS"])
            self.assertEqual(res_auto["payloadFormats"], ["Spirv13", "GlslEs300", "Dxil"])
            self.assertEqual(res_auto["entryPoints"], ["vsMain", "main", "csMain"])

    def test_nvsh_v2_metal_mtlb_inspection_json_and_text(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-nvsh-v2-") as tmp:
            metal_blob = _build_nvsh_v2_metal_fixture(include_compute=True)
            metal_path = Path(tmp) / "ios_metal.nvsh"
            metal_path.write_bytes(metal_blob)

            rc, out, err = _run_cli(["shader-inspect", str(metal_path), "--json"])
            self.assertEqual(rc, 0, err)
            res = json.loads(out)
            self.assertTrue(res["ok"])
            self.assertEqual(res["integrityStatus"], "ok")
            self.assertEqual(res["cppIntegrityStatus"], "Valid")
            self.assertEqual(res["formatVersion"], 2)
            self.assertEqual(res["bundleBackend"], "Metal")
            self.assertEqual(res["totalBytes"], len(metal_blob))
            self.assertEqual(res["fileSha256"], hashlib.sha256(metal_blob).hexdigest())
            self.assertEqual(res["stageMask"], ["VS", "PS", "CS"])
            self.assertEqual(res["stageMaskBits"], 7)
            self.assertEqual(res["payloadFormats"], ["MetalLibrary"])
            self.assertEqual(res["entryPoints"], ["vsMain", "fsMain", "csMain"])
            self.assertEqual(res["variantCount"], 3)
            self.assertEqual(res["compiledVariantCount"], 3)
            self.assertEqual(res["metalLibraryCount"], 1)
            self.assertEqual(res["metalMinIosVersion"], "15.0.0")
            self.assertEqual(res["metalMslVersion"], "2.4.0")
            self.assertEqual(res["uniformBlockCount"], 2)  # VS buffer + CS buffer
            self.assertEqual(res["samplerBindingCount"], 2)  # PS texture + PS sampler
            self.assertEqual(res["metalBindingCount"], 4)
            self.assertEqual(res["totalBindingCount"], 4)

            rc_txt, out_txt, err_txt = _run_cli(["shader-inspect", str(metal_path)])
            self.assertEqual(rc_txt, 0, err_txt)
            self.assertIn("OK (NVSH v2)", out_txt)
            self.assertIn("Backend: Metal", out_txt)
            self.assertIn("Metal: libraries=1, minIOS=15.0.0, MSL=2.4.0", out_txt)
            self.assertIn("Payload Formats: MetalLibrary", out_txt)

    def test_shader_inspect_on_real_web_export_nvsh(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-nvsh-web-") as tmp:
            root = Path(tmp)
            proj_dir = root / "web_game"
            dist_dir = root / "web_dist"
            scaffold_project(proj_dir, game_id="shader_web_demo", template="minimal")

            exp_rc, _exp_out, exp_err = _run_cli([
                "export",
                "--project", str(proj_dir),
                "--target", "web",
                "--profile", "release-2d-web-source",
                "--out", str(dist_dir),
            ])
            self.assertEqual(exp_rc, 0, exp_err)

            nvsh_files = sorted(dist_dir.rglob("*.nvsh"))
            self.assertGreaterEqual(len(nvsh_files), 1, "Expected at least one .nvsh bundle in Web export")
            nvsh_path = nvsh_files[0]

            rc, out, err = _run_cli(["shader-inspect", str(nvsh_path), "--json"])
            self.assertEqual(rc, 0, err)
            res = json.loads(out)
            self.assertTrue(res["ok"], res)
            self.assertEqual(res["integrityStatus"], "ok")
            self.assertEqual(res["formatVersion"], 1)
            self.assertEqual(res["bundleBackend"], "WebGL2")
            self.assertEqual(res["stageMask"], ["VS", "PS"])
            self.assertEqual(res["payloadFormats"], ["GlslEs300"])
            self.assertEqual(res["variantCount"], 4)
            self.assertEqual(res["compiledVariantCount"], 4)
            self.assertEqual(res["uncompiledVariantCount"], 0)
            self.assertEqual(res["fileSha256"], hashlib.sha256(nvsh_path.read_bytes()).hexdigest())
            self.assertGreater(res["uniformBlockCount"], 0)
            self.assertGreater(res["samplerBindingCount"], 0)
            self.assertEqual(res["entryPoints"], ["main"])

            # Verify human-readable CLI output on the real exported .nvsh
            rc_txt, out_txt, err_txt = _run_cli(["shader-inspect", str(nvsh_path)])
            self.assertEqual(rc_txt, 0, err_txt)
            self.assertIn("OK (NVSH v1)", out_txt)
            self.assertIn("Backend: WebGL2", out_txt)
            self.assertIn("GlslEs300", out_txt)

    def test_fail_closed_rejection_for_corrupt_and_truncated_packages(self) -> None:
        valid_v1 = _build_nvsh_v1_fixture(BACKEND_VULKAN, [{
            "shaderId": "S.VS", "variantKey": "vk_vs", "entryPoint": "vsMain",
            "stageBit": STAGE_VERTEX, "targetBackend": BACKEND_VULKAN,
            "payloadFormat": PAYLOAD_FMT_SPIRV13, "payload": _make_spirv13_payload(),
            "uniformBlockCount": 2, "samplerSlotCount": 1,
        }])
        valid_v2 = _build_nvsh_v2_metal_fixture(include_compute=False)

        # Build bad cases covering every required fail-closed integrityStatus.
        bad_magic = b"NOPE" + valid_v1[4:]

        unsupported_ver = bytearray(valid_v1)
        struct.pack_into("<H", unsupported_ver, 4, 99)

        truncated_empty = b""
        truncated_hdr = valid_v1[:16]
        truncated_body = valid_v1[:-8]

        # Corrupted bundle checksum (bit flip in payload without resealing)
        bad_checksum = bytearray(valid_v1)
        bad_checksum[-1] ^= 0xFF

        # Resealed bounds overflow in entryTableOffset (points past EOF)
        bounds_table = bytearray(valid_v1)
        struct.pack_into("<I", bounds_table, 24, len(valid_v1) + 64)
        bounds_table_bytes = _reseal_nvsh(bounds_table)

        # Resealed bounds overflow in entry payload size (past EOF)
        bounds_payload = bytearray(valid_v1)
        struct.pack_into("<I", bounds_payload, 88 + 48, 999999)
        bounds_payload_bytes = _reseal_nvsh(bounds_payload)

        # Resealed corrupt NVSH v2 table (corrupt MTLB magic & rehash library + bundle)
        corrupt_v2 = bytearray(valid_v2)
        payload_off_v2 = struct.unpack_from("<I", corrupt_v2, 52)[0]
        lib_off_v2 = struct.unpack_from("<I", corrupt_v2, 32)[0]
        corrupt_v2[payload_off_v2] ^= 0x55
        corrupt_v2[lib_off_v2 : lib_off_v2 + 32] = hashlib.sha256(corrupt_v2[payload_off_v2:]).digest()
        corrupt_v2_bytes = _reseal_nvsh(corrupt_v2)

        # Resealed NVSH v2 trailing byte overflow (size matches header but exceeds library cursor)
        trailing_v2 = bytearray(valid_v2) + b"\x00\x00\x00\x00"
        struct.pack_into("<I", trailing_v2, 16, len(trailing_v2))
        trailing_v2_bytes = _reseal_nvsh(trailing_v2)

        cases = [
            ("empty.nvsh", truncated_empty, "truncated", "EmptyInput"),
            ("short_hdr.nvsh", truncated_hdr, "truncated", "TruncatedHeader"),
            ("trunc_body.nvsh", truncated_body, "truncated", "SizeMismatch"),
            ("bad_magic.nvsh", bad_magic, "bad_magic", "InvalidMagic"),
            ("bad_ver.nvsh", bytes(unsupported_ver), "unsupported_version", "UnsupportedVersion"),
            ("bad_sha.nvsh", bytes(bad_checksum), "corrupt_table", "ChecksumMismatch"),
            ("bounds_tbl.nvsh", bounds_table_bytes, "bounds_overflow", "TableOutOfBounds"),
            ("bounds_pay.nvsh", bounds_payload_bytes, "bounds_overflow", "InvalidPayloadRange"),
            ("corrupt_v2.nvsh", corrupt_v2_bytes, "corrupt_table", "InvalidMetalLibrary"),
            ("trailing_v2.nvsh", trailing_v2_bytes, "bounds_overflow", "SizeMismatch"),
        ]

        with tempfile.TemporaryDirectory(prefix="nova-dx-nvsh-bad-") as tmp:
            root = Path(tmp)
            for fname, blob, expected_status, expected_cpp in cases:
                with self.subTest(case=fname):
                    fpath = root / fname
                    fpath.write_bytes(blob)

                    # JSON CLI mode: non-zero rc, structured fail-closed JSON with cleared untrusted aggregates
                    rc_json, out_json, err_json = _run_cli(["shader-inspect", str(fpath), "--json"])
                    self.assertEqual(rc_json, 1, f"{fname} should fail closed: {out_json}\n{err_json}")
                    res = json.loads(out_json)
                    self.assertFalse(res["ok"])
                    self.assertEqual(res["integrityStatus"], expected_status)
                    self.assertEqual(res["cppIntegrityStatus"], expected_cpp)
                    self.assertEqual(res["fileSha256"], hashlib.sha256(blob).hexdigest())
                    self.assertEqual(res["bundleSha256"], "")
                    self.assertEqual(res["stageMask"], [])
                    self.assertEqual(res["payloadFormats"], [])
                    self.assertEqual(res["entryPoints"], [])
                    self.assertEqual(res["totalBindingCount"], 0)
                    self.assertEqual(res["uniformBlockCount"], 0)
                    self.assertEqual(res["variantCount"], 0)

                    # Human-readable CLI mode: non-zero rc and clear FAIL banner
                    rc_txt, out_txt, _err_txt = _run_cli(["shader-inspect", str(fpath)])
                    self.assertEqual(rc_txt, 1)
                    self.assertIn(f"FAIL ({expected_status})", out_txt)
                    self.assertIn(expected_cpp, out_txt)

            # Missing file & directory paths fail cleanly with rc=2 and stderr JSON error
            rc_miss, _out_miss, err_miss = _run_cli(["shader-inspect", str(root / "does_not_exist.nvsh"), "--json"])
            self.assertEqual(rc_miss, 2)
            self.assertEqual(json.loads(err_miss)["code"], "missing_shader_package")

            rc_dir, _out_dir, err_dir = _run_cli(["shader-inspect", str(root), "--json"])
            self.assertEqual(rc_dir, 2)
            self.assertEqual(json.loads(err_dir)["code"], "not_a_file")

            with self.assertRaises(ShaderInspectError) as ctx:
                inspect_shader_package_file(root / "nope.nvsh")
            self.assertEqual(ctx.exception.code, "missing_shader_package")

            # Direct formatting check
            formatted = format_shader_inspect_report(inspect_shader_package_bytes(bad_magic))
            self.assertIn("FAIL (bad_magic)", formatted)


class PathSafetyHardeningTests(unittest.TestCase):
    def test_safe_join_rejects_traversal_absolute_drive_unc_control_and_reserved(self) -> None:
        from nova_builder.path_safety import (
            PathTraversalError,
            assert_no_case_collisions,
            detect_case_collisions,
            safe_join,
            validate_identifier,
        )

        with tempfile.TemporaryDirectory(prefix="nova-dx-ps-") as tmp:
            root = Path(tmp)
            bad_rels = (
                "",
                "   ",
                ".",
                "./.",
                "../escape.txt",
                "sub/../../escape.txt",
                ".. /escape.txt",
                "/etc/passwd",
                "\\windows\\system32",
                "//server/share/file.txt",
                r"\\server\share\file.txt",
                r"\\?\C:\Windows\win.ini",
                "C:/Windows/win.ini",
                "C:relative.txt",
                "file.txt:ads",
                "bad\x00null.txt",
                "bad\x1fctrl.txt",
                "bad\x7fdel.txt",
                "bad\nline.txt",
                "CON",
                "con.txt",
                "NUL",
                "nul ",
                "COM1",
                "com1 .log",
                "LPT9.dat",
                "sub/PRN.json",
                "sub/AUX",
                "sub/foo.",
                "sub/foo ",
            )
            for rel in bad_rels:
                with self.subTest(rel=rel):
                    with self.assertRaises(PathTraversalError):
                        safe_join(root, rel)

            # Valid nested relative path succeeds.
            ok_path = safe_join(root, "assets/sprites/hero.png")
            self.assertEqual(ok_path, root.resolve() / "assets" / "sprites" / "hero.png")

            # validate_identifier rejects control chars, trailing dot/space, and reserved names.
            for bad_id in ("", "foo\x00bar", "foo\x07bar", "foo.", "foo ", "CON", "nul.ext", "com1", "lpt9", "a/b", ".."):
                with self.subTest(identifier=bad_id):
                    with self.assertRaises(PathTraversalError):
                        validate_identifier(bad_id)

            # Case-insensitive collision detection (exact + file/dir prefix).
            self.assertEqual(
                detect_case_collisions(["Assets/Hero.png", "assets/hero.png"]),
                [("Assets/Hero.png", "assets/hero.png")],
            )
            self.assertEqual(
                detect_case_collisions(["Data", "data/stage.json"]),
                [("Data", "data/stage.json")],
            )
            with self.assertRaises(PathTraversalError):
                assert_no_case_collisions(["ui/HUD.rml", "ui/hud.rml"])
            assert_no_case_collisions(["ui/hud.rml", "ui/hud.rcss", "scripts/main.das"])

    def test_safe_join_rejects_symlinks_and_windows_junctions(self) -> None:
        import os
        import subprocess
        from nova_builder.path_safety import PathTraversalError, is_symlink_or_junction, safe_join

        with tempfile.TemporaryDirectory(prefix="nova-dx-junc-") as tmp:
            root = Path(tmp) / "root"
            root.mkdir()
            inside_dir = root / "real_sub"
            inside_dir.mkdir()
            (inside_dir / "secret.txt").write_text("ok", encoding="utf-8")

            if os.name == "nt":
                junction = root / "junc_sub"
                proc = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction), str(inside_dir)],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    check=False,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
                self.assertTrue(is_symlink_or_junction(junction))
                # Even though the junction points inside root, safe_join must reject it!
                with self.assertRaises(PathTraversalError):
                    safe_join(root, "junc_sub/secret.txt")
                with self.assertRaises(PathTraversalError):
                    safe_join(root, "junc_sub")
            else:
                link = root / "link_sub"
                link.symlink_to(inside_dir, target_is_directory=True)
                self.assertTrue(is_symlink_or_junction(link))
                with self.assertRaises(PathTraversalError):
                    safe_join(root, "link_sub/secret.txt")


class ScaffoldAndPluginAtomicRollbackTests(unittest.TestCase):
    def test_scaffold_project_atomic_rollback_on_new_and_force_dirs(self) -> None:
        from nova_builder import scaffold as scaffold_mod

        with tempfile.TemporaryDirectory(prefix="nova-dx-atomic-") as tmp:
            root = Path(tmp)

            # 1. Failure mid-staging on non-existent target dir leaves zero target or staging dirs.
            target_new = root / "nested" / "atomic_game"
            orig_write_text = Path.write_text
            calls = 0

            def _fail_on_third_write(self_path: Path, *args: object, **kwargs: object) -> int:
                nonlocal calls
                calls += 1
                if calls == 3:
                    raise OSError("simulated disk full")
                return orig_write_text(self_path, *args, **kwargs)

            with patch.object(Path, "write_text", _fail_on_third_write):
                with self.assertRaises(OSError):
                    scaffold_project(target_new, game_id="atomic_demo", template="minimal")

            self.assertFalse(target_new.exists())
            self.assertEqual([p.name for p in root.rglob("*.staging-*")], [])

            # 2. Failure mid-commit with --force restores pre-existing files and deletes newly created ones.
            target_force = root / "existing_force"
            target_force.mkdir()
            (target_force / "nova.project.json").write_text('{"sentinel": true}\n', encoding="utf-8")
            (target_force / "keep.txt").write_text("untouched", encoding="utf-8")

            import os as _os
            orig_replace = _os.replace
            replace_calls = 0

            def _fail_on_third_replace(src: object, dst: object) -> None:
                nonlocal replace_calls
                replace_calls += 1
                if replace_calls == 3:
                    raise OSError("simulated replace error")
                orig_replace(src, dst)

            with patch.object(scaffold_mod.os, "replace", _fail_on_third_replace):
                with self.assertRaises(OSError):
                    scaffold_project(target_force, game_id="force_demo", template="minimal", force=True)

            self.assertEqual((target_force / "nova.project.json").read_text(encoding="utf-8"), '{"sentinel": true}\n')
            self.assertEqual((target_force / "keep.txt").read_text(encoding="utf-8"), "untouched")
            self.assertFalse((target_force / "scripts/main.das").exists())
            self.assertEqual([p.name for p in root.glob(".*staging-*")], [])
            self.assertEqual([p.name for p in root.glob(".*backup-*")], [])

    def test_scaffold_plugin_atomic_rollback_and_reserved_name_hardening(self) -> None:
        from nova_builder.plugin_scaffold import _derive_display_name, _derive_file_extension

        # Derived names must never collapse to Windows reserved device names.
        self.assertNotEqual(_derive_display_name("c_o_n").lower(), "con")
        self.assertNotEqual(_derive_file_extension("c_o_n").lower(), "con")

        with tempfile.TemporaryDirectory(prefix="nova-dx-plug-atomic-") as tmp:
            root = Path(tmp)
            # Reserved target directory leaf name rejected cleanly.
            with self.assertRaises(PluginScaffoldError) as ctx_res:
                scaffold_plugin(root / "CON", plugin_id="good_plug")
            self.assertEqual(ctx_res.exception.code, "invalid_target_path")

            # Mid-write failure leaves zero partial output dir.
            target_plug = root / "atomic_plug"
            orig_write_text = Path.write_text
            calls = 0

            def _fail_second(self_path: Path, *args: object, **kwargs: object) -> int:
                nonlocal calls
                calls += 1
                if calls == 2:
                    raise OSError("simulated plugin write failure")
                return orig_write_text(self_path, *args, **kwargs)

            with patch.object(Path, "write_text", _fail_second):
                with self.assertRaises(OSError):
                    scaffold_plugin(target_plug, plugin_id="good_plug")

            self.assertFalse(target_plug.exists())
            self.assertEqual([p.name for p in root.glob(".*staging-*")], [])


class TemplatesEngineHardeningTests(unittest.TestCase):
    def test_unknown_placeholders_fail_closed_and_injection_rejected(self) -> None:
        from nova_builder.templates_engine import (
            apply_overlays,
            extract_overlays,
            render_template_dir,
            render_template_string,
        )

        # Single-pass rendering: variable value containing {{OTHER}} is NOT re-expanded.
        out = render_template_string("A={{FIRST}} B={{SECOND}}", {"FIRST": "{{SECOND}}", "SECOND": "real"})
        self.assertEqual(out, "A={{SECOND}} B=real")

        # Unknown placeholder fails closed.
        with self.assertRaises(ResolveError) as ctx_unk:
            render_template_string("hello {{MISSING_VAR}}", {"KNOWN": "ok"})
        self.assertEqual(ctx_unk.exception.code, "unknown_template_placeholder")

        # Overlay marker or NUL injection in variable values fails closed.
        for bad_val in ("x\x00y", "bad\nNOVA_OVERLAY_BEGIN:html_head\nevil", "bad NOVA_OVERLAY_END:html_head"):
            with self.assertRaises(ResolveError) as ctx_inj:
                render_template_string("hello {{NAME}}", {"NAME": bad_val})
            self.assertEqual(ctx_inj.exception.code, "template_injection_rejected")

        # Nested overlay marker injection in overlay body fails closed.
        malicious_overlay = (
            "// NOVA_OVERLAY_BEGIN:custom\n"
            "ok();\n// NOVA_OVERLAY_BEGIN:other\n"
            "// NOVA_OVERLAY_END:custom\n"
        )
        with self.assertRaises(ResolveError) as ctx_ov:
            extract_overlays(malicious_overlay)
        self.assertEqual(ctx_ov.exception.code, "template_injection_rejected")

        with self.assertRaises(ResolveError) as ctx_ov2:
            apply_overlays(
                "// NOVA_OVERLAY_BEGIN:slot1\ndefault\n// NOVA_OVERLAY_END:slot1\n",
                {"slot1": "x\nNOVA_OVERLAY_END:slot1\nevil"},
                {"slot1"},
            )
        self.assertEqual(ctx_ov2.exception.code, "template_injection_rejected")

        # render_template_dir fails closed on unknown placeholder without writing partial files,
        # and rejects case-insensitive destination collisions.
        with tempfile.TemporaryDirectory(prefix="nova-dx-tpl-") as tmp:
            t = Path(tmp)
            tpl_root = t / "templates"
            (tpl_root / "web").mkdir(parents=True)
            (tpl_root / "web" / "a.tmpl").write_text("ok={{GOOD}}\n", encoding="utf-8")
            (tpl_root / "web" / "b.tmpl").write_text("bad={{NO_SUCH_VAR}}\n", encoding="utf-8")
            (tpl_root / "web" / "template.json").write_text(
                json.dumps({
                    "target": "web",
                    "templateVersion": "1.0.0",
                    "files": [
                        {"src": "a.tmpl", "dst": "a.txt"},
                        {"src": "b.tmpl", "dst": "b.txt"},
                    ],
                }),
                encoding="utf-8",
            )
            stage = t / "stage"
            with self.assertRaises(ResolveError) as ctx_dir:
                render_template_dir(templates_root=tpl_root, target="web", staging_dir=stage, variables={"GOOD": "1"})
            self.assertEqual(ctx_dir.exception.code, "unknown_template_placeholder")
            self.assertFalse((stage / "a.txt").exists())

            # Case-insensitive dst collision in template.json rejected.
            (tpl_root / "web" / "template.json").write_text(
                json.dumps({
                    "target": "web",
                    "templateVersion": "1.0.0",
                    "files": [
                        {"src": "a.tmpl", "dst": "Index.html"},
                        {"src": "a.tmpl", "dst": "index.html"},
                    ],
                }),
                encoding="utf-8",
            )
            with self.assertRaises(ResolveError) as ctx_col:
                render_template_dir(templates_root=tpl_root, target="web", staging_dir=stage, variables={"GOOD": "1"})
            self.assertEqual(ctx_col.exception.code, "path_collision_rejected")

            # Non-finite JSON constants (NaN/Infinity/-Infinity) in template.json fail closed.
            for bad_const in ("NaN", "Infinity", "-Infinity"):
                (tpl_root / "web" / "template.json").write_text(
                    f'{{"target": "web", "files": [], "extra": {bad_const}}}',
                    encoding="utf-8",
                )
                with self.assertRaises(ResolveError) as ctx_nan:
                    render_template_dir(templates_root=tpl_root, target="web", staging_dir=stage, variables={})
                self.assertEqual(ctx_nan.exception.code, "malformed_template_metadata")


class CryptoHardeningTests(unittest.TestCase):
    def test_constant_time_compare_and_key_hash_format_validation(self) -> None:
        from nova_builder.crypto import (
            canonicalize_update_manifest,
            constant_time_compare,
            ed25519_public_key,
            ed25519_sign,
            ed25519_verify,
            sha256_hex,
            validate_ed25519_public_key_hex,
            validate_ed25519_seed_hex,
            validate_ed25519_signature_hex,
            validate_sha256_hex,
            verify_sha256_hex,
        )

        self.assertTrue(constant_time_compare(b"abc", b"abc"))
        self.assertFalse(constant_time_compare(b"abc", b"abd"))
        self.assertTrue(constant_time_compare("hello-\u4f60\u597d", "hello-\u4f60\u597d"))
        self.assertFalse(constant_time_compare("abc", b"abc"))  # type: ignore[arg-type]
        self.assertFalse(constant_time_compare(None, "abc"))  # type: ignore[arg-type]

        digest = sha256_hex(b"nova")
        self.assertEqual(validate_sha256_hex(digest), digest)
        self.assertTrue(verify_sha256_hex(b"nova", digest))
        self.assertFalse(verify_sha256_hex(b"nova", digest.upper()))
        self.assertTrue(verify_sha256_hex(b"nova", digest.upper(), allow_uppercase=True))
        for bad_hex in ("", "0" * 63, "0" * 65, "g" * 64, "0x" + "0" * 62, f" {digest}", None, 123):
            with self.assertRaises(ValueError):
                validate_sha256_hex(bad_hex)
            self.assertFalse(verify_sha256_hex(b"nova", bad_hex))

        seed_hex = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
        seed = validate_ed25519_seed_hex(seed_hex)
        pub = ed25519_public_key(seed)
        sig = ed25519_sign(seed, b"payload")
        self.assertEqual(validate_ed25519_public_key_hex(pub.hex()), pub)
        self.assertEqual(validate_ed25519_signature_hex(sig.hex()), sig)
        self.assertTrue(ed25519_verify(pub, b"payload", sig))

        # Malformed types return False in ed25519_verify rather than crashing.
        self.assertFalse(ed25519_verify(pub.hex(), b"payload", sig))  # type: ignore[arg-type]
        self.assertFalse(ed25519_verify(None, b"payload", sig))  # type: ignore[arg-type]
        # Non-canonical scalar S >= L rejected.
        bad_s_sig = sig[:32] + (b"\xff" * 32)
        with self.assertRaises(ValueError):
            validate_ed25519_signature_hex(bad_s_sig.hex())
        self.assertFalse(ed25519_verify(pub, b"payload", bad_s_sig))
        # Out-of-field public key (y = 2^255 - 1 >= P) rejected.
        with self.assertRaises(ValueError):
            validate_ed25519_public_key_hex("ff" * 32)

        # canonicalize_update_manifest rejects non-32-byte digests.
        with self.assertRaises(ValueError):
            canonicalize_update_manifest(
                game_id="demo",
                channel="stable",
                platform_enum=1,
                abi="wasm32",
                engine_abi_version=1,
                min_runtime_version=1,
                schema_hash=1,
                feature_hash=1,
                content_version=1,
                security_version=1,
                min_security_version_floor=1,
                update_kind_enum=1,
                required_representation_bit=1,
                shell_digest=b"short",
                logic_content_digest=b"\x00" * 32,
                derived_digest=b"\x00" * 32,
                items=[],
            )


class DevWatchHardeningTests(unittest.TestCase):
    def test_debounce_coalescing_and_revert_suppression(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-dx-debounce-") as tmp:
            proj = Path(tmp) / "deb_game"
            scaffold_project(proj, game_id="deb_demo", template="starter-2d")

            now = [100.0]
            session = DevWatchSession(proj, debounce_seconds=0.25, clock_fn=lambda: now[0])
            ev0 = session.step()
            self.assertIsNotNone(ev0)
            assert ev0 is not None
            self.assertTrue(ev0["ok"])

            # Edit script at t=100.0 -> buffered, not emitted yet.
            das = proj / "scripts/main.das"
            orig_das = das.read_text(encoding="utf-8")
            das.write_text(orig_das + "\n// edit 1\n", encoding="utf-8")
            self.assertIsNone(session.step())

            # Second edit in ui/ at t=100.1 -> resets debounce timer, still buffered.
            now[0] = 100.10
            rcss = proj / "ui/hud.rcss"
            orig_rcss = rcss.read_text(encoding="utf-8")
            rcss.write_text(orig_rcss + "\n/* edit 2 */\n", encoding="utf-8")
            self.assertIsNone(session.step())

            # Before 0.25s quiet window elapses (t=100.30, only 0.20s since last edit) -> still None.
            now[0] = 100.30
            self.assertIsNone(session.step())

            # Once quiet window elapses (t=100.40) -> ONE coalesced event covering both domains.
            now[0] = 100.40
            ev1 = session.step()
            self.assertIsNotNone(ev1)
            assert ev1 is not None
            self.assertEqual(ev1["cycle"], 2)
            self.assertEqual(sorted(ev1["changes"]["modified"]), ["scripts/main.das", "ui/hud.rcss"])
            self.assertEqual(sorted(ev1["validatedDomains"]), ["script", "ui"])

            # Edit and revert back to identical content within debounce window -> zero event emitted.
            now[0] = 101.0
            das.write_text(orig_das + "\n// transient\n", encoding="utf-8")
            self.assertIsNone(session.step())
            now[0] = 101.05
            das.write_text(orig_das + "\n// edit 1\n", encoding="utf-8")
            self.assertIsNone(session.step())
            now[0] = 101.50
            self.assertIsNone(session.step())

    def test_deleted_and_renamed_required_file_updates_paths_and_no_busy_loop(self) -> None:
        from nova_builder.dev_watch import DevWatchError

        with tempfile.TemporaryDirectory(prefix="nova-dx-rename-") as tmp:
            proj = Path(tmp) / "ren_game"
            scaffold_project(proj, game_id="ren_demo", template="starter-2d")

            session = DevWatchSession(proj)
            ev0 = session.step()
            assert ev0 is not None
            self.assertTrue(ev0["ok"])

            # Rename a requiredProjectFiles VFX effect -> detected in renamed + fails paths check!
            src_vfx = proj / "vfx/spark_burst.effect.json"
            dst_vfx = proj / "vfx/spark_renamed.effect.json"
            src_vfx.rename(dst_vfx)

            ev1 = session.step()
            assert ev1 is not None
            self.assertEqual(ev1["changes"]["renamed"], [["vfx/spark_burst.effect.json", "vfx/spark_renamed.effect.json"]])
            self.assertIn("paths", ev1["validatedDomains"])
            self.assertFalse(ev1["ok"])
            self.assertFalse(ev1["checks"]["paths"]["ok"])

            # Rename back -> recovers to ok=True.
            dst_vfx.rename(src_vfx)
            ev2 = session.step()
            assert ev2 is not None
            self.assertTrue(ev2["ok"])
            self.assertTrue(ev2["checks"]["paths"]["ok"])

            # Sub-floor busy-loop intervals rejected cleanly.
            for bad_interval in (0.0, -0.5, 1e-6, 0.001, float("nan"), float("inf"), True):
                with self.subTest(interval=bad_interval):
                    with self.assertRaises(DevWatchError) as ctx_int:
                        run_dev_watch(proj, interval=bad_interval, once=True)  # type: ignore[arg-type]
                    self.assertEqual(ctx_int.exception.code, "invalid_interval")

            # Deterministic max_polls stops cleanly without infinite busy loop.
            sleeps: list[float] = []
            stdout = io.StringIO()
            with patch("sys.stdout", stdout):
                rc = run_dev_watch(proj, interval=0.05, as_json=True, sleep_fn=sleeps.append, max_polls=2)
            self.assertEqual(rc, 0)
            self.assertEqual(sleeps, [0.05, 0.05])


class DoctorHardeningTests(unittest.TestCase):
    def test_doctor_honest_reporting_on_broken_probes_and_no_crash_on_bad_env(self) -> None:
        # 1. Broken shims returning rc != 0 must NOT be reported as status="ok" or compileReady=True.
        tools = {
            "cmake": "C:/broken/cmake.exe",
            "node": "C:/broken/node.exe",
            "cl": "C:/broken/cl.exe",
            "em++": "C:/broken/em++.bat",
            "dxc": "C:/broken/dxc.exe",
        }
        report_broken = run_doctor(
            env={
                "PATH": "",
                "ProgramFiles(x86)": "",
                "ANDROID_SDK_ROOT": "bad\x00path",
                "ANDROID_NDK_HOME": "bad\x00ndk",
                "EMSDK": "bad\x00emsdk",
                "SLANG_DIR": "bad\x00slang",
                "VULKAN_SDK": "bad\x00vk",
            },
            platform_name="win32",
            python_version=(3, 12, 0),
            which_fn=lambda name, _p: tools.get(name),
            probe_fn=lambda _argv: (1, "[WinError 193] not a valid Win32 application"),
        )
        self.assertTrue(report_broken["ok"])
        by_id = {c["id"]: c for c in report_broken["checks"]}
        for tid in ("cmake", "node", "msvc", "emscripten", "dxc"):
            self.assertEqual(by_id[tid]["status"], "warn", f"{tid} should warn on failed probe")
            self.assertFalse(by_id[tid]["found"], f"{tid} must not claim found=True on failed probe")
            self.assertIsNone(by_id[tid]["version"])
        for target in ("web", "windows", "android", "headless"):
            self.assertFalse(report_broken["targets"][target]["compileReady"])

        # 2. Throwing which_fn / probe_fn never crashes run_doctor.
        def _boom_which(_name: str, _path: str | None) -> str | None:
            raise OSError("PATH unreadable")

        def _boom_probe(_argv: list[str]) -> tuple[int, str]:
            raise OSError("exec failed")

        report_boom = run_doctor(
            env={"PATH": ""},
            platform_name="linux",
            python_version=(3, 12, 0),
            which_fn=_boom_which,
            probe_fn=_boom_probe,
        )
        self.assertTrue(report_boom["ok"])
        self.assertEqual(report_boom["summary"]["readyTargets"], [])

        # 3. macOS Xcode present but iPhoneOS SDK probe fails -> honest warn & ios compileReady=False.
        mac_tools = {"cmake": "/usr/bin/cmake", "clang++": "/usr/bin/clang++", "xcodebuild": "/usr/bin/xcodebuild", "xcrun": "/usr/bin/xcrun"}

        def _mac_probe(argv: list[str]) -> tuple[int, str]:
            if "xcrun" in argv[0]:
                return 1, "xcrun: error: SDK 'iphoneos' cannot be located"
            return 0, f"{Path(argv[0]).name} 1.0"

        report_mac = run_doctor(
            env={"PATH": ""},
            platform_name="darwin",
            python_version=(3, 12, 0),
            which_fn=lambda name, _p: mac_tools.get(name),
            probe_fn=_mac_probe,
        )
        mac_by_id = {c["id"]: c for c in report_mac["checks"]}
        self.assertEqual(mac_by_id["xcode"]["status"], "warn")
        self.assertFalse(mac_by_id["xcode"]["found"])
        self.assertFalse(report_mac["targets"]["ios"]["compileReady"])


if __name__ == "__main__":
    unittest.main()
