"""Regression tests for the QA-01 authoring verifier."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("authoring_verify", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class AuthoringVerificationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.out = self.base / "checks"

    def test_output_can_be_a_sibling_but_not_inside_the_checkout(self):
        root = self.base / "checkout"
        with patch.object(verify, "ROOT", root):
            self.assertEqual(verify.prepare_output(self.out), self.out)
            with self.assertRaises(ValueError):
                verify.prepare_output(root / "checks")
            (self.base / ".git").mkdir()
            with self.assertRaises(ValueError):
                verify.prepare_output(self.out)

    def test_existing_evidence_is_preserved(self):
        self.out.mkdir()
        evidence = self.out / "prior-failure.log"
        evidence.write_bytes(b"keep")
        with self.assertRaises(ValueError):
            verify.prepare_output(self.out)
        self.assertEqual(evidence.read_bytes(), b"keep")

    def publication(self):
        directory = self.out / "bin" / "wasm"
        directory.mkdir(parents=True)
        runner = directory / "nova_qa_runner.js"
        purity = directory / "nova_qa_purity_probe.js"
        for path in (runner, purity):
            path.write_bytes(b"// loader")
            path.with_suffix(".wasm").write_bytes(b"\0asm\1\0\0\0")
        link_map = directory / "nova_qa_runner.map"
        link_map.write_bytes(b"libnova_game.a(test.o)")
        info = {"runnerPath": str(runner), "purityPath": str(purity),
                "linkMapAudit": verify.audit_link_map(link_map)}
        cli = {"ok": True, "publishedDir": str(self.out), "runners": {"wasm": info}}
        manifest = self.out / "qa-build-manifest.json"
        manifest.write_text(json.dumps(cli), encoding="utf-8")
        self.assertEqual(verify.published_wasm_runner(self.out, cli), runner)
        return cli, manifest, info

    def test_cli_and_manifest_must_agree_on_published_paths(self):
        cli, manifest, info = self.publication()
        for fields, key in ((info, "runnerPath"), (info, "purityPath"), (info["linkMapAudit"], "mapPath")):
            with self.subTest(key=key):
                expected = Path(fields[key])
                other = self.base / expected.name
                other.write_bytes(expected.read_bytes())
                fields[key] = str(other)
                with self.assertRaisesRegex(ValueError, "differs from CLI"):
                    verify.published_wasm_runner(self.out, cli)
                manifest.write_text(json.dumps(cli), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "Expected published path"):
                    verify.published_wasm_runner(self.out, cli)
                fields[key] = str(expected)
                manifest.write_text(json.dumps(cli), encoding="utf-8")

    def test_published_files_must_exist_and_map_must_still_pass(self):
        cli, manifest, info = self.publication()
        directory = self.out / "bin" / "wasm"
        for path in [manifest, *directory.iterdir()]:
            with self.subTest(name=path.name):
                payload = path.read_bytes()
                path.unlink()
                with self.assertRaises(FileNotFoundError):
                    verify.published_wasm_runner(self.out, cli)
                path.write_bytes(payload)
        for path in directory.glob("*.wasm"):
            with self.subTest(name=path.name):
                payload = path.read_bytes()
                path.write_bytes(b"invalid")
                with self.assertRaisesRegex(ValueError, "Invalid WASM header"):
                    verify.published_wasm_runner(self.out, cli)
                path.write_bytes(payload)
        link_map = Path(info["linkMapAudit"]["mapPath"])
        link_map.write_bytes(b"libnova_other.a(test.o)")
        with self.assertRaisesRegex(ValueError, "Published link map"):
            verify.published_wasm_runner(self.out, cli)
        link_map.write_bytes(b"libnova_rhi.a(test.o)")
        info["linkMapAudit"] = verify.audit_link_map(link_map)
        manifest.write_text(json.dumps(cli), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Published link map"):
            verify.published_wasm_runner(self.out, cli)

    def test_only_requested_export_failure_counts(self):
        def accepted(stage, code):
            stderr = json.dumps({
                "ok": False, "step": "02_project_export", "code": "project_export_failed",
                "details": {"exitCode": 2, "stderr": json.dumps({"stage": stage, "code": code})},
            })
            return verify.injected_failure(
                2, stderr, self.out, step="02_project_export", code="project_export_failed",
                cause="injected_mid_stage_failure", stage="05_plan_generate",
            )

        self.assertFalse(accepted("01_validate_config", "missing_simulation_mode"))
        self.assertFalse(accepted("04_cook_assets", "injected_mid_stage_failure"))
        self.assertFalse(accepted("05_plan_generate", "unexpected_failure"))
        self.assertTrue(accepted("05_plan_generate", "injected_mid_stage_failure"))
        self.out.mkdir()
        self.assertFalse(accepted("05_plan_generate", "injected_mid_stage_failure"))


if __name__ == "__main__":
    unittest.main()
