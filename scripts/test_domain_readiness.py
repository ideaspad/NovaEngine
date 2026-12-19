import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import domain_readiness as audit


class DomainReadinessTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.stages = self.root / "stages.json"
        self.reviews = self.root / "reviews.json"
        self.batch = dict(batch_id="one", revision="1" * 64, verified=1)
        self.codes = dict.fromkeys("archive base docs engineering integration inventory perf scripts".split(), 0)
        self.stage = dict(batch="one", revision=self.batch["revision"], codes=self.codes,
                          stats={"blind": "pass"}, replay=0, parity=0)
        summary = dict(evidence_files={"vendor-lock.json": "2" * 64},
                       results=[dict(name="blind", status="pass")],
                       gates=dict(product_release_gate="blocked", release_blocker_count=18))
        (self.root / "budget_audit.json").write_text(json.dumps(summary), encoding="utf-8")
        reader = patch.object(audit.runpy, "run_path", return_value={
            "verify_archive_readback": lambda archive: self.batch.copy(),
        })
        reader.start()
        self.addCleanup(reader.stop)

    def run_review(self, *records):
        self.stages.write_text(json.dumps(self.stage), encoding="utf-8")
        self.reviews.write_text(json.dumps(records), encoding="utf-8")
        return audit.report(self.stages, self.root, self.reviews)

    def reference(self, host):
        row = dict(domain="24", task="PILOT-03", host=host, batch_id="one",
                   revision=self.batch["revision"], vendor_sha256="2" * 64,
                   author="tester", reviewer="reviewer")
        for field in ("artifact", "evidence"):
            path = self.root / field
            path.write_text(field, encoding="utf-8")
            row[field] = dict(path=field, sha256=audit.checksum(path))
        return row

    def test_coverage_is_never_product_approval(self):
        data = self.run_review()
        self.assertEqual(25, len(data["domains"]))
        self.assertNotIn("17", data["domains"])
        probe = data["domains"]["24"]
        self.assertEqual("PILOT-03", probe["task"])
        self.assertEqual(dict(probe08_gpu="not_run", blind="pass"), probe["engineering"])
        self.assertEqual(list(audit.HOSTS), probe["missing_hosts"])
        self.assertEqual("blocked", data["archive_gates"]["product_release_gate"])

    def test_host_reference_does_not_replace_independent_author_review(self):
        refs = [self.reference(host) for host in audit.HOSTS]
        partial = self.run_review(*refs[:-1])["domains"]["24"]
        self.assertEqual(["WebGL2-iOS"], partial["missing_hosts"])
        full = self.run_review(*refs)["domains"]["24"]
        self.assertFalse(full["missing_hosts"])
        self.assertIn("BLIND-03", str(full["review_required"]))
        self.assertEqual(audit.matrix()["24"]["recorded_level"], full["recorded_level"])

    def test_reject_wrong_batch_summary_or_incomplete_stage(self):
        for field, value in [("batch", "other"), ("revision", ""), ("stats", {}),
                             ("parity", False), ("replay", 1), ("codes", {})]:
            with self.subTest(field=field), patch.dict(self.stage, {field: value}):
                with self.assertRaises(ValueError):
                    self.run_review()

    def test_reject_mixed_records(self):
        for field, value in [("batch_id", "other"), ("revision", "x"), ("vendor_sha256", "x"),
                             ("host", "simulator"), ("reviewer", " TESTER "), ("task", "SUST-01")]:
            with self.subTest(field=field):
                ref = self.reference("Metal")
                ref[field] = value
                with self.assertRaises(ValueError):
                    self.run_review(ref)

    def test_reject_changed_or_missing_file_and_mixed_web_packages(self):
        ref = self.reference("WebGL2-desktop")
        for content in (b"changed", b""):
            (self.root / "evidence").write_bytes(content)
            with self.assertRaises(ValueError):
                self.run_review(ref)
        other = self.reference("WebGL2-iOS")
        package = self.root / "other"
        package.write_bytes(b"different build")
        other["artifact"] = dict(path=package.name, sha256=audit.checksum(package))
        with self.assertRaisesRegex(ValueError, "mixed artifacts"):
            self.run_review(ref, other)
        with self.assertRaisesRegex(ValueError, "duplicate review"):
            self.run_review(ref, ref)

    def test_reader_failure_does_not_fall_back_to_summary(self):
        def failed(_):
            raise ValueError("invalid log")

        with patch.object(audit.runpy, "run_path", return_value={"verify_archive_readback": failed}):
            with self.assertRaisesRegex(ValueError, "invalid log"):
                self.run_review()


if __name__ == "__main__":
    unittest.main()
