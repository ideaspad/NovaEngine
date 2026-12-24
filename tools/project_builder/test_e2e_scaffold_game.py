"""Wave 3 End-to-End Developer Journey Harness for external `starter-2d` projects.

Exercises the complete NovaEngine developer workflow strictly outside the repo (ADR-0022):
  1. `nova_build.py init <tmp>/my_game --name my_game --template starter-2d --json`
  2. `nova_build.py doctor --json`
  3. `nova_build.py check --project <tmp>/my_game --json`
  4. `nova_build.py vfx-preflight --project <tmp>/my_game --json`
  5. `nova_build.py dev --project <tmp>/my_game --once --json` + incremental watch mutations
  6. `nova_build.py export --project <tmp>/my_game --target web --profile release-2d-web-source --out <tmp>/dist_web`
     + `nova_build.py validate --manifest <tmp>/dist_web/build-manifest.json`
  7. `nova_build.py sdk pack --out <tmp>/sdk` -> `sdk verify` -> `sdk upgrade-check --project <tmp>/my_game`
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
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.crypto import sha256_hex
from nova_builder.dev_watch import DevWatchSession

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
            self.assertIn("vfx/spark_burst.effect.json", cfg["requiredProjectFiles"])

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

            # Verify ui/themes.json and multi-node VFX asset are cooked & digest-verified in export output.
            cooked_themes = dist_web / "content/ui/themes.json"
            cooked_vfx = dist_web / "content/vfx/spark_burst.effect.json"
            self.assertTrue(cooked_themes.is_file())
            self.assertTrue(cooked_vfx.is_file())
            by_art_path = {a["path"]: a for a in manifest["artifacts"]}
            self.assertIn("content/ui/themes.json", by_art_path)
            self.assertIn("content/vfx/spark_burst.effect.json", by_art_path)
            self.assertEqual(
                by_art_path["content/ui/themes.json"]["sha256"],
                sha256_hex((game_dir / "ui/themes.json").read_bytes()),
            )
            self.assertEqual(
                by_art_path["content/vfx/spark_burst.effect.json"]["sha256"],
                sha256_hex((game_dir / "vfx/spark_burst.effect.json").read_bytes()),
            )
            bootstrap = json.loads((dist_web / "content/bootstrap.pak").read_text(encoding="utf-8"))
            self.assertEqual(bootstrap["runtime2d"]["uiThemesJson"], "ui/themes.json")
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


if __name__ == "__main__":
    unittest.main()
