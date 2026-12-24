import json
import os
from pathlib import Path
import stat
import subprocess
import sys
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
        self.assertEqual("阻塞", full["recorded_status"])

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

    def _write_summary(self, summary):
        (self.root / "budget_audit.json").write_text(json.dumps(summary), encoding="utf-8")

    def test_fail_closed_on_nan_infinity_and_duplicate_json_keys(self):
        self.stages.write_text('{"batch":"one","revision":"' + "1" * 64 + '","codes":{},"stats":{},"replay":NaN,"parity":0}',
                               encoding="utf-8")
        with self.assertRaises(ValueError):
            audit.report(self.stages, self.root)

        self.stages.write_text(json.dumps(self.stage), encoding="utf-8")
        (self.root / "budget_audit.json").write_text(
            '{"evidence_files":{"vendor-lock.json":"' + "2" * 64 + '"},'
            '"results":[{"name":"blind","status":"pass"}],'
            '"gates":{"product_release_gate":"blocked","product_release_gate":"approved","release_blocker_count":18}}',
            encoding="utf-8",
        )
        with self.assertRaises(ValueError):
            audit.report(self.stages, self.root)

        (self.root / "budget_audit.json").write_text(
            '{"evidence_files":{"vendor-lock.json":"' + "2" * 64 + '"},'
            '"results":[{"name":"blind","status":"pass"}],'
            '"gates":{"product_release_gate":"blocked","release_blocker_count":Infinity}}',
            encoding="utf-8",
        )
        with self.assertRaises(ValueError):
            audit.report(self.stages, self.root)

    def test_never_mask_blocked_gates_or_accept_premature_approval(self):
        base_summary = dict(
            evidence_files={"vendor-lock.json": "2" * 64},
            results=[dict(name="blind", status="pass")],
        )
        bad_gates = [
            dict(product_release_gate="approved", release_blocker_count=0),
            dict(product_release_gate="approved", release_blocker_count=18),
            dict(product_release_gate="blocked", release_blocker_count=0),
            dict(product_release_gate="blocked", release_blocker_count=-1),
            dict(product_release_gate="blocked", release_blocker_count=True),
            dict(product_release_gate="fail", release_blocker_count=1),
            dict(product_release_gate="pass", release_blocker_count=0),
            dict(product_release_gate="blocked", release_blocker_count=2, release_blockers=["only-one"]),
            dict(product_release_gate="blocked", release_blocker_count=1, engineering_regression_gate="fail"),
        ]
        for gates in bad_gates:
            with self.subTest(gates=gates):
                self._write_summary(dict(base_summary, gates=gates))
                with self.assertRaises(ValueError):
                    self.run_review()

        # Top-level gate/status contradicting gates object must fail closed.
        self._write_summary(dict(
            base_summary,
            product_release_gate="approved",
            gates=dict(product_release_gate="blocked", release_blocker_count=18),
        ))
        with self.assertRaises(ValueError):
            self.run_review()

    def test_reject_failing_or_duplicate_suite_results_and_bad_archive_hashes(self):
        # Failing suite agreeing between archive and stages must still fail closed.
        self._write_summary(dict(
            evidence_files={"vendor-lock.json": "2" * 64},
            results=[dict(name="blind", status="fail")],
            gates=dict(product_release_gate="blocked", release_blocker_count=18),
        ))
        with patch.dict(self.stage, {"stats": {"blind": "fail"}}):
            with self.assertRaises(ValueError):
                self.run_review()

        # Duplicate suite result hiding an earlier fail behind a later pass must fail closed.
        self._write_summary(dict(
            evidence_files={"vendor-lock.json": "2" * 64},
            results=[dict(name="blind", status="fail"), dict(name="blind", status="pass")],
            gates=dict(product_release_gate="blocked", release_blocker_count=18),
        ))
        with self.assertRaises(ValueError):
            self.run_review()

        # Non-64-hex vendor_sha256 in archive summary must fail closed.
        self._write_summary(dict(
            evidence_files={"vendor-lock.json": "not-a-sha256"},
            results=[dict(name="blind", status="pass")],
            gates=dict(product_release_gate="blocked", release_blocker_count=18),
        ))
        with self.assertRaises(ValueError):
            self.run_review()

    def test_strict_matrix_grade_validation_rejects_invalid_or_inflated_grades(self):
        pr_src = (audit.ROOT / "docs/engineering/PRODUCTION_READINESS.md").read_text(encoding="utf-8")
        r32_src = (audit.ROOT / "reports/r32-domains.md").read_text(encoding="utf-8")

        def build_matrix_root(pr_text, r32_text=r32_src):
            sub = tempfile.TemporaryDirectory()
            self.addCleanup(sub.cleanup)
            fake = Path(sub.name)
            (fake / "docs/engineering").mkdir(parents=True)
            (fake / "reports").mkdir(parents=True)
            (fake / "docs/engineering/PRODUCTION_READINESS.md").write_text(pr_text, encoding="utf-8")
            (fake / "reports/r32-domains.md").write_text(r32_text, encoding="utf-8")
            return fake

        cases = [
            ("invalid_level", pr_src.replace("| 01 | Foundation | L3 |", "| 01 | Foundation | L6 |", 1)),
            ("l3_without_formal_integration",
             pr_src.replace("| 01 | Foundation | L3 | 正式接入 |", "| 01 | Foundation | L3 | 部分接入 |", 1)),
            ("premature_ready_on_l3",
             pr_src.replace("| 01 | Foundation | L3 | 正式接入 | 待验 |", "| 01 | Foundation | L3 | 正式接入 | 就绪 |", 1)),
            ("blocked_l4_contradiction",
             pr_src.replace("| 24 | AI-Probe | L3 | 正式接入 | 阻塞 |", "| 24 | AI-Probe | L4 | 正式接入 | 阻塞 |", 1)),
            ("unknown_domain_row",
             pr_src + "\n| 99 | Rogue | L3 | 正式接入 | 待验 | X-01 | gap | [e](a) |\n"),
            ("truncated_row",
             pr_src.replace("| 01 | Foundation | L3 | 正式接入 | 待验 | SUST-01 |", "| 01 | Foundation | L3", 1)),
        ]
        for name, bad_pr in cases:
            with self.subTest(case=name):
                with self.assertRaises(ValueError):
                    audit.matrix(build_matrix_root(bad_pr))

    def test_strict_review_schema_rejects_inflation_unknown_domain_empty_path_and_traversal(self):
        # Grade-inflation extra keys in review entry must be rejected.
        inflated = self.reference("Metal")
        inflated["recorded_level"] = "L4"
        with self.assertRaises(ValueError):
            self.run_review(inflated)

        # Archived domain 17 and unknown domain 99 must be rejected.
        for bad_domain in ("17", "99", 1):
            with self.subTest(domain=bad_domain):
                row = self.reference("Metal")
                row["domain"] = bad_domain
                with self.assertRaises(ValueError):
                    self.run_review(row)

        # Absolute path even when inside self.root must be rejected.
        abs_ref = self.reference("Metal")
        abs_ref["evidence"]["path"] = str((self.root / "evidence").resolve())
        with self.assertRaises(ValueError):
            self.run_review(abs_ref)

        # Traversal path must be rejected.
        trav_ref = self.reference("Metal")
        trav_ref["evidence"]["path"] = "../evidence"
        with self.assertRaises(ValueError):
            self.run_review(trav_ref)

        # Empty reviews string must fail closed, never silently skip reviews.
        self.stages.write_text(json.dumps(self.stage), encoding="utf-8")
        with self.assertRaises(ValueError):
            audit.report(self.stages, self.root, "")

        # Symlinked evidence file must be rejected.
        sym_ref = self.reference("Metal")
        real_lstat = os.lstat

        def fake_lstat(path, *args, **kwargs):
            st = real_lstat(path, *args, **kwargs)
            if Path(path).name == "evidence":
                return os.stat_result((stat.S_IFLNK | 0o777, *st[1:]))
            return st

        with patch("domain_readiness.os.lstat", side_effect=fake_lstat):
            with self.assertRaises(ValueError):
                self.run_review(sym_ref)

        # On Windows, NTFS directory junction in evidence path must also be rejected.
        if sys.platform == "win32":
            outside = tempfile.TemporaryDirectory()
            self.addCleanup(outside.cleanup)
            outside_file = Path(outside.name) / "ev.md"
            outside_file.write_text("external evidence", encoding="utf-8")
            junc = self.root / "junc_dir"
            subprocess.run(["cmd", "/c", "mklink", "/J", str(junc), outside.name],
                           check=True, capture_output=True)
            self.addCleanup(lambda: junc.rmdir() if junc.exists() else None)
            jref = self.reference("Metal")
            jref["evidence"] = dict(path="junc_dir/ev.md", sha256=audit.checksum(outside_file))
            with self.assertRaises(ValueError):
                self.run_review(jref)


if __name__ == "__main__":
    unittest.main()
