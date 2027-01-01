"""Negative checks for the CPU receipt oracle. No game, native library or display required."""
import base64
from collections import Counter
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "flow/badge"))
try:
    import early_proof as proof
finally:
    del sys.path[0]


class EarlyTests(unittest.TestCase):
    def test_all_lane_choices(self):
        winners = proof.sweep()["winners"]
        self.assertEqual(Counter(w["gems"] for w in winners), {6: 28, 7: 8, 8: 1})
        self.assertEqual(max(w["due"] for w in winners), 1700)
        self.assertEqual(len(set(w["mask"] for w in winners)), 37)

    def test_last_eligible_pickup(self):
        cases = proof.routes("pack", "B")
        for mode, gems in (("six", 6), ("seven", 7), ("eight", 8)):
            actual, plan = proof.schedule(cases[mode])
            self.assertEqual(actual, gems)
            self.assertEqual(plan[gems], 1700)
            self.assertEqual(max(plan), gems)  # never add one at 20s or 23s
        for mode, gems in (("late6", 6), ("late7", 7)):
            self.assertEqual(proof.schedule(cases[mode]), (gems, {6: 1100, 7: 1400, 8: 1700}))

    def test_no_rounding_or_late_sample(self):
        self.assertEqual(proof.latency(1, 7_500_001, 10_000_000), 750)
        for end in (0, 7_500_002, 15_000_001):
            with self.assertRaises(ValueError):
                proof.latency(1, end, 10_000_000)

    def test_wrong_outcome_or_lost_flush(self):
        records = proof.images("1" * 32, 6, 8)
        names = ["client/credential.json", "ledger/ledger.json", "ledger/ledger.json",
                 "client/progress.json", "client/credential.json"]
        docs = {f"{name}.{i:032x}.tmp": base64.b64encode(records[i]) for i, name in enumerate(names)}
        raw = dict(images=docs, flushed=dict.fromkeys(docs, 10), closedAt=50)
        proof.drafts(raw, {6: 1}, 8)
        with self.assertRaises(ValueError):
            proof.drafts(raw, {6: 1}, 6)
        raw["flushed"].popitem()
        with self.assertRaises(ValueError):
            proof.drafts(raw, {6: 1}, 8)
