"""Unit tests for tools/project_builder (PKG-01..04, EXPORT-01..08, REL-04, Ed25519)."""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.crypto import ed25519_public_key, ed25519_sign, ed25519_verify, sha256_hex
from nova_builder.manifest import diff_builds, generate_release_checklist, validate_manifest
from nova_builder.path_safety import PathTraversalError, safe_join, validate_identifier
from nova_builder.pipeline import PipelineError, _cook_runtime2d_assets, redact_secrets, redact_structure, run_export_pipeline
from nova_builder.prewarm import build_pso_prewarm_table
from nova_builder.profiles import (
    FEATURE_PROFILES,
    PLATFORM_POLICIES,
    RETIRED_PROFILES,
    RETIRED_TARGETS,
    ResolveError,
    resolve_feature_profile,
)
from nova_builder.templates_engine import render_template_dir


def _make_sample_project(root: Path, overrides: dict | None = None) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    (root / "scripts").mkdir(exist_ok=True)
    (root / "scripts" / "main.das").write_text(
        "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) { add_score(ctx, 1) }\n",
        encoding="utf-8",
    )
    (root / "assets").mkdir(exist_ok=True)
    (root / "assets" / "level1.json").write_text('{"level":1,"scoreStep":10}\n', encoding="utf-8")
    (root / "ui").mkdir(exist_ok=True)
    (root / "ui/layout.rml").write_text("<rml><body>Package fixture</body></rml>", encoding="utf-8")
    (root / "ui/style.rcss").write_text("body { opacity: 1; }", encoding="utf-8")
    cfg = {
        "projectName": "PackageFixture",
        "gameId": "com.novaengine.packagefixture",
        "simulationMode": "script-driven",
        "entryScript": "scripts/main.das",
        "channel": "local-test",
        "requiredProjectFiles": ["scripts/main.das", "assets/level1.json", "ui/layout.rml", "ui/style.rcss"],
        "scenes": [
            {"path": "scenes/main_2d.scene", "components": ["Sprite2D", "Camera2D"]},
        ],
        "subpackages": [
            {"name": "level_01", "assets": ["assets/level1.json"], "dependencies": ["bootstrap"]},
        ],
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)"},
        ],
        "fontLicenses": [
            {"name": "DejaVuSans", "license": "Bitstream-Vera"},
        ],
    }
    if overrides:
        cfg.update(overrides)
    (root / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    return root


class ProjectBuilderTests(unittest.TestCase):
    def test_ed25519_rfc8032_vector1(self):
        # RFC 8032 Section 7.1 TEST 1 (empty message)
        seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
        expected_pub = bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
        expected_sig = bytes.fromhex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
        )
        self.assertEqual(ed25519_public_key(seed), expected_pub)
        sig = ed25519_sign(seed, b"")
        self.assertEqual(sig, expected_sig)
        self.assertTrue(ed25519_verify(expected_pub, b"", sig))
        bad = bytearray(sig)
        bad[0] ^= 0x01
        self.assertFalse(ed25519_verify(expected_pub, b"", bytes(bad)))

    def test_pkg01_all_seven_profiles_and_conflicts(self):
        sample_pairs = [
            ("web", "dev-desktop"),
            ("web", "release-2d-web-static"),
            ("web", "release-2d-web-source"),
            ("web", "experiment-2d-serialized"),
            ("ios", "release-2d-mobile"),
            ("windows", "release-2d-windows-static"),
            ("headless", "headless"),
        ]
        self.assertEqual(len(FEATURE_PROFILES), 7)
        self.assertIn("windows", PLATFORM_POLICIES)
        self.assertNotIn("minigame_wx", PLATFORM_POLICIES)
        self.assertNotIn("minigame_tt", PLATFORM_POLICIES)
        self.assertNotIn("ohos", PLATFORM_POLICIES)
        for target, prof in sample_pairs:
            res = resolve_feature_profile(target, prof, {})
            self.assertIn("foundation", res["enabledModules"])
            self.assertNotIn("animation_fixed", res["enabledModules"])
            self.assertIn("allowlist", res)
            self.assertNotIn("animationBindings", res["allowlist"])

        # Retired targets (ADR-0020 / ADR-0024/0027) and legacy minigame profiles must fail explicitly
        for bad_target in ("minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos"):
            self.assertIn(bad_target, RETIRED_TARGETS)
            with self.assertRaises(ResolveError) as ctx_ret:
                resolve_feature_profile(bad_target, "release-2d-web-static", {})
            self.assertEqual(ctx_ret.exception.code, "retired_target_adr0020")
            self.assertIn("ADR-0020", ctx_ret.exception.message)

        for bad_prof in ("release-2d-minigame-static", "release-2d-minigame-source", "release-2d-minigame-custom"):
            with self.assertRaises(ResolveError) as ctx_prof:
                resolve_feature_profile("web", bad_prof, {})
            self.assertEqual(ctx_prof.exception.code, "retired_profile_adr0020")
            self.assertIn("ADR-0020", ctx_prof.exception.message)
        self.assertEqual(RETIRED_PROFILES["release-2d-minigame-static"], "release-2d-web-static")
        self.assertEqual(RETIRED_PROFILES["release-2d-minigame-source"], "release-2d-web-source")

        # ADR-0020 retired animation_fixed module requested in extraModules fails explicitly
        with self.assertRaises(ResolveError) as ctx_anim:
            resolve_feature_profile("web", "release-2d-web-static", {"extraModules": ["animation_fixed"]})
        self.assertEqual(ctx_anim.exception.code, "retired_module_adr0020")

        # Negative 1: headless enabling RHI or UI must block export
        with self.assertRaises(ResolveError) as ctx:
            resolve_feature_profile("headless", "headless", {"featureSwitches": {"enableRhi": True}})
        self.assertEqual(ctx.exception.code, "contradictory_feature_switch")

        with self.assertRaises(ResolveError) as ctx2:
            resolve_feature_profile("headless", "headless", {"featureSwitches": {"enableUi": True}})
        self.assertEqual(ctx2.exception.code, "contradictory_feature_switch")

        # Negative 2: Debug component referenced when stripped without explicit StripPolicy
        scene_debug = {"scenes": [{"path": "scenes/bad.scene", "components": ["Sprite2D", "DebugDrawGizmo"]}]}
        with self.assertRaises(ResolveError) as ctx3:
            resolve_feature_profile("web", "release-2d-web-static", scene_debug)
        self.assertEqual(ctx3.exception.code, "stripped_module_referenced")
        self.assertIn("scenes/bad.scene", str(ctx3.exception))

        # Positive with explicit StripPolicy
        scene_debug_stripped = dict(scene_debug, stripPolicy={"DebugDrawGizmo": "remove"})
        res_ok = resolve_feature_profile("web", "release-2d-web-static", scene_debug_stripped)
        self.assertEqual(len(res_ok["strippedReplacements"]), 1)

        # Negative 3: iOS with JIT enabled blocked
        with self.assertRaises(ResolveError) as ctx4:
            resolve_feature_profile("ios", "release-2d-mobile", {"featureSwitches": {"enableJit": True}})
        self.assertEqual(ctx4.exception.code, "jit_forbidden_by_policy")

    def test_runtime2d_cook_rejects_invalid_config_and_mutated_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _make_sample_project(Path(tmp))
            cfg = json.loads((root / "nova.project.json").read_text(encoding="utf-8"))
            deps = {name: root / name for name in cfg["requiredProjectFiles"]}
            hashes = {name: sha256_hex(path.read_bytes()) for name, path in deps.items()}

            def cook(**settings):
                return _cook_runtime2d_assets(
                    dict(cfg, runtime2d=settings), deps, hashes, root / "content",
                    dynamic_script_allowed=True,
                )

            meta, _, backend, _ = cook(initialLevelId=3)
            self.assertEqual(meta["initialLevelId"], 3)
            self.assertEqual(backend, "dascript")
            for key, invalid in (("width", 4097), ("initialLevelId", True), ("height", 0)):
                with self.subTest(key=key), self.assertRaisesRegex(PipelineError, "invalid_runtime2d_assets"):
                    cook(**{key: invalid})
            script = deps["scripts/main.das"]
            script.write_text("invalid script", encoding="utf-8")
            with self.assertRaisesRegex(PipelineError, "source_changed"):
                cook()
            hashes["scripts/main.das"] = sha256_hex(script.read_bytes())
            with self.assertRaisesRegex(PipelineError, "missing_or_empty_script"):
                cook()

    def test_pkg02_atomic_staging_and_secret_redaction(self):
        redacted = redact_secrets("private_key=abcdef1234567890 token=XYZ99999999", ["abcdef1234567890"])
        self.assertNotIn("abcdef1234567890", redacted)
        self.assertNotIn("XYZ99999999", redacted)

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            # First publish a valid Web build
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            marker = out / "build-manifest.json"
            original_manifest = marker.read_text(encoding="utf-8")

            # Now interrupt mid-stage -> previous published output MUST remain untouched!
            with self.assertRaises(PipelineError) as ctx:
                run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                    fail_at_stage="05_plan_generate",
                )
            self.assertEqual(ctx.exception.stage, "05_plan_generate")
            self.assertEqual(marker.read_text(encoding="utf-8"), original_manifest)

    def test_pkg03_dev_tool_leakage_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            # Inject ai_probe symbol into release build -> stage 8 validation must fail!
            with self.assertRaises(PipelineError) as ctx:
                run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                    injected_link_symbols=["nova::ai_probe::ExecuteStep"],
                )
            self.assertEqual(ctx.exception.stage, "08_validate_artifacts")
            self.assertIn("DEV_TOOL_LEAK", ctx.exception.message)

    def test_pkg04_offline_reproducibility_and_overlay_preservation(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out_a = t / "clean_a" / "pkg"
            out_b = t / "clean_b" / "pkg"
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out_a,
                templates_root=REPO_ROOT / "templates",
            )
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out_b,
                templates_root=REPO_ROOT / "templates",
            )
            diff = diff_builds(out_a / "build-manifest.json", out_b / "build-manifest.json", normalized=True)
            self.assertTrue(diff["identical"], diff)

            # Test overlay preservation
            overlay = t / "user_overlay"
            overlay.mkdir()
            (overlay / "index.html").write_text(
                "<!-- NOVA_OVERLAY_BEGIN:html_head -->\n  <meta name=\"custom-user\" content=\"kept\">\n  <!-- NOVA_OVERLAY_END:html_head -->\n",
                encoding="utf-8",
            )
            out_ov = t / "with_overlay"
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out_ov,
                templates_root=REPO_ROOT / "templates",
                overlay_dir=overlay,
            )
            rendered_html = (out_ov / "index.html").read_text(encoding="utf-8")
            self.assertIn('name="custom-user" content="kept"', rendered_html)

    def test_export05_android_wrong_abi_rejection(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_android"
            run_export_pipeline(
                project_dir=proj,
                target="android", backend="Vulkan",
                profile="release-2d-mobile",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            self.assertTrue(validate_manifest(out / "build-manifest.json")["ok"])
            self.assertFalse(list(out.rglob("*.so")), "Template-only Android export must not emit fake ELF .so stubs")
            # Drop a wrong-ABI x86_64 ELF (e_machine=0x3E instead of 0xB7) into libs/arm64-v8a/ -> ANDROID_ABI_ERROR
            so_path = out / "libs" / "arm64-v8a" / "libnova_game.so"
            so_path.parent.mkdir(parents=True, exist_ok=True)
            bad_elf = bytearray(64)
            bad_elf[0:4] = b"\x7fELF"
            bad_elf[4] = 2
            bad_elf[5] = 1
            struct.pack_into("<HHI", bad_elf, 16, 3, 0x3E, 1)
            so_path.write_bytes(bytes(bad_elf))
            val = validate_manifest(out / "build-manifest.json")
            self.assertFalse(val["ok"])
            self.assertTrue(any("ANDROID_ABI_ERROR" in e for e in val["errors"]))

    def test_export08_shader_prewarm_missing_variant_blocks(self):
        cfg = {
            "requiredShaderVariants": ["sprite_default", "missing_shader"],
            "shaderVariants": [
                {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "1" * 64, "tier": "bootstrap"},
            ],
        }
        with self.assertRaises(ResolveError) as ctx:
            build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="nova-test")
        self.assertEqual(ctx.exception.code, "uncompiled_shader_variant")

    def test_export08_prewarm_rejects_malformed_digest_then_retries(self):
        variant = {"variantKey": "quad", "backend": "WebGL2", "compiled": True, "tier": "bootstrap"}
        cfg = {"shaderVariants": [variant]}
        for bad in ("a" * 63, "a" * 65, "g" * 64, "a" * 63 + "\n", "０" * 64, 123):
            with self.subTest(binaryHash=bad):
                variant["binaryHash"] = bad
                with self.assertRaises(ResolveError) as ctx:
                    build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="test")
                self.assertEqual(ctx.exception.code, "invalid_shader_variant")
                self.assertEqual(ctx.exception.details["variantKey"], "quad")
        variant["binaryHash"] = "aB01" * 16
        table = build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="test")
        self.assertEqual(table["tiers"]["bootstrap"][0]["binaryHash"], variant["binaryHash"])

    def test_export08_prewarm_keys_are_unique_across_tiers_per_backend(self):
        first = {"variantKey": "quad", "backend": "WebGL2", "compiled": True, "binaryHash": "a" * 64, "tier": "bootstrap"}
        second = dict(first, binaryHash="b" * 64, tier="scene")
        cfg = {"shaderVariants": [first, second]}
        with self.assertRaises(ResolveError) as ctx:
            build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="test")
        self.assertEqual(ctx.exception.code, "duplicate_shader_variant")
        second["backend"] = "Vulkan"
        table = build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="test")
        self.assertEqual(table["totalVariants"], 1)
        self.assertEqual(table["filteredOutCount"], 1)
        self.assertEqual(table["tiers"]["bootstrap"][0]["binaryHash"], first["binaryHash"])

    def test_export08_prewarm_empty_and_missing_optional(self):
        optional = {"variantKey": "fx", "backend": "WebGL2", "compiled": True, "tier": "optional"}
        for cfg in ({}, {"shaderVariants": [optional]}):
            table = build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="test")
            self.assertEqual(table["totalVariants"], 0)
            self.assertEqual(table["tiers"], {"bootstrap": [], "scene": [], "optional": []})

    def test_rel04_checklist_never_marks_missing_license_or_review_approved(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj", overrides={"fontLicenses": [{"name": "MysteryFont", "license": "MISSING"}]})
            out = t / "dist_ios"
            run_export_pipeline(
                project_dir=proj,
                target="ios",
                profile="release-2d-mobile",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            chk = generate_release_checklist([out / "build-manifest.json"])
            self.assertEqual(chk["approvedCount"], 0)
            self.assertEqual(chk["targets"][0]["verdict"], "blocked")
            self.assertIn("missing_license", chk["targets"][0]["blockers"])
            self.assertIn("channel_review_not_approved", chk["targets"][0]["blockers"])

    def test_sec_redact_secrets_bearer_authorization_and_json_integrity(self):
        # 1. Bearer & Authorization headers must never leak tokens verbatim
        bearer_in = "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.REAL_SECRET_JWT.SIG_999"
        bearer_out = redact_secrets(bearer_in)
        self.assertEqual(bearer_out, "Authorization: Bearer [REDACTED]")
        self.assertNotIn("REAL_SECRET_JWT", bearer_out)
        self.assertNotIn("SIG_999", bearer_out)

        basic_out = redact_secrets("Authorization: Basic dXNlcjpzdXBlcnNlY3JldA==")
        self.assertEqual(basic_out, "Authorization: Basic [REDACTED]")
        self.assertNotIn("dXNlcjpzdXBlcnNlY3JldA==", basic_out)

        tok_hdr_out = redact_secrets("Authorization: Token my_secret_token_42")
        self.assertEqual(tok_hdr_out, "Authorization: Token [REDACTED]")
        self.assertNotIn("my_secret_token_42", tok_hdr_out)

        raw_auth_out = redact_secrets("Authorization: raw_cred_value_99")
        self.assertEqual(raw_auth_out, "Authorization: [REDACTED]")
        self.assertNotIn("raw_cred_value_99", raw_auth_out)

        # 2. JSON-formatted secrets and embedded k=v must NEVER corrupt valid JSON
        json_samples = [
            '{"token": "REAL_SECRET_TOKEN", "password": "MyPassword123", "Authorization": "Bearer eyJ.abc.def", "api_key": "k-999"}',
            '{"msg": "token=MY_SECRET", "note": "Authorization: Bearer eyJ.123.456"}',
            '{"nested": {"msg": "secret=\\"HIDDEN_VAL\\" and password=PASS_123"}}',
        ]
        for raw_json in json_samples:
            redacted = redact_secrets(raw_json)
            parsed = json.loads(redacted)  # Must remain valid JSON!
            self.assertIsInstance(parsed, dict)
            for leaked in ("REAL_SECRET_TOKEN", "MyPassword123", "eyJ.abc.def", "k-999", "MY_SECRET", "eyJ.123.456", "HIDDEN_VAL", "PASS_123"):
                self.assertNotIn(leaked, redacted)

        # 3. Case-insensitive extra_secrets, PEM blocks, and personal user paths
        seed_hex = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
        mixed = (
            f"upper={seed_hex.upper()} lower={seed_hex} "
            "path=C:\\Users\\Alice\\secrets.json posix=/home/bob/key.pem\n"
            "-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG9w0\n-----END PRIVATE KEY-----"
        )
        cleaned = redact_secrets(mixed, [seed_hex])
        self.assertNotIn(seed_hex, cleaned.lower())
        self.assertNotIn("Alice", cleaned)
        self.assertNotIn("bob", cleaned)
        self.assertNotIn("MIIEvQIBADANBgkqhkiG9w0", cleaned)

        # 4. Recursive structured redaction preserves JSON structure cleanly
        structured = {
            "Authorization": "Bearer eyJ.top.secret",
            "password": "ClearTextPassword!",
            "note": "token=EMBEDDED_TOK and private_key=EMBEDDED_PK",
            "items": [{"api_key": "KEY_777", "label": "ok"}],
        }
        safe_struct = redact_structure(structured, [seed_hex])
        dumped = json.dumps(safe_struct, sort_keys=True)
        reloaded = json.loads(dumped)
        self.assertEqual(reloaded["Authorization"], "Bearer [REDACTED]")
        self.assertEqual(reloaded["password"], "[REDACTED]")
        self.assertEqual(reloaded["items"][0]["api_key"], "[REDACTED]")
        self.assertEqual(reloaded["items"][0]["label"], "ok")
        self.assertNotIn("EMBEDDED_TOK", reloaded["note"])
        self.assertNotIn("EMBEDDED_PK", reloaded["note"])

    def test_sec_path_traversal_blocked_across_builder(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            root = t / "sandbox"
            root.mkdir()

            # Direct safe_join & validate_identifier checks
            for bad_rel in ("../outside.txt", "a/../../outside.txt", "/etc/passwd", r"C:\Windows\win.ini", r"\\host\share\x", "bad\x00path", ""):
                with self.assertRaises(PathTraversalError, msg=f"expected rejection for {bad_rel!r}"):
                    safe_join(root, bad_rel)
            for bad_id in ("../evil", "a/b", r"a\b", "CON", "aux.txt", "", "bad..name"):
                with self.assertRaises(PathTraversalError, msg=f"expected rejection for {bad_id!r}"):
                    validate_identifier(bad_id)

            # 1. requiredProjectFiles traversal rejected at Stage 1
            (t / "outside_secret.txt").write_text("TOP_SECRET\n", encoding="utf-8")
            proj_dep = _make_sample_project(t / "proj_bad_dep", overrides={
                "requiredProjectFiles": ["scripts/main.das", "../outside_secret.txt"],
            })
            with self.assertRaises(PipelineError) as ctx1:
                run_export_pipeline(
                    project_dir=proj_dep,
                    target="web",
                    profile="release-2d-web-static",
                    out_dir=t / "out_bad_dep",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx1.exception.stage, "01_validate_config")
            self.assertEqual(ctx1.exception.code, "path_traversal_rejected")

            # 2. projectName traversal rejected at Stage 1
            proj_name = _make_sample_project(t / "proj_bad_name", overrides={"projectName": "../EscapeDemo"})
            with self.assertRaises(PipelineError) as ctx2:
                run_export_pipeline(
                    project_dir=proj_name,
                    target="web",
                    profile="release-2d-web-static",
                    out_dir=t / "out_bad_name",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx2.exception.stage, "01_validate_config")
            self.assertEqual(ctx2.exception.code, "path_traversal_rejected")

            # 3. subpackage name traversal rejected at Stage 4
            proj_sp = _make_sample_project(t / "proj_bad_sp", overrides={
                "subpackages": [{"name": "../../escape_pkg", "assets": ["assets/level1.json"], "dependencies": ["bootstrap"]}],
            })
            with self.assertRaises(PipelineError) as ctx3:
                run_export_pipeline(
                    project_dir=proj_sp,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=t / "out_bad_sp",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx3.exception.stage, "04_cook_assets")
            self.assertEqual(ctx3.exception.code, "path_traversal_rejected")

            # 4. templates_engine src/dst traversal rejected
            tpl_root = t / "bad_templates"
            (tpl_root / "web").mkdir(parents=True)
            (tpl_root / "web" / "ok.tmpl").write_text("hi\n", encoding="utf-8")
            (tpl_root / "web" / "template.json").write_text(
                json.dumps({"target": "web", "templateVersion": "1.0.0", "files": [{"src": "ok.tmpl", "dst": "../../pwned.txt"}]}),
                encoding="utf-8",
            )
            with self.assertRaises(ResolveError) as ctx4:
                render_template_dir(
                    templates_root=tpl_root,
                    target="web",
                    staging_dir=t / "stage",
                    variables={},
                )
            self.assertEqual(ctx4.exception.code, "path_traversal_rejected")
            self.assertFalse((t / "pwned.txt").exists())

            # 5. manifest.py artifact path traversal rejected
            proj_ok = _make_sample_project(t / "proj_ok")
            out_ok = t / "dist_ok"
            run_export_pipeline(
                project_dir=proj_ok,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out_ok,
                templates_root=REPO_ROOT / "templates",
            )
            mpath = out_ok / "build-manifest.json"
            mdata = json.loads(mpath.read_text(encoding="utf-8"))
            mdata["artifacts"][0]["path"] = "../outside_secret.txt"
            mpath.write_text(json.dumps(mdata, indent=2, sort_keys=True), encoding="utf-8")
            val = validate_manifest(mpath)
            self.assertFalse(val["ok"])
            self.assertTrue(any("PATH_TRAVERSAL_ERROR" in e for e in val["errors"]))

    def test_sec_build_stages_excluded_from_release_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_clean"
            stage_logs = t / "external_stage_logs"
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
                stage_logs_dir=stage_logs,
            )
            # .build_stages must NEVER be packaged inside out_dir
            self.assertFalse((out / ".build_stages").exists())
            self.assertTrue((stage_logs / "08_validate_artifacts" / "input.json").is_file())
            stage8_in = json.loads((stage_logs / "08_validate_artifacts" / "input.json").read_text(encoding="utf-8"))
            self.assertEqual(stage8_in["manifestPath"], "build-manifest.json")

            # Placing .build_stages inside release output must fail validation
            (out / ".build_stages").mkdir()
            val = validate_manifest(out / "build-manifest.json")
            self.assertFalse(val["ok"])
            self.assertTrue(any("UNDECLARED_BUILD_METADATA" in e for e in val["errors"]))

            # Passing stage_logs_dir inside out_dir must be rejected
            with self.assertRaises(PipelineError) as ctx:
                run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    out_dir=t / "dist_nested",
                    templates_root=REPO_ROOT / "templates",
                    stage_logs_dir=t / "dist_nested" / ".build_stages",
                )
            self.assertEqual(ctx.exception.code, "stage_logs_inside_output")

    def test_sec_nova_foundation_license_mit_and_manifest_references(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            # 1. Default project without thirdPartyLicenses gets MIT (Godot Engine) + accurate licenseFile/SHA-256
            proj = _make_sample_project(t / "proj_default")
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg.pop("thirdPartyLicenses", None)
            cfg_path.write_text(json.dumps(cfg, indent=2), encoding="utf-8")

            out = t / "dist_default"
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            manifest = json.loads((out / "build-manifest.json").read_text(encoding="utf-8"))
            by_name = {entry["name"]: entry for entry in manifest["thirdPartyLicenses"]}
            self.assertIn("nova_foundation", by_name)
            nf = by_name["nova_foundation"]
            self.assertEqual(nf["license"], "MIT (Godot Engine)")
            self.assertEqual(nf["licenseFile"], "engine/foundation/upstream/LICENSE-Godot.txt")
            godot_lic_path = REPO_ROOT / nf["licenseFile"]
            self.assertTrue(godot_lic_path.is_file())
            self.assertEqual(nf["licenseSha256"], sha256_hex(godot_lic_path.read_bytes()))
            # Enabled third-party modules (daScript, RmlUi) are accurately declared
            self.assertEqual(by_name["daScript"]["license"], "BSD-3-Clause")
            self.assertEqual(by_name["RmlUi"]["license"], "MIT")

            # 2. Legacy Apache-2.0 mislabel in project config is corrected during export
            proj_legacy = _make_sample_project(t / "proj_legacy", overrides={
                "thirdPartyLicenses": [{"name": "nova_foundation", "license": "Apache-2.0", "origin": "in-repo"}],
            })
            out_legacy = t / "dist_legacy"
            run_export_pipeline(
                project_dir=proj_legacy,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out_legacy,
                templates_root=REPO_ROOT / "templates",
            )
            m_legacy = json.loads((out_legacy / "build-manifest.json").read_text(encoding="utf-8"))
            nf_legacy = [e for e in m_legacy["thirdPartyLicenses"] if e["name"] == "nova_foundation"][0]
            self.assertEqual(nf_legacy["license"], "MIT (Godot Engine)")

            # 3. Direct strict validation rejects tampered Apache-2.0 mislabel
            m_legacy["thirdPartyLicenses"][0]["license"] = "Apache-2.0"
            m_path = out_legacy / "build-manifest.json"
            m_path.write_text(json.dumps(m_legacy, indent=2, sort_keys=True), encoding="utf-8")
            val_bad = validate_manifest(m_path, strict_licenses=True)
            self.assertFalse(val_bad["ok"])
            self.assertFalse(val_bad["licensesComplete"])
            self.assertTrue(any("Mislabeled license for 'nova_foundation'" in e for e in val_bad["errors"]))

    def test_adr0020_cli_rejects_retired_targets_and_profiles_preserving_existing_output(self):
        self.assertNotIn("windows", RETIRED_TARGETS)
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out_web = t / "existing_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                rc_ok = nova_build.main([
                    "export", "--project", str(proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot", "--out", str(out_web),
                ])
            self.assertEqual(rc_ok, 0)
            baseline = {
                p.relative_to(out_web).as_posix(): sha256_hex(p.read_bytes())
                for p in sorted(out_web.rglob("*")) if p.is_file()
            }

            for bad_target in ("minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos"):
                with self.subTest(retired_target=bad_target):
                    err_buf = io.StringIO()
                    with patch("sys.stderr", err_buf):
                        rc = nova_build.main([
                            "export", "--project", str(proj), "--target", bad_target,
                            "--profile", "release-2d-web-static", "--out", str(out_web),
                        ])
                    self.assertEqual(rc, 2)
                    payload = json.loads(err_buf.getvalue())
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["code"], "retired_target_adr0020")
                    self.assertIn("ADR-0020", payload["message"])
                    after = {
                        p.relative_to(out_web).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out_web.rglob("*")) if p.is_file()
                    }
                    self.assertEqual(after, baseline)

            for bad_profile in ("release-2d-minigame-static", "release-2d-minigame-source", "release-2d-minigame-v1"):
                with self.subTest(retired_profile=bad_profile):
                    err_buf = io.StringIO()
                    with patch("sys.stderr", err_buf):
                        rc = nova_build.main([
                            "export", "--project", str(proj), "--target", "web",
                            "--profile", bad_profile, "--out", str(out_web),
                        ])
                    self.assertEqual(rc, 2)
                    payload = json.loads(err_buf.getvalue())
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["code"], "retired_profile_adr0020")
                    self.assertIn("ADR-0020", payload["message"])
                    after = {
                        p.relative_to(out_web).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out_web.rglob("*")) if p.is_file()
                    }
                    self.assertEqual(after, baseline)

            # validate_manifest also rejects manifests tampered with retired targets or profiles
            mpath = out_web / "build-manifest.json"
            mraw = json.loads(mpath.read_text(encoding="utf-8"))
            mraw["target"] = "ohos"
            mraw["profile"] = "release-2d-minigame-static"
            tampered = t / "tampered_manifest.json"
            tampered.write_text(json.dumps(mraw, indent=2), encoding="utf-8")
            val = validate_manifest(tampered)
            self.assertFalse(val["ok"])
            self.assertTrue(any("RETIRED_TARGET_ADR0020" in e for e in val["errors"]))
            self.assertTrue(any("RETIRED_PROFILE_ADR0020" in e for e in val["errors"]))

    def test_m5_default_web_template_pins_project_assets_and_rejects_windows_with_web_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "project")
            key = t / "sign.json"
            key.write_text(json.dumps({"keyId": 1, "seedHex": "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"}), encoding="utf-8")

            # Reject Windows with a Web-only profile before selecting a runtime.
            with self.assertRaises(PipelineError) as ctx_win:
                run_export_pipeline(
                    project_dir=proj,
                    target="windows",
                    profile="release-2d-web-source",
                    out_dir=t / "bad_win",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_win.exception.code, "empty_target_profile_intersection")

            # Neither CLI flags nor the project select a runtime. The Web default must use project assets.
            out_web = t / "dist_web"
            res_web = run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-source",
                out_dir=out_web,
                templates_root=REPO_ROOT / "templates",
                signing_key_path=key,
            )
            self.assertTrue(res_web["ok"])
            self.assertEqual(res_web["delivery"]["runtimeMode"], "runtime-2d")
            val_web = validate_manifest(out_web / "build-manifest.json", strict_licenses=True)
            self.assertTrue(val_web["ok"] and val_web["signatureVerified"], val_web)
            for rel in ("content/bootstrap.pak", "content/scripts/main.das", "content/ui/hud.rml", "content/ui/hud.rcss"):
                self.assertTrue((out_web / rel).is_file(), f"missing {rel}")
            boot_web = json.loads((out_web / "content/bootstrap.pak").read_text(encoding="utf-8"))
            self.assertEqual(boot_web["runtimeMode"], "runtime-2d")
            for key, source in (("script", "scripts/main.das"), ("uiRml", "ui/layout.rml"), ("uiRcss", "ui/style.rcss")):
                asset = boot_web["deliveryAssets"][key]
                data = (proj / source).read_bytes()
                self.assertEqual((out_web / asset["path"]).read_bytes(), data)
                self.assertEqual(asset["sha256"], sha256_hex(data))
            self.assertFalse((out_web / "indexed_db.mjs").exists())
            host_js = (out_web / "nova_web_host.js").read_text(encoding="utf-8")
            self.assertIn("globalThis.__novaRuntime2DReady", host_js)
            self.assertNotIn("indexed_db.mjs", host_js)

    def test_c08_prewarm_canonical_identities_builtins_and_tamper_gate(self):
        # Empty project table STILL accounts for 4 built-in Runtime2D pipelines on GPU backends (0 on headless).
        empty_gpu = build_pso_prewarm_table(project_config={}, target="web", gpu_backend="WebGL2", build_id="nova-test")
        self.assertEqual(empty_gpu["totalVariants"], 0)
        self.assertEqual(empty_gpu["builtinPipelinesRequired"], 4)
        self.assertEqual(len(empty_gpu["builtinPipelines"]), 4)
        empty_none = build_pso_prewarm_table(project_config={}, target="headless", gpu_backend="None", build_id="nova-test")
        self.assertEqual(empty_none["builtinPipelinesRequired"], 0)

        # Full 64-hex variantIdentities, stage, reflectionSha256, outputOrientation normalization.
        vid = "ab" * 32
        cfg = {
            "requiredShaderVariants": [vid],
            "shaderVariants": [
                {
                    "variantKey": "legacy_slot",
                    "variantIdentities": {"WebGL2": vid, "Vulkan": "cd" * 32},
                    "backend": "WebGL2",
                    "compiled": True,
                    "glslEs300Sha256": "11" * 32,
                    "inputDigest": "22" * 32,
                    "reflectionSha256": "33" * 32,
                    "layoutSha256": "44" * 32,
                    "stage": "fragment",
                    "outputOrientation": "direct",
                    "tier": "bootstrap",
                }
            ],
        }
        table = build_pso_prewarm_table(project_config=cfg, target="web", gpu_backend="WebGL2", build_id="nova-test")
        entry = table["tiers"]["bootstrap"][0]
        self.assertEqual(entry["variantKey"], vid)
        self.assertEqual(entry["binaryHash"], "11" * 32)
        self.assertEqual(entry["shaderHash"], "22" * 32)
        self.assertEqual(entry["reflectionSha256"], "33" * 32)
        self.assertEqual(entry["layout"], "44" * 32)
        self.assertEqual(entry["stage"], "fragment")
        self.assertEqual(entry["outputOrientation"], "default_fb")
        self.assertEqual(table["requiredVariants"], [vid])

        # Truncated variantIdentities, invalid stage, zero reflectionSha256, unknown tier, invalid orientation rejected.
        for label, bad_patch in (
            ("truncated_id", {"variantIdentities": {"WebGL2": "abcd1234"}}),
            ("bad_stage", {"stage": "geometry"}),
            ("zero_refl", {"reflectionSha256": "0" * 64}),
            ("bad_tier", {"tier": "mystery"}),
            ("bad_orient", {"outputOrientation": "upside_down"}),
            ("zero_bin", {"binaryHash": "0" * 64}),
        ):
            with self.subTest(case=label):
                v = dict(cfg["shaderVariants"][0], **bad_patch)
                with self.assertRaises(ResolveError) as ctx:
                    build_pso_prewarm_table(
                        project_config={"shaderVariants": [v]}, target="web", gpu_backend="WebGL2", build_id="nova-test"
                    )
                self.assertEqual(ctx.exception.code, "invalid_shader_variant")

        # Tampering v2 shaders/web/WebGL2/pso_prewarm.json MUST fail validate_manifest with PREWARM_ERROR!
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            pw_path = out / "shaders" / "web" / "WebGL2" / "pso_prewarm.json"
            self.assertTrue(pw_path.is_file())
            pw = json.loads(pw_path.read_text(encoding="utf-8"))
            self.assertEqual(pw["schemaVersion"], 2)
            pw["tiers"]["bootstrap"].pop()
            pw_path.write_bytes(json.dumps(pw, sort_keys=True, separators=(",", ":")).encode("utf-8"))
            val = validate_manifest(out / "build-manifest.json")
            self.assertFalse(val["ok"])
            self.assertTrue(any("PREWARM_ERROR" in e for e in val["errors"]), val["errors"])

    def test_c19_api_schema_sha256_separate_and_baseline_compat_gate(self):
        base_schema = {
            "schemaVersion": 1,
            "abi": {"major": 1, "minor": 0},
            "enums": [],
            "types": [
                {
                    "guid": "1001",
                    "name": "PlayerState",
                    "schemaVersion": 1,
                    "size": 16,
                    "alignment": 8,
                    "triviallyRelocatable": True,
                    "properties": [
                        {
                            "name": "hp",
                            "stableFieldId": "10",
                            "type": "Int64",
                            "exactTypeGuid": "101",
                            "enumTypeGuid": "0",
                            "flags": ["Readable", "Writable", "Save", "Observe"],
                            "defaultValue": {"type": "Int64", "value": "100"},
                        }
                    ],
                    "methods": [],
                    "signals": [],
                    "tombstoneFieldIds": ["99"],
                }
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj", overrides={"apiSchema": base_schema})
            out = t / "dist_web"
            res = run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            self.assertTrue(res["ok"])
            manifest = json.loads((out / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertIn("apiSchemaSha256", manifest)
            self.assertNotEqual(manifest["apiSchemaSha256"], manifest["schemaHash"])
            self.assertEqual(manifest["staticProgramManifest"]["apiSchemaSha256"], manifest["apiSchemaSha256"])
            baseline_snap = {p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}

            base_file = t / "baseline_schema.json"
            base_file.write_text(json.dumps(base_schema, indent=2), encoding="utf-8")

            # Incompatible 1: i32->u32 exactTypeGuid change; Incompatible 2: reuse tombstone 99.
            for label, mut in (
                ("exact_type_change", lambda s: s["types"][0]["properties"][0].__setitem__("exactTypeGuid", "102")),
                ("tombstone_reuse", lambda s: s["types"][0]["properties"].append({
                    "name": "reused", "stableFieldId": "99", "type": "Int64", "exactTypeGuid": "101",
                    "enumTypeGuid": "0", "flags": ["Readable", "Writable", "Save"], "defaultValue": {"type": "Int64", "value": "0"},
                })),
            ):
                with self.subTest(case=label):
                    cand = json.loads(json.dumps(base_schema))
                    mut(cand)
                    p_bad = _make_sample_project(t / f"proj_{label}", overrides={"apiSchema": cand})
                    with self.assertRaises(PipelineError) as ctx:
                        run_export_pipeline(
                            project_dir=p_bad,
                            target="web",
                            profile="release-2d-web-static",
                            web_script_profile="nano-aot",
                            out_dir=out,
                            templates_root=REPO_ROOT / "templates",
                            baseline_api_schema_path=base_file,
                        )
                    self.assertEqual(ctx.exception.stage, "03_freeze_ids")
                    self.assertIn(ctx.exception.code, ("api_schema_incompatible", "invalid_api_schema"))
                    after_snap = {p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}
                    self.assertEqual(after_snap, baseline_snap)

    def test_export_rejects_overlapping_directories_before_stage_writes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            proj = _make_sample_project(root / "proj")
            out = root / "dist"
            staging = root / ".nova_staging_dist"
            backup = root / ".nova_prev_dist"
            logs = root / "logs"
            args = [
                "export", "--project", str(proj), "--out", str(out), "--target", "web",
                "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
            ]
            with patch("sys.stdout", io.StringIO()), patch("nova_builder.pipeline._probe_compiler_version", return_value="test"):
                self.assertEqual(nova_build.main(args), 0)
            for folder in (staging, backup, logs):
                folder.mkdir()
                (folder / "keep").write_bytes(b"prior contents")

            def snapshot():
                return {p.relative_to(root).as_posix(): sha256_hex(p.read_bytes()) if p.is_file() else None
                        for p in root.rglob("*")}

            before = snapshot()
            self.assertIn("dist/build-manifest.json", before)
            cases = [
                (out, logs, "output"),
                (out / "cache", logs, "output"),
                (root, logs, "output"),
                (root / "missing" / ".." / "dist", logs, "output"),
                (staging, logs, "staging"),
                (staging / "package", logs, "staging"),
                (backup, logs, "backup"),
                (backup / "cache", logs, "backup"),
                (logs, logs, "logs"),
                (logs / "cache", logs, "logs"),
                (logs, logs / "stages", "logs"),
            ]
            if os.name == "nt":
                cases.append((root / "DIST" / "cache", logs, "output"))
            for cache, log_dir, conflict in cases:
                with self.subTest(cache=cache, logs=log_dir), patch("sys.stderr", io.StringIO()) as errors:
                    status = nova_build.main([
                        *args, "--cache-dir", str(cache), "--stage-logs-dir", str(log_dir),
                        "--fail-at-stage", "05_plan_generate",
                    ])
                    self.assertEqual(snapshot(), before)
                    self.assertEqual(status, 2)
                    failure = json.loads(errors.getvalue())
                    self.assertEqual(failure["stage"], "01_validate_config")
                    self.assertEqual(failure["code"], f"cache_dir_overlaps_{conflict}")

    def test_c12_duplicate_keys_subpackage_closure_and_corrupt_cache_fail_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            cache = t / "build_cache"
            res = run_export_pipeline(
                project_dir=proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
                cache_dir=cache,
            )
            self.assertTrue(res["ok"])
            self.assertTrue((cache / "build_cache.json").is_file())
            baseline = {p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}

            # 1. Corrupt cache blob -> fail closed, NEVER overwrite out or borrow ambient cache!
            idx = json.loads((cache / "build_cache.json").read_text(encoding="utf-8"))
            first_blob = cache / next(iter(idx["entries"].values()))["blobPath"]
            first_blob.write_bytes(b"CORRUPTED_CACHE_BYTES")
            with self.assertRaises(PipelineError) as ctx_cache:
                run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                    cache_dir=cache,
                )
            self.assertEqual(ctx_cache.exception.code, "corrupt_build_cache")
            self.assertEqual({p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}, baseline)

            # 2. Duplicate JSON key in nova.project.json -> rejected at Stage 1
            p_dup = _make_sample_project(t / "proj_dup")
            (p_dup / "nova.project.json").write_text('{"projectName":"A","projectName":"B"}', encoding="utf-8")
            with self.assertRaises(PipelineError) as ctx_dup:
                run_export_pipeline(
                    project_dir=p_dup,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_dup.exception.code, "invalid_project_config")
            self.assertIn("duplicate JSON key", ctx_dup.exception.message)

            # 3. Missing tail dependency in requiredProjectFiles -> rejected at Stage 1
            p_tail = _make_sample_project(t / "proj_tail")
            (p_tail / "ui/style.rcss").unlink()
            with self.assertRaises(PipelineError) as ctx_tail:
                run_export_pipeline(
                    project_dir=p_tail,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_tail.exception.code, "missing_project_dependency")

            # 4. Dangling subpackage dependency & subpackage cycle -> rejected at Stage 4
            p_dangling = _make_sample_project(t / "proj_dangling", overrides={
                "subpackages": [{"name": "lvl", "assets": [], "dependencies": ["missing_pkg"]}],
            })
            with self.assertRaises(PipelineError) as ctx_dang:
                run_export_pipeline(
                    project_dir=p_dangling,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_dang.exception.code, "missing_subpackage_dependency")

            p_cycle = _make_sample_project(t / "proj_cycle", overrides={
                "subpackages": [
                    {"name": "pkg_a", "assets": [], "dependencies": ["pkg_b"]},
                    {"name": "pkg_b", "assets": [], "dependencies": ["pkg_a"]},
                ],
            })
            with self.assertRaises(PipelineError) as ctx_cyc:
                run_export_pipeline(
                    project_dir=p_cycle,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_cyc.exception.code, "subpackage_dependency_cycle")
            self.assertEqual({p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}, baseline)

    def test_g16_builtin_camera_layout_and_previous_package_rejection(self):
        from nova_builder.prewarm_v2 import (
            ShaderPackageError, build_default_builtin_prewarm_v2,
            canonical_json_v2_bytes, validate_pso_prewarm_v2,
        )

        first = ["viewport", "f32", 4, 1, 0, 16, 1, 0, 0, False]
        second = ["viewportY", "f32", 4, 1, 16, 16, 1, 0, 0, False]
        for target, backend in (("web", "WebGL2"), ("android", "GLES3"), ("android", "Vulkan")):
            with self.subTest(target=target, backend=backend):
                package, _ = build_default_builtin_prewarm_v2(target=target, backend_type=backend, build_id="camera")
                stages = [s for s in package["stages"] if s["stage"] == "vertex"]
                self.assertEqual({s["request"]["shaderId"] for s in stages},
                                 {"Runtime2D.quad.vertex", "Runtime2D.mesh.vertex"})
                for stage in stages:
                    self.assertEqual(stage["reflection"]["layout"]["resources"],
                                     [[1, 0, "buffer", 32, [first, second]]])
                validate_pso_prewarm_v2(canonical_json_v2_bytes(package))

        # Generate the old, internally consistent hashes and NVSH, then use the current reader.
        with patch("nova_builder.prewarm_v2._runtime2d_viewport_resource", return_value=[1, 0, "buffer", 16, [first]]):
            old, _ = build_default_builtin_prewarm_v2(target="web", backend_type="WebGL2", build_id="prior")
        with self.assertRaisesRegex(ShaderPackageError, "viewport layout changed") as error:
            validate_pso_prewarm_v2(canonical_json_v2_bytes(old))
        self.assertEqual(error.exception.code, "shader_stage")

    def test_g12_prewarm_v2_vectors_and_negative_matrix(self):
        from nova_builder.prewarm_v2 import (
            PAYLOAD_FMT_DXIL,
            RHI_BACKEND_D3D12,
            ShaderPackageError,
            build_default_builtin_prewarm_v2,
            canonical_json_v2_bytes,
            canonical_sha256_v2,
            merge_program_reflection,
            serialize_nvsh_v1_bytes,
            validate_pso_prewarm_v2,
            validate_stage_reflection,
            verify_nvsh_v1_bytes,
        )

        # 1. Exact SHADER_PACKAGE.md §6 SHA-256 cross-impl vectors
        vs_dual = {
            "layout": {"inputs": [], "resources": []},
            "blocks": [],
            "pairs": [],
            "metalBindings": [],
        }
        fs_dual = {
            "layout": {
                "inputs": [],
                "resources": [
                    [1, 0, "texture", 0, []],
                    [1, 1, "sampler", 0, []],
                    [1, 2, "sampler", 0, []],
                ],
            },
            "blocks": [],
            "pairs": [
                [1, 0, 1, 1, "zNearest", False],
                [1, 0, 1, 2, "aLinear", False],
            ],
            "metalBindings": [],
        }
        _, _, _, sha_group1 = merge_program_reflection(vs_dual, fs_dual, is_essl=True)
        self.assertEqual(sha_group1, "43d33974631de999e5c0e98d1c0cb64641e33d8520ab382fef83a2e96440139c")
        # The published vector uses group 2 for both image and samplers.
        for resource in fs_dual["layout"]["resources"]:
            resource[0] = 2
        for pair in fs_dual["pairs"]:
            pair[0] = pair[2] = 2
        _, _, mapping, sha_dual = merge_program_reflection(vs_dual, fs_dual, is_essl=True)
        self.assertEqual(mapping["pairs"], [[2, 0, 2, 1, 0, [[2, "zNearest", False]]],
                                            [2, 0, 2, 2, 1, [[2, "aLinear", False]]]])
        self.assertEqual(sha_dual, "3ffc3487868a0d16ce8ac70637982751aa7af263aebdef2dbfbe5dccae409fc5")

        _, _, _, sha_empty = merge_program_reflection(vs_dual, vs_dual, is_essl=True)
        self.assertEqual(sha_empty, "a16b51a2a4563ccc94897ae8fbd38dc1be4175aecbf75746b0335bcee8771132")

        # 2. U+007F escaping in C(x)
        self.assertEqual(canonical_json_v2_bytes({"k": "\x7f"}), b'{"k":"\\u007f"}')
        self.assertEqual(len(canonical_sha256_v2({"k": 1})), 64)

        # 3. Round-trip + negative matrix on real compiled Runtime2D builtins
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            obj, nvsh = build_default_builtin_prewarm_v2(target="web", backend_type="WebGL2", build_id="bid-01")
            for rel, data in nvsh.items():
                p = root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(data)
            raw = canonical_json_v2_bytes(obj)
            validate_pso_prewarm_v2(raw, expected_target="web", expected_backend="WebGL2", expected_build_id="bid-01", package_root=root)
            blends = ("Alpha", "Premul", "Opaque", "Additive", "Multiply")
            expected_uses = {
                ("builtin", f"Runtime2D.{geometry}{blend}", "main", "", "bootstrap", slots)
                for geometry, slots in (("Quad", 4), ("Mesh", 1))
                for blend in blends
            }
            self.assertCountEqual([tuple(use[:6]) for use in obj["uses"]], expected_uses)
            self.assertEqual(len(obj["builtinPipelines"]), 10)
            self.assertEqual(len(obj["programs"]), 2)
            self.assertEqual(len(obj["stages"]), 4)
            wrong_slots = json.loads(raw)
            wrong_slots["uses"][0][5] = 8
            with self.assertRaises(ShaderPackageError) as c_slots:
                validate_pso_prewarm_v2(canonical_json_v2_bytes(wrong_slots), package_root=root)
            self.assertEqual(c_slots.exception.code, "shader_coverage")

            # Non-canonical JSON (pretty-printed) -> shader_schema
            with self.assertRaises(ShaderPackageError) as c_nc:
                validate_pso_prewarm_v2(json.dumps(obj, indent=2).encode("utf-8"), expected_target="web", expected_backend="WebGL2")
            self.assertEqual(c_nc.exception.code, "shader_schema")

            # SHADER_PACKAGE §5 classifies both target and build mismatches as shader_target.
            with self.assertRaises(ShaderPackageError) as c_tgt:
                validate_pso_prewarm_v2(raw, expected_target="android", expected_backend="GLES3", expected_build_id="bid-01")
            self.assertEqual(c_tgt.exception.code, "shader_target")
            with self.assertRaises(ShaderPackageError) as c_bid:
                validate_pso_prewarm_v2(raw, expected_target="web", expected_backend="WebGL2", expected_build_id="other-bid")
            self.assertEqual(c_bid.exception.code, "shader_target")
            with self.assertRaises(ShaderPackageError) as c_bad_bid:
                validate_pso_prewarm_v2(canonical_json_v2_bytes(dict(obj, buildId="")))
            self.assertEqual(c_bad_bid.exception.code, "shader_schema")

            # Wrong schemaVersion (v1) -> shader_schema
            v1_bad = dict(obj, schemaVersion=1)
            with self.assertRaises(ShaderPackageError) as c_v1:
                validate_pso_prewarm_v2(canonical_json_v2_bytes(v1_bad))
            self.assertEqual(c_v1.exception.code, "shader_schema")

            # Ambiguous uses (same attachment formats, different blend mode on same passId) -> shader_coverage
            bad_ambig = json.loads(raw)
            # Opaque is now a real pipeline. Reuse its key to keep the pipeline table valid.
            by_material = {use[1]: use for use in bad_ambig["uses"]}
            dup_use = list(by_material["Runtime2D.QuadAlpha"])
            dup_use[6] = by_material["Runtime2D.QuadOpaque"][6]
            bad_ambig["uses"] = sorted(
                bad_ambig["uses"] + [dup_use],
                key=lambda u: (u[0].encode(), u[1].encode(), u[2].encode(), u[3].encode(), u[4].encode(), u[5], u[6].encode()),
            )
            with self.assertRaises(ShaderPackageError) as c_amb:
                validate_pso_prewarm_v2(canonical_json_v2_bytes(bad_ambig))
            self.assertEqual(c_amb.exception.code, "shader_coverage")
            self.assertIn("Ambiguous use", c_amb.exception.message)

            # Corrupt NVSH bundle checksum -> shader_stage
            nvsh_rel = next(iter(nvsh))
            corrupt = bytearray(nvsh[nvsh_rel])
            corrupt[-1] ^= 0xFF
            (root / nvsh_rel).write_bytes(bytes(corrupt))
            with self.assertRaises(ShaderPackageError) as c_chk:
                validate_pso_prewarm_v2(raw, expected_target="web", expected_backend="WebGL2", expected_build_id="bid-01", package_root=root)
            self.assertEqual(c_chk.exception.code, "shader_stage")

            # NVSH overlapping section offsets -> shader_stage
            bad_off = bytearray(nvsh[nvsh_rel])
            struct.pack_into("<I", bad_off, 28, 8)  # uniform_off=8 overlaps header
            with self.assertRaises(ShaderPackageError) as c_ov:
                verify_nvsh_v1_bytes(bytes(bad_off))
            self.assertEqual(c_ov.exception.code, "shader_stage")

        # 4. Metal VS reserved buffer slot 0/1 rejected
        bad_metal_vs = {
            "layout": {"inputs": [], "resources": [[0, 0, "buffer", 16, [["v", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]]},
            "blocks": [[0, 0, "U", False]],
            "pairs": [],
            "metalBindings": [[0, 0, 0, "buffer", 1]],
        }
        with self.assertRaises(ShaderPackageError) as c_mtl:
            validate_stage_reflection(bad_metal_vs, stage="vertex", is_essl=False, is_metal=True)
        self.assertEqual(c_mtl.exception.code, "shader_target")

        # 5. Windows D3D12 DXIL wire serialization & validation (SHADER_PACKAGE.md §1)
        # Structural unit fixture only. Device validation requires real signed DXC output.
        dxil_payload = struct.pack(
            "<4s16sIIII4sIII4sIII4s", b"DXBC", b"\x11" * 16, 1, 72, 1, 36,
            b"DXIL", 28, 0x10060, 7, b"DXIL", 0x100, 16, 4, b"BC\xc0\xde",
        )
        dxil_nvsh = serialize_nvsh_v1_bytes(
            RHI_BACKEND_D3D12,
            [{
                "shaderId": "test.dxil.vs",
                "variantKey": "1" * 64,
                "entryPoint": "vertexMain",
                "stageBit": 1,
                "targetBackend": RHI_BACKEND_D3D12,
                "payloadFormat": PAYLOAD_FMT_DXIL,
                "surfaceKind": 0,
                "payload": dxil_payload,
                "reflectionSha256": "2" * 64,
                "layoutSha256": "3" * 64,
            }],
        )
        parsed_dxil = verify_nvsh_v1_bytes(
            dxil_nvsh, expected_backend=RHI_BACKEND_D3D12, expected_payload_format=PAYLOAD_FMT_DXIL
        )
        self.assertEqual(parsed_dxil["bundleBackend"], RHI_BACKEND_D3D12)
        with self.assertRaises(ShaderPackageError) as c_dxil_none:
            build_default_builtin_prewarm_v2(target="windows", backend_type="D3D12", build_id="bid-win")
        self.assertEqual(c_dxil_none.exception.code, "shader_artifact")

    def test_g12_formal_export_rejects_legacy_shader_variants_and_uncompiled_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            out = t / "dist_web"
            # Establish valid baseline first
            good_proj = _make_sample_project(t / "good")
            run_export_pipeline(
                project_dir=good_proj, target="web", profile="release-2d-web-static",
                web_script_profile="nano-aot", out_dir=out, templates_root=REPO_ROOT / "templates",
            )
            baseline = {p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()}

            # Legacy shaderVariants -> rejected with shader_schema, old out_dir preserved
            legacy_proj = _make_sample_project(t / "legacy", overrides={
                "shaderVariants": [{"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "a" * 64}],
            })
            with self.assertRaises(PipelineError) as ctx_leg:
                run_export_pipeline(
                    project_dir=legacy_proj, target="web", profile="release-2d-web-static",
                    web_script_profile="nano-aot", out_dir=out, templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_leg.exception.code, "shader_schema")
            self.assertEqual(
                {p.relative_to(out).as_posix(): sha256_hex(p.read_bytes()) for p in sorted(out.rglob("*")) if p.is_file()},
                baseline,
            )

            # Custom shaderPasses without stage sources -> fail closed (shader_artifact).
            pass_proj = _make_sample_project(t / "custom_pass", overrides={
                "shaderPasses": [{
                    "materialId": "fx.tint",
                    "passId": "alpha",
                    "vertex": ["tint.v", "shaders/tint.slang", "vertexMain"],
                    "fragment": ["tint.f", "shaders/tint.slang", "fragmentMain"],
                    "defines": [],
                    "slotCounts": [0],
                    "orientations": ["Direct"],
                    "usage": [["scene", "battle"]],
                    "state": {
                        "vertexLayout": {"buffers": [[0, 16, False]], "attributes": [[0, 0, "Float32x4", 0]]},
                        "primitive": ["TriangleList", "None", "CounterClockwise"],
                        "depthStencil": ["Undefined", False, "Always", False],
                        "colorTargets": [["RGBA8Unorm", 15, True, ["SrcAlpha", "OneMinusSrcAlpha", "Add"], ["One", "OneMinusSrcAlpha", "Add"]]],
                        "sampleCount": 1,
                    },
                }],
            })
            with self.assertRaises(PipelineError) as ctx_pass:
                run_export_pipeline(
                    project_dir=pass_proj, target="web", profile="release-2d-web-static",
                    web_script_profile="nano-aot", out_dir=out, templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_pass.exception.code, "shader_artifact")
            (pass_proj / "shaders").mkdir(exist_ok=True)
            (pass_proj / "shaders/tint.slang").write_text("// missing entry points", encoding="utf-8")
            with patch("nova_builder.pipeline._run_tool_argv", return_value=(1, "compiler unavailable")) as run:
                with self.assertRaises(PipelineError) as ctx_no_tool:
                    run_export_pipeline(
                        project_dir=pass_proj, target="web", profile="release-2d-web-static",
                        web_script_profile="nano-aot", out_dir=out, templates_root=REPO_ROOT / "templates",
                    )
                self.assertEqual(ctx_no_tool.exception.code, "shader_artifact")
                self.assertIn("build-v2", run.call_args.args[0])
            self.assertEqual({p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                              for p in sorted(out.rglob("*")) if p.is_file()}, baseline)

    def test_g12_nova_baker_cooked_bundle_integration_and_tamper_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            res = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out, templates_root=REPO_ROOT / "templates",
            )
            self.assertTrue(res["ok"])
            mpath = out / "build-manifest.json"
            manifest = json.loads(mpath.read_text(encoding="utf-8"))
            self.assertIn("cookedBundle", manifest)
            cm_rel = manifest["cookedBundle"]["manifestPath"]
            self.assertEqual(cm_rel, "content/cooked/cooked_manifest.json")
            self.assertGreaterEqual(manifest["cookedBundle"]["assetCount"], 3)
            self.assertTrue(validate_manifest(mpath)["ok"])
            original = mpath.read_bytes()
            manifest["prewarmManifest"]["pipelineCount"] += 1
            mpath.write_text(json.dumps(manifest), encoding="utf-8")
            stale = validate_manifest(mpath)
            self.assertFalse(stale["ok"])
            self.assertTrue(any("PREWARM_ERROR" in e for e in stale["errors"]), stale["errors"])
            mpath.write_bytes(original)

            # Tamper a cooked blob -> COOKED_BUNDLE_ERROR
            cm = json.loads((out / cm_rel).read_text(encoding="utf-8"))
            first_row = cm["assets"][0]
            blob = out / "content" / "cooked" / "versions" / cm["tree"] / f"{first_row['guid']}.bin"
            blob.write_bytes(blob.read_bytes() + b"\x00")
            bad = validate_manifest(mpath)
            self.assertFalse(bad["ok"])
            self.assertTrue(any("COOKED_BUNDLE_ERROR" in e for e in bad["errors"]), bad["errors"])

    def test_g12_rejects_duplicate_sources_and_inconsistent_baker_ids_before_staging(self):
        from nova_builder import baker_bridge as bridge

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = {rel: root / rel for rel in ("a.bin", "b.bin")}
            for rel, path in files.items():
                path.write_bytes(rel.encode())
            options = dict(validated_dep_paths=files, staging_parent=root / "stage", package_stage=root / "package",
                           source_fingerprints={rel: sha256_hex(p.read_bytes()) for rel, p in files.items()})
            entry = {"path": "a.bin", "kind": "Blob"}
            with self.assertRaises(bridge.BakerBridgeError) as duplicate:
                bridge.cook_project_bundle_with_nova_baker(
                    project_cfg={"cookedAssets": [entry, dict(entry, kind="Font")]}, **options)
            self.assertEqual(duplicate.exception.code, "invalid_cooked_assets")
            original = bridge._run_baker_cli

            def tampered(argv, **kwargs):
                rc, text, err = original(argv, **kwargs)
                self.assertEqual(rc, 0, err)
                if argv[0] == "register-batch":
                    reply = json.loads(text)
                    ids = reply["guids"]
                    ids["a.bin"], ids["b.bin"] = ids["b.bin"], ids["a.bin"]
                    text = json.dumps(reply)
                elif argv[0] == "cook":
                    manifest = Path(argv[argv.index("--output") + 1]) / "cooked_manifest.json"
                    doc = json.loads(manifest.read_bytes())
                    doc["assets"][0]["type"] = "Font"
                    manifest.write_text(json.dumps(doc), encoding="utf-8")
                return rc, text, err

            for mode, expected in (("register-batch", "asset_bake_failed"), ("cook", "invalid_cooked_manifest")):
                with patch.object(bridge, "_run_baker_cli", lambda argv, **kw:
                                  (tampered if argv[0] == mode else original)(argv, **kw)):
                    with self.assertRaises(bridge.BakerBridgeError) as mismatch:
                        bridge.cook_project_bundle_with_nova_baker(project_cfg={}, **options)
                    self.assertEqual(mismatch.exception.code, expected)
                    self.assertFalse(options["package_stage"].exists())
            retry = bridge.cook_project_bundle_with_nova_baker(
                project_cfg={"cookedAssets": [dict(entry, guid="0xAB")]}, **options)
            self.assertEqual({row["sourcePath"] for row in retry["assets"]}, set(files))
            self.assertEqual(next(row["guid"] for row in retry["assets"] if row["sourcePath"] == "a.bin"),
                             "00000000000000ab")

    def test_g12_web_runtime_abi_smoke_and_shipping_map_audit(self):
        from nova_builder.web_runtime import audit_web_runtime2d_linker_map, smoke_runtime2d_game

        # Linker map audit: DesktopGlyphRasterizer & *ForTest always forbidden in release; NullDevice/probe gated by forbid_legacy_probe
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            map_path = t / "game.map"
            map_path.write_text("00001000 00000020 4 DesktopGlyphRasterizer::Rasterize\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                audit_web_runtime2d_linker_map(map_path, is_release=True)

            map_path.write_text("00001000 00000020 4 CommandBuffer::CreateSyntheticForTest\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                audit_web_runtime2d_linker_map(map_path, is_release=True)

            libs = ("libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a", "libnova_kernel.a",
                    "libnova_input.a", "libnova_localization.a", "libnova_runtime_2d_script_das.a")
            for symbol in ("nova_r2d_probe_wasm_ready", "NullDevice"):
                map_path.write_text("\n".join(libs) + "\n00001000 00000020 4 " + symbol + "\n", encoding="utf-8")
                audit_web_runtime2d_linker_map(map_path, is_release=True, forbid_legacy_probe=False)
                with self.assertRaisesRegex(RuntimeError, symbol):
                    audit_web_runtime2d_linker_map(map_path, is_release=True)

        # The Node check must require the shipping ABI, even with a successful legacy probe.
        captured_cmd: list[str] = []
        def fake_runner(argv, *, env, cwd, timeout):
            captured_cmd[:] = list(argv)
            return 0, "NOVA_WEB_RUNTIME2D_OK abi=1 game_id=com.test\n"

        with tempfile.TemporaryDirectory() as tmp, patch("nova_builder.web_runtime.shutil.which", return_value="node"):
            detail = smoke_runtime2d_game(Path(tmp), "game.wasm", {}, fake_runner)
            self.assertEqual(detail, "NOVA_WEB_RUNTIME2D_OK abi=1 game_id=com.test")
            self.assertIn("_nova_r2d_verify_runtime_abi(...pointers)", captured_cmd[2])
            self.assertNotIn("_nova_r2d_probe_wasm_ready(", captured_cmd[2])
            self.assertIn("bootstrap_identity_mismatch", captured_cmd[2])
            with self.assertRaises(RuntimeError):
                smoke_runtime2d_game(Path(tmp), "game.wasm", {},
                                     lambda *a, **kw: (0, "NOVA_WEB_RUNTIME2D_OK ticks=1 game_id=com.test"))

    def test_g12_security_hardening_overlap_reserved_names_and_trusted_key(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            # --out pointing at project_dir must fail BEFORE wiping project!
            with self.assertRaises(PipelineError) as ctx_ov:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=proj, templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_ov.exception.stage, "01_validate_config")
            self.assertTrue((proj / "nova.project.json").is_file())

            # Regular file at out_dir must fail closed
            reg_file = t / "not_a_dir"
            reg_file.write_text("keep", encoding="utf-8")
            with self.assertRaises(PipelineError) as ctx_nf:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=reg_file, templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_nf.exception.code, "output_not_directory")
            self.assertEqual(reg_file.read_text(encoding="utf-8"), "keep")

            # safe_join rejects Windows reserved device names and control characters
            for bad_rel in ("CON", "sub/NUL.txt", "COM1/file", "a\x07b.txt"):
                with self.assertRaises(PathTraversalError):
                    safe_join(t, bad_rel)

            # validate_manifest trusted_public_keys_hex rejects untrusted self-signed key
            out = t / "dist_signed"
            key = t / "sign.json"
            seed_hex = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
            key.write_text(json.dumps({"keyId": 1, "seedHex": seed_hex}), encoding="utf-8")
            run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out, templates_root=REPO_ROOT / "templates", signing_key_path=key,
            )
            good_pub = ed25519_public_key(bytes.fromhex(seed_hex)).hex()
            ok_trusted = validate_manifest(out / "build-manifest.json", trusted_public_keys_hex=[good_pub])
            self.assertTrue(ok_trusted["ok"] and ok_trusted["signingKeyTrusted"], ok_trusted)
            bad_trusted = validate_manifest(out / "build-manifest.json", trusted_public_keys_hex=["ff" * 32])
            self.assertFalse(bad_trusted["ok"])
            self.assertTrue(any("UNTRUSTED_SIGNING_KEY" in e for e in bad_trusted["errors"]))

    def test_e2e_multi_target_clean_exports_are_byte_deterministic_and_diff_build_detects_drift(self):
        cases = (
            ("web_static", ["--target", "web", "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot"]),
            ("web_source", ["--target", "web", "--profile", "release-2d-web-source"]),
            ("android_vulkan", ["--target", "android", "--profile", "release-2d-mobile", "--backend", "Vulkan"]),
            ("android_gles3", ["--target", "android", "--profile", "release-2d-mobile", "--backend", "GLES3"]),
            ("windows_static", ["--target", "windows", "--profile", "release-2d-windows-static"]),
        )
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            for label, extra_args in cases:
                with self.subTest(case=label):
                    out_a = t / f"{label}_a"
                    out_b = t / f"{label}_b"
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="det-mock"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                          patch("sys.stdout", io.StringIO())):
                        rc_a = nova_build.main(["export", "--project", str(proj), "--out", str(out_a), *extra_args])
                        rc_b = nova_build.main(["export", "--project", str(proj), "--out", str(out_b), *extra_args])
                    self.assertEqual(rc_a, 0)
                    self.assertEqual(rc_b, 0)

                    # Every non-manifest file must be byte-for-byte identical across clean exports.
                    files_a = {
                        p.relative_to(out_a).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out_a.rglob("*"))
                        if p.is_file() and p.name != "build-manifest.json"
                    }
                    files_b = {
                        p.relative_to(out_b).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out_b.rglob("*"))
                        if p.is_file() and p.name != "build-manifest.json"
                    }
                    self.assertEqual(files_a, files_b)

                    m_a = json.loads((out_a / "build-manifest.json").read_text(encoding="utf-8"))
                    m_b = json.loads((out_b / "build-manifest.json").read_text(encoding="utf-8"))
                    for digest_key in ("shellDigest", "logicContentDigest", "derivedDigest", "schemaHash"):
                        self.assertEqual(m_a[digest_key], m_b[digest_key], f"{label}: {digest_key} drifted")

                    diff_out = io.StringIO()
                    with patch("sys.stdout", diff_out):
                        rc_diff = nova_build.main([
                            "diff-build",
                            "--base", str(out_a / "build-manifest.json"),
                            "--new", str(out_b / "build-manifest.json"),
                        ])
                    self.assertEqual(rc_diff, 0)
                    self.assertTrue(json.loads(diff_out.getvalue())["identical"])

            # Mutating one project asset must cause diff-build to return 3 (non-identical).
            out_base = t / "web_static_a"
            (proj / "assets" / "level1.json").write_text('{"level":2,"scoreStep":25}\n', encoding="utf-8")
            out_drift = t / "web_static_drift"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="det-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stdout", io.StringIO())):
                rc_drift = nova_build.main([
                    "export", "--project", str(proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--out", str(out_drift),
                ])
            self.assertEqual(rc_drift, 0)
            drift_buf = io.StringIO()
            with patch("sys.stdout", drift_buf):
                rc_diff_bad = nova_build.main([
                    "diff-build",
                    "--base", str(out_base / "build-manifest.json"),
                    "--new", str(out_drift / "build-manifest.json"),
                ])
            self.assertEqual(rc_diff_bad, 3)
            self.assertFalse(json.loads(drift_buf.getvalue())["identical"])

    def test_e2e_warm_cache_matches_cold_export_and_corrupt_cache_index_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out_cold = t / "dist_cold"
            out_warm = t / "dist_warm"
            cache = t / "cache"
            base_args = [
                "export", "--project", str(proj), "--target", "web",
                "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
            ]
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="cache-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stdout", io.StringIO())):
                self.assertEqual(nova_build.main([*base_args, "--out", str(out_cold)]), 0)
                self.assertEqual(nova_build.main([*base_args, "--out", str(out_warm), "--cache-dir", str(cache)]), 0)
                # Second warm export hits populated cache.
                self.assertEqual(nova_build.main([*base_args, "--out", str(out_warm), "--cache-dir", str(cache)]), 0)

            diff = diff_builds(out_cold / "build-manifest.json", out_warm / "build-manifest.json", normalized=True)
            self.assertTrue(diff["identical"], diff)
            baseline = {
                p.relative_to(out_warm).as_posix(): sha256_hex(p.read_bytes())
                for p in sorted(out_warm.rglob("*")) if p.is_file()
            }

            # Corrupt build_cache.json syntax -> CLI must fail closed with rc=2 and preserve out_warm.
            (cache / "build_cache.json").write_text("{corrupt json", encoding="utf-8")
            err_buf = io.StringIO()
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="cache-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stderr", err_buf)):
                rc_bad = nova_build.main([*base_args, "--out", str(out_warm), "--cache-dir", str(cache)])
            self.assertEqual(rc_bad, 2)
            payload = json.loads(err_buf.getvalue())
            self.assertFalse(payload["ok"])
            self.assertEqual(payload["code"], "corrupt_build_cache")
            after = {
                p.relative_to(out_warm).as_posix(): sha256_hex(p.read_bytes())
                for p in sorted(out_warm.rglob("*")) if p.is_file()
            }
            self.assertEqual(after, baseline)

    def test_e2e_cli_validate_negative_matrix_tampered_artifact_sig_and_malformed_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_signed"
            key = t / "sign.json"
            seed_hex = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
            key.write_text(json.dumps({"keyId": 7, "seedHex": seed_hex}), encoding="utf-8")

            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="val-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stdout", io.StringIO())):
                self.assertEqual(nova_build.main([
                    "export", "--project", str(proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--signing-key", str(key), "--out", str(out),
                ]), 0)

            mpath = out / "build-manifest.json"
            original_manifest = mpath.read_bytes()
            val_ok_buf = io.StringIO()
            with patch("sys.stdout", val_ok_buf):
                self.assertEqual(nova_build.main(["validate", "--manifest", str(mpath), "--strict-licenses"]), 0)
            self.assertTrue(json.loads(val_ok_buf.getvalue())["signatureVerified"])

            # 1. Tamper 1 byte of an exported artifact -> rc=2
            pak = out / "content" / "bootstrap.pak"
            original_pak = pak.read_bytes()
            pak.write_bytes(original_pak + b" ")
            buf = io.StringIO()
            with patch("sys.stdout", buf):
                self.assertEqual(nova_build.main(["validate", "--manifest", str(mpath)]), 2)
            self.assertFalse(json.loads(buf.getvalue())["ok"])
            pak.write_bytes(original_pak)

            # 2. Tamper Ed25519 signatureHex -> rc=2
            mobj = json.loads(original_manifest.decode("utf-8"))
            sig_hex = mobj["signing"]["signatureHex"]
            mobj["signing"]["signatureHex"] = ("0" if sig_hex[0] != "0" else "1") + sig_hex[1:]
            mpath.write_text(json.dumps(mobj, indent=2, sort_keys=True), encoding="utf-8")
            buf = io.StringIO()
            with patch("sys.stdout", buf):
                self.assertEqual(nova_build.main(["validate", "--manifest", str(mpath)]), 2)
            res_sig = json.loads(buf.getvalue())
            self.assertFalse(res_sig["ok"])
            self.assertFalse(res_sig["signatureVerified"])
            mpath.write_bytes(original_manifest)

            # 3. Malformed / non-object / duplicate-key JSON manifests fail closed with rc=2
            for label, bad_text in (
                ("truncated", '{"schemaVersion": 1,'),
                ("array_root", "[]"),
                ("duplicate_key", '{"target":"web","target":"ios"}'),
            ):
                with self.subTest(case=label):
                    bad_manifest = t / f"bad_{label}.json"
                    bad_manifest.write_text(bad_text, encoding="utf-8")
                    out_buf, err_buf = io.StringIO(), io.StringIO()
                    with patch("sys.stdout", out_buf), patch("sys.stderr", err_buf):
                        rc = nova_build.main(["validate", "--manifest", str(bad_manifest)])
                    self.assertEqual(rc, 2)
                    combined = out_buf.getvalue().strip() or err_buf.getvalue().strip()
                    self.assertFalse(json.loads(combined)["ok"])

    def test_e2e_cli_cross_target_backend_and_signing_key_negatives_preserve_prior_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out = t / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="neg-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stdout", io.StringIO())):
                self.assertEqual(nova_build.main([
                    "export", "--project", str(proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--out", str(out),
                ]), 0)
            baseline = {
                p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                for p in sorted(out.rglob("*")) if p.is_file()
            }

            bad_key_short = t / "short_key.json"
            bad_key_short.write_text(json.dumps({"keyId": 1, "seedHex": "abcd"}), encoding="utf-8")
            bad_key_json = t / "corrupt_key.json"
            bad_key_json.write_text("{broken", encoding="utf-8")

            negatives = (
                ("android_missing_backend", ["--target", "android", "--profile", "release-2d-mobile"]),
                ("windows_vulkan", ["--target", "windows", "--profile", "release-2d-windows-static", "--backend", "Vulkan"]),
                ("web_d3d12", ["--target", "web", "--profile", "release-2d-web-static", "--backend", "D3D12"]),
                ("ios_gles3", ["--target", "ios", "--profile", "release-2d-mobile", "--backend", "GLES3"]),
                ("headless_web_profile", ["--target", "headless", "--profile", "release-2d-web-static"]),
                ("short_signing_key", [
                    "--target", "web", "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--signing-key", str(bad_key_short),
                ]),
                ("corrupt_signing_key", [
                    "--target", "web", "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--signing-key", str(bad_key_json),
                ]),
            )
            for label, extra in negatives:
                with self.subTest(case=label):
                    err_buf = io.StringIO()
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="neg-mock"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                          patch("sys.stderr", err_buf)):
                        rc = nova_build.main(["export", "--project", str(proj), "--out", str(out), *extra])
                    self.assertEqual(rc, 2)
                    err_payload = json.loads(err_buf.getvalue())
                    self.assertFalse(err_payload["ok"])
                    after = {
                        p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out.rglob("*")) if p.is_file()
                    }
                    self.assertEqual(after, baseline)

    def test_e2e_cli_checklist_determinism_and_missing_manifest_rejection(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "proj")
            out_web = t / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="chk-mock"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                  patch("sys.stdout", io.StringIO())):
                self.assertEqual(nova_build.main([
                    "export", "--project", str(proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--out", str(out_web),
                ]), 0)

            chk_a = t / "checklist_a.json"
            chk_b = t / "checklist_b.json"
            with patch("sys.stdout", io.StringIO()):
                self.assertEqual(nova_build.main([
                    "checklist", "--manifests", str(out_web / "build-manifest.json"), "--out", str(chk_a),
                ]), 0)
                self.assertEqual(nova_build.main([
                    "checklist", "--manifests", str(out_web / "build-manifest.json"), "--out", str(chk_b),
                ]), 0)
            self.assertEqual(chk_a.read_bytes(), chk_b.read_bytes())

            # Missing manifest path fails closed with rc=2 and does not create output checklist file.
            chk_missing = t / "checklist_missing.json"
            err_buf = io.StringIO()
            with patch("sys.stderr", err_buf):
                rc_missing = nova_build.main([
                    "checklist", "--manifests", str(t / "does_not_exist.json"), "--out", str(chk_missing),
                ])
            self.assertEqual(rc_missing, 2)
            self.assertFalse(json.loads(err_buf.getvalue())["ok"])
            self.assertFalse(chk_missing.exists())

    def test_e2e_junction_and_nul_control_guards_preserve_existing_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            good_proj = _make_sample_project(t / "proj_good")
            out = t / "dist_existing"
            run_export_pipeline(
                project_dir=good_proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            baseline = {
                p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                for p in sorted(out.rglob("*")) if p.is_file()
            }

            # 1. NUL byte and Windows reserved device name in requiredProjectFiles rejected at Stage 1.
            for label, bad_rel in (
                ("nul_byte", "assets/bad\x00.json"),
                ("reserved_con", "assets/CON.json"),
                ("ctrl_char", "assets/bad\x07.json"),
            ):
                with self.subTest(case=label):
                    p_bad = _make_sample_project(t / f"proj_{label}", overrides={
                        "requiredProjectFiles": ["scripts/main.das", bad_rel],
                    })
                    with self.assertRaises(PipelineError) as ctx:
                        run_export_pipeline(
                            project_dir=p_bad,
                            target="web",
                            profile="release-2d-web-static",
                            web_script_profile="nano-aot",
                            out_dir=out,
                            templates_root=REPO_ROOT / "templates",
                        )
                    self.assertEqual(ctx.exception.stage, "01_validate_config")
                    self.assertEqual(ctx.exception.code, "path_traversal_rejected")
                    self.assertEqual({
                        p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out.rglob("*")) if p.is_file()
                    }, baseline)

            # 2. NTFS junction / POSIX symlink inside project assets pointing outside root rejected fail-closed.
            outside_dir = t / "outside_secret_dir"
            outside_dir.mkdir()
            (outside_dir / "leak.json").write_text('{"secret":true}\n', encoding="utf-8")
            p_link = _make_sample_project(t / "proj_link", overrides={
                "requiredProjectFiles": ["scripts/main.das", "assets/linked/leak.json", "ui/layout.rml", "ui/style.rcss"],
            })
            link_path = p_link / "assets" / "linked"
            link_created = False
            try:
                if os.name == "nt":
                    import _winapi
                    _winapi.CreateJunction(str(outside_dir), str(link_path))
                    link_created = True
                else:
                    os.symlink(outside_dir, link_path)
                    link_created = True
            except OSError:
                link_created = False

            if link_created:
                try:
                    with self.assertRaises(PipelineError) as ctx_link:
                        run_export_pipeline(
                            project_dir=p_link,
                            target="web",
                            profile="release-2d-web-static",
                            web_script_profile="nano-aot",
                            out_dir=out,
                            templates_root=REPO_ROOT / "templates",
                        )
                    self.assertEqual(ctx_link.exception.stage, "01_validate_config")
                    self.assertEqual(ctx_link.exception.code, "path_traversal_rejected")
                    self.assertEqual({
                        p.relative_to(out).as_posix(): sha256_hex(p.read_bytes())
                        for p in sorted(out.rglob("*")) if p.is_file()
                    }, baseline)
                finally:
                    if os.name == "nt" and link_path.exists():
                        link_path.rmdir()
                    elif link_path.is_symlink():
                        link_path.unlink()


if __name__ == "__main__":
    unittest.main()
