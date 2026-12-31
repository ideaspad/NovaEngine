"""Synthetic verifier tests. Run oracle.py separately for the actual CPU observations."""
from copy import deepcopy
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import oracle


def frames(x, together):
    steps = [([], 2, 4, 0, 0)]
    if not together:
        steps += [(["Right"], 3, 4, 1, 0)]
    steps += [(["Right"] * (2 if together else 1), 4, 5, 2, int(x == 5)), (["Z"], 3, 4, 1, 0)]
    return [dict(frame=n, actions=keys, sprites=96,
                 state=dict(level=1, socket=[x, 3], player=[player, 3], box=[box, 3], steps=count,
                            matched=matched, won=bool(matched)))
            for n, (keys, player, box, count, matched) in enumerate(steps, 1)]


def cards(rewards):
    def record(state):
        words = [0x4e470002, 0, 2 + state["stars"]]
        for tag in [16, 17, *range(100, 100 + state["stars"])]:
            words.extend([0] * 7 + [tag, 5 if tag < 100 else 14, 0])
        return dict(state=dict(state), commands=words)

    result = {}
    pending = rewards["cases"][1]["expect"]
    for case in rewards["cases"]:
        target = case["expect"]
        result[case["id"]] = dict(tapped=record(pending if case["enabled"] else target),
                                  receipt=case["receipt"], received=record(target), duplicate=record(target),
                                  secondView=record(target), expired=record(dict(target, stars=0)))
    return result


class VerifyTests(unittest.TestCase):
    def setUp(self):
        self.variants, self.rewards = oracle.truth()
        self.facts = {name: dict(separate=frames(x, False), together=frames(x, True),
                                 cards=cards(self.rewards)) for name, x in (("A", 6), ("B", 5))}

    def verify(self):
        oracle.verify(self.facts, self.variants, self.rewards)

    def test_recorder_receives_only_inputs(self):
        inputs = oracle.actions(self.variants["A"], self.rewards)
        self.assertEqual(inputs["keyPairs"], ["Right", "Right", "Z"])
        self.assertEqual(set(inputs), {"keyPairs", "elapsedMs", "tap", "cases"})
        for case in inputs["cases"]:
            self.assertEqual(set(case), {"id", "enabled", "receipt"})

    def test_counterexamples(self):
        rejected = oracle.challenge(self.facts, self.variants, self.rewards)
        self.assertEqual(set(rejected), {"lost-win", "lost-match", "late-undo", "false-reward",
                                         "duplicate-reward", "lost-reason"})

    def test_same_box_wrong_win(self):
        rows = self.facts["B"]["separate"]
        self.assertEqual(rows[2]["state"]["box"], self.facts["A"]["separate"][2]["state"]["box"])
        rows[2]["state"]["won"] = False
        with self.assertRaisesRegex(oracle.Mismatch, "update 3 won"):
            self.verify()

    def test_delay_or_skip_undo(self):
        frames_b = self.facts["B"]["together"]
        frames_b.insert(2, deepcopy(frames_b[1]))
        with self.assertRaisesRegex(oracle.Mismatch, "update count"):
            self.verify()
        del frames_b[2:]
        with self.assertRaisesRegex(oracle.Mismatch, "update count"):
            self.verify()

    def test_same_commands_wrong_reward(self):
        states = self.facts["B"]["cards"]
        self.assertEqual(states["denied"]["expired"]["commands"], states["granted"]["expired"]["commands"])
        states["denied"]["expired"]["state"]["right"] = 1
        with self.assertRaisesRegex(oracle.Mismatch, "denied.expired"):
            self.verify()

    def test_missing_business_check_fails_verification(self):
        strict = oracle.same

        def omit_win(actual, expected, where):
            if not where.endswith(" won"):
                strict(actual, expected, where)

        with patch.object(oracle, "same", omit_win):
            self.verify()
            with self.assertRaisesRegex(oracle.Mismatch, "counterexample lost-win"):
                oracle.challenge(self.facts, self.variants, self.rewards)

    def test_missing_receipt_cannot_be_treated_as_denied(self):
        self.facts["A"]["cards"]["pending"]["received"]["state"]["result"] = "denied"
        with self.assertRaisesRegex(oracle.Mismatch, "pending.received"):
            self.verify()

    def test_ambiguous_or_mistyped_observations(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "facts.json"
            path.write_text('{"won":true,"won":false}', encoding="utf-8")
            with self.assertRaisesRegex(oracle.Mismatch, "Duplicate key"):
                oracle.load(path)
        with self.assertRaises(oracle.Mismatch):
            oracle.same(1, True, "won")


if __name__ == "__main__":
    unittest.main()
