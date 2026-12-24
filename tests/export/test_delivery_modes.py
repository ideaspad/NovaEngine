"""Lightweight CLI regressions for ADR-0026 graphics profiles, ADR-0020 retired targets, and manifest/signature gates."""
from __future__ import annotations

import copy
import io
import json
import runpy
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
BUILDER = HERE.parents[1] / "tools/project_builder"
if str(BUILDER) not in sys.path:
    sys.path.insert(0, str(BUILDER))

cli = runpy.run_path(str(BUILDER / "nova_build.py"))["main"]
fixture = runpy.run_path(str(HERE / "verify.py"))
from nova_builder.manifest import validate_manifest  # noqa: E402


def snapshot(folder: Path) -> dict[str, bytes]:
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob("*") if p.is_file()}


class DeliveryModes(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(prefix="nova-delivery-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.project = fixture["write_sample_project"](self.root / "game")
        # Real argument parsing, asset cooking, template generation and publication.
        # Do not invoke compilers or allow an unsupported request to reach one.
        self.enterContext(patch("nova_builder.pipeline._probe_compiler_version", return_value="not probed"))
        self.enterContext(patch("nova_builder.pipeline._run_tool_argv",
                                side_effect=AssertionError("unexpected native build")))

    def run_cli(self, argv: list[str]) -> tuple[int, dict]:
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            status = cli(argv)
        out_text = stdout.getvalue().strip()
        err_text = stderr.getvalue().strip()
        payload = err_text if (status and err_text) else out_text
        return status, json.loads(payload)

    def export(self, target: str, profile: str, output: Path, *flags: str) -> tuple[int, dict]:
        return self.run_cli([
            "export", "--project", str(self.project), "--target", target,
            "--profile", profile, "--out", str(output), *flags,
        ])

    def validate_cli(self, manifest_path: Path, *flags: str) -> tuple[int, dict]:
        return self.run_cli(["validate", "--manifest", str(manifest_path), *flags])

    def test_default_exports_describe_templates_only(self) -> None:
        for target, profile, backend in fixture["ALL_EXPORT_TARGETS"]:
            with self.subTest(target=target, backend=backend):
                output = self.root / f"{target}_{backend}"
                extra = fixture["export_flags"](target, backend)
                status, result = self.export(target, profile, output, *extra)
                self.assertEqual(status, 0, result)
                manifest = json.loads((output / "build-manifest.json").read_bytes())
                self.assertEqual(manifest["capabilityTable"]["gpuBackend"], backend)
                self.assertEqual(result["delivery"], manifest["delivery"])
                self.assertEqual(result["smokeResult"], manifest["smokeResult"])
                delivery = manifest["delivery"]
                self.assertEqual(delivery["kind"], "template")
                self.assertIs(delivery["compiled"], False)
                self.assertIsNone(delivery["entryPoint"])
                self.assertIsNone(delivery["gameplay"])
                self.assertEqual(delivery["execution"], "not_run")
                self.assertIs(delivery["physicalDeviceExecuted"], False)
                self.assertIs(delivery["dynamicScriptSupported"], False)
                self.assertIs(manifest["smokeResult"]["physicalDeviceExecuted"], False)
                self.assertIn(manifest["smokeResult"]["status"], ("not_run", "blocked_missing_external_device"))
                if target == "web":
                    self.assertEqual(delivery["runtimeMode"], "runtime-2d")
                    self.assertIsNone(delivery["templatePayload"])
                    self.assertFalse(list(output.rglob("*.wasm")))
                    self.assertTrue((output / "shaders" / "web" / "WebGL2" / "pso_prewarm.json").is_file())
                    self.assertTrue((output / "content" / "cooked" / "cooked_manifest.json").is_file())
                elif target == "android":
                    self.assertIsNone(delivery["templatePayload"])
                    self.assertFalse(list(output.rglob("*.so")))
                    self.assertTrue((output / "shaders" / "android" / backend / "pso_prewarm.json").is_file())
                else:
                    self.assertIsNone(delivery["templatePayload"])
                    self.assertNotIn("prewarmManifest", manifest)
                    self.assertFalse(list(output.rglob("*.nvsh")))
                    self.assertFalse(list(output.rglob("pso_prewarm.json")))

    def test_all_three_web_profiles_delivery_modes(self) -> None:
        cases = (
            ("release-2d-web-static", ("--web-script-profile", "nano-aot"), "StaticAotOnly", False),
            ("release-2d-web-source", (), "SourceScript", True),
            ("experiment-2d-serialized", (), "SerializedProgram", True),
        )
        for profile, extra, expected_rep, expected_dynamic in cases:
            with self.subTest(profile=profile):
                output = self.root / f"web_{profile}"
                status, result = self.export("web", profile, output, *extra)
                self.assertEqual(status, 0, result)
                manifest = json.loads((output / "build-manifest.json").read_bytes())
                self.assertEqual(manifest["profile"], profile)
                self.assertEqual(manifest["capabilityTable"]["programRepresentation"], expected_rep)
                self.assertIs(manifest["capabilityTable"]["dynamicScriptAllowed"], expected_dynamic)
                # Template-only deliveries never claim compiled dynamic script support even when the profile allows it.
                self.assertIs(manifest["delivery"]["dynamicScriptSupported"], False)
                self.assertEqual(manifest["delivery"]["kind"], "template")
                self.assertIs(manifest["delivery"]["compiled"], False)
                val_status, val_res = self.validate_cli(output / "build-manifest.json", "--strict-licenses")
                self.assertEqual(val_status, 0, val_res)
                self.assertIs(val_res["ok"], True)

    def test_unsupported_native_export_preserves_previous_package(self) -> None:
        for target, profile, backend in fixture["ALL_EXPORT_TARGETS"]:
            if target == "web":
                continue
            with self.subTest(target=target, backend=backend):
                output = self.root / f"{target}_{backend}"
                extra = fixture["export_flags"](target, backend)
                status, previous = self.export(target, profile, output, *extra)
                self.assertEqual(status, 0, previous)
                (output / "local-note.txt").write_bytes(b"retain this delivery")
                before = snapshot(output)
                status, error = self.export(target, profile, output, *extra, "--compile-native")
                self.assertEqual(status, 2, error)
                self.assertIs(error["ok"], False)
                self.assertEqual(error["stage"], "01_validate_config")
                self.assertEqual(error["code"], "unsupported_compile_target")
                self.assertEqual(snapshot(output), before)

    def test_web_source_profile_cannot_silently_downgrade(self) -> None:
        output = self.root / "web"
        status, previous = self.export("web", "release-2d-web-static", output, "--web-script-profile", "nano-aot")
        self.assertEqual(status, 0, previous)
        before = snapshot(output)
        # Remove entryScript from a copy of the project; source-capable profile MUST reject it and keep old output.
        cfg_path = self.project / "nova.project.json"
        cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
        cfg["gameId"] = "nova_source_missing"
        cfg.pop("entryScript", None)
        cfg["requiredProjectFiles"] = [f for f in cfg["requiredProjectFiles"] if not f.endswith(".das")]
        cfg_path.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
        status, error = self.export("web", "release-2d-web-source", output, "--compile-native")
        self.assertEqual(status, 2, error)
        self.assertEqual(error["stage"], "04_cook_assets")
        self.assertEqual(error["code"], "missing_or_empty_script")
        self.assertEqual(snapshot(output), before)

    def test_retired_runtime_modes_preserve_web_delivery(self) -> None:
        output = self.root / "web"
        status, previous = self.export("web", "release-2d-web-static", output, "--web-script-profile", "nano-aot")
        self.assertEqual(status, 0, previous)
        before = snapshot(output)
        for mode in ("static", "full-2d"):
            with self.subTest(mode=mode):
                status, error = self.export("web", "release-2d-web-static", output, "--runtime-mode", mode)
                self.assertEqual(status, 2, error)
                self.assertEqual(error["stage"], "01_validate_config")
                self.assertEqual(error["code"], "retired_runtime_mode")
                self.assertEqual(snapshot(output), before)

    def test_invalid_graphics_requests_preserve_implicit_d3d12_template(self) -> None:
        output = self.root / "windows"
        status, result = self.export("windows", "release-2d-windows-static", output)
        self.assertEqual(status, 0, result)
        manifest = json.loads((output / "build-manifest.json").read_bytes())
        self.assertEqual(manifest["capabilityTable"]["gpuBackend"], "D3D12")
        self.assertIn("rhi_d3d12", manifest["enabledModules"])
        self.assertNotIn("rhi_vulkan", manifest["enabledModules"])
        before = snapshot(output)
        for target, profile, backend, code in fixture["INVALID_GRAPHICS_TARGETS"]:
            flags = ("--backend", backend) if backend else ()
            with self.subTest(target=target, profile=profile, backend=backend):
                status, error = self.export(target, profile, output, *flags)
                self.assertEqual(status, 2, error)
                self.assertIs(error["ok"], False)
                self.assertEqual(error["stage"], "01_validate_config")
                self.assertEqual(error["code"], code)
                self.assertEqual(snapshot(output), before)

    def test_adr0020_retired_targets_and_profiles_rejected_without_touching_output(self) -> None:
        for retired_target in fixture["RETIRED_EXPORT_TARGETS"]:
            with self.subTest(retired_target=retired_target):
                output = self.root / f"retired_{retired_target}"
                output.mkdir(parents=True, exist_ok=True)
                (output / "existing.txt").write_bytes(b"keep-me-intact")
                before = snapshot(output)
                status, error = self.export(retired_target, "release-2d-web-static", output)
                self.assertEqual(status, 2, error)
                self.assertIs(error["ok"], False)
                self.assertEqual(error["stage"], "01_validate_config")
                self.assertEqual(error["code"], "retired_target_adr0020")
                self.assertEqual(snapshot(output), before)

        for retired_profile in ("release-2d-minigame-static", "release-2d-minigame-source"):
            with self.subTest(retired_profile=retired_profile):
                output = self.root / f"retired_{retired_profile}"
                output.mkdir(parents=True, exist_ok=True)
                (output / "existing.txt").write_bytes(b"keep-me-intact")
                before = snapshot(output)
                status, error = self.export("web", retired_profile, output)
                self.assertEqual(status, 2, error)
                self.assertIs(error["ok"], False)
                self.assertEqual(error["stage"], "01_validate_config")
                self.assertEqual(error["code"], "retired_profile_adr0020")
                self.assertEqual(snapshot(output), before)

    def test_negative_manifest_schema_abi_and_version_fields(self) -> None:
        base_out = self.root / "web_versions_base"
        status, res = self.export("web", "release-2d-web-static", base_out, "--web-script-profile", "nano-aot")
        self.assertEqual(status, 0, res)
        base_manifest = json.loads((base_out / "build-manifest.json").read_text(encoding="utf-8"))

        mutations = (
            ("schema_version_99", lambda m: m.update(schemaVersion=99), "schemaVersion"),
            ("engine_abi_2", lambda m: m.update(engineABI=2), "engineABI"),
            ("empty_build_id", lambda m: m.update(buildId=""), "INVALID_BUILD_ID"),
            ("oversized_build_id", lambda m: m.update(buildId="b" * 64), "INVALID_BUILD_ID"),
            ("newline_build_id", lambda m: m.update(buildId="bad\nid"), "INVALID_BUILD_ID"),
            ("bad_api_schema_sha", lambda m: m.update(apiSchemaSha256="not-a-sha256"), "INVALID_API_SCHEMA_SHA256"),
            ("missing_shell_digest", lambda m: m.pop("shellDigest", None), "Missing required manifest field: shellDigest"),
        )
        for label, mutate, expected_substr in mutations:
            with self.subTest(case=label):
                case_dir = self.root / f"neg_ver_{label}"
                shutil.copytree(base_out, case_dir)
                mutated = copy.deepcopy(base_manifest)
                mutate(mutated)
                mp = case_dir / "build-manifest.json"
                mp.write_text(json.dumps(mutated, indent=2, sort_keys=True), encoding="utf-8")
                v_status, v_res = self.validate_cli(mp)
                self.assertEqual(v_status, 2, v_res)
                self.assertIs(v_res["ok"], False)
                self.assertTrue(any(expected_substr in e for e in v_res["errors"]), v_res["errors"])

        # Duplicate JSON key in manifest must fail strict JSON object parsing.
        dup_dir = self.root / "neg_ver_duplicate_key"
        shutil.copytree(base_out, dup_dir)
        dup_mp = dup_dir / "build-manifest.json"
        dup_mp.write_text('{"schemaVersion": 1, "schemaVersion": 1}', encoding="utf-8")
        dup_status, dup_res = self.validate_cli(dup_mp)
        self.assertEqual(dup_status, 2, dup_res)
        self.assertIs(dup_res["ok"], False)
        self.assertTrue(any("duplicate JSON field" in e for e in dup_res["errors"]), dup_res["errors"])

    def test_negative_manifest_signature_and_trusted_key_verification(self) -> None:
        key_path = self.root / "signing_key.json"
        key_path.write_text(
            json.dumps({
                "keyId": 1,
                "seedHex": "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
            }),
            encoding="utf-8",
        )
        signed_dir = self.root / "web_signed_base"
        status, res = self.export(
            "web", "release-2d-web-static", signed_dir,
            "--web-script-profile", "nano-aot", "--signing-key", str(key_path),
        )
        self.assertEqual(status, 0, res)
        signed_mp = signed_dir / "build-manifest.json"
        signed_manifest = json.loads(signed_mp.read_text(encoding="utf-8"))
        pub_hex = signed_manifest["signing"]["publicKeyHex"]

        # Positive control with trusted keyring
        trusted_ok = validate_manifest(signed_mp, strict_licenses=True, trusted_public_keys_hex=[pub_hex])
        self.assertIs(trusted_ok["ok"], True, trusted_ok)
        self.assertIs(trusted_ok["signatureVerified"], True)
        self.assertIs(trusted_ok["signingKeyTrusted"], True)

        # Negative 1: untrusted signing key rejected
        other_pub = "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"
        untrusted = validate_manifest(signed_mp, strict_licenses=True, trusted_public_keys_hex=[other_pub])
        self.assertIs(untrusted["ok"], False)
        self.assertTrue(any("UNTRUSTED_SIGNING_KEY" in e for e in untrusted["errors"]), untrusted["errors"])

        # Negative 2: tampered signed field breaks Ed25519 verification
        tampered_dir = self.root / "neg_sig_tampered_field"
        shutil.copytree(signed_dir, tampered_dir)
        tampered = copy.deepcopy(signed_manifest)
        tampered["projectName"] = "TamperedGame"
        (tampered_dir / "build-manifest.json").write_text(json.dumps(tampered, indent=2, sort_keys=True), encoding="utf-8")
        t_status, t_res = self.validate_cli(tampered_dir / "build-manifest.json")
        self.assertEqual(t_status, 2, t_res)
        self.assertIs(t_res["signatureVerified"], False)
        self.assertTrue(any("signature verification FAILED" in e for e in t_res["errors"]), t_res["errors"])

        # Negative 3: flipped signature byte fails Ed25519 verification
        flipped_dir = self.root / "neg_sig_flipped_byte"
        shutil.copytree(signed_dir, flipped_dir)
        flipped = copy.deepcopy(signed_manifest)
        orig_sig = flipped["signing"]["signatureHex"]
        flipped["signing"]["signatureHex"] = ("0" if orig_sig[0] != "0" else "1") + orig_sig[1:]
        (flipped_dir / "build-manifest.json").write_text(json.dumps(flipped, indent=2, sort_keys=True), encoding="utf-8")
        f_status, f_res = self.validate_cli(flipped_dir / "build-manifest.json")
        self.assertEqual(f_status, 2, f_res)
        self.assertTrue(any("signature verification FAILED" in e for e in f_res["errors"]), f_res["errors"])

        # Negative 4: incomplete signing block (signed=True without signatureHex)
        incomp_dir = self.root / "neg_sig_incomplete"
        shutil.copytree(signed_dir, incomp_dir)
        incomp = copy.deepcopy(signed_manifest)
        incomp["signing"].pop("signatureHex", None)
        (incomp_dir / "build-manifest.json").write_text(json.dumps(incomp, indent=2, sort_keys=True), encoding="utf-8")
        i_status, i_res = self.validate_cli(incomp_dir / "build-manifest.json")
        self.assertEqual(i_status, 2, i_res)
        self.assertTrue(any("missing signatureHex" in e for e in i_res["errors"]), i_res["errors"])

        # Negative 5: non-hex signatureHex rejected
        badhex_dir = self.root / "neg_sig_bad_hex"
        shutil.copytree(signed_dir, badhex_dir)
        badhex = copy.deepcopy(signed_manifest)
        badhex["signing"]["signatureHex"] = "zzzz_not_hex"
        (badhex_dir / "build-manifest.json").write_text(json.dumps(badhex, indent=2, sort_keys=True), encoding="utf-8")
        h_status, h_res = self.validate_cli(badhex_dir / "build-manifest.json")
        self.assertEqual(h_status, 2, h_res)
        self.assertTrue(any("Invalid hex in signing block" in e for e in h_res["errors"]), h_res["errors"])

    def test_negative_manifest_artifact_tampering_and_dev_tool_leaks(self) -> None:
        base_out = self.root / "web_art_base"
        status, res = self.export("web", "release-2d-web-static", base_out, "--web-script-profile", "nano-aot")
        self.assertEqual(status, 0, res)
        base_manifest = json.loads((base_out / "build-manifest.json").read_text(encoding="utf-8"))

        # 1. Tampered artifact bytes on disk
        tamper_dir = self.root / "neg_art_tamper"
        shutil.copytree(base_out, tamper_dir)
        boot_path = tamper_dir / "content" / "bootstrap.pak"
        boot_path.write_bytes(boot_path.read_bytes() + b" ")
        s1, r1 = self.validate_cli(tamper_dir / "build-manifest.json")
        self.assertEqual(s1, 2, r1)
        self.assertTrue(any("size mismatch" in e or "SHA-256 mismatch" in e for e in r1["errors"]), r1["errors"])

        # 2. Path traversal artifact entry
        trav_dir = self.root / "neg_art_traversal"
        shutil.copytree(base_out, trav_dir)
        trav = copy.deepcopy(base_manifest)
        trav["artifacts"].append({
            "path": "../escape.txt", "rootSource": "escape", "role": "derived",
            "sizeBytes": 1, "sha256": "0" * 64,
        })
        (trav_dir / "build-manifest.json").write_text(json.dumps(trav, indent=2, sort_keys=True), encoding="utf-8")
        s2, r2 = self.validate_cli(trav_dir / "build-manifest.json")
        self.assertEqual(s2, 2, r2)
        self.assertTrue(any("PATH_TRAVERSAL_ERROR" in e for e in r2["errors"]), r2["errors"])

        # 3. Duplicate artifact path
        dup_dir = self.root / "neg_art_duplicate"
        shutil.copytree(base_out, dup_dir)
        dup = copy.deepcopy(base_manifest)
        dup["artifacts"].append(copy.deepcopy(dup["artifacts"][0]))
        (dup_dir / "build-manifest.json").write_text(json.dumps(dup, indent=2, sort_keys=True), encoding="utf-8")
        s3, r3 = self.validate_cli(dup_dir / "build-manifest.json")
        self.assertEqual(s3, 2, r3)
        self.assertTrue(any("DUPLICATE_ARTIFACT_PATH" in e for e in r3["errors"]), r3["errors"])

        # 4. Dev-tool leakage (Mock SDK flag & debug_draw module & .build_stages directory)
        leak_dir = self.root / "neg_art_dev_leak"
        shutil.copytree(base_out, leak_dir)
        leak = copy.deepcopy(base_manifest)
        leak["capabilityTable"]["hasMockPlatformSdk"] = True
        leak["enabledModules"].append("debug_draw")
        (leak_dir / "build-manifest.json").write_text(json.dumps(leak, indent=2, sort_keys=True), encoding="utf-8")
        (leak_dir / ".build_stages").mkdir()
        s4, r4 = self.validate_cli(leak_dir / "build-manifest.json")
        self.assertEqual(s4, 2, r4)
        self.assertTrue(any("hasMockPlatformSdk" in e for e in r4["errors"]), r4["errors"])
        self.assertTrue(any("debug_draw" in e for e in r4["errors"]), r4["errors"])
        self.assertTrue(any("UNDECLARED_BUILD_METADATA" in e for e in r4["errors"]), r4["errors"])

    def test_negative_delivery_mode_simulation_mode_and_budget_tampering(self) -> None:
        base_out = self.root / "web_delivery_neg"
        status, res = self.export("web", "release-2d-web-static", base_out, "--web-script-profile", "nano-aot")
        self.assertEqual(status, 0, res)
        base_manifest = json.loads((base_out / "build-manifest.json").read_text(encoding="utf-8"))

        # 1. Tampered delivery.simulationMode, delivery.renderBackend, capabilityTable.dynamicScriptAllowed, webBudget
        tamper_cases = (
            ("bad_sim_mode", lambda m: m["delivery"].update(simulationMode="default-sandbox"), "SIMULATION_MODE_ERROR"),
            ("bad_render_backend", lambda m: m["delivery"].update(renderBackend="Vulkan"), "TARGET_ERROR"),
            ("bad_dynamic_flag", lambda m: m["capabilityTable"].update(dynamicScriptAllowed=True), "TARGET_ERROR"),
            (
                "bad_web_budget",
                lambda m: (
                    m["webBudget"].update(firstLoadTotalBrotliBytes=m["webBudget"]["firstLoadTotalBrotliBytes"] + 1),
                    m.update(firstLoadTotalBrotliBytes=m["webBudget"]["firstLoadTotalBrotliBytes"]),
                ),
                "WEB_BUDGET_ERROR",
            ),
        )
        for label, mutate, expected_code in tamper_cases:
            with self.subTest(case=label):
                cdir = self.root / f"neg_del_{label}"
                shutil.copytree(base_out, cdir)
                mutated = copy.deepcopy(base_manifest)
                mutate(mutated)
                mp = cdir / "build-manifest.json"
                mp.write_text(json.dumps(mutated, indent=2, sort_keys=True), encoding="utf-8")
                vs, vr = self.validate_cli(mp)
                self.assertEqual(vs, 2, vr)
                self.assertTrue(any(expected_code in e for e in vr["errors"]), vr["errors"])

        # 2. Export rejects legacy/invalid/missing/conflicting simulationMode and retired ADR-0020 animJson without touching output
        before = snapshot(base_out)
        for label, patch_cfg, expected_code in (
            ("missing_sim_mode", lambda c: c.pop("simulationMode", None), "missing_simulation_mode"),
            ("legacy_sandbox", lambda c: c.update(simulationMode="default-sandbox"), "legacy_sandbox_forbidden"),
            ("invalid_sim_mode", lambda c: c.update(simulationMode="unsupported-mode"), "invalid_simulation_mode"),
            (
                "conflicting_sim_mode",
                lambda c: c.update(runtime2d={"simulationMode": "default-sandbox"}),
                "conflicting_simulation_mode",
            ),
            ("retired_anim_json", lambda c: c.update(animJson="assets/legacy.anim.json"), "retired_field_adr0020"),
        ):
            with self.subTest(export_case=label):
                bad_proj = fixture["write_sample_project"](self.root / f"proj_{label}")
                cfg_p = bad_proj / "nova.project.json"
                cfg = json.loads(cfg_p.read_text(encoding="utf-8"))
                patch_cfg(cfg)
                cfg_p.write_text(json.dumps(cfg, indent=2, sort_keys=True), encoding="utf-8")
                es, er = self.run_cli([
                    "export", "--project", str(bad_proj), "--target", "web",
                    "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
                    "--out", str(base_out),
                ])
                self.assertEqual(es, 2, er)
                self.assertEqual(er["stage"], "01_validate_config")
                self.assertEqual(er["code"], expected_code)
                self.assertEqual(snapshot(base_out), before)

    def test_negative_template_checklist_cannot_forge_approval_and_diff_detects_drift(self) -> None:
        out_a = self.root / "web_repro_a"
        out_b = self.root / "web_repro_b"
        s_a, r_a = self.export("web", "release-2d-web-static", out_a, "--web-script-profile", "nano-aot")
        self.assertEqual(s_a, 0, r_a)

        # Forged channelReview.status = "approved" on a template-only delivery MUST NEVER mark approved!
        forged_dir = self.root / "web_forged_channel"
        shutil.copytree(out_a, forged_dir)
        forged_mp = forged_dir / "build-manifest.json"
        forged = json.loads(forged_mp.read_text(encoding="utf-8"))
        forged["channelReview"] = {"status": "approved", "reviewer": "forged", "policyDate": "2026-12-24"}
        forged_mp.write_text(json.dumps(forged, indent=2, sort_keys=True), encoding="utf-8")
        chk_out = self.root / "forged-checklist.json"
        cs, cr = self.run_cli(["checklist", "--manifests", str(forged_mp), "--out", str(chk_out)])
        self.assertEqual(cs, 0, cr)
        self.assertEqual(cr["approvedCount"], 0, cr)
        self.assertIn("runnable_artifact_missing", cr["targets"][0]["blockers"])

        # Modify a single asset byte -> diff-build MUST detect drift (rc=3, identical=False)
        (self.project / "assets" / "palette.json").write_text('{"color":"#00ff00"}\n', encoding="utf-8")
        s_b, r_b = self.export("web", "release-2d-web-static", out_b, "--web-script-profile", "nano-aot")
        self.assertEqual(s_b, 0, r_b)
        ds, dr = self.run_cli([
            "diff-build", "--base", str(out_a / "build-manifest.json"), "--new", str(out_b / "build-manifest.json"),
        ])
        self.assertEqual(ds, 3, dr)
        self.assertIs(dr["identical"], False)
        self.assertGreaterEqual(dr["differenceCount"], 1)


if __name__ == "__main__":
    unittest.main()
