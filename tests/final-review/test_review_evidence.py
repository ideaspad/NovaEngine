"""Synthetic receipts check identity, coverage and admission only. No product approval."""
import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

import review_evidence as review
import verify


class ReviewEvidenceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.eng, self.packet, self.out = (self.root / n for n in ("engineering", "input", "observations"))
        self.eng.mkdir()
        self.packet.mkdir()
        self.artifact = self.root / "synthetic.web"
        self.artifact.write_bytes(b"synthetic web package")
        self.summary = dict(revision="a" * 64, batch_id="c26-test", tier="release")
        verify.save(self.eng / "budget_audit.json", self.summary)
        self.identity = dict(revision=self.summary["revision"], batch_id=self.summary["batch_id"],
                             artifact_sha256=verify.digest(self.artifact),
                             budget_audit_sha256=verify.digest(self.eng / "budget_audit.json"))
        self.required = [(None, metric) for metric in verify.PRODUCT_REQUIREMENTS]
        self.required += [(r["host"], r["metric"]) for r in verify.hardware_gaps()]
        self.records = [dict(**self.identity, host=host, metric=metric, samples={"counter": [0, 1.5]})
                        for host, metric in self.required]
        self.receipt = dict(**self.identity, schema="nova-web-review/1", producer="tester", reviewer="second")
        self.write_packet()

    def write_packet(self):
        sources = []
        for row in self.records:
            temp = self.packet / "current.json"
            verify.save(temp, row)
            digest = verify.digest(temp)
            sources.append(digest)
            temp.replace(self.packet / f"{digest}.json")
        verify.save(self.packet / "receipt.json", dict(self.receipt, sources=sources))

    def collect(self):
        return review.collect(self.eng, self.summary, self.required, self.artifact, self.packet, self.out)

    def replay(self):
        return review.collect(self.eng, self.summary, self.required, self.artifact, self.out)

    def test_archive_is_detached_recomputed_and_never_grants_approval(self):
        result = self.collect()
        self.assertEqual(len(result["observations"]), 17)
        self.assertEqual(result["product_release_gate"], "blocked")
        self.assertFalse(result["releaseAccepted"] or result["n04Accepted"])
        self.assertEqual(result, self.replay())
        with self.assertRaises(FileExistsError):
            self.collect()
        path = self.out / (result["observations"][0]["source_sha256"] + ".json")
        raw = path.read_bytes()
        path.write_bytes(raw + b" ")
        with self.assertRaisesRegex(ValueError, "digest"):
            self.replay()
        path.write_bytes(raw)
        self.assertEqual(self.replay(), result)
        verify.save(self.out / "review.json", dict(result, releaseAccepted=True))
        with self.assertRaisesRegex(ValueError, "summary"):
            self.replay()

    def test_fail_closed_partial_duplicate_mixed_or_label_only(self):
        for field, value in (("batch_id", "old"), ("artifact_sha256", "b" * 64), ("revision", "other"),
                             ("samples", {"fps": ["PASS"]}), ("samples", {"fps": [True]}),
                             ("samples", {}), ("samples", {"fps": []}), ("samples", "PASS"),
                             ("host", "Desktop browser")):
            with self.subTest(field=field, value=value):
                old = self.records[-1][field]
                self.records[-1][field] = value
                self.write_packet()
                with self.assertRaises(ValueError):
                    self.collect()
                self.records[-1][field] = old
        self.records.pop()
        self.write_packet()
        with self.assertRaises(ValueError):
            self.collect()
        self.assertFalse(self.out.exists())

    def test_approval_field_alias_and_incomplete_or_replaced_files(self):
        self.receipt["status"] = "approved"
        self.write_packet()
        with self.assertRaises(ValueError):
            self.collect()
        self.receipt.pop("status")
        self.receipt["reviewer"] = " TESTER "
        self.write_packet()
        with self.assertRaises(ValueError):
            self.collect()
        self.receipt["reviewer"] = "independent"
        self.write_packet()
        self.summary["tier"] = "nightly"
        with self.assertRaises(ValueError):
            self.collect()
        self.summary["tier"] = "release"
        self.collect()
        self.artifact.write_bytes(b"new package")
        with self.assertRaises(ValueError):
            self.replay()
        self.artifact.write_bytes(b"synthetic web package")
        verify.save(self.eng / "budget_audit.json", dict(self.summary, drift=True))
        with self.assertRaises(ValueError):
            self.replay()

    def test_cli_composes_engineering_readback_and_receipts(self):
        base = ["verify", "--verify-archive", str(self.eng), "--web-artifact", str(self.artifact)]
        create = [*base, "--review-evidence", str(self.packet), "--review-output", str(self.out)]
        read = [*base, "--review-archive", str(self.out)]
        with mock.patch.object(verify, "verify_archive_readback", return_value=self.summary) as run, \
                contextlib.redirect_stdout(io.StringIO()) as stdout, contextlib.redirect_stderr(io.StringIO()):
            for args in (create, read):
                with mock.patch.object(sys, "argv", args):
                    self.assertEqual(verify.main(), 0)
            self.assertEqual(run.call_count, 2)
            self.assertIn("product_release_gate=BLOCKED", stdout.getvalue())
            run.side_effect = ValueError("bad batch")
            with mock.patch.object(sys, "argv", read):
                self.assertEqual(verify.main(), 1)
            with mock.patch.object(sys, "argv", [*read, "--gate-mode", "release"]):
                with self.assertRaises(SystemExit):
                    verify.main()
