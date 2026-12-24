"""Wave 3-13 End-to-End Developer Journey Harness for external `starter-2d` & plugin projects.

Exercises the complete NovaEngine developer workflow strictly outside the repo (ADR-0022):
  1. `nova_build.py init <tmp>/my_game --name my_game --template starter-2d --json`
  2. `nova_build.py doctor --json`
  3. `nova_build.py check --project <tmp>/my_game --json` (including Wave 10 actionMap profiles/combos & 9-slice/flipbook atlas)
  4. `nova_build.py vfx-preflight --project <tmp>/my_game --json`
  5. `nova_build.py dev --project <tmp>/my_game --once --json` + incremental watch mutations
  6. `nova_build.py export --project <tmp>/my_game --target web --profile release-2d-web-source --out <tmp>/dist_web`
     + `nova_build.py validate --manifest <tmp>/dist_web/build-manifest.json`
     + `nova_build.py shader-inspect <exported.nvsh> --json` (Wave 12-13 NVSH v1/v2 integrity & QA shader gate)
  7. `nova_build.py sdk pack --out <tmp>/sdk` -> `sdk verify` -> `sdk upgrade-check --project <tmp>/my_game`
  8. Wave 4-5: `nova_build.py vfx-init` (all 4 Schema-2 presets) -> `vfx-preflight` -> `check` -> `export --target web`
     + `nova_build.py plugin-init` (external C99 native plugin manifest & symbol check + ADR-0022 guard)
  9. Wave 6-13: Full Waves 1-13 integration pipeline adding `i18n audit/pseudo/export-pack/import-pack`,
     `nova_qa.py preflight` (`localeAudit` + `vfxPreflight` + `projectCheck`), incremental `ui/themes.json`
     + VFX watch validation, multi-profile input combos (`input/actions.json`), 9-slice/flipbook atlas
     (`assets/atlas.json`), and post-export `shader-inspect --json` + QA `shaderAudit` gate with fail-closed tests.
"""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
QA_CLI = REPO_ROOT / "tools" / "qa_cli" / "nova_qa.py"
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.action_map import validate_project_map
from nova_builder.atlas_tiles import normalize_atlas_entry, parse_atlas_tiles
from nova_builder.crypto import sha256_hex
from nova_builder.dev_watch import DevWatchSession
from nova_builder.locale_graph import extract_placeholders, parse_locale_csv
from nova_builder.plugin_scaffold import VFX_PRESETS

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def _run_cli(argv: list[str]) -> tuple[int, str, str]:
    stdout = io.StringIO()
    stderr = io.StringIO()
    with patch("sys.stdout", stdout), patch("sys.stderr", stderr):
        rc = nova_build.main(argv)
    return rc, stdout.getvalue(), stderr.getvalue()


