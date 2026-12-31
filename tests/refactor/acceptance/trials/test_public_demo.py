"""Check the public calibration exercise without opening a model or GPU."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import public_demo


class PublicDemo(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()

    def test_prompt_variants_have_identical_inputs_and_permissions(self):
        for n in range(1, 13):
            snapshots = []
            for name in public_demo.PROMPTS:
                folder = self.root / (name + str(n))
                folder.mkdir()
                item = public_demo.Reader(name).prepare(n, folder, 123)
                project = item.pop("project")
                self.assertEqual(item.pop("prompt"), public_demo.PROMPTS[name])
                snapshots.append((item, (project / "label.txt").read_bytes()))
                self.assertEqual(item["read"], ["label.txt"])
                self.assertEqual(item["write"], [])
                self.assertEqual(item["capabilities"], [])
            self.assertEqual(snapshots[0], snapshots[1])

    def test_wrong_value_and_wrong_receipts_are_separate_failures(self):
        source = public_demo.Reader("short")
        read = dict(action="read", ok=True, receipt=dict(data=dict(text="shelf 6 has 36 tickets.\n")))
        result = dict(status="done", summary="36", evidence=["r1"], steps=[read])
        self.assertTrue(source.judge(6, None, result)["passed"])
        for diff in (dict(summary="1票"), dict(evidence=["r88"]), dict(evidence=[]),
                     dict(summary="6"), dict(steps=[dict(read, ok=False)])):
            verdict = source.judge(6, None, result | diff)
            self.assertFalse(verdict["passed"])
            self.assertTrue(verdict["wrong_success"])
        self.assertFalse(source.judge(6, None, result | dict(status="decline"))["wrong_success"])

    def test_read_only_verification_stops_before_an_unpinned_archive(self):
        root = self.root / "study"
        root.mkdir()
        (root / "summary.json").write_bytes(b"{}")
        with patch.object(public_demo.model, "Server") as server:
            with self.assertRaises(ValueError):
                public_demo.verify(self.root, "short", "a" * 64)
            server.assert_not_called()
        self.assertEqual({p.name for p in root.iterdir()}, {"summary.json"})

    def test_cross_check_rejects_lossy_comparisons(self):
        original = {"arms": {"plus": {"passed": 1}}}
        self.assertTrue(public_demo._contained(original, original | {"extra": "ok"}))
        for count in (True, 1.0, 0, "1"):
            self.assertFalse(public_demo._contained(original, {"arms": {"plus": {"passed": count}}}))
        self.assertFalse(public_demo._contained(original, {"arms": {}}))


if __name__ == "__main__":
    unittest.main()
