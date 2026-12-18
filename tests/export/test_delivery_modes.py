"""Lightweight CLI regressions for ADR-0026 graphics profiles and ADR-0020 retired targets."""
from __future__ import annotations

import io
import json
import runpy
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
BUILDER = HERE.parents[1] / "tools/project_builder"
cli = runpy.run_path(str(BUILDER / "nova_build.py"))["main"]
fixture = runpy.run_path(str(HERE / "verify.py"))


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

    def export(self, target: str, profile: str, output: Path, *flags: str) -> tuple[int, dict]:
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            status = cli(["export", "--project", str(self.project), "--target", target,
                          "--profile", profile, "--out", str(output), *flags])
        return status, json.loads((stderr if status else stdout).getvalue())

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


if __name__ == "__main__":
    unittest.main()