class E2EScaffoldGameJourneyTests(unittest.TestCase):
    """Full end-to-end developer journey for a scaffolded external `starter-2d` game."""

    def test_complete_developer_journey_starter_2d_outside_repo(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-e2e-journey-") as tmp:
            tmp_root = Path(tmp).resolve()
            self.assertFalse(
                tmp_root.is_relative_to(REPO_ROOT.resolve()),
                "Temp workspace must stay strictly outside NovaEngine repo (ADR-0022)",
            )
            game_dir = tmp_root / "my_game"
            dist_web = tmp_root / "dist_web"
            sdk_dir = tmp_root / "sdk"

            # ---- Step 1: init starter-2d project outside the repo ----
            rc, out, err = _run_cli([
                "init",
                str(game_dir),
                "--name",
                "my_game",
                "--template",
                "starter-2d",
                "--json",
            ])
            self.assertEqual(rc, 0, f"init failed: {err}")
            init_res = json.loads(out)
            self.assertTrue(init_res["ok"])
            self.assertEqual(init_res["gameId"], "my_game")
            self.assertEqual(init_res["template"], "starter-2d")

            # Verify enriched starter-2d project manifest & assets.
            cfg = json.loads((game_dir / "nova.project.json").read_text(encoding="utf-8"))
            self.assertEqual(cfg["runtime"], {"workerThreads": "auto"})
            self.assertEqual(cfg["ui"], {"defaultTheme": "nova-dark"})
            self.assertIn("ui/themes.json", cfg["requiredProjectFiles"])
            self.assertIn("input/actions.json", cfg["requiredProjectFiles"])
            self.assertIn("assets/atlas.json", cfg["requiredProjectFiles"])
            self.assertIn("vfx/spark_burst.effect.json", cfg["requiredProjectFiles"])
            self.assertEqual(cfg["runtime2d"]["actionMapJson"], "input/actions.json")
            self.assertEqual(cfg["runtime2d"]["atlasManifestJson"], "assets/atlas.json")

            # Verify Wave 9/10 input/actions.json (default & gamepad profiles, analogCalibration, dash_strike combo).
            actions_doc = json.loads((game_dir / "input/actions.json").read_text(encoding="utf-8"))
            validated_map = validate_project_map(actions_doc)
            self.assertEqual([p["name"] for p in validated_map["profiles"]], ["default", "gamepad"])
            self.assertIsNotNone(validated_map["analogCalibration"])
            self.assertEqual(len(validated_map["combos"]), 1)
            self.assertEqual(validated_map["combos"][0]["name"], "dash_strike")
            self.assertEqual(validated_map["combos"][0]["kind"], "chord")

            # Verify Wave 9/10 sprite atlas metadata (flipbook animated sprite & 9-slice HUD panel).
            atlas_doc = json.loads((game_dir / "assets/atlas.json").read_text(encoding="utf-8"))
            self.assertEqual(len(atlas_doc["textures"]), 1)
            norm_tex = normalize_atlas_entry(atlas_doc["textures"][0])
            self.assertEqual(len(parse_atlas_tiles(atlas_doc["textures"][0])), 2)
            self.assertEqual(norm_tex["tiles"][0]["flipbook"]["cols"], 2)
            self.assertEqual(norm_tex["tiles"][0]["flipbook"]["rows"], 2)
            self.assertEqual(norm_tex["tiles"][0]["flipbook"]["frameCount"], 4)
            self.assertEqual(norm_tex["tiles"][1]["nineSlice"], [4, 4, 4, 4])

            # Verify multi-theme token file (default, dark, nova-dark, high_contrast).
            themes_doc = json.loads((game_dir / "ui/themes.json").read_text(encoding="utf-8"))
            theme_ids = {t["id"] for t in themes_doc["themes"]}
            for expected_theme in ("default", "dark", "nova-dark", "high_contrast"):
                self.assertIn(expected_theme, theme_ids)
            for theme_entry in themes_doc["themes"]:
                self.assertGreaterEqual(len(theme_entry["tokens"]), 6)

            # Verify rich HUD (theme vars, score/wave/theme-toggle/toast elements).
            hud_rml = (game_dir / "ui/hud.rml").read_text(encoding="utf-8")
            for needle in ("hud_score", "hud_wave", "theme_btn", "ui_theme_toggle", "hud_toast", "ui_action"):
                self.assertIn(needle, hud_rml)
            hud_rcss = (game_dir / "ui/hud.rcss").read_text(encoding="utf-8")
            self.assertIn("var(--nova-surface)", hud_rcss)
            self.assertIn("#hud_toast", hud_rcss)
            self.assertIn("#theme_btn", hud_rcss)

            # Verify multi-language tables + fallback graph.
            en_csv = (game_dir / "locales/en.csv").read_text(encoding="utf-8")
            zh_csv = (game_dir / "locales/zh-CN.csv").read_text(encoding="utf-8")
            self.assertIn("hud.wave,", en_csv)
            self.assertIn("hud.btn.theme,", en_csv)
            self.assertIn("hud.toast.burst,", en_csv)
            self.assertIn("hud.wave,", zh_csv)
            self.assertIn("hud.btn.theme,", zh_csv)
            self.assertIn("hud.toast.burst,", zh_csv)
            locale_graph = json.loads((game_dir / "locales/locale_graph.json").read_text(encoding="utf-8"))
            self.assertEqual(locale_graph["defaultLocale"], "en")
            self.assertEqual(locale_graph["fallbackEdges"], [{"from": "zh-CN", "to": "en"}])

            # Verify multi-node Schema-2 VFX effect (burst + smoke sub-emitter).
            vfx_doc = json.loads((game_dir / "vfx/spark_burst.effect.json").read_text(encoding="utf-8"))
            self.assertEqual(vfx_doc["schema"], 2)
            self.assertEqual(len(vfx_doc["emitters"]), 2)
            self.assertIn("bursts", vfx_doc["emitters"][0])
            self.assertEqual(vfx_doc["emitters"][1]["onDeath"]["source"], vfx_doc["emitters"][0]["emitterId"])

            # Verify interactive starter daScript game script (@nova.field, theme toggle, burst trigger).
            main_das = (game_dir / "scripts/main.das").read_text(encoding="utf-8")
            self.assertIn("@nova.field id=1 name=score", main_das)
            self.assertIn("@nova.field id=4 name=theme_index", main_das)
            self.assertIn("ui_theme_toggle", main_das)
            self.assertIn("stage_vfx_event", main_das)

            # ---- Step 2: doctor --json ----
            rc_doc, out_doc, err_doc = _run_cli(["doctor", "--json"])
            self.assertEqual(rc_doc, 0, f"doctor failed: {err_doc}")
            doc_res = json.loads(out_doc)
            self.assertEqual(doc_res["schemaVersion"], 1)
            self.assertTrue(doc_res["ok"])
            self.assertIn("web", doc_res["targets"])

            # ---- Step 3: check --project <tmp>/my_game --json ----
            rc_chk, out_chk, err_chk = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk, 0, f"check failed: {out_chk}\n{err_chk}")
            chk_res = json.loads(out_chk)
            self.assertTrue(chk_res["ok"], chk_res["diagnostics"])
            self.assertEqual(chk_res["errorCount"], 0)
            self.assertEqual(chk_res["warningCount"], 0)
            for cat in ("manifest", "paths", "script", "locales", "vfx"):
                self.assertTrue(chk_res["checks"][cat]["ok"], f"Category {cat} failed")

            # ---- Step 4: vfx-preflight --project <tmp>/my_game --json ----
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_vfx, out_vfx, err_vfx = _run_cli(["vfx-preflight", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_vfx, 0, f"vfx-preflight failed: {out_vfx}\n{err_vfx}")
            vfx_res = json.loads(out_vfx)
            self.assertTrue(vfx_res["ok"], vfx_res)
            self.assertEqual(vfx_res["effectCount"], 1)
            self.assertEqual(vfx_res["passedCount"], 1)
            eff_rep = vfx_res["effects"][0]
            self.assertEqual(eff_rep["path"], "vfx/spark_burst.effect.json")
            self.assertEqual(eff_rep["emitterCount"], 2)
            self.assertEqual(eff_rep["deathEdgeCount"], 1)
            self.assertEqual(eff_rep["maxCascadeDepth"], 1)
            self.assertEqual(eff_rep["totals"]["maxLiveSlots"], 56)
            self.assertGreater(eff_rep["estimatedPeakMemoryBytes"]["cpu"], 0)

            # ---- Step 5: dev --once --json + incremental mutations (valid & injected errors) ----
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_dev, out_dev, err_dev = _run_cli(["dev", "--project", str(game_dir), "--once", "--json"])
            self.assertEqual(rc_dev, 0, f"dev --once failed: {out_dev}\n{err_dev}")
            dev_ev = json.loads(out_dev.strip())
            self.assertEqual(dev_ev["event"], "initial_check")
            self.assertTrue(dev_ev["ok"], dev_ev["diagnostics"])
            self.assertEqual(dev_ev["errorCount"], 0)

            # Live incremental watch session on scripts/main.das and vfx/spark_burst.effect.json.
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                session = DevWatchSession(game_dir)
                init_ev = session.step()
                self.assertIsNotNone(init_ev)
                assert init_ev is not None
                self.assertTrue(init_ev["ok"])

                # 5a. Valid script edit -> incremental script-only pass.
                das_path = game_dir / "scripts/main.das"
                orig_das = das_path.read_text(encoding="utf-8")
                das_path.write_text(orig_das + "\n// valid incremental edit\n", encoding="utf-8")
                ev_valid_das = session.step()
                assert ev_valid_das is not None
                self.assertTrue(ev_valid_das["ok"])
                self.assertTrue(ev_valid_das["incremental"])
                self.assertEqual(ev_valid_das["validatedDomains"], ["script"])

                # 5b. Injected script syntax error -> caught incrementally.
                das_path.write_text(
                    orig_das + '\ndef broken_helper() {\n    let s = "unterminated\n}\n',
                    encoding="utf-8",
                )
                ev_bad_das = session.step()
                assert ev_bad_das is not None
                self.assertFalse(ev_bad_das["ok"])
                self.assertTrue(ev_bad_das["incremental"])
                self.assertEqual(ev_bad_das["validatedDomains"], ["script"])
                self.assertTrue(
                    any(d["code"] == "unterminated_string_literal" for d in ev_bad_das["diagnostics"])
                )

                # Restore valid script.
                das_path.write_text(orig_das, encoding="utf-8")
                ev_fixed_das = session.step()
                assert ev_fixed_das is not None
                self.assertTrue(ev_fixed_das["ok"])

                # 5c. Valid VFX edit (adjust smoke particle count) -> incremental vfx-only pass.
                vfx_path = game_dir / "vfx/spark_burst.effect.json"
                orig_vfx_text = vfx_path.read_text(encoding="utf-8")
                mutated_vfx = json.loads(orig_vfx_text)
                mutated_vfx["emitters"][1]["maxParticles"] = 40
                vfx_path.write_text(json.dumps(mutated_vfx, indent=2) + "\n", encoding="utf-8")
                ev_valid_vfx = session.step()
                assert ev_valid_vfx is not None
                self.assertTrue(ev_valid_vfx["ok"])
                self.assertTrue(ev_valid_vfx["incremental"])
                self.assertEqual(ev_valid_vfx["validatedDomains"], ["vfx"])

                # 5d. Injected VFX dependency cycle (10 -> 20 -> 10) -> caught incrementally.
                cyclic_vfx = json.loads(orig_vfx_text)
                cyclic_vfx["emitters"][0].pop("bursts", None)
                cyclic_vfx["emitters"][0]["onDeath"] = {"source": 20, "count": 1}
                vfx_path.write_text(json.dumps(cyclic_vfx, indent=2) + "\n", encoding="utf-8")
                ev_bad_vfx = session.step()
                assert ev_bad_vfx is not None
                self.assertFalse(ev_bad_vfx["ok"])
                self.assertTrue(ev_bad_vfx["incremental"])
                self.assertEqual(ev_bad_vfx["validatedDomains"], ["vfx"])
                self.assertTrue(
                    any(d["code"] == "dependency_cycle" for d in ev_bad_vfx["diagnostics"]),
                    ev_bad_vfx["diagnostics"],
                )

                # Restore valid VFX before export.
                vfx_path.write_text(orig_vfx_text, encoding="utf-8")
                ev_fixed_vfx = session.step()
                assert ev_fixed_vfx is not None
                self.assertTrue(ev_fixed_vfx["ok"])

            # ---- Step 6: export --target web + validate build-manifest.json ----
            rc_exp, out_exp, err_exp = _run_cli([
                "export",
                "--project",
                str(game_dir),
                "--target",
                "web",
                "--profile",
                "release-2d-web-source",
                "--out",
                str(dist_web),
            ])
            self.assertEqual(rc_exp, 0, f"export failed: {err_exp}")
            exp_res = json.loads(out_exp)
            self.assertTrue(exp_res["ok"])
            self.assertEqual(exp_res["stagesCompleted"], 9)

            manifest_path = dist_web / "build-manifest.json"
            self.assertTrue(manifest_path.is_file())
            rc_val, out_val, err_val = _run_cli(["validate", "--manifest", str(manifest_path)])
            self.assertEqual(rc_val, 0, f"validate failed: {out_val}\n{err_val}")
            val_res = json.loads(out_val)
            self.assertTrue(val_res["ok"], val_res["errors"])

            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(manifest["runtime"], {"workerThreads": "auto"})
            self.assertEqual(manifest["ui"], {"defaultTheme": "nova-dark"})
            for digest_key in ("shellDigest", "logicContentDigest", "derivedDigest"):
                self.assertRegex(manifest[digest_key], _HEX64_RE)

            # Verify ui/themes.json, input/actions.json, assets/atlas.json, and multi-node VFX asset are cooked & digest-verified in export output.
            cooked_themes = dist_web / "content/ui/themes.json"
            cooked_actions = dist_web / "content/input/actions.json"
            cooked_atlas = dist_web / "content/assets/atlas.json"
            cooked_vfx = dist_web / "content/vfx/spark_burst.effect.json"
            self.assertTrue(cooked_themes.is_file())
            self.assertTrue(cooked_actions.is_file())
            self.assertTrue(cooked_atlas.is_file())
            self.assertTrue(cooked_vfx.is_file())
            by_art_path = {a["path"]: a for a in manifest["artifacts"]}
            self.assertIn("content/ui/themes.json", by_art_path)
            self.assertIn("content/input/actions.json", by_art_path)
            self.assertIn("content/assets/atlas.json", by_art_path)
            self.assertIn("content/vfx/spark_burst.effect.json", by_art_path)
            self.assertEqual(
                by_art_path["content/ui/themes.json"]["sha256"],
                sha256_hex((game_dir / "ui/themes.json").read_bytes()),
            )
            self.assertEqual(
                by_art_path["content/input/actions.json"]["sha256"],
                sha256_hex((game_dir / "input/actions.json").read_bytes()),
            )
            self.assertEqual(
                by_art_path["content/assets/atlas.json"]["sha256"],
                sha256_hex((game_dir / "assets/atlas.json").read_bytes()),
            )
            self.assertEqual(
                by_art_path["content/vfx/spark_burst.effect.json"]["sha256"],
                sha256_hex((game_dir / "vfx/spark_burst.effect.json").read_bytes()),
            )
            bootstrap = json.loads((dist_web / "content/bootstrap.pak").read_text(encoding="utf-8"))
            self.assertEqual(bootstrap["runtime2d"]["uiThemesJson"], "ui/themes.json")
            self.assertEqual(bootstrap["runtime2d"]["actionMapJson"], "input/actions.json")
            self.assertEqual(
                bootstrap["runtime2d"]["actionMapSha256"],
                sha256_hex((game_dir / "input/actions.json").read_bytes()),
            )
            self.assertEqual(bootstrap["runtime2d"]["atlasManifestJson"], "assets/atlas.json")
            self.assertIn("vfx/spark_burst.effect.json", bootstrap["runtime2d"]["vfxEffects"])

            # ---- Step 7: sdk pack -> sdk verify -> sdk upgrade-check ----
            rc_pack, out_pack, err_pack = _run_cli([
                "sdk", "pack",
                "--out", str(sdk_dir),
                "--sdk-version", "0.1.0",
                "--channel", "stable",
            ])
            self.assertEqual(rc_pack, 0, f"sdk pack failed: {err_pack}")
            pack_res = json.loads(out_pack)
            self.assertTrue(pack_res["ok"])
            sdk_manifest_path = Path(pack_res["manifestPath"])
            self.assertTrue(sdk_manifest_path.is_file())

            rc_ver, out_ver, err_ver = _run_cli([
                "sdk", "verify",
                "--sdk-manifest", str(sdk_manifest_path),
            ])
            self.assertEqual(rc_ver, 0, f"sdk verify failed: {out_ver}\n{err_ver}")
            ver_res = json.loads(out_ver)
            self.assertTrue(ver_res["ok"], ver_res["errors"])

            rc_up, out_up, err_up = _run_cli([
                "sdk", "upgrade-check",
                "--sdk-manifest", str(sdk_manifest_path),
                "--project", str(game_dir),
            ])
            self.assertEqual(rc_up, 0, f"sdk upgrade-check failed: {out_up}\n{err_up}")
            up_res = json.loads(out_up)
            self.assertEqual(up_res["classification"], "Compatible")

    def test_pipeline_rejects_corrupt_themes_json_and_cyclic_vfx_in_check_and_export(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-e2e-neg-") as tmp:
            tmp_root = Path(tmp).resolve()
            game_dir = tmp_root / "neg_game"
            rc, _, err = _run_cli(["init", str(game_dir), "--name", "neg_game", "--template", "starter-2d", "--json"])
            self.assertEqual(rc, 0, err)

            # 1. Corrupt ui/themes.json (bad color hex) -> caught by both check and export.
            themes_path = game_dir / "ui/themes.json"
            orig_themes = themes_path.read_text(encoding="utf-8")
            bad_themes = json.loads(orig_themes)
            bad_themes["themes"][0]["tokens"][0]["value"] = "NOT-A-HEX-COLOR"
            themes_path.write_text(json.dumps(bad_themes, indent=2) + "\n", encoding="utf-8")

            rc_chk, out_chk, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk, 1)
            chk_res = json.loads(out_chk)
            self.assertTrue(any(d["code"] == "invalid_ui_theme_color" for d in chk_res["diagnostics"]))

            rc_exp, _, err_exp = _run_cli([
                "export", "--project", str(game_dir), "--target", "web",
                "--profile", "release-2d-web-source", "--out", str(tmp_root / "dist_bad_themes"),
            ])
            self.assertEqual(rc_exp, 2)
            self.assertEqual(json.loads(err_exp)["code"], "invalid_ui_themes")

            # Restore valid themes.json.
            themes_path.write_text(orig_themes, encoding="utf-8")

            # 2. Cyclic multi-node VFX -> caught by check, vfx-preflight, and export.
            vfx_path = game_dir / "vfx/spark_burst.effect.json"
            bad_vfx = json.loads(vfx_path.read_text(encoding="utf-8"))
            bad_vfx["emitters"][0].pop("bursts", None)
            bad_vfx["emitters"][0]["onDeath"] = {"source": 20, "count": 1}
            vfx_path.write_text(json.dumps(bad_vfx, indent=2) + "\n", encoding="utf-8")

            rc_chk2, out_chk2, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk2, 1)
            chk2 = json.loads(out_chk2)
            self.assertTrue(any(d["code"] == "dependency_cycle" for d in chk2["diagnostics"]))

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_pf, out_pf, _ = _run_cli(["vfx-preflight", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_pf, 1)
            pf_res = json.loads(out_pf)
            self.assertFalse(pf_res["ok"])
            self.assertTrue(any(e["code"] == "dependency_cycle" for e in pf_res["effects"][0]["errors"]))

            rc_exp2, _, err_exp2 = _run_cli([
                "export", "--project", str(game_dir), "--target", "web",
                "--profile", "release-2d-web-source", "--out", str(tmp_root / "dist_bad_vfx"),
            ])
            self.assertEqual(rc_exp2, 2)
            self.assertEqual(json.loads(err_exp2)["code"], "invalid_runtime2d_assets")

    def test_real_subprocess_cli_journey_and_adr0022_guard(self) -> None:
        cli_script = HERE / "nova_build.py"
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        env.pop("NOVA_VFX_COOK_CLI", None)

        def _exec(*args: str) -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                [sys.executable, "-B", str(cli_script), *args],
                cwd=str(REPO_ROOT),
                env=env,
                shell=False,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=60,
                check=False,
            )

        # ADR-0022: refuse scaffolding inside repo via real CLI subprocess.
        forbidden_dir = REPO_ROOT / "tmp_e2e_forbidden_game"
        p_bad = _exec("init", str(forbidden_dir), "--name", "bad_game", "--template", "starter-2d", "--json")
        self.assertEqual(p_bad.returncode, 2)
        self.assertEqual(json.loads(p_bad.stderr)["code"], "inside_engine_repo")
        self.assertFalse(forbidden_dir.exists())

        with tempfile.TemporaryDirectory(prefix="nova-e2e-subproc-") as tmp:
            game_dir = Path(tmp).resolve() / "cli_game"
            p_init = _exec("init", str(game_dir), "--name", "cli_game", "--template", "starter-2d", "--json")
            self.assertEqual(p_init.returncode, 0, p_init.stderr)
            self.assertTrue(json.loads(p_init.stdout)["ok"])

            p_chk = _exec("check", "--project", str(game_dir), "--json")
            self.assertEqual(p_chk.returncode, 0, p_chk.stdout + p_chk.stderr)
            self.assertTrue(json.loads(p_chk.stdout)["ok"])

            p_vfx = _exec("vfx-preflight", "--project", str(game_dir), "--json")
            self.assertEqual(p_vfx.returncode, 0, p_vfx.stdout + p_vfx.stderr)
            self.assertTrue(json.loads(p_vfx.stdout)["ok"])

            p_dev = _exec("dev", "--project", str(game_dir), "--once", "--json")
            self.assertEqual(p_dev.returncode, 0, p_dev.stdout + p_dev.stderr)
            self.assertTrue(json.loads(p_dev.stdout.strip())["ok"])

        # ADR-0022: refuse plugin-init and vfx-init inside repo via real CLI subprocess.
        forbidden_plugin = REPO_ROOT / "tmp_e2e_forbidden_plugin"
        p_bad_plug = _exec("plugin-init", str(forbidden_plugin), "--name", "bad_plugin", "--json")
        self.assertEqual(p_bad_plug.returncode, 2)
        self.assertEqual(json.loads(p_bad_plug.stderr)["code"], "inside_engine_repo")
        self.assertFalse(forbidden_plugin.exists())

        forbidden_vfx = REPO_ROOT / "tmp_e2e_forbidden_vfx.effect.json"
        p_bad_vfx = _exec("vfx-init", str(forbidden_vfx), "--preset", "burst_sparks", "--json")
        self.assertEqual(p_bad_vfx.returncode, 2)
        self.assertEqual(json.loads(p_bad_vfx.stderr)["code"], "inside_engine_repo")
        self.assertFalse(forbidden_vfx.exists())

    def test_wave4_vfx_init_presets_and_plugin_init_e2e_journey(self) -> None:
        """Chain `vfx-init` (all 4 presets) -> `vfx-preflight` -> `check` -> `export --target web`
        plus `plugin-init` (C99 manifest/symbols + ADR-0022 refusal), strictly outside repo.
        """
        expected_presets = {
            "burst_sparks": ("c300000000000001", 2),
            "smoke_plume": ("c300000000000002", 2),
            "hit_flash": ("c300000000000003", 3),
            "weapon_trail": ("c300000000000004", 2),
        }
        self.assertEqual(set(VFX_PRESETS), set(expected_presets))

        with tempfile.TemporaryDirectory(prefix="nova-e2e-w5-vfx-plugin-") as tmp:
            tmp_root = Path(tmp).resolve()
            self.assertFalse(
                tmp_root.is_relative_to(REPO_ROOT.resolve()),
                "Temp workspace must stay strictly outside NovaEngine repo (ADR-0022)",
            )
            game_dir = tmp_root / "vfx_preset_game"
            dist_web = tmp_root / "dist_web_presets"
            plugin_dir = tmp_root / "combat_vfx_plugin"

            # ---- Part A: Scaffold starter-2d + generate all 4 VFX presets via `vfx-init` ----
            rc, out, err = _run_cli([
                "init", str(game_dir), "--name", "vfx_preset_game", "--template", "starter-2d", "--json",
            ])
            self.assertEqual(rc, 0, f"init failed: {err}")
            self.assertTrue(json.loads(out)["ok"])

            cfg_path = game_dir / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            preset_rel_paths: list[str] = []

            for preset in VFX_PRESETS:
                rel_eff = f"vfx/{preset}.effect.json"
                out_eff = game_dir / rel_eff
                with patch("nova_builder.plugin_scaffold._resolve_optional_vfx_cli", return_value=None):
                    rc_vi, out_vi, err_vi = _run_cli([
                        "vfx-init", str(out_eff), "--preset", preset, "--json",
                    ])
                self.assertEqual(rc_vi, 0, f"vfx-init {preset} failed: {err_vi}")
                vi_res = json.loads(out_vi)
                exp_guid, exp_emitters = expected_presets[preset]
                self.assertTrue(vi_res["ok"])
                self.assertEqual(vi_res["preset"], preset)
                self.assertEqual(vi_res["schema"], 2)
                self.assertEqual(vi_res["assetGuid"], exp_guid)
                self.assertEqual(vi_res["emitterCount"], exp_emitters)
                self.assertTrue(out_eff.is_file())
                preset_rel_paths.append(rel_eff)
                if rel_eff not in cfg["requiredProjectFiles"]:
                    cfg["requiredProjectFiles"].append(rel_eff)

            cfg_path.write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")

            # ---- Part B: Chain `vfx-preflight --json` across starter + all 4 presets ----
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_pf, out_pf, err_pf = _run_cli(["vfx-preflight", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_pf, 0, f"vfx-preflight failed: {out_pf}\n{err_pf}")
            pf_res = json.loads(out_pf)
            self.assertTrue(pf_res["ok"], pf_res)
            self.assertEqual(pf_res["effectCount"], 1 + len(VFX_PRESETS))
            self.assertEqual(pf_res["passedCount"], 1 + len(VFX_PRESETS))
            self.assertEqual(pf_res["failedCount"], 0)
            self.assertEqual(pf_res["errorCount"], 0)
            by_eff_path = {e["path"]: e for e in pf_res["effects"]}
            for preset, (exp_guid, exp_emitters) in expected_presets.items():
                rel_eff = f"vfx/{preset}.effect.json"
                self.assertIn(rel_eff, by_eff_path)
                self.assertTrue(by_eff_path[rel_eff]["ok"])
                self.assertEqual(by_eff_path[rel_eff]["assetGuid"], exp_guid)
                self.assertEqual(by_eff_path[rel_eff]["emitterCount"], exp_emitters)

            # ---- Part C: Chain `check --json` ----
            rc_chk, out_chk, err_chk = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk, 0, f"check failed: {out_chk}\n{err_chk}")
            chk_res = json.loads(out_chk)
            self.assertTrue(chk_res["ok"], chk_res["diagnostics"])
            self.assertEqual(chk_res["errorCount"], 0)
            self.assertEqual(chk_res["warningCount"], 0)
            for cat in ("manifest", "paths", "script", "locales", "vfx"):
                self.assertTrue(chk_res["checks"][cat]["ok"], f"Category {cat} failed")

            # ---- Part D: Chain `export --target web` + `validate` ----
            rc_exp, out_exp, err_exp = _run_cli([
                "export",
                "--project", str(game_dir),
                "--target", "web",
                "--profile", "release-2d-web-source",
                "--out", str(dist_web),
            ])
            self.assertEqual(rc_exp, 0, f"export failed: {err_exp}")
            exp_res = json.loads(out_exp)
            self.assertTrue(exp_res["ok"])
            self.assertEqual(exp_res["stagesCompleted"], 9)

            manifest_path = dist_web / "build-manifest.json"
            rc_val, out_val, err_val = _run_cli(["validate", "--manifest", str(manifest_path)])
            self.assertEqual(rc_val, 0, f"validate failed: {out_val}\n{err_val}")
            self.assertTrue(json.loads(out_val)["ok"])

            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            by_art_path = {a["path"]: a for a in manifest["artifacts"]}
            bootstrap = json.loads((dist_web / "content/bootstrap.pak").read_text(encoding="utf-8"))
            for rel_eff in preset_rel_paths:
                cooked_path = dist_web / "content" / rel_eff
                self.assertTrue(cooked_path.is_file(), f"Missing cooked preset {rel_eff}")
                art_key = f"content/{rel_eff}"
                self.assertIn(art_key, by_art_path)
                self.assertEqual(
                    by_art_path[art_key]["sha256"],
                    sha256_hex((game_dir / rel_eff).read_bytes()),
                )
                self.assertIn(rel_eff, bootstrap["runtime2d"]["vfxEffects"])

            # ---- Part E: `plugin-init` external C99 plugin scaffold + manifest & entry symbols ----
            rc_plug, out_plug, err_plug = _run_cli([
                "plugin-init", str(plugin_dir), "--name", "combat_vfx_ext", "--json",
            ])
            self.assertEqual(rc_plug, 0, f"plugin-init failed: {err_plug}")
            plug_res = json.loads(out_plug)
            self.assertTrue(plug_res["ok"])
            self.assertEqual(plug_res["pluginId"], "combat_vfx_ext")
            self.assertEqual(plug_res["displayName"], "CombatVfxExt")
            self.assertEqual(plug_res["cmakeTarget"], "nova_plugin_combat_vfx_ext")
            self.assertEqual(plug_res["entrySymbol"], "nova_extension_get_entry")
            self.assertEqual(plug_res["contractSymbol"], "nova_extension_get_contract")
            self.assertEqual(plug_res["abi"], {"major": 1, "minMinor": 0, "maxMinor": 0})
            self.assertEqual(
                tuple(plug_res["files"]),
                ("CMakeLists.txt", "README.md", "plugin.manifest.json", "src/plugin_main.c"),
            )

            plug_manifest = json.loads((plugin_dir / "plugin.manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(plug_manifest["schemaVersion"], 1)
            self.assertEqual(plug_manifest["pluginId"], "combat_vfx_ext")
            self.assertEqual(plug_manifest["entrySymbol"], "nova_extension_get_entry")
            self.assertEqual(plug_manifest["contractSymbol"], "nova_extension_get_contract")
            self.assertEqual(plug_manifest["abi"], {"major": 1, "minMinor": 0, "maxMinor": 0})
            self.assertTrue(plug_manifest["hotUpgrade"]["supported"])
            self.assertEqual(plug_manifest["hotUpgrade"]["stateExportHook"], "nova_plugin_export_state")
            self.assertEqual(plug_manifest["hotUpgrade"]["stateImportHook"], "nova_plugin_import_state")
            self.assertEqual(plug_manifest["build"]["standard"], "c99")
            self.assertEqual(plug_manifest["build"]["stl"], "forbidden")
            self.assertEqual(plug_manifest["build"]["cmakeTarget"], "nova_plugin_combat_vfx_ext")
            self.assertEqual(plug_manifest["build"]["sources"], ["src/plugin_main.c"])

            c_src = (plugin_dir / "src/plugin_main.c").read_text(encoding="utf-8")
            for required_symbol in (
                '#include "nova_extension_api.h"',
                '#include "nova_extension_loader.h"',
                "NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info)",
                "NOVA_EXTENSION_EXPORT int32_t nova_extension_get_contract(NovaPluginContract* out_contract)",
                "NOVA_EXTENSION_EXPORT int32_t nova_plugin_export_state(",
                "NOVA_EXTENSION_EXPORT int32_t nova_plugin_import_state(",
            ):
                self.assertIn(required_symbol, c_src)
            for forbidden_cpp in ("<vector>", "<string>", "std::", "namespace "):
                self.assertNotIn(forbidden_cpp, c_src)

            cmake_txt = (plugin_dir / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn("LANGUAGES C", cmake_txt)
            self.assertIn("C_STANDARD 99", cmake_txt)
            self.assertIn("nova_plugin_combat_vfx_ext", cmake_txt)

            # ---- Part F: ADR-0022 inside-repo refusal for `plugin-init` & `vfx-init` ----
            inside_plugin = REPO_ROOT / "tmp_e2e_inside_plugin_refused"
            rc_in_p, _, err_in_p = _run_cli(["plugin-init", str(inside_plugin), "--name", "inside_plug", "--json"])
            self.assertEqual(rc_in_p, 2)
            err_in_p_obj = json.loads(err_in_p)
            self.assertEqual(err_in_p_obj["code"], "inside_engine_repo")
            self.assertIn("ADR-0022", err_in_p_obj["message"])
            self.assertFalse(inside_plugin.exists())

            inside_vfx = REPO_ROOT / "tmp_e2e_inside_vfx_refused.effect.json"
            rc_in_v, _, err_in_v = _run_cli(["vfx-init", str(inside_vfx), "--preset", "hit_flash", "--json"])
            self.assertEqual(rc_in_v, 2)
            err_in_v_obj = json.loads(err_in_v)
            self.assertEqual(err_in_v_obj["code"], "inside_engine_repo")
            self.assertIn("ADR-0022", err_in_v_obj["message"])
            self.assertFalse(inside_vfx.exists())

    def test_waves_1_to_7_full_external_game_pipeline(self) -> None:
        """Wave 8 full Waves 1-7 end-to-end external game & tooling integration journey (ADR-0022)."""
        with tempfile.TemporaryDirectory(prefix="nova-e2e-w1-w7-") as tmp:
            tmp_root = Path(tmp).resolve()
            self.assertFalse(
                tmp_root.is_relative_to(REPO_ROOT.resolve()),
                "Temp workspace must stay strictly outside NovaEngine repo (ADR-0022)",
            )
            game_dir = tmp_root / "nova_quest"
            plugin_dir = tmp_root / "nova_quest_plugin"
            pseudo_csv_path = tmp_root / "pseudo_en.csv"
            pack_path = tmp_root / "zh_cn_pack.json"
            qa_preflight_out = tmp_root / "qa_preflight"
            dist_web = tmp_root / "dist_web"
            sdk_dir = tmp_root / "sdk"

            # ---- 1. init --template starter-2d (outside repo) ----
            rc, out, err = _run_cli([
                "init", str(game_dir), "--name", "nova_quest", "--template", "starter-2d", "--json",
            ])
            self.assertEqual(rc, 0, f"init failed: {err}")
            init_res = json.loads(out)
            self.assertTrue(init_res["ok"])
            self.assertEqual(init_res["gameId"], "nova_quest")
            self.assertEqual(init_res["template"], "starter-2d")

            cfg_path = game_dir / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            self.assertEqual(cfg["ui"], {"defaultTheme": "nova-dark"})
            self.assertEqual(cfg["runtime"], {"workerThreads": "auto"})

            # ---- 2. vfx-init preset into game + vfx-preflight --json ----
            preset_rel = "vfx/burst_sparks.effect.json"
            preset_path = game_dir / preset_rel
            with patch("nova_builder.plugin_scaffold._resolve_optional_vfx_cli", return_value=None):
                rc_vi, out_vi, err_vi = _run_cli([
                    "vfx-init", str(preset_path), "--preset", "burst_sparks", "--json",
                ])
            self.assertEqual(rc_vi, 0, f"vfx-init failed: {err_vi}")
            vi_res = json.loads(out_vi)
            self.assertTrue(vi_res["ok"])
            self.assertEqual(vi_res["preset"], "burst_sparks")
            self.assertEqual(vi_res["schema"], 2)
            self.assertTrue(preset_path.is_file())

            if preset_rel not in cfg["requiredProjectFiles"]:
                cfg["requiredProjectFiles"].append(preset_rel)
                cfg_path.write_text(
                    json.dumps(cfg, indent=2, ensure_ascii=False) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_vpf, out_vpf, err_vpf = _run_cli([
                    "vfx-preflight", "--project", str(game_dir), "--json",
                ])
            self.assertEqual(rc_vpf, 0, f"vfx-preflight failed: {out_vpf}\n{err_vpf}")
            vpf_res = json.loads(out_vpf)
            self.assertTrue(vpf_res["ok"], vpf_res)
            self.assertEqual(vpf_res["effectCount"], 2)
            self.assertEqual(vpf_res["passedCount"], 2)
            self.assertEqual(vpf_res["failedCount"], 0)
            self.assertEqual(vpf_res["errorCount"], 0)
            vpf_paths = {eff["path"] for eff in vpf_res["effects"]}
            self.assertEqual(vpf_paths, {"vfx/spark_burst.effect.json", preset_rel})

            # ---- 3. plugin-init external C99 plugin alongside game ----
            rc_plug, out_plug, err_plug = _run_cli([
                "plugin-init", str(plugin_dir), "--name", "quest_combat_ext", "--json",
            ])
            self.assertEqual(rc_plug, 0, f"plugin-init failed: {err_plug}")
            plug_res = json.loads(out_plug)
            self.assertTrue(plug_res["ok"])
            self.assertEqual(plug_res["pluginId"], "quest_combat_ext")
            self.assertEqual(plug_res["entrySymbol"], "nova_extension_get_entry")
            self.assertEqual(plug_res["contractSymbol"], "nova_extension_get_contract")
            plug_manifest = json.loads((plugin_dir / "plugin.manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(plug_manifest["build"]["standard"], "c99")
            self.assertEqual(plug_manifest["build"]["stl"], "forbidden")
            self.assertTrue((plugin_dir / "src/plugin_main.c").is_file())
            self.assertTrue((plugin_dir / "CMakeLists.txt").is_file())

            # ---- 4. i18n audit -> pseudo -> export-pack -> modify -> import-pack round-trip ----
            rc_aud, out_aud, err_aud = _run_cli([
                "i18n", "audit", "--project", str(game_dir), "--json",
            ])
            self.assertEqual(rc_aud, 0, f"i18n audit failed: {out_aud}\n{err_aud}")
            aud_res = json.loads(out_aud)
            self.assertTrue(aud_res["ok"], aud_res)
            self.assertEqual(aud_res["baseLocale"], "en")
            self.assertEqual(aud_res["errorCount"], 0)
            self.assertEqual(aud_res["placeholderIssues"], [])
            self.assertEqual(aud_res["missingReferencedKeyCount"], 0)
            self.assertGreaterEqual(aud_res["baseKeyCount"], 14)
            for tag in ("en", "zh-CN"):
                self.assertIn(tag, aud_res["locales"])
                self.assertEqual(aud_res["locales"][tag]["coverageRate"], 1.0)
                self.assertEqual(aud_res["locales"][tag]["untranslatedKeys"], [])
                self.assertEqual(aud_res["locales"][tag]["missingKeys"], [])
                self.assertEqual(aud_res["locales"][tag]["emptyKeys"], [])

            rc_ps, out_ps, err_ps = _run_cli([
                "i18n", "pseudo",
                "--project", str(game_dir),
                "--out", str(pseudo_csv_path),
                "--json",
            ])
            self.assertEqual(rc_ps, 0, f"i18n pseudo failed: {err_ps}")
            ps_res = json.loads(out_ps)
            self.assertTrue(ps_res["ok"])
            self.assertEqual(ps_res["sourceLocale"], "en")
            self.assertEqual(ps_res["entryCount"], aud_res["baseKeyCount"])
            self.assertTrue(pseudo_csv_path.is_file())

            en_entries = parse_locale_csv(game_dir / "locales/en.csv")
            pseudo_entries = parse_locale_csv(pseudo_csv_path)
            self.assertEqual(list(pseudo_entries.keys()), list(en_entries.keys()))
            placeholder_keys_checked = 0
            for key, en_entry in en_entries.items():
                pseudo_text = pseudo_entries[key]["text"]
                self.assertTrue(
                    pseudo_text.startswith("[") and pseudo_text.endswith("]"),
                    f"Pseudo text for {key!r} should be bracketed: {pseudo_text!r}",
                )
                en_ph = extract_placeholders(en_entry["text"])
                pseudo_ph = extract_placeholders(pseudo_text)
                self.assertEqual(
                    pseudo_ph,
                    en_ph,
                    f"Pseudo-locale altered placeholders for {key!r}: {pseudo_text!r}",
                )
                if en_ph:
                    placeholder_keys_checked += 1
            self.assertGreaterEqual(placeholder_keys_checked, 6)
            self.assertIn("{level}", pseudo_entries["hud.level"]["text"])
            self.assertIn("{wave}", pseudo_entries["hud.toast.burst_summary"]["text"])
            self.assertIn("{score}", pseudo_entries["hud.toast.burst_summary"]["text"])
            self.assertIn("{count, plural,", pseudo_entries["hud.toast.burst_summary"]["text"])

            rc_ep, out_ep, err_ep = _run_cli([
                "i18n", "export-pack",
                "--project", str(game_dir),
                "--locale", "zh-CN",
                "--out", str(pack_path),
                "--json",
            ])
            self.assertEqual(rc_ep, 0, f"i18n export-pack failed: {err_ep}")
            ep_res = json.loads(out_ep)
            self.assertTrue(ep_res["ok"])
            self.assertEqual(ep_res["baseLocale"], "en")
            self.assertEqual(ep_res["targetLocale"], "zh-CN")
            self.assertEqual(ep_res["entryCount"], aud_res["baseKeyCount"])
            self.assertEqual(ep_res["untranslatedCount"], 0)
            self.assertTrue(pack_path.is_file())

            # Modify two translations in the exported pack (one plain, one with {placeholder}).
            pack_doc = json.loads(pack_path.read_text(encoding="utf-8"))
            updated_targets = {
                "hud.btn.action": "脉冲爆发",
                "hud.toast.theme_switched": "当前主题: {theme}",
            }
            for item in pack_doc["entries"]:
                if item["key"] in updated_targets:
                    item["translation"] = updated_targets[item["key"]]
            pack_path.write_text(
                json.dumps(pack_doc, indent=2, ensure_ascii=False) + "\n",
                encoding="utf-8",
                newline="\n",
            )

            rc_ip, out_ip, err_ip = _run_cli([
                "i18n", "import-pack",
                "--project", str(game_dir),
                "--pack", str(pack_path),
                "--json",
            ])
            self.assertEqual(rc_ip, 0, f"i18n import-pack failed: {out_ip}\n{err_ip}")
            ip_res = json.loads(out_ip)
            self.assertTrue(ip_res["ok"], ip_res)
            self.assertTrue(ip_res["written"])
            self.assertEqual(ip_res["targetLocale"], "zh-CN")
            self.assertEqual(ip_res["unresolvedConflictCount"], 0)
            self.assertEqual(ip_res["conflicts"], [])
            self.assertEqual(ip_res["placeholderIssues"], [])
            self.assertEqual(sorted(ip_res["updatedKeys"]), sorted(updated_targets.keys()))

            zh_entries_after = parse_locale_csv(game_dir / "locales/zh-CN.csv")
            for k, expected_val in updated_targets.items():
                self.assertEqual(zh_entries_after[k]["text"], expected_val)

            rc_aud2, out_aud2, err_aud2 = _run_cli([
                "i18n", "audit", "--project", str(game_dir), "--json",
            ])
            self.assertEqual(rc_aud2, 0, f"post-import i18n audit failed: {out_aud2}\n{err_aud2}")
            aud2_res = json.loads(out_aud2)
            self.assertTrue(aud2_res["ok"])
            self.assertEqual(aud2_res["errorCount"], 0)
            self.assertEqual(aud2_res["locales"]["zh-CN"]["coverageRate"], 1.0)

            # ---- 5. nova_build.py check --json + nova_qa.py preflight ----
            rc_chk, out_chk, err_chk = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk, 0, f"check failed: {out_chk}\n{err_chk}")
            chk_res = json.loads(out_chk)
            self.assertTrue(chk_res["ok"], chk_res["diagnostics"])
            self.assertEqual(chk_res["errorCount"], 0)
            self.assertEqual(chk_res["warningCount"], 0)
            for cat in ("manifest", "paths", "script", "locales", "vfx"):
                self.assertTrue(chk_res["checks"][cat]["ok"], f"Category {cat} failed")

            qa_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
            qa_env.pop("NOVA_VFX_COOK_CLI", None)
            qa_proc = subprocess.run(
                [
                    sys.executable, "-B", str(QA_CLI), "preflight",
                    "--project", str(game_dir),
                    "--out", str(qa_preflight_out),
                ],
                cwd=str(REPO_ROOT),
                env=qa_env,
                shell=False,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=90,
                check=False,
            )
            self.assertEqual(
                qa_proc.returncode,
                0,
                f"nova_qa.py preflight failed (rc={qa_proc.returncode}):\n{qa_proc.stdout}\n{qa_proc.stderr}",
            )
            qa_res = json.loads(qa_proc.stdout)
            self.assertTrue(qa_res["ok"], qa_res)
            self.assertEqual(qa_res["failedStages"], [])
            self.assertEqual(qa_res["errorCount"], 0)
            self.assertTrue(qa_res["checks"]["projectCheck"]["ok"])
            self.assertEqual(qa_res["checks"]["projectCheck"]["warningCount"], 0)
            self.assertTrue(qa_res["checks"]["vfxPreflight"]["ok"])
            self.assertEqual(qa_res["checks"]["vfxPreflight"]["errorCount"], 0)
            self.assertEqual(qa_res["checks"]["vfxPreflight"]["effectCount"], 2)
            self.assertEqual(qa_res["checks"]["vfxPreflight"]["passedCount"], 2)
            self.assertTrue(qa_res["localeAudit"]["ok"])
            self.assertTrue(qa_res["localeAudit"]["audited"])
            self.assertEqual(qa_res["localeAudit"]["placeholderErrorCount"], 0)
            self.assertEqual(qa_res["localeAudit"]["missingKeyWarningCount"], 0)
            self.assertEqual(qa_res["localeAudit"]["warningCount"], 0)
            self.assertEqual(qa_res["localeAudit"]["locales"]["en"]["coverageRate"], 1.0)
            self.assertEqual(qa_res["localeAudit"]["locales"]["zh-CN"]["coverageRate"], 1.0)
            self.assertTrue((qa_preflight_out / "preflight_report.json").is_file())

            # ---- 6. dev --once --json + incremental ui/themes.json & VFX mutations ----
            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                rc_dev, out_dev, err_dev = _run_cli([
                    "dev", "--project", str(game_dir), "--once", "--json",
                ])
            self.assertEqual(rc_dev, 0, f"dev --once failed: {out_dev}\n{err_dev}")
            dev_once = json.loads(out_dev.strip())
            self.assertEqual(dev_once["event"], "initial_check")
            self.assertTrue(dev_once["ok"], dev_once["diagnostics"])
            self.assertTrue(dev_once["uiThemes"]["present"])
            self.assertTrue(dev_once["uiThemes"]["ok"])
            self.assertEqual(dev_once["uiThemes"]["defaultTheme"], "nova-dark")
            self.assertTrue(dev_once["vfxPreflight"]["ok"])
            self.assertEqual(dev_once["vfxPreflight"]["effectCount"], 2)

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                session = DevWatchSession(game_dir)
                ev0 = session.step()
                assert ev0 is not None
                self.assertTrue(ev0["ok"])

                # 6a. Incremental valid + invalid + restored ui/themes.json mutation.
                themes_path = game_dir / "ui/themes.json"
                orig_themes_txt = themes_path.read_text(encoding="utf-8")
                tweaked_themes = json.loads(orig_themes_txt)
                for theme_obj in tweaked_themes["themes"]:
                    if theme_obj["id"] == "nova-dark":
                        for tok in theme_obj["tokens"]:
                            if tok["name"] == "color.accent":
                                tok["value"] = "#38BDF8FF"
                themes_path.write_text(
                    json.dumps(tweaked_themes, indent=2, ensure_ascii=False) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )
                ev_ui_ok = session.step()
                assert ev_ui_ok is not None
                self.assertTrue(ev_ui_ok["ok"], ev_ui_ok["diagnostics"])
                self.assertTrue(ev_ui_ok["incremental"])
                self.assertEqual(ev_ui_ok["validatedDomains"], ["ui"])
                self.assertTrue(ev_ui_ok["uiThemes"]["ok"])

                broken_themes = json.loads(orig_themes_txt)
                broken_themes["themes"][0]["tokens"][0]["value"] = "NOT_HEX"
                themes_path.write_text(
                    json.dumps(broken_themes, indent=2, ensure_ascii=False) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )
                ev_ui_bad = session.step()
                assert ev_ui_bad is not None
                self.assertFalse(ev_ui_bad["ok"])
                self.assertTrue(ev_ui_bad["incremental"])
                self.assertEqual(ev_ui_bad["validatedDomains"], ["ui"])
                self.assertFalse(ev_ui_bad["uiThemes"]["ok"])
                self.assertFalse(ev_ui_bad["checks"]["ui"]["ok"])

                themes_path.write_text(orig_themes_txt, encoding="utf-8", newline="\n")
                ev_ui_fixed = session.step()
                assert ev_ui_fixed is not None
                self.assertTrue(ev_ui_fixed["ok"], ev_ui_fixed["diagnostics"])
                self.assertEqual(ev_ui_fixed["validatedDomains"], ["ui"])
                self.assertTrue(ev_ui_fixed["uiThemes"]["ok"])

                # 6b. Incremental valid + cyclic + restored VFX preset mutation.
                orig_preset_txt = preset_path.read_text(encoding="utf-8")
                tweaked_vfx = json.loads(orig_preset_txt)
                tweaked_vfx["emitters"][0]["maxParticles"] += 8
                preset_path.write_text(
                    json.dumps(tweaked_vfx, indent=2) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )
                ev_vfx_ok = session.step()
                assert ev_vfx_ok is not None
                self.assertTrue(ev_vfx_ok["ok"], ev_vfx_ok["diagnostics"])
                self.assertTrue(ev_vfx_ok["incremental"])
                self.assertEqual(ev_vfx_ok["validatedDomains"], ["vfx"])
                self.assertIn(preset_rel, ev_vfx_ok["vfxPreflight"]["targeted"])

                cyclic_vfx = json.loads(orig_preset_txt)
                cyclic_vfx["emitters"][0].pop("bursts", None)
                cyclic_vfx["emitters"][0]["onDeath"] = {
                    "source": cyclic_vfx["emitters"][1]["emitterId"],
                    "count": 1,
                }
                preset_path.write_text(
                    json.dumps(cyclic_vfx, indent=2) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )
                ev_vfx_bad = session.step()
                assert ev_vfx_bad is not None
                self.assertFalse(ev_vfx_bad["ok"])
                self.assertTrue(ev_vfx_bad["incremental"])
                self.assertEqual(ev_vfx_bad["validatedDomains"], ["vfx"])
                self.assertGreaterEqual(ev_vfx_bad["vfxPreflight"]["cycleCount"], 1)
                self.assertTrue(
                    any(d["code"] == "dependency_cycle" for d in ev_vfx_bad["diagnostics"]),
                    ev_vfx_bad["diagnostics"],
                )

                preset_path.write_text(orig_preset_txt, encoding="utf-8", newline="\n")
                ev_vfx_fixed = session.step()
                assert ev_vfx_fixed is not None
                self.assertTrue(ev_vfx_fixed["ok"], ev_vfx_fixed["diagnostics"])
                self.assertEqual(ev_vfx_fixed["validatedDomains"], ["vfx"])
                self.assertEqual(ev_vfx_fixed["vfxPreflight"]["cycleCount"], 0)

            # ---- 7. export --target web + validate + sdk pack/verify/upgrade-check ----
            rc_exp, out_exp, err_exp = _run_cli([
                "export",
                "--project", str(game_dir),
                "--target", "web",
                "--profile", "release-2d-web-source",
                "--out", str(dist_web),
            ])
            self.assertEqual(rc_exp, 0, f"export failed: {err_exp}")
            exp_res = json.loads(out_exp)
            self.assertTrue(exp_res["ok"])
            self.assertEqual(exp_res["stagesCompleted"], 9)

            manifest_path = dist_web / "build-manifest.json"
            rc_val, out_val, err_val = _run_cli(["validate", "--manifest", str(manifest_path)])
            self.assertEqual(rc_val, 0, f"validate failed: {out_val}\n{err_val}")
            self.assertTrue(json.loads(out_val)["ok"])

            # Verify round-tripped zh-CN CSV, ui/themes.json, input/actions.json, assets/atlas.json, and both VFX effects landed in Web export.
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            by_art_path = {a["path"]: a for a in manifest["artifacts"]}
            for rel_asset in (
                "locales/zh-CN.csv",
                "ui/themes.json",
                "input/actions.json",
                "assets/atlas.json",
                "vfx/spark_burst.effect.json",
                preset_rel,
            ):
                cooked_path = dist_web / "content" / rel_asset
                self.assertTrue(cooked_path.is_file(), f"Missing exported asset {rel_asset}")
                art_key = f"content/{rel_asset}"
                self.assertIn(art_key, by_art_path)
                self.assertEqual(
                    by_art_path[art_key]["sha256"],
                    sha256_hex((game_dir / rel_asset).read_bytes()),
                )
            bootstrap = json.loads((dist_web / "content/bootstrap.pak").read_text(encoding="utf-8"))
            self.assertEqual(bootstrap["runtime2d"]["actionMapJson"], "input/actions.json")
            self.assertEqual(
                bootstrap["runtime2d"]["actionMapSha256"],
                sha256_hex((game_dir / "input/actions.json").read_bytes()),
            )
            self.assertEqual(bootstrap["runtime2d"]["atlasManifestJson"], "assets/atlas.json")
            exported_zh = parse_locale_csv(dist_web / "content/locales/zh-CN.csv")
            for k, expected_val in updated_targets.items():
                self.assertEqual(exported_zh[k]["text"], expected_val)

            # ---- 7b. Wave 12-13: shader-inspect --json on exported .nvsh packages ----
            exported_nvsh = sorted(dist_web.rglob("*.nvsh"))
            self.assertGreaterEqual(len(exported_nvsh), 1, "Expected at least one exported .nvsh shader package")
            cli_script = HERE / "nova_build.py"
            for nvsh_path in exported_nvsh:
                raw_nvsh = nvsh_path.read_bytes()
                self.assertEqual(raw_nvsh[:4], b"NVSH", f"Invalid NVSH magic in {nvsh_path}")
                rel_nvsh = nvsh_path.relative_to(dist_web).as_posix()
                self.assertIn(rel_nvsh, by_art_path)
                sh_proc = subprocess.run(
                    [sys.executable, "-B", str(cli_script), "shader-inspect", str(nvsh_path), "--json"],
                    cwd=str(REPO_ROOT),
                    env=qa_env,
                    shell=False,
                    stdin=subprocess.DEVNULL,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    timeout=60,
                    check=False,
                )
                self.assertEqual(
                    sh_proc.returncode,
                    0,
                    f"shader-inspect failed for {rel_nvsh}: {sh_proc.stdout}\n{sh_proc.stderr}",
                )
                sh_res = json.loads(sh_proc.stdout)
                self.assertTrue(sh_res["ok"], sh_res)
                self.assertEqual(sh_res["integrityStatus"], "ok")
                self.assertEqual(sh_res["cppIntegrityStatus"], "Valid")
                self.assertEqual(sh_res["formatVersion"], 1)
                self.assertEqual(sh_res["bundleBackend"], "WebGL2")
                self.assertRegex(sh_res["bundleSha256"], _HEX64_RE)
                self.assertEqual(sh_res["fileSha256"], sha256_hex(raw_nvsh))
                self.assertEqual(sh_res["fileSha256"], by_art_path[rel_nvsh]["sha256"])
                self.assertEqual(sh_res["payloadFormats"], ["GlslEs300"])
                self.assertEqual(sh_res["stageMask"], ["VS", "PS"])
                self.assertGreaterEqual(sh_res["variantCount"], 4)
                self.assertEqual(sh_res["compiledVariantCount"], sh_res["variantCount"])
                self.assertEqual(sh_res["uncompiledVariantCount"], 0)
                self.assertGreater(sh_res["totalPayloadBytes"], 0)

            rc_pack, out_pack, err_pack = _run_cli([
                "sdk", "pack",
                "--out", str(sdk_dir),
                "--sdk-version", "0.1.0",
                "--channel", "stable",
            ])
            self.assertEqual(rc_pack, 0, f"sdk pack failed: {err_pack}")
            pack_res = json.loads(out_pack)
            self.assertTrue(pack_res["ok"])
            sdk_manifest_path = Path(pack_res["manifestPath"])
            self.assertTrue(sdk_manifest_path.is_file())

            rc_ver, out_ver, err_ver = _run_cli([
                "sdk", "verify", "--sdk-manifest", str(sdk_manifest_path),
            ])
            self.assertEqual(rc_ver, 0, f"sdk verify failed: {out_ver}\n{err_ver}")
            ver_res = json.loads(out_ver)
            self.assertTrue(ver_res["ok"], ver_res["errors"])

            rc_up, out_up, err_up = _run_cli([
                "sdk", "upgrade-check",
                "--sdk-manifest", str(sdk_manifest_path),
                "--project", str(game_dir),
            ])
            self.assertEqual(rc_up, 0, f"sdk upgrade-check failed: {out_up}\n{err_up}")
            up_res = json.loads(out_up)
            self.assertEqual(up_res["classification"], "Compatible")

    def test_wave11_invalid_input_combos_and_nineslice_fail_closed_in_check_dev_and_export(self) -> None:
        """Wave 11 fail-closed verification: invalid input profiles/combos & out-of-bounds 9-slice/flipbook atlas."""
        with tempfile.TemporaryDirectory(prefix="nova-e2e-w11-neg-") as tmp:
            tmp_root = Path(tmp).resolve()
            self.assertFalse(
                tmp_root.is_relative_to(REPO_ROOT.resolve()),
                "Temp workspace must stay strictly outside NovaEngine repo (ADR-0022)",
            )
            game_dir = tmp_root / "wave11_guard_game"
            rc, out, err = _run_cli([
                "init", str(game_dir), "--name", "wave11_guard_game", "--template", "starter-2d", "--json",
            ])
            self.assertEqual(rc, 0, f"init failed: {err}")
            self.assertTrue(json.loads(out)["ok"])

            actions_path = game_dir / "input/actions.json"
            atlas_path = game_dir / "assets/atlas.json"
            orig_actions = actions_path.read_text(encoding="utf-8")
            orig_atlas = atlas_path.read_text(encoding="utf-8")

            # ---- 1. Injected invalid input combo (unknown actionId) fails closed in check, dev, and export ----
            bad_combo_doc = json.loads(orig_actions)
            bad_combo_doc["combos"][0]["steps"] = [2, 999]
            actions_path.write_text(json.dumps(bad_combo_doc, indent=2) + "\n", encoding="utf-8", newline="\n")

            rc_chk, out_chk, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk, 1)
            chk_res = json.loads(out_chk)
            self.assertFalse(chk_res["ok"])
            self.assertFalse(chk_res["checks"]["paths"]["ok"])
            combo_diags = [
                d for d in chk_res["diagnostics"]
                if d["code"] == "invalid_action_map" and d["file"] == "input/actions.json"
            ]
            self.assertEqual(len(combo_diags), 1, chk_res["diagnostics"])
            self.assertIn("unknown actionId 999", combo_diags[0]["message"])
            self.assertGreater(combo_diags[0]["line"], 1)

            rc_exp, _, err_exp = _run_cli([
                "export", "--project", str(game_dir), "--target", "web",
                "--profile", "release-2d-web-source", "--out", str(tmp_root / "dist_bad_combo"),
            ])
            self.assertEqual(rc_exp, 2)
            exp_err = json.loads(err_exp)
            self.assertEqual(exp_err["code"], "invalid_runtime2d_assets")
            self.assertIn("unknown actionId 999", exp_err["message"])

            # Injected conflicting profile binding also fails closed during check.
            bad_prof_doc = json.loads(orig_actions)
            bad_prof_doc["profiles"][1]["overrides"][0]["keys"] = ["KeyA"]  # conflicts with gameplay move.negX
            actions_path.write_text(json.dumps(bad_prof_doc, indent=2) + "\n", encoding="utf-8", newline="\n")
            rc_chk_p, out_chk_p, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk_p, 1)
            chk_p = json.loads(out_chk_p)
            self.assertTrue(
                any(
                    d["code"] == "invalid_action_map" and "conflicting control KeyA" in d["message"]
                    for d in chk_p["diagnostics"]
                ),
                chk_p["diagnostics"],
            )

            # Restore valid actions.json.
            actions_path.write_text(orig_actions, encoding="utf-8", newline="\n")

            # ---- 2. Injected out-of-bounds 9-slice atlas margins fail closed in check and export ----
            bad_slice_atlas = json.loads(orig_atlas)
            bad_slice_atlas["textures"][0]["tiles"][1]["nineSlice"] = [12, 4, 12, 4]  # 12+12=24 > tile width 16
            atlas_path.write_text(json.dumps(bad_slice_atlas, indent=2) + "\n", encoding="utf-8", newline="\n")

            rc_chk_s, out_chk_s, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk_s, 1)
            chk_s = json.loads(out_chk_s)
            self.assertFalse(chk_s["ok"])
            self.assertFalse(chk_s["checks"]["paths"]["ok"])
            slice_diags = [
                d for d in chk_s["diagnostics"]
                if d["code"] == "invalid_atlas_manifest" and d["file"] == "assets/atlas.json"
            ]
            self.assertEqual(len(slice_diags), 1, chk_s["diagnostics"])
            self.assertIn("nineSlice", slice_diags[0]["message"])
            self.assertIn("exceed tile width (16)", slice_diags[0]["message"])
            self.assertGreater(slice_diags[0]["line"], 1)

            rc_exp_s, _, err_exp_s = _run_cli([
                "export", "--project", str(game_dir), "--target", "web",
                "--profile", "release-2d-web-source", "--out", str(tmp_root / "dist_bad_nineslice"),
            ])
            self.assertEqual(rc_exp_s, 2)
            exp_s_err = json.loads(err_exp_s)
            self.assertEqual(exp_s_err["code"], "invalid_runtime2d_assets")
            self.assertIn("nineSlice", exp_s_err["message"])

            # Injected invalid flipbook frameCount (> cols*rows) also fails closed in check.
            bad_fb_atlas = json.loads(orig_atlas)
            bad_fb_atlas["textures"][0]["tiles"][0]["flipbook"]["frameCount"] = 9  # cols*rows = 4
            atlas_path.write_text(json.dumps(bad_fb_atlas, indent=2) + "\n", encoding="utf-8", newline="\n")

            rc_chk_fb, out_chk_fb, _ = _run_cli(["check", "--project", str(game_dir), "--json"])
            self.assertEqual(rc_chk_fb, 1)
            chk_fb = json.loads(out_chk_fb)
            self.assertTrue(
                any(
                    d["code"] == "invalid_atlas_manifest" and "flipbook.frameCount" in d["message"]
                    for d in chk_fb["diagnostics"]
                ),
                chk_fb["diagnostics"],
            )

            # Restore valid atlas.json -> watch session sees clean recovery on both input & atlas mutations.
            atlas_path.write_text(orig_atlas, encoding="utf-8", newline="\n")

            with patch("nova_builder.dev_watch._resolve_optional_effect_compiler", return_value=None):
                session = DevWatchSession(game_dir)
                ev0 = session.step()
                assert ev0 is not None
                self.assertTrue(ev0["ok"], ev0["diagnostics"])

                # Mutate input/actions.json with invalid combo -> caught incrementally in watch loop.
                actions_path.write_text(json.dumps(bad_combo_doc, indent=2) + "\n", encoding="utf-8", newline="\n")
                ev_bad_in = session.step()
                assert ev_bad_in is not None
                self.assertFalse(ev_bad_in["ok"])
                self.assertTrue(ev_bad_in["incremental"])
                self.assertIn("paths", ev_bad_in["validatedDomains"])
                self.assertTrue(
                    any(d["code"] == "invalid_action_map" for d in ev_bad_in["diagnostics"]),
                    ev_bad_in["diagnostics"],
                )

                actions_path.write_text(orig_actions, encoding="utf-8", newline="\n")
                ev_fix_in = session.step()
                assert ev_fix_in is not None
                self.assertTrue(ev_fix_in["ok"], ev_fix_in["diagnostics"])

                # Mutate assets/atlas.json with out-of-bounds nineSlice -> caught incrementally in watch loop.
                atlas_path.write_text(json.dumps(bad_slice_atlas, indent=2) + "\n", encoding="utf-8", newline="\n")
                ev_bad_atlas = session.step()
                assert ev_bad_atlas is not None
                self.assertFalse(ev_bad_atlas["ok"])
                self.assertTrue(ev_bad_atlas["incremental"])
                self.assertIn("paths", ev_bad_atlas["validatedDomains"])
                self.assertTrue(
                    any(d["code"] == "invalid_atlas_manifest" for d in ev_bad_atlas["diagnostics"]),
                    ev_bad_atlas["diagnostics"],
                )

                atlas_path.write_text(orig_atlas, encoding="utf-8", newline="\n")
                ev_fix_atlas = session.step()
                assert ev_fix_atlas is not None
                self.assertTrue(ev_fix_atlas["ok"], ev_fix_atlas["diagnostics"])

    def test_e2e_dx_hardening_debounce_rename_and_deterministic_sdk_archive(self) -> None:
        from nova_builder.dev_watch import DevWatchSession
        from nova_builder.sdk_pack import pack_sdk, verify_sdk_archive

        with tempfile.TemporaryDirectory(prefix="nova-e2e-dx-harden-") as tmp:
            root = Path(tmp)
            proj = root / "hardened_game"
            rc, out, err = _run_cli(["init", str(proj), "--name", "hardened_game", "--template", "starter-2d", "--json"])
            self.assertEqual(rc, 0, err)
            self.assertTrue(json.loads(out)["ok"])

            # Debounced watch session catches delete/rename of required file and recovers cleanly.
            clock = [10.0]
            session = DevWatchSession(proj, debounce_seconds=0.2, clock_fn=lambda: clock[0])
            init_ev = session.step()
            assert init_ev is not None
            self.assertTrue(init_ev["ok"])

            src = proj / "locales/en.csv"
            dst = proj / "locales/en_renamed.csv"
            src.rename(dst)
            self.assertIsNone(session.step())  # debouncing
            clock[0] = 10.25
            ev_ren = session.step()
            assert ev_ren is not None
            self.assertEqual(ev_ren["changes"]["renamed"], [["locales/en.csv", "locales/en_renamed.csv"]])
            self.assertFalse(ev_ren["ok"])
            self.assertFalse(ev_ren["checks"]["paths"]["ok"])

            dst.rename(src)
            clock[0] = 11.0
            self.assertIsNone(session.step())
            clock[0] = 11.25
            ev_rec = session.step()
            assert ev_rec is not None
            self.assertTrue(ev_rec["ok"])

            # Pack deterministic SDK archive from repo and verify end-to-end.
            arch_1 = root / "sdk_1.zip"
            arch_2 = root / "sdk_2.zip"
            p1 = pack_sdk(out_dir=root / "sdk_stage_1", repo_root=REPO_ROOT, archive_path=arch_1)
            p2 = pack_sdk(out_dir=root / "sdk_stage_2", repo_root=REPO_ROOT, archive_path=arch_2)
            self.assertEqual(p1["archiveSha256"], p2["archiveSha256"])
            ver = verify_sdk_archive(arch_1)
            self.assertTrue(ver["ok"], ver["errors"])

    def test_wave13_shader_inspect_cli_and_qa_gate_e2e_outside_repo(self) -> None:
        """Wave 13 E2E: export web/android shader packages, run `shader-inspect --json` + QA `shaderAudit` gate."""
        qa_dir = str(QA_CLI.parent)
        if qa_dir not in sys.path:
            sys.path.insert(0, qa_dir)
        from qa_core.pipeline import QaBuildError, validate_exported_shaders

        cli_script = HERE / "nova_build.py"
        sub_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        sub_env.pop("NOVA_VFX_COOK_CLI", None)

        with tempfile.TemporaryDirectory(prefix="nova-e2e-w13-shader-") as tmp:
            tmp_root = Path(tmp).resolve()
            self.assertFalse(
                tmp_root.is_relative_to(REPO_ROOT.resolve()),
                "Temp workspace must stay strictly outside NovaEngine repo (ADR-0022)",
            )
            game_dir = tmp_root / "shader_gate_game"
            rc, out, err = _run_cli([
                "init", str(game_dir), "--name", "shader_gate_game", "--template", "starter-2d", "--json",
            ])
            self.assertEqual(rc, 0, f"init failed: {err}")
            self.assertTrue(json.loads(out)["ok"])

            export_matrix = (
                ("web", "release-2d-web-source", None, "WebGL2", "GlslEs300"),
                ("android", "release-2d-mobile", "Vulkan", "Vulkan", "Spirv13"),
                ("android", "release-2d-mobile", "GLES3", "WebGL2", "GlslEs300"),
            )
            first_dist: Path | None = None
            first_manifest: dict | None = None
            first_nvsh: Path | None = None

            for target, profile, backend_arg, exp_nvsh_backend, exp_payload_fmt in export_matrix:
                tag = f"{target}_{backend_arg or 'default'}"
                dist_dir = tmp_root / f"dist_{tag}"
                exp_argv = [
                    "export",
                    "--project", str(game_dir),
                    "--target", target,
                    "--profile", profile,
                    "--out", str(dist_dir),
                ]
                if backend_arg is not None:
                    exp_argv.extend(["--backend", backend_arg])
                rc_exp, out_exp, err_exp = _run_cli(exp_argv)
                self.assertEqual(rc_exp, 0, f"export {tag} failed: {err_exp}")
                self.assertTrue(json.loads(out_exp)["ok"])

                manifest = json.loads((dist_dir / "build-manifest.json").read_text(encoding="utf-8"))
                by_art = {a["path"]: a for a in manifest["artifacts"]}
                nvsh_files = sorted(dist_dir.rglob("*.nvsh"))
                self.assertGreaterEqual(len(nvsh_files), 1, f"Expected .nvsh package(s) in {tag}")

                for nvsh_path in nvsh_files:
                    raw = nvsh_path.read_bytes()
                    rel = nvsh_path.relative_to(dist_dir).as_posix()
                    self.assertEqual(raw[:4], b"NVSH")
                    proc = subprocess.run(
                        [sys.executable, "-B", str(cli_script), "shader-inspect", str(nvsh_path), "--json"],
                        cwd=str(REPO_ROOT),
                        env=sub_env,
                        shell=False,
                        stdin=subprocess.DEVNULL,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        text=True,
                        timeout=60,
                        check=False,
                    )
                    self.assertEqual(proc.returncode, 0, f"shader-inspect {tag} failed: {proc.stdout}\n{proc.stderr}")
                    res = json.loads(proc.stdout)
                    self.assertTrue(res["ok"], res)
                    self.assertEqual(res["integrityStatus"], "ok")
                    self.assertEqual(res["cppIntegrityStatus"], "Valid")
                    self.assertEqual(res["formatVersion"], 1)
                    self.assertEqual(res["bundleBackend"], exp_nvsh_backend)
                    self.assertEqual(res["payloadFormats"], [exp_payload_fmt])
                    self.assertEqual(res["stageMask"], ["VS", "PS"])
                    self.assertRegex(res["bundleSha256"], _HEX64_RE)
                    self.assertEqual(res["fileSha256"], sha256_hex(raw))
                    self.assertEqual(res["fileSha256"], by_art[rel]["sha256"])
                    self.assertGreaterEqual(res["variantCount"], 4)
                    self.assertEqual(res["compiledVariantCount"], res["variantCount"])
                    self.assertEqual(res["uncompiledVariantCount"], 0)

                # Chain QA pipeline shaderAudit gate directly on the real exported package.
                audit = validate_exported_shaders(dist_dir, manifest["capabilityTable"], manifest=manifest)
                self.assertTrue(audit["ok"])
                self.assertEqual(audit["packageCount"], len(nvsh_files))
                self.assertEqual(audit["validCount"], len(nvsh_files))
                self.assertEqual(audit["backends"], [exp_nvsh_backend])
                self.assertEqual(audit["payloadFormats"], [exp_payload_fmt])
                self.assertEqual(audit["errors"], [])

                if first_dist is None:
                    first_dist = dist_dir
                    first_manifest = manifest
                    first_nvsh = nvsh_files[0]

            # Fail-closed tamper verification (corrupt checksum + truncated file) strictly in out-of-tree temp dir.
            assert first_dist is not None and first_manifest is not None and first_nvsh is not None
            orig_bytes = first_nvsh.read_bytes()
            corrupt_path = tmp_root / "corrupt.nvsh"
            corrupt_buf = bytearray(orig_bytes)
            corrupt_buf[-1] ^= 0xFF
            corrupt_path.write_bytes(bytes(corrupt_buf))

            p_bad = subprocess.run(
                [sys.executable, "-B", str(cli_script), "shader-inspect", str(corrupt_path), "--json"],
                cwd=str(REPO_ROOT),
                env=sub_env,
                shell=False,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=60,
                check=False,
            )
            self.assertEqual(p_bad.returncode, 1)
            bad_res = json.loads(p_bad.stdout)
            self.assertFalse(bad_res["ok"])
            self.assertEqual(bad_res["integrityStatus"], "corrupt_table")
            self.assertEqual(bad_res["cppIntegrityStatus"], "ChecksumMismatch")
            self.assertEqual(bad_res["payloadFormats"], [])
            self.assertEqual(bad_res["variantCount"], 0)

            trunc_path = tmp_root / "truncated.nvsh"
            trunc_path.write_bytes(orig_bytes[:-16])
            p_trunc = subprocess.run(
                [sys.executable, "-B", str(cli_script), "shader-inspect", str(trunc_path), "--json"],
                cwd=str(REPO_ROOT),
                env=sub_env,
                shell=False,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=60,
                check=False,
            )
            self.assertEqual(p_trunc.returncode, 1)
            trunc_res = json.loads(p_trunc.stdout)
            self.assertFalse(trunc_res["ok"])
            self.assertEqual(trunc_res["integrityStatus"], "truncated")
            self.assertEqual(trunc_res["cppIntegrityStatus"], "SizeMismatch")

            # Tampering exported .nvsh in dist_dir must fail closed in QA shader gate.
            first_nvsh.write_bytes(bytes(corrupt_buf))
            with self.assertRaises(QaBuildError) as ctx:
                validate_exported_shaders(first_dist, first_manifest["capabilityTable"], manifest=first_manifest)
            self.assertEqual(ctx.exception.step, "03_shader_audit")
            self.assertEqual(ctx.exception.code, "shader_package_invalid")
            self.assertFalse(ctx.exception.details["shaderAudit"]["ok"])


if __name__ == "__main__":
    unittest.main()
