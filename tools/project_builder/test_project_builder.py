"""Unit tests for tools/project_builder (PKG-01..04, EXPORT-01..08, REL-04, Ed25519)."""
from __future__ import annotations

import io
import json
import os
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
        "requiredShaderVariants": ["sprite_default", "sdf_text_default"],
        "shaderVariants": [
            {"variantKey": "sprite_default", "backend": "Vulkan", "compiled": True, "binaryHash": "a" * 64, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Vulkan", "compiled": True, "binaryHash": "b" * 64, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "c" * 64, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "WebGL2", "compiled": True, "binaryHash": "d" * 64, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "Metal", "compiled": True, "binaryHash": "e" * 64, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Metal", "compiled": True, "binaryHash": "f" * 64, "tier": "bootstrap"},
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

    def test_pkg01_all_six_profiles_and_conflicts(self):
        sample_pairs = [
            ("web", "dev-desktop"),
            ("web", "release-2d-web-static"),
            ("web", "release-2d-web-source"),
            ("web", "experiment-2d-serialized"),
            ("ios", "release-2d-mobile"),
            ("headless", "headless"),
        ]
        self.assertEqual(len(FEATURE_PROFILES), 6)
        self.assertNotIn("windows", PLATFORM_POLICIES)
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
        for bad_target in ("windows", "minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos"):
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
                target="android",
                profile="release-2d-mobile",
                out_dir=out,
                templates_root=REPO_ROOT / "templates",
            )
            self.assertTrue(validate_manifest(out / "build-manifest.json")["ok"])
            # Corrupt arm64-v8a with an x86_64 ELF header (e_machine=0x3E instead of 0xB7)
            so_path = out / "libs" / "arm64-v8a" / "libnova_game.so"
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
                json.dumps({"templateVersion": "1.0.0", "files": [{"src": "ok.tmpl", "dst": "../../pwned.txt"}]}),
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
        self.assertFalse((REPO_ROOT / "templates/windows").exists(), "templates/windows/ must be deleted under ADR-0020")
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

            for bad_target in ("windows", "minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos"):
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
            mraw["target"] = "windows"
            mraw["profile"] = "release-2d-minigame-static"
            tampered = t / "tampered_manifest.json"
            tampered.write_text(json.dumps(mraw, indent=2), encoding="utf-8")
            val = validate_manifest(tampered)
            self.assertFalse(val["ok"])
            self.assertTrue(any("RETIRED_TARGET_ADR0020" in e for e in val["errors"]))
            self.assertTrue(any("RETIRED_PROFILE_ADR0020" in e for e in val["errors"]))

    def test_m5_default_web_template_pins_project_assets_and_rejects_windows(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            proj = _make_sample_project(t / "project")
            key = t / "sign.json"
            key.write_text(json.dumps({"keyId": 1, "seedHex": "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"}), encoding="utf-8")

            # Retired platforms are rejected before selecting a runtime.
            with self.assertRaises(PipelineError) as ctx_win:
                run_export_pipeline(
                    project_dir=proj,
                    target="windows",
                    profile="release-2d-web-source",
                    out_dir=t / "bad_win",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertEqual(ctx_win.exception.code, "retired_target_adr0020")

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

        # Tampering pso_prewarm.json by deleting last sorted variant AND decrementing totalVariants MUST fail validate_manifest!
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
            pw_path = out / "pso_prewarm.json"
            pw = json.loads(pw_path.read_text(encoding="utf-8"))
            pw["tiers"]["bootstrap"].pop()
            pw["totalVariants"] -= 1
            pw_path.write_text(json.dumps(pw, indent=2, sort_keys=True), encoding="utf-8")
            val = validate_manifest(out / "build-manifest.json")
            self.assertFalse(val["ok"])
            self.assertTrue(any("PREWARM_ERROR" in e and "required variant" in e for e in val["errors"]), val["errors"])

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


if __name__ == "__main__":
    unittest.main()
