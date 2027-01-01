"""Self-checks for the independent baseline. These are not game acceptance results."""
from hashlib import sha256
import json
from pathlib import Path
import runpy
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent
FREEZE = runpy.run_path(str(ROOT / "freeze.py"))
CARDS = runpy.run_path(str(ROOT / "cards.py"))
CARD_PIN = "2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02"


class OracleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = FREEZE["encoded"]()
        cls.expected = json.loads(cls.raw)
        cls.cards = list(CARDS["cards"](cls.expected))

    def test_preplay_pins(self):
        self.assertEqual(sha256(self.raw).hexdigest(), CARDS["PIN"])
        raw = json.dumps(self.cards, separators=(",", ":"), allow_nan=False, sort_keys=True) + "\n"
        self.assertEqual(sha256(raw.encode("utf-8")).hexdigest(), CARD_PIN)

    def test_reject_changed_eligibility(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "oracle.json"
            path.write_bytes(self.raw.replace(b'"awardA":1', b'"awardA":0', 1))
            with self.assertRaisesRegex(ValueError, "wrong oracle"):
                CARDS["load_oracle"](path)
            path.write_bytes(self.raw)
            self.assertEqual(CARDS["load_oracle"](path), self.expected)

    def test_starfall_routes(self):
        plans = self.expected["starfall"]["plans"]
        for index, (route, g, lives, shield, bonus, grant, step) in enumerate((
                ("LRLRLLRL", 5, 1, False, 0, 0, 2500),
                ("LRLRLRRL", 6, 2, False, 0, 1, 2500),
                ("LRLRLRLL", 7, 3, False, 1, 1, 2500),
                ("LRLRLRLR", 8, 3, True, 2, 1, 2500),
                ("RLRLRLRL", 0, 0, False, 0, 0, 1100))):
            with self.subTest(route=route):
                plan = plans[route]
                self.assertEqual(plan["result"], {"step": step, "gems": g, "lives": lives,
                                                 "shield": shield, "won": bool(grant),
                                                 "lit": min(g, 6), "stars": bonus})
                self.assertEqual(plan["awardA"], grant)
                steps = self.cards[index]["steps"]
                self.assertEqual(steps[0], {"tap": "Launch"})
                lanes = [(s["atBattleStep"], s["tap"]) for s in steps if "atBattleStep" in s]
                waves = [(i * 300, [336 if c == "L" else 624, 446]) for i, c in enumerate(route)
                         if i * 300 < step]
                self.assertEqual(lanes, waves)
                self.assertEqual(steps.count({"tap": "Claim"}), grant)
                self.assertEqual(steps[-1], {"tap": "PlayAgain"})

    def test_pause_uses_wall_time(self):
        self.assertEqual(self.cards[5]["steps"][2:5],
                         [{"atBattleStep": 250, "tap": [902, 45]}, {"waitMs": 1000},
                          {"atBattleStep": 250, "tap": [480, 366]}])

    def test_starport_continuous_descent(self):
        reference = self.expected["starport"]["reference"]
        self.assertEqual(len(self.cards), 16)
        self.assertEqual(len(reference["frames"]), 1620)
        for index, (w, h) in enumerate(((1080, 1800), (1080, 2400), (720, 1600),
                                       (768, 1024), (393, 853))):
            with self.subTest(viewport=[w, h]):
                switch, reverse = self.cards[6 + 2 * index:8 + 2 * index]
                self.assertEqual(switch["viewport"], [w, h])
                self.assertEqual(reverse["viewport"], [w, h])
                left = {"tap": [int(w / 4 + .5), int(h * .85 + .5)]}
                right = {"tap": [int(w * .75 + .5), int(h * .85 + .5)]}
                wait = {"waitMs": 100}
                common = [left, right] + [wait] * 5 + [left, right] + [wait] * 4
                self.assertEqual(switch["steps"], common + [left, wait, right, wait])
                self.assertEqual(reverse["steps"], common + [right, wait])
                frames = {f["input"]["step"]: f for f in reference["frames"]
                          if f["input"]["session"] == f"{w}x{h}/late-switch/1"}
                at_400 = frames["switch-at-400"]
                self.assertEqual(at_400["input"]["dtNs"], 0)
                self.assertEqual(at_400["phase"], "descending")
                self.assertAlmostEqual(at_400["aboveFloorPx"], 1.68192 * h / 1800, places=6)
                self.assertEqual(frames["first-ground"]["phase"], "ground")
                self.assertEqual(frames["first-ground"]["aboveFloorPx"], 0)

    def test_input_cards_have_no_game_state(self):
        for card in self.cards:
            self.assertEqual(set(card), {"game", "viewport", "steps"})
            for step in card["steps"]:
                self.assertIn(set(step), ({"tap"}, {"atBattleStep", "tap"}, {"waitFor"}, {"waitMs"}))


if __name__ == "__main__":
    unittest.main()
