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
