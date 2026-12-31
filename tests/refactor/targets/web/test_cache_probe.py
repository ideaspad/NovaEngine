"""Check a pinned cache capture and mutate its events in memory. No browser."""
import argparse
import copy
import json
from pathlib import Path
import unittest

import cache_probe as probe


class CacheTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        a = cls.args
        cls.baseline = a.expect == "baseline"
        cls.result = probe.verify(a.source, a.pin, cls.baseline, a.out, a.replay)
        cls.files = probe.site(a.source, a.pin, cls.baseline)
        cls.header = probe.header(cls.files, a.pin, cls.baseline)
        cls.rows = probe.run.read_rows(a.out / "events.jsonl")
        cls.reports = [i for i, row in enumerate(cls.rows) if row["action"] == "report"]

    def reject(self, mutate):
        rows = copy.deepcopy(self.rows)
        mutate(rows)
        with self.assertRaises(AssertionError):
            probe.validate(rows, self.files, self.header)

    def test_summary(self):
        actual = json.loads((self.args.out / "result.json").read_bytes())
        self.assertEqual(probe.run.identity(self.result), probe.run.identity(actual))
        counts = tuple(actual[k] for k in ("reads", "fetches", "refusals", "restored"))
        self.assertEqual(counts, (3, 0, 2, False) if self.baseline else (19, 13, 8, True))

    def test_pins(self):
        a = self.args
        for pin, replay in [("0" * 64, a.replay), (a.pin, "0" * 64)]:
            with self.assertRaises(AssertionError):
                probe.verify(a.source, pin, self.baseline, a.out, replay)
        for key in ("worker", "site", "js", "py"):
            self.reject(lambda rows: rows[0].update({key: "0" * 64}))

    def test_launch_and_clock(self):
        self.reject(lambda rows: rows[1].update(address="127.0.0.2:80"))
        self.reject(lambda rows: rows[1]["flags"].pop())
        self.reject(lambda rows: rows[-1].update(ns=rows[0]["ns"]))

    def test_preload(self):
        ready = self.reports[0]
        self.reject(lambda rows: rows[2].update(sha="0" * 64))
        self.reject(lambda rows: rows[ready]["data"]["keys"].pop())
        self.reject(lambda rows: rows[ready]["data"].update(worker="/worker.js"))

    def test_deletion(self):
        _, initial, deleted, reread = self.reports[:4]
        for i, key in [(initial, "before"), (deleted, "prior"), (deleted, "after"), (reread, "before")]:
            self.reject(lambda rows: rows[i]["data"].update({key: "0" * 64}))

    def test_read_receipts(self):
        for i in self.reports[1:]:
            result = self.rows[i]["data"]["result"]
            fake = {"error": "TypeError"} if "sha" in result else self.rows[self.reports[1]]["data"]["result"]
            self.reject(lambda rows: rows[i]["data"].update(result=fake))
            self.reject(lambda rows: rows[i]["data"].update(after="0" * 64))

    def test_origin_requests(self):
        for i in self.reports[1:]:
            if self.rows[i - 1]["action"] == "get":
                self.reject(lambda rows: rows.pop(i - 1))
                self.reject(lambda rows: rows[i - 1].update(sha="0" * 64))
                self.reject(lambda rows: rows[i - 1].update(path="/other.json"))
            else:
                # Extra origin traffic on a cache hit must fail even with the correct bytes.
                path = self.rows[i]["data"]["read"]
                extra = dict(action="get", path=path, status=200, sha=probe.sha(self.files[path]), ns=self.rows[i]["ns"])
                self.reject(lambda rows: rows.insert(i, extra))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--replay", required=True)
    parser.add_argument("--expect", choices=("baseline", "repair"), required=True)
    CacheTests.args, rest = parser.parse_known_args()
    unittest.main(argv=[__file__, *rest])
