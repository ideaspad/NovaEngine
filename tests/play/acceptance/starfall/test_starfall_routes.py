"""Independent game.md examples and input boundaries. No SDK or window required."""

from collections import Counter
from math import comb
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from starfall.observations import RECORD, cases, inputs, validate
from starfall.routes import plan, routes


class StarfallRoutes(unittest.TestCase):
    def test_distinct_outcomes(self):
        choices = set(routes())
        self.assertEqual(len(choices), 256)
        ends = Counter()
        for choice in choices:
            case = plan(choice)
            result = case["result"]
            self.assertEqual(len(case["crossings"]), sum(a["action"] in ("L", "R") for a in case["actions"]))
            ends["win" if result["won"] else "miss" if result["lives"] else result["step"]] += 1
        # The last hit is fixed. Choose its three predecessors and any unplayed suffix.
        deaths = {200 + 300 * i: comb(i, 3) * 2 ** (7 - i) for i in range(3, 8)}
        self.assertEqual(ends, {"win": 37, "miss": 56, **deaths})

    def test_contract_panels(self):
        examples = {"LRLRLLRL": (5, 1, False, False, 5, 0), "LRLRLRRL": (6, 2, False, True, 6, 0),
                    "LRLRLRLL": (7, 3, False, True, 6, 1), "LRLRLRLR": (8, 3, True, True, 6, 2)}
        for choice, wanted in examples.items():
            with self.subTest(route=choice):
                end = plan(choice)["result"]
                self.assertEqual(end["step"], 2500)
                self.assertEqual(tuple(end[k] for k in ("gems", "lives", "shield", "won", "lit", "stars")), wanted)

    def test_fourth_hit_ends_input(self):
        for route, steps, gems in (("LLLLLLLL", 2300, 4), ("RLRLRLRL", 1100, 0)):
            case = plan(route)
            self.assertEqual(case["actions"][-1], {"action": "PLAY_AGAIN", "step": steps, "x": 480, "y": 366})
            self.assertEqual(case["result"]["gems"], gems)
            self.assertEqual(case["result"]["lives"], 0)
            self.assertFalse(case["result"]["won"])
        self.assertEqual([w["lives"] for w in plan("RLRLRLRL")["crossings"]], [3, 2, 1, 0])

    def test_midpoint_neither_reward_nor_damage(self):
        case = plan("midpoint")
        self.assertEqual(case["actions"][2], {"action": "R", "step": 190, "x": 624, "y": 446})
        self.assertEqual(case["crossings"][0], {"step": 200, "x": 480, "gems": 0, "lives": 3, "shield": True})
        self.assertEqual(case["result"]["gems"], 7)
        self.assertTrue(case["result"]["shield"])
        self.assertFalse(plan("LRLRLRLL")["result"]["shield"])

    def test_pause_is_wall_time_only(self):
        case = plan("LRLRLRLR", pause=True)
        self.assertEqual(case["result"], plan("LRLRLRLR")["result"])
        timed = [(e["action"], e["ms"]) for e in inputs(case) if e["xy"]]
        self.assertEqual(timed[:5], [("LAUNCH", 0), ("L", 0), ("PAUSE", 2500), ("RESUME", 3500), ("R", 4000)])
        self.assertEqual(timed[-1], ("PLAY_AGAIN", 26000))
        self.assertEqual(case["retry"], {"step": 0, "x": 336, "gems": 0, "lives": 3, "shield": True, "score": 0})

    def test_input_stream_has_no_game_state(self):
        identities = set()
        for case in cases():
            steps = list(inputs(case))
            self.assertEqual([e["xy"] for e in steps if e["xy"]], [[a["x"], a["y"]] for a in case["actions"]])
            for event in steps:
                self.assertEqual(set(event), {"action", "xy", "ms", "frame", "session"})
                key = (event["session"], event["frame"])
                self.assertNotIn(key, identities)
                identities.add(key)

    def test_require_matching_game_and_revision(self):
        case = plan("LRLRLRLR")
        header = dict(RECORD, route=case["route"], pause=False, trial=False)
        for key, value in (("game", "starport"), ("baseline", "other"), ("trial", True), ("route", "LLLLLLLL")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                validate(case, {**header, key: value})

    def test_reject_invalid_route(self):
        for value in ("", "LRLRLRL", "LRLRLRLRR", "LRLRLRL1", "starport", "score=8"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                plan(value)


if __name__ == "__main__":
    unittest.main()
