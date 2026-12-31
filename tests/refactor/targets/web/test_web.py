"""Mutation tests on an actual browser receipt. Run with --out DIR --pin SHA256."""
import argparse
import copy
import json
from pathlib import Path
import unittest

from verify import check_reports, verify


class Replay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.result = verify(cls.out, cls.pin)
        cls.events = [json.loads(line) for line in (cls.out / "events.jsonl").read_text(encoding="utf-8").splitlines()]
        cls.manifests = {item["manifest"]["version"]: item["manifest"] for item in cls.events
                         if item["action"] == "issued"}

    def test_pin(self):
        with self.assertRaisesRegex(AssertionError, "event pin"):
            verify(self.out, "0" * 64)

    def test_fresh_instances(self):
        self.assertEqual((self.result["instances"], self.result["frames"]), (9, 10))
        self.assertEqual(self.result["android"], "unmeasured")
        self.assertEqual(self.result["ios"], "unmeasured")

    def rejected(self, edit, expected):
        events = copy.deepcopy(self.events)
        indexed = {row["report"]["event"]: row["report"] for row in events if row["action"] == "browser"}
        edit(indexed)
        with self.assertRaisesRegex(AssertionError, expected):
            check_reports(events, self.manifests, events[2], events[10]["files"])

    def test_stale_result(self):
        self.rejected(lambda r: r["disconnect"]["receipt"]["result"].update(allowed=[False, True, True, True]),
                      "business result")

    def test_wrong_dependency(self):
        self.rejected(lambda r: r["offline"]["receipt"]["result"].update(dependency=r["mixed"]["old"]),
                      "executed assembly")

    def test_reused_application(self):
        self.rejected(lambda r: r["offline"]["receipt"]["result"].update(
            instance=r["disconnect"]["receipt"]["result"]["instance"]), "reused execution")

    def test_online_reload(self):
        self.rejected(lambda r: r["offline"].update(offlineEnd=10**15), "offline execution")

    def test_network_download(self):
        self.rejected(lambda r: r["offline"]["receipt"].update(transfer=1), "offline probes")

    def test_generation(self):
        self.rejected(lambda r: r["complete"]["receipt"].update(generation=8), "selection")

    def test_late_confirmation(self):
        self.rejected(lambda r: r["late"].update(rejection=None), "late health")

    def test_wrong_recovery(self):
        self.rejected(lambda r: r["late"]["rival"].update(version="B3"), "selection")

    def test_changed_browser(self):
        self.rejected(lambda r: r["first"].update(browser="HeadlessChrome/123"), "desktop Chrome")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    args, extra = parser.parse_known_args()
    Replay.out, Replay.pin = args.out, args.pin
    unittest.main(argv=[__file__, *extra])
