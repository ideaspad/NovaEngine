"""N00: exact graphics selection and atomic refusal before native tools are run."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder import pipeline
from nova_builder.profiles import ResolveError, resolve_feature_profile, resolve_target_policy
from nova_builder.templates_engine import render_template_dir
from test_project_builder import _make_sample_project

MOBILE = "release-2d-mobile"
WINDOWS = "release-2d-windows-static"
WEB = "release-2d-web-source"


class TargetProfileTests(unittest.TestCase):
    def test_graphics_profiles_have_a_single_rhi_and_abi(self):
        for target, backend, profile, abi, module in (
            ("web", "WebGL2", WEB, "wasm32", "rhi_webgl2"),
            ("web", "WebGL2", "release-2d-web-static", "wasm32", "rhi_webgl2"),
            ("android", "GLES3", MOBILE, "arm64-v8a", "rhi_gles3"),
            ("android", "Vulkan", MOBILE, "arm64-v8a", "rhi_vulkan"),
            ("windows", "D3D12", WINDOWS, "x64", "rhi_d3d12"),
            ("ios", "Metal", MOBILE, "arm64", "rhi_metal"),
        ):
            with self.subTest(target=target, backend=backend, profile=profile):
                resolved = resolve_feature_profile(target, profile, {"backendType": backend}, backend=backend)
                self.assertEqual([m for m in resolved["enabledModules"] if m.startswith("rhi_")], [module])
                self.assertEqual(resolved["capabilityTable"]["gpuBackend"], backend)
                self.assertEqual(resolved["capabilityTable"]["abis"], [abi])
                if target != "android":
                    self.assertEqual(resolved, resolve_feature_profile(target, profile, {}))
        first = resolve_target_policy("android", "Vulkan")
        first["abis"].clear()
        self.assertEqual(resolve_target_policy("android", "GLES3")["abis"], ["arm64-v8a"])

    def test_no_competing_native_modules_or_source_frontend(self):
        for target, profile, backend, module in (
            ("android", MOBILE, "GLES3", "rhi_webgl2"),
            ("android", MOBILE, "Vulkan", "rhi_gles3"),
            ("ios", MOBILE, None, "rhi_vulkan"),
            ("headless", "headless", None, "rhi_d3d12"),
            ("windows", WINDOWS, None, "dascript_frontend"),
            ("windows", WINDOWS, None, "dascript_interpreter"),
            ("web", WEB, None, "rhi_vulkan"),
        ):
            with self.subTest(target=target, module=module), self.assertRaises(ResolveError) as caught:
                resolve_feature_profile(target, profile, {"extraModules": [module]}, backend=backend)
            self.assertIn(caught.exception.code, ("rhi_module_conflict", "contradictory_feature_switch"))

    def test_cli_conflicts_do_not_touch_prior_output_or_probe_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = root / "nova.project.json"
            out = root / "out"
            out.mkdir()
            (out / "keep").write_bytes(b"prior")
            for target, profile, backend, config, code in (
                ("android", MOBILE, None, {"backend": "GLES3"}, "missing_backend"),
                ("android", MOBILE, "gles3", {}, "unsupported_backend"),
                ("android", MOBILE, "Auto", {}, "unsupported_backend"),
                ("android", MOBILE, "GLES3", {"backendType": "Vulkan"}, "project_target_conflict"),
                ("windows", WINDOWS, "Vulkan", {}, "unsupported_backend"),
                ("windows", WEB, None, {}, "empty_target_profile_intersection"),
                ("ios", "release-2d-web-static", None, {}, "empty_target_profile_intersection"),
                ("ios", MOBILE, None, {"target": "android"}, "project_target_conflict"),
                ("web", WEB, "WebGL2", {"profile": "release-2d-web-static"}, "project_target_conflict"),
                ("web", WEB, "GLES3", {}, "unsupported_backend"),
                ("headless", "headless", "WebGL2", {}, "unsupported_backend"),
            ):
                project.write_text(json.dumps(config), encoding="utf-8")
                args = ["export", "--project", str(root), "--out", str(out), "--profile", profile, "--target", target]
                if backend is not None:
                    args.extend(["--backend", backend])
                stderr = io.StringIO()
                with (self.subTest(target=target, backend=backend, config=config), redirect_stderr(stderr),
                      patch.object(pipeline, "_probe_compiler_version") as probe):
                    self.assertEqual(nova_build.main(args), 2)
                    self.assertEqual(json.loads(stderr.getvalue())["code"], code)
                    probe.assert_not_called()
                    self.assertEqual((out / "keep").read_bytes(), b"prior")
                    self.assertFalse((root / ".nova_staging_out").exists())

    def test_two_android_exports_have_distinct_builds_and_shader_roots(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = _make_sample_project(root / "project", {"gameId": "native_test"})
            ids = set()
            for backend in ("GLES3", "Vulkan"):
                out = root / backend
                with patch.object(pipeline, "_probe_compiler_version") as probe:
                    result = pipeline.run_export_pipeline(
                        project_dir=project, out_dir=out, templates_root=HERE.parents[1] / "templates",
                        target="android", backend=backend, profile=MOBILE, runtime_mode="runtime-2d",
                    )
                probe.assert_not_called()
                ids.add(result["buildId"])
                self.assertFalse(result["delivery"]["compiled"])
                manifest = json.loads((out / "build-manifest.json").read_bytes())
                self.assertEqual(manifest["scriptBackend"], "dascript_nano_aot")
                self.assertIn("staticProgramManifest", manifest)
                self.assertEqual(manifest["cookedBundle"]["profile"], f"android_{backend.lower()}")
                self.assertEqual(list((out / "shaders/android").iterdir()), [out / "shaders/android" / backend])
                self.assertFalse(list(out.rglob("*.das")))
            self.assertEqual(len(ids), 2)

    def test_candidate_outputs_must_be_unused_and_isolated(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = _make_sample_project(root / "project")
            for candidate in (project, root / "out" / "gen", project / "gen", root / ".nova_staging_out/gen"):
                with self.subTest(candidate=candidate), self.assertRaises(pipeline.PipelineError) as caught:
                    pipeline.run_export_pipeline(
                        project_dir=project, out_dir=root / "out", templates_root=HERE.parents[1] / "templates",
                        target="android", backend="GLES3", profile=MOBILE, native_package_dir=candidate,
                    )
                self.assertEqual(caught.exception.stage, "01_validate_config")
                self.assertFalse((root / "out").exists())

    def test_wrong_template_and_incomplete_lock_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "ios").mkdir()
            (root / "ios/template.json").write_text('{"target":"web"}', encoding="utf-8")
            with self.assertRaises(ResolveError) as wrong:
                render_template_dir(templates_root=root, target="ios", staging_dir=root / "stage", variables={})
            self.assertEqual(wrong.exception.code, "template_target_mismatch")
            with self.assertRaises(pipeline.PipelineError) as lock:
                pipeline.run_export_pipeline(project_dir=root, target="web", profile=WEB, out_dir=root / "out",
                                             templates_root=root, toolchain_lock=root / "lock")
            self.assertEqual(lock.exception.code, "invalid_toolchain_lock")

    def test_native_digest_binds_shared_templates(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for folder in ("web", "native", "windows"):
                (root / folder).mkdir()
            original = pipeline._compute_template_fingerprint(root, "windows")
            (root / "native/registration.tmpl").write_bytes(b"reg")
            shared = pipeline._compute_template_fingerprint(root, "windows")
            (root / "web/runtime2d_nano_aot_host.hpp.tmpl").write_bytes(b"host")
            host = pipeline._compute_template_fingerprint(root, "windows")
            self.assertEqual(len({original, shared, host}), 3)

    def test_validate_metal_versions_come_from_verified_lock(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "build-manifest.json"
            pin = "9" * 64
            key = {"target": "ios", "backendType": "Metal", "profile": MOBILE,
                   "abi": "arm64", "configuration": "Release"}
            manifest = {"toolchainTarget": key, "toolchainLockSha256": pin}
            path.write_text(json.dumps(manifest), encoding="utf-8")
            args = ["validate", "--manifest", str(path), "--toolchain-lock", "external.json",
                    "--toolchain-inventory", "current.json", "--toolchain-sha256", pin]
            inventory = {"minimumOS": "15.0.1", "platform": {"msl": "2.4"}}
            with (patch("nova_builder.toolchain_lock.load_inventory", return_value=inventory),
                  patch("nova_builder.toolchain_lock.verify_toolchain_lock", return_value=manifest) as verify,
                  patch.object(nova_build, "validate_manifest", return_value={"ok": True}) as read,
                  redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO())):
                self.assertEqual(nova_build.main(args), 0)
                verify.assert_called_once_with(Path("external.json"), pin, inventory, target="ios",
                                               backend_type="Metal", profile=MOBILE, abi="arm64",
                                               configuration="Release")
                read.assert_called_once_with(path, strict_licenses=False, expected_min_ios=0xF0001,
                                             expected_msl=0x20400)
                self.assertEqual(nova_build.main(args[:-1] + ["0" * 64]), 2)
                self.assertEqual(nova_build.main(args[:-2]), 2)
                inventory["platform"]["msl"] = "2.4.1"
                self.assertEqual(nova_build.main(args), 2)
                self.assertEqual(read.call_count, 1)

    def test_unknown_and_non_string_targets_profiles_backends_fail_closed(self):
        for bad_target in (None, [], {}, 123, "", "unknown_target", "Windows", "WEB"):
            with self.subTest(bad_target=bad_target), self.assertRaises(ResolveError) as err:
                resolve_target_policy(bad_target)  # type: ignore[arg-type]
            self.assertEqual(err.exception.code, "unknown_target")

        for bad_backend in ("", 123, [], {}, "webgl2", "Auto"):
            with self.subTest(bad_backend=bad_backend), self.assertRaises(ResolveError) as err:
                resolve_target_policy("web", bad_backend)  # type: ignore[arg-type]
            self.assertEqual(err.exception.code, "unsupported_backend")

        for bad_profile in (None, [], 123, "", "unknown-profile"):
            with self.subTest(bad_profile=bad_profile), self.assertRaises(ResolveError) as err:
                resolve_feature_profile("web", bad_profile, {})  # type: ignore[arg-type]
            self.assertEqual(err.exception.code, "unknown_profile")

    def test_feature_switches_fail_closed_on_unknown_falsy_and_non_bool(self):
        # Unknown feature switch MUST fail closed even when set to False.
        with self.assertRaises(ResolveError) as err:
            resolve_feature_profile("web", WEB, {"featureSwitches": {"unknownSwitch": False}})
        self.assertEqual(err.exception.code, "unknown_switch")

        # Non-boolean feature switches MUST fail closed instead of truthy/falsy coercion.
        for switch_name, bad_val in (
            ("enableUi", "false"),
            ("enableUi", 1),
            ("enableDebugDraw", 0),
            ("enableRhi", "yes"),
            ("enableJit", "false"),
            ("spine", 1),
            ("compute", "true"),
        ):
            with self.subTest(switch=switch_name, val=bad_val), self.assertRaises(ResolveError) as err:
                resolve_feature_profile("web", "dev-desktop", {"featureSwitches": {switch_name: bad_val}})
            self.assertEqual(err.exception.code, "invalid_feature_switch")

    def test_malformed_project_config_and_deterministic_module_ordering(self):
        for bad_cfg in (
            None,
            [],
            "not-a-dict",
            {"extraModules": "graphics_2d"},
            {"extraModules": [[]]},
            {"featureSwitches": ["enableUi"]},
            {"stripPolicy": "remove"},
            {"stripPolicy": {"DebugDrawGizmo": "ignore_me"}},
            {"scenes": "not-a-list"},
            {"scenes": [{"path": "s.json", "components": [[]]}]},
            {"reflectionTypes": [1, "Transform2D"]},
            {"aotBindings": "single"},
        ):
            with self.subTest(bad_cfg=bad_cfg), self.assertRaises(ResolveError):
                resolve_feature_profile("web", WEB, bad_cfg)  # type: ignore[arg-type]

        # Permuted extraModules and featureSwitches yield identical deterministic enabledModules.
        r1 = resolve_feature_profile(
            "macos", "dev-desktop",
            {
                "extraModules": ["dascript_aot_nano", "dascript_serialized_reader"],
                "featureSwitches": {"compute": True, "spine": True, "enableUi": True},
            },
        )
        r2 = resolve_feature_profile(
            "macos", "dev-desktop",
            {
                "extraModules": ["dascript_serialized_reader", "dascript_aot_nano"],
                "featureSwitches": {"enableUi": True, "spine": True, "compute": True},
            },
        )
        self.assertEqual(r1, r2)
        self.assertEqual(
            json.dumps(r1, sort_keys=True, separators=(",", ":")),
            json.dumps(r2, sort_keys=True, separators=(",", ":")),
        )


if __name__ == "__main__":
    unittest.main()

