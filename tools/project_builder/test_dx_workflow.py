"""C25 Developer Experience unit tests: init, doctor, fast check, and runtime/ui config schema."""
from __future__ import annotations

import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.doctor import format_doctor_report, run_doctor
from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import PipelineError, format_check_report, run_export_pipeline, run_project_check
from nova_builder.profiles import (
    ResolveError,
    resolve_feature_profile,
    validate_runtime_config,
    validate_ui_config,
)
from nova_builder.scaffold import ScaffoldError, scaffold_project, validate_game_id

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


if __name__ == "__main__":
    unittest.main()
