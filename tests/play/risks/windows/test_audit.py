"""Fast PLRISK-01 checks. No build, process start or device reservation."""
import importlib.util
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("risk_audit", Path(__file__).with_name("audit.py"))
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.root = Path("offline")
        self.selection = dict(kind="selected", runtime=str(self.root / "runtime/shared/Microsoft.NETCore.App/10.0.16"),
                              version="B", reason="attempt_write", module="beef")
        self.frame = dict(kind="frame", allowed=[False, False, False, True], elapsedMs=50, peakBytes=1_000_000)

    def verify(self, *frames):
        with patch.object(audit, "digest", return_value="beef"):
            audit.check_frame("keep", [self.selection, *frames], "B", "attempt_write", self.root)

    def test_plan_distinguishes_abort_from_committed(self):
        plan = list(audit.plan())
        cases = {name: (kinds, version, reason) for name, kinds, version, reason in plan}
        self.assertEqual(len(plan), len(cases))
        self.assertEqual(cases["denied.keep"], (["reject.before", "reject.after", "selected", "frame"],
                                               "B", "attempt_write"))
        self.assertEqual(cases["busy.keep"], (["attempt.before", "reject.before", "selected", "frame"],
                                             "B", "attempt_write"))
        self.assertEqual(cases["confirmed.before.keep"][1:], ("B", "unconfirmed"))
        self.assertEqual(cases["confirmed.after.offline"][1:], ("C", None))
        self.assertEqual(cases["race.old"][2], "stale_health")

    def test_valid_rule(self):
        self.verify(self.frame)

    def test_unchanged_label_different_rule(self):
        for decisions in ([False, True, True, True], [False, False, True, True], [0, 0, 0, 1]):
            with self.subTest(decisions=decisions), self.assertRaisesRegex(AssertionError, "rule"):
                self.verify(self.frame, dict(self.frame, allowed=decisions))

    def test_no_business_frame(self):
        with self.assertRaisesRegex(AssertionError, "rule"):
            self.verify()

    def test_wrong_digest(self):
        self.selection.update(module="cafe")
        with self.assertRaisesRegex(AssertionError, "module"):
            self.verify(self.frame)

    def test_external_runtime(self):
        self.selection.update(runtime="developer")
        with self.assertRaisesRegex(AssertionError, "external runtime"):
            self.verify(self.frame)

    def test_wrong_failure_stage(self):
        self.selection.update(reason="candidate_changed")
        with self.assertRaisesRegex(AssertionError, "selection"):
            self.verify(self.frame)


if "NOVA_PLRISK01_RUN" in os.environ:
    class RecordedTests(unittest.TestCase):
        """Check a real transcript supplied by an independent receiver. Never edit its files."""

        def test_reject_altered_history(self):
            root = Path(os.environ["NOVA_PLRISK01_RUN"]).resolve(strict=True)
            report = root / "result.json"
            self.assertEqual(audit.digest(report), os.environ["NOVA_PLRISK01_PIN"])
            self.assertEqual(audit.verify(root), audit.read(report))
            hashes = {v: audit.digest(audit.package(root, v) / "manifest.json") for v in audit.RESULTS}
            lines = (root / "events.jsonl").read_bytes().splitlines()
            for tag, kind, field, bad in (
                ("B.offline", "start", "source", True),
                ("B.running", "frame", "allowed", [False, False, True, True]),
                ("missing.keep", "selected", "module", "0" * 64),
                ("changed.keep", "selected", "version", "A"),
                ("denied.keep", "selected", "reason", "unconfirmed"),
                ("busy.keep", "reject.before", "journal", None),
                ("busy.release", "reject.after", "journal", None),
                ("race.old", "error", "reason", "accepted"),
                ("race.keep", "selected", "attempt", "foreign"),
                ("attempt.after.cut", "exit", "status", 0),
                ("confirmed.before.keep", "selected", "version", "C"),
                ("confirmed.after.offline", "selected", "version", "B"),
                ("confirmed.after.previous", "frame", "pid", 0),
            ):
                with self.subTest(tag=tag):
                    events = [json.loads(line) for line in lines]
                    row = next(e.get("row", e) for e in events
                               if e.get("tag") == tag and e.get("row", {}).get("kind", e["action"]) == kind)
                    self.assertNotEqual(row[field], bad)
                    row[field] = bad
                    with self.assertRaises(AssertionError):
                        audit.replay(events, root, hashes)


if __name__ == "__main__":
    unittest.main()
