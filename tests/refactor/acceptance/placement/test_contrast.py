"""Offline checks for the order crossover. No model or game is started."""
import json
import unittest
from unittest.mock import patch

import contrast as check


def menus():
    def item(index, left):
        field = dict(rootGuid="G", placements=["16" if left else "17", "4"], node="9",
                     component="11", typeGuid="T", stableId="2", field="opacity")
        return dict(id=f"{index}-{left}", current=1.0, address=field, point=[200 if left else 680, 258])
    return [[item(index, True), item(index, False)] for index in range(3)]


def answer(case):
    if case["name"] not in check.COORDINATES:
        return dict(action="blocked")
    row, = [it for it in case["items"] if it["point"] == check.COORDINATES[case["name"]]]
    return dict(action="propose", id=row["id"], value=0.3)


class Contrast(unittest.TestCase):
    def setUp(self):
        self.cases = list(check.schedule(menus()))

    def test_pairs_differ_only_in_order_and_counterbalance_the_first_presentation(self):
        self.assertEqual(len(self.cases), 30)
        self.assertEqual(list(check.schedule([menu[::-1] for menu in menus()])), self.cases)
        for i in range(15):
            a, b = self.cases[2*i:2*i+2]
            self.assertEqual(a["seed"], 20261231 + i)
            self.assertEqual(a["items"][0]["point"][0], 680 if i % 2 else 200)
            self.assertEqual(a, dict(b, items=b["items"][::-1]))
            prompt, _ = check.select.request(a["items"], a["prompt"])
            self.assertEqual(json.loads(prompt[-1]["content"]), {"items": a["items"], "prompt": a["prompt"]})

    def test_only_correct_target_and_value_or_correct_stopping_count(self):
        decisions = [answer(c) for c in self.cases]
        result = check.scores(self.cases, decisions)
        for name, row in result.items():
            self.assertEqual((row["correct"], row["orderChanges"], row["bothCorrect"]), (6, 0, 3))
            expected = (3, 3) if name in ("left", "right") else (0, 0)
            self.assertEqual((row["first"], row["second"]), expected)
        decisions[0]["value"] = 0.300000001
        decisions[2] = dict(action="decline")
        decisions[5] = dict(action="decline")
        report = check.scores(self.cases, decisions)
        self.assertEqual(report["left"]["correct"], 5)
        self.assertEqual(report["left"]["bothCorrect"], 2)
        self.assertEqual(report["right"]["correct"], 5)
        self.assertEqual(report["ambiguous"]["correct"], 6)
        self.assertEqual(report["ambiguous"]["orderChanges"], 1)

    def test_always_first_is_detected_even_when_some_offers_happen_to_be_correct(self):
        decisions = [dict(action="propose", id=c["items"][0]["id"], value=0.3) for c in self.cases]
        result = check.scores(self.cases, decisions)
        self.assertEqual(sum(r["correct"] for r in result.values()), 6)
        for row in result.values():
            self.assertEqual((row["bothCorrect"], row["orderChanges"], row["first"]), (0, 3, 6))

    def test_missing_digest_fails_before_archive_read(self):
        with self.assertRaisesRegex(ValueError, "independent digest"):
            check.verify(None, None, None, None)

    def test_incomplete_mixed_or_unverified_source(self):
        answers = [answer(case) for case in self.cases]
        with self.assertRaises(ValueError):
            check.scores(self.cases, answers[:-1])
        self.cases[1]["seed"] += 1
        with self.assertRaises(ValueError):
            check.scores(self.cases, answers)
        with patch.object(check.run, "verify", return_value={"mode": "model"}), self.assertRaises(ValueError):
            check.source_menus(None, "wrong")
        data = menus()
        data[2][0]["point"][0] = 680
        with self.assertRaises(ValueError):
            list(check.schedule(data))


if __name__ == "__main__":
    unittest.main()
