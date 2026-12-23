"""Delivery metadata and signed template checks. No C++ toolchain is invoked."""

import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder import pipeline
from nova_builder.manifest import generate_release_checklist, validate_manifest
from nova_builder.profiles import PLATFORM_POLICIES, FEATURE_PROFILES


class DeliveryTests(unittest.TestCase):
    def test_explicit_builder_checkout_precedes_other_pythonpath_entries(self):
        with tempfile.TemporaryDirectory() as tmp:
            other = Path(tmp) / "nova_builder"
            other.mkdir()
            # An older SDK on PYTHONPATH lacks the current builder modules.
            (other / "__init__.py").write_text("", encoding="utf-8")
            env = dict(os.environ, PYTHONPATH=os.pathsep.join((tmp, str(HERE))))
            for cli in ("nova_build.py", "build_native.py", "n04_evidence.py", "../asset_baker/baker.py"):
                with self.subTest(cli=cli):
                    proc = subprocess.run([sys.executable, "-B", "-P", str(HERE / cli), "--help"],
                                          cwd=tmp, env=env, capture_output=True, timeout=90)
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    self.assertIn(b"--help", proc.stdout)

    def test_retired_modes_rejected_by_cli_and_project_without_replacing_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = root / "nova.project.json"
            published = root / "published"
            published.mkdir()
            marker = published / "prior.pak"
            marker.write_bytes(b"previous build")
            for mode in ("static", "full-2d"):
                for source in ("cli", "project", "project_with_cli_override"):
                    with self.subTest(mode=mode, source=source):
                        config = {"projectName": "Fixture"}
                        args = ["export", "--target", "web", "--project", str(root),
                                "--profile", "release-2d-web-static", "--out", str(published)]
                        if source == "cli":
                            args.extend(["--runtime-mode", mode])
                        else:
                            config["runtimeMode"] = mode
                            if source == "project_with_cli_override":
                                args.extend(["--runtime-mode", "runtime-2d"])
                        manifest.write_text(json.dumps(config), encoding="utf-8")
                        with patch("sys.stderr", new_callable=io.StringIO) as errors:
                            self.assertEqual(nova_build.main(args), 2)
                        self.assertEqual(json.loads(errors.getvalue())["code"], "retired_runtime_mode")
                        self.assertEqual(list(published.iterdir()), [marker])
                        self.assertEqual(marker.read_bytes(), b"previous build")

    def test_compiled_description_is_not_execution_evidence(self):
        delivery = pipeline._describe_delivery("web", "demo.wasm", runtime_mode="runtime-2d")
        self.assertEqual(delivery["entryPoint"], "demo.wasm")
        self.assertEqual(delivery["kind"], "web_wasm")
        self.assertTrue(delivery["compiled"])
        self.assertEqual(delivery["renderBackend"], "WebGL2")
        self.assertEqual(delivery["execution"], "not_run")
        self.assertEqual(delivery["gameplay"], "runtime_2d_generic")
        self.assertFalse(delivery["dynamicScriptSupported"])
        self.assertFalse(delivery["browserExecuted"])
        self.assertFalse(delivery["physicalDeviceExecuted"])
        self.assertIsNone(delivery["templatePayload"])

    def test_unsupported_compile_requests_leave_staging_untouched(self):
        requests = [(target, next(name for name, spec in FEATURE_PROFILES.items() if target in spec["supportedTargets"]),
                     "unsupported_compile_target")
                    for target in PLATFORM_POLICIES if target != "web"]
        requests.extend([
            ("windows", "release-2d-web-static", "empty_target_profile_intersection"),
            ("minigame_wx", "release-2d-web-static", "retired_target_adr0020"),
            ("minigame_tt", "release-2d-web-static", "retired_target_adr0020"),
            ("web", "release-2d-minigame-static", "retired_profile_adr0020"),
        ])
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            # No project or signing file required to reject an unsupported request.
            with patch.object(pipeline, "_default_toolchain_env") as probe:
                for target, profile, reason in requests:
                    with self.subTest(target=target, profile=profile), self.assertRaises(pipeline.PipelineError) as caught:
                        pipeline.run_export_pipeline(
                            project_dir=root / "missing", templates_root=root / "templates",
                            signing_key_path=root / "missing-key", target=target, profile=profile,
                            backend="GLES3" if target == "android" else None,
                            out_dir=root / "new-directory" / "dist", compile_native=True,
                        )
                    self.assertEqual((caught.exception.stage, caught.exception.code), ("01_validate_config", reason))
                    if reason != "retired_profile_adr0020":
                        self.assertEqual(caught.exception.details["target"], target)
                probe.assert_not_called()
            self.assertEqual(list(root.iterdir()), [])

    def test_signed_template_policy_cannot_be_mistaken_for_a_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            project = root / "project"
            project.mkdir()
            files = {
                "main.das": "options gen2\ndef on_step(var ctx: Runtime2DStepCtx) {}\n",
                "layout.rml": "<rml><body>Demo</body></rml>",
                "style.rcss": "body { display: block; }",
            }
            for name, data in files.items():
                (project / name).write_text(data, encoding="utf-8")
            config = {
                "projectName": "Demo",
                "gameId": "demo",
                "simulationMode": "script-driven",
                "entryScript": "main.das",
                "requiredProjectFiles": list(files),
            }
            (project / "nova.project.json").write_text(json.dumps(config), encoding="utf-8")
            key = root / "test-key.json"
            key.write_text(json.dumps({"seedHex": bytes(range(32)).hex()}), encoding="utf-8")
            with (patch.object(pipeline, "_probe_compiler_version", return_value="not_probed"),
                  patch.object(pipeline, "_default_toolchain_env", return_value={})):
                result = pipeline.run_export_pipeline(
                    project_dir=project, templates_root=HERE.parents[1] / "templates",
                    target="web", profile="release-2d-web-source", out_dir=root / "web",
                    signing_key_path=key,
                )
            path = Path(result["manifestPath"])
            manifest = json.loads(path.read_bytes())
            self.assertTrue(validate_manifest(path)["signatureVerified"])
            self.assertEqual(result["delivery"], manifest["delivery"])
            self.assertEqual(manifest["capabilityTableScope"], "profile_policy")
            self.assertTrue(manifest["capabilityTable"]["dynamicScriptAllowed"])
            self.assertEqual(manifest["linkMapSymbols"], [])
            self.assertEqual(manifest["linkMapEvidence"], "not_collected")
            self.assertEqual(manifest["smokeResult"]["status"], "not_run")
            self.assertIsNone(manifest["delivery"]["templatePayload"])
            self.assertFalse(manifest["delivery"]["compiled"])
            self.assertFalse((root / "web" / "demo.wasm").exists())
            self.assertTrue((root / "web" / "shaders" / "web" / "WebGL2" / "pso_prewarm.json").is_file())
            self.assertTrue((root / "web" / "content" / "cooked" / "cooked_manifest.json").is_file())
            self.assertIsNone(manifest["delivery"]["renderBackend"])
            self.assertFalse(manifest["delivery"]["dynamicScriptSupported"])
            readiness = generate_release_checklist([path])["targets"][0]
            self.assertFalse(readiness["approved"])
            self.assertIn("runnable_artifact_missing", readiness["blockers"])
            self.assertIn("browser_not_run", readiness["blockers"])
            self.assertIn("link_map_not_verified", readiness["blockers"])
            manifest["delivery"]["compiled"] = True
            path.write_text(json.dumps(manifest), encoding="utf-8")
            self.assertFalse(validate_manifest(path)["ok"])
