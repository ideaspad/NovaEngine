import json
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest

import verify_inputs as check


class FrozenInputs(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.base, self.integration, self.review = (root / name for name in ("base", "integration", "review"))
        self.source = {"tests/diagnostics/verify.py": sha256(b"F:/ninja-win").hexdigest()}
        self.relocated = {"tests/diagnostics/verify.py": sha256(b"F:/tools").hexdigest()}
        rev = sha256(json.dumps(self.relocated, sort_keys=True).encode()).hexdigest()
        self.inputs = dict(source=self.source, relocated=self.relocated, revision=rev,
                           paths={"tests/diagnostics/verify.py": {"F:/ninja-win": "F:/tools"}})
        (self.review / "s/ge/tests/diagnostics").mkdir(parents=True)
        (self.review / "s/ge/tests/diagnostics/verify.py").write_bytes(b"F:/tools")
        self.save(self.review / "inputs.json", self.inputs)
        self.save(self.review / "plan.json", dict(revision=rev, batch_id="case"))
        for folder in (self.base, self.integration):
            (folder / "src/tests/diagnostics").mkdir(parents=True)
            (folder / "src/tests/diagnostics/verify.py").write_bytes(b"F:/ninja-win")
            self.report = dict(ok=True, evidence_errors=[],
                               source_tree=dict(file_count=1, post_run_clean=True, post_run_drift=[],
                                                combined_sha256=check.CLEAN["combined_tree_sha256"](self.source)),
                               runtime2d_integration=dict(enabled=folder == self.integration, skip_chrome=False,
                                                          status="pass"))
            self.save(folder / "clean_build_report.json", self.report)

    def save(self, path, value):
        path.write_text(json.dumps(value), encoding="utf-8")

    def compare(self):
        return check.compare(self.base, self.integration, self.review)

    def test_relocation_is_not_source_drift(self):
        self.assertEqual(self.compare()["relocated_files"], ["tests/diagnostics/verify.py"])

    def test_rejects_diagnostic_or_failed_run(self):
        self.report["runtime2d_integration"]["skip_chrome"] = True
        self.save(self.integration / "clean_build_report.json", self.report)
        self.assertRaisesRegex(ValueError, "mode", self.compare)
        self.report["runtime2d_integration"]["skip_chrome"] = False
        self.report["ok"] = False
        self.save(self.integration / "clean_build_report.json", self.report)
        self.assertRaisesRegex(ValueError, "failed", self.compare)

    def test_rechecks_content_even_if_reports_match(self):
        for path in (self.base / "src/tests/diagnostics/verify.py", self.integration / "src/tests/diagnostics/verify.py",
                     self.review / "s/ge/tests/diagnostics/verify.py"):
            with self.subTest(path=path):
                before = path.read_bytes()
                path.write_bytes(b"changed")
                self.assertRaisesRegex(ValueError, "changed", self.compare)
                path.write_bytes(before)

    def test_rejects_other_source_and_wrong_relocation(self):
        self.save(self.review / "inputs.json", dict(self.inputs, source=self.relocated))
        self.assertRaisesRegex(ValueError, "different source", self.compare)
        self.save(self.review / "inputs.json", dict(self.inputs, paths={}))
        self.assertRaisesRegex(ValueError, "unreported", self.compare)
        self.inputs["paths"]["tests/diagnostics/verify.py"]["F:/ninja-win"] = "Z:/different"
        self.save(self.review / "inputs.json", self.inputs)
        self.assertRaisesRegex(ValueError, "does not explain", self.compare)

    def test_rejects_non_tool_substitutions(self):
        for old, new in (("ninja-win", "F:/tools"), ("F:/ninja-win", "relative"),
                         ("F:/ninja-win", "F:/tools\\npass")):
            with self.subTest(old=old, new=new):
                self.inputs["paths"]["tests/diagnostics/verify.py"] = {old: new}
                self.save(self.review / "inputs.json", self.inputs)
                self.assertRaisesRegex(ValueError, "unexpected tool", self.compare)
