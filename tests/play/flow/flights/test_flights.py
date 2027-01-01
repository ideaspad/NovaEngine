"""CPU controls for the evidence reader only. No desktop or local award is needed."""
from pathlib import Path
import json
import tempfile
import unittest

from flight_proof import (CARDS, TICK, badge_plate, battle_timeline, combat, digest, effect,
                          image, ledger, oracle, panel, read)
from recording import archived


def book(data, **changes):
    value = dict(version=1, kind="ledger", app="starfall", player="local", activity="flight",
                 data=data, checksum="")
    value.update(changes)
    value["checksum"] = digest(json.dumps(value, separators=(",", ":")).encode())
    return json.dumps(value, separators=(",", ":")).encode()


class FlightEvidenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.plans = oracle()

    def test_timelines_with_predeclared_crossings(self):
        for case, (steps, plan) in self.plans.items():
            with self.subTest(case=case):
                path = list(battle_timeline(steps, plan))
                self.assertEqual(sum(a.get("dt", 0) for a in path), plan["result"]["step"] * TICK)
                self.assertTrue(all(0 < a["dt"] <= 15*TICK for a in path if "dt" in a))
                self.assertEqual([a["expected"] for a in path if a.get("crossing")], plan["crossings"])
                self.assertEqual([(a["tick"], a["point"]) for a in path if "point" in a],
                                 [(x["step"], (x["x"], x["y"])) for x in plan["actions"][1:-1]])
                self.assertEqual(sum(a.get("wait", 0) for a in path), 1000 if case == "pause" else 0)
        self.assertEqual([self.plans[c][1]["result"]["gems"] for c in CARDS], [5, 6, 7, 8, 0, 8])
        self.assertEqual(self.plans["death"][1]["result"]["step"], 1100)
        self.assertEqual(self.plans["midpoint"][1]["crossings"][0]["x"], 480)

    def test_changed_operator_input_refused(self):
        for name in ("expected.json", "actions.json"):
            with self.assertRaisesRegex(ValueError, "unexpected oracle"):
                read(b"{}", name)

    def test_injection_pause_jump_and_score_mismatch(self):
        crossing = self.plans["six"][1]["crossings"][0]
        s = dict(screen="Paused", scene="Flight", ticks=250, x=336, shield=True,
                 lives=3, gems=1, kills=1, score=150)
        for change in (dict(gems=2, score=250), dict(ticks=251), dict(score=200),
                       dict(shield=False), dict(screen="Playing"), dict(x=624)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                combat(dict(s, **change), 250, crossing, 336, "Paused")
        combat(s, 250, crossing, 336, "Paused")

    def test_independent_ledger_and_original_account(self):
        request = "12345678" * 4
        identity = dict(id=request, gems=6)
        t = dict(requestId=request, won=True, crystals=6, minimum=6, state="claimed")
        good = book(dict(balance=1, requests=[t]))
        empty = book(dict(balance=0, requests=[]))
        self.assertEqual(ledger(empty), digest(empty))
        self.assertEqual(ledger(good, identity), digest(good))
        for bad in (good + b" ", empty, book(dict(balance=1, requests=[t]), player="away"),
                    book(dict(balance=2, requests=[t, t])), book(dict(balance=1, requests=[dict(t, crystals=7)])),
                    book(dict(balance=1, requests=[dict(t, requestId="f"*32)])),
                    book(dict(balance=1, requests=[dict(t, state="pending")]))):
            with self.assertRaises(ValueError):
                ledger(bad, identity)

    def test_result_and_claim_stars_are_not_interchangeable(self):
        target = self.plans["eight"][1]["result"]
        def row(tag, slot, tint=0xffffffff):
            return [0]*6 + [tint, tag, slot, 0]
        sprites = [row(3001, 9), row(3006, 11)] + [row(3010+i, 2) for i in range(6)]
        sprites.extend(row(3016+i, 5, 0xffd16bff) for i in range(2))
        fx = dict(requested=0, accepted=0, drawn=0, live=0, clipped=0, budgetDropped=0, dropped=0)
        frame = dict(rows=sum(sprites, []), receipt=dict(records=len(sprites)),
                     observation=dict(state=dict(badge=dict(credit=False, effect=fx))))
        panel(frame, target)
        effect(frame, 0)
        with self.assertRaisesRegex(ValueError, "burst"):
            effect(frame, 12, birth=True)
        frame["rows"][-3] = 3500
        with self.assertRaisesRegex(ValueError, "bonus stars"):
            panel(frame, target)

    def test_badge_face_must_change_on_credit(self):
        for color, owned in (("ffd16b", False), ("83f7bb", True)):
            pixels = bytes.fromhex(color) * (960 * 540)
            badge_plate(pixels, owned)
            with self.assertRaisesRegex(ValueError, "visible badge"):
                badge_plate(pixels, not owned)

    def test_matching_buffers_still_need_correct_visible_crystals_and_result(self):
        # Synthetic RGB fixture for the reader. Give each socket 110 lit pixels.
        rgb = bytearray(960 * 540 * 3)
        for i in range(6):
            x = 368 + i * 38
            for y in range(33, 43):
                start = (y * 960 + x) * 3
                rgb[start:start+33] = bytes.fromhex("00ffda") * 11
        for y in range(308, 314):
            start = (y * 960 + 424) * 3
            rgb[start:start+336] = bytes.fromhex("8cfc9f") * 112
        p6 = b"P6\n960 540\n255\n" + rgb
        raw = bytearray(960 * 540 * 4)
        for i in range(3):
            raw[i::4] = rgb[i::3]
        state = dict(scene="Flight", screen="Won", gems=6)
        f = dict(filename="a.rgba", file="a.ppm", sha256=digest(raw), screen=digest(p6),
                 observation=dict(state=state))
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            (folder / "output").mkdir()
            (folder / "output/a.rgba").write_bytes(raw)
            (folder / "a.ppm").write_bytes(p6)
            self.assertEqual(image(folder, f), rgb)
            for gems, result in ((5, "Lost"), (7, "Won"), (6, "Lost")):
                state.update(gems=gems, screen=result)
                with self.assertRaises(ValueError):
                    image(folder, f)

    def test_archived_commands_cannot_claim_a_different_frame(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            start, exit_row = dict(pid=42), dict(frames=1)
            reply = dict(number=1, observation=dict(world=2), rows=[0]*10)
            req = dict(op="step", number=1, elapsed=0, sample=True, dropReadback=False, disconnect=False)
            (folder / "commands.txt").write_bytes((json.dumps(req)+"\nstop\n").encode())
            (folder / "replies.jsonl").write_bytes(("\n".join(map(json.dumps, [start, reply, exit_row]))+"\n").encode())
            log = dict(closed=True, returncode=0, queries=[], pid=42, start=dict(start, dpi=96), exit=exit_row,
                       frames=[dict(reply, elapsed=0, sample=True)],
                       logs={p.name: digest(p.read_bytes()) for p in folder.iterdir()})
            path = folder / "capture.json"
            path.write_bytes(json.dumps(log).encode())
            self.assertEqual(archived(folder)[1], digest(path.read_bytes()))
            log["frames"][0]["observation"]["world"] = 3
            path.write_bytes(json.dumps(log).encode())
            with self.assertRaisesRegex(ValueError, "changed reply"):
                archived(folder)
            (folder / "commands.txt").write_bytes(b"stop\n")
            with self.assertRaisesRegex(ValueError, "changed log"):
                archived(folder)


if __name__ == "__main__":
    unittest.main()
