"""Offline contract checks. No process is launched and no desktop is touched."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parent))
from course import BURST_SAMPLES, CASES, itinerary, load_cards
from pixels import Frame, badge, feedback
from review import account, books, compact, timeline
from run import attempts, check_pair


def layout(card, again=False):
    times, steps, now = {}, [], 10.
    for event in itinerary(card, reopened=again):
        if event.after:
            now = max(now, times[event.after] + event.delay)
        for op, key in event.steps():
            row = dict(name=key, op=op, start=now)
            if op == "capture":
                row.update(file=key + ".ppm")
            elif op == "minimize":
                row.update(heldBefore=True, minimized=True, foreground=False)
            elif op == "restore":
                row.update(heldAfter=False, minimized=False, foreground=True)
            else:
                down = op == "down"
                row.update(point=event.point, client=event.point, logical=event.point,
                           heldBefore=not down and not event.interrupt, heldAfter=down,
                           message=0x201 if down else 0x202, flags=int(down))
            now += .04 if op == "up" else .015
            row["time"] = now
            steps.append(row)
            if event.interrupt and op in ("down", "minimize"):
                now += .12 if op == "down" else .5
        times[event.name] = now
    return {"steps": steps}


def ledger(gems=None, *, twice=False, player="local", minimum=6):
    rows = [] if gems is None else [dict(requestId="a" * 32, won=True, crystals=gems,
                                      minimum=minimum, state="claimed")]
    document = dict(version=1, kind="ledger", app="starfall", player=player, activity="flight",
                    data=dict(balance=int(bool(rows)), requests=2*rows if twice else rows), checksum="")
    document["checksum"] = sha256(compact(document)).hexdigest()
    return compact(document)


class TestFlightReplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cards = load_cards()

    def test_six_plans_and_one_cold_launch(self):
        self.assertEqual(list(self.cards), list(CASES))
        self.assertEqual([name for _, name in attempts(CASES)], ["5", "6", "6-again", "7", "8", "death", "pause"])
        for key, name in attempts(CASES):
            with self.subTest(key=name):
                card, plan = self.cards[key]
                frames, taps = timeline(layout(card, name != key), card, name != key)
                self.assertEqual(len([n for n in taps if n.startswith("lane-")]), 4 if key == "death" else 8)
                self.assertEqual("owned" in frames, plan["result"]["won"])
                self.assertEqual("paused" in frames, key == "pause")
                self.assertEqual("returned" in frames, name != key)
                self.assertEqual("claim" in taps, plan["result"]["won"])
                self.assertEqual([k for k in frames if k.startswith("burst-")],
                                 [k for k, _ in BURST_SAMPLES] if plan["result"]["won"] else [])
                self.assertLess(len(frames) * (960*540*3 + 16), 128 << 20)

    def test_changed_cards(self):
        with TemporaryDirectory() as folder:
            root = Path(folder)
            for file in ("expected.json", "actions.json"):
                (root / file).write_bytes(b"{}")
            with self.assertRaisesRegex(ValueError, "frozen input"):
                load_cards(root)

    def test_original_edges_and_frame_ownership(self):
        card, _ = self.cards["6"]
        source = layout(card)
        for label, changes in (("claim-down", {"point": [480, 366]}), ("claim-up", {"heldBefore": False}),
                               ("claim-up", {"message": 0x201}), ("won", {"file": "owned.ppm"}),
                               ("won", {"file": "../won.ppm"}), ("owned", {"start": -1})):
            with self.subTest(label=label, changes=changes):
                amended = deepcopy(source)
                next(s for s in amended["steps"] if s["name"] == label).update(changes)
                with self.assertRaises(ValueError):
                    timeline(amended, card, False)
        with self.assertRaisesRegex(ValueError, "extra input"):
            timeline({"steps": source["steps"] + source["steps"][-2:]}, card, False)

    def test_wrong_route_or_missing_press(self):
        card, _ = self.cards["5"]
        steps = layout(card)
        with self.assertRaises(ValueError):
            timeline(steps, self.cards["7"][0], False)
        steps["steps"].pop(2)
        with self.assertRaises(ValueError):
            timeline(steps, card, False)

    def test_stalled_capture_may_not_be_caught_up(self):
        card, _ = self.cards["death"]
        cross = next(event for event in itinerary(card) if event.name == "crossed-2")
        launch = {"launch": 10.}
        cross.check_time(launch, 15.32)
        with self.assertRaisesRegex(ValueError, r"missed crossed-2 by 3\.430s"):
            cross.check_time(launch, 18.75)
        # Also reject a request made on time whose actual observation is late.
        for key in ("crossed-2", "lane-2-up"):
            with self.subTest(key=key):
                trace = layout(card)
                step = next(s for s in trace["steps"] if s["name"] == key)
                step["time"] = step["start"] + .38
                with self.assertRaisesRegex(ValueError, "missed"):
                    timeline(trace, card, False)

    def test_stale_press_requires_real_focus_loss_and_cancellation(self):
        card, _ = self.cards["6"]
        for name, field in (("minimize-1", "minimized"), ("restore-1", "heldAfter"),
                            ("interrupted-launch-up", "heldBefore")):
            trace = layout(card, True)
            edge = next(s for s in trace["steps"] if s["name"] == name)
            edge[field] = not edge[field]
            with self.assertRaises(ValueError):
                timeline(trace, card, True)

    def test_paid_only_once_for_this_route(self):
        self.assertIsNone(account(ledger(), 5, False))
        self.assertEqual(account(ledger(6), 6, True), "a" * 32)
        for raw in (ledger(), ledger(7), ledger(6, twice=True), ledger(6, player="elsewhere"),
                    ledger(6, minimum=8), ledger(6).replace(b'"balance":1', b'"balance":0')):
            with self.assertRaises(ValueError):
                account(raw, 6, True)
        with self.assertRaises(ValueError):
            account(ledger(6), 5, False)

    def test_defeat_allows_no_badge_plate(self):
        sample = Frame.__new__(Frame)
        sample.width, sample.height = (960, 540)
        sample.pixels = bytes(960*540*3)
        self.assertIsNone(badge(sample, None))
        for rgb in ((255, 209, 107), (131, 247, 187), (175, 218, 255), (255, 152, 171)):
            with self.subTest(rgb=rgb):
                sample.pixels = bytes(rgb) * (960*540)
                with self.assertRaises(ValueError):
                    badge(sample, None)

    def test_new_process_same_persistent_receipt(self):
        prior = dict(local="account", healthStart="t1", ledger={"after": {"request": "first"}})
        recovered = dict(local="account", healthStart="t2", ledger={"initial": {"request": "first"}})
        check_pair(prior, recovered)
        for bad in (dict(local="other"), dict(healthStart="t1"), dict(ledger={"initial": {"request": "second"}})):
            with self.assertRaises(ValueError):
                check_pair(prior, recovered | bad)

    def test_grant_belongs_to_click_between_snapshots(self):
        card, _ = self.cards["6"]
        frames, taps = timeline(layout(card), card, False)
        with TemporaryDirectory() as folder:
            work = Path(folder)
            reads = {}
            for label, name in (("initial", "hangar"), ("before", "won"), ("after", "owned"), ("restored", "retry")):
                data = ledger(6 if name in ("owned", "retry") else None)
                (work / f"ledger-{label}.json").write_bytes(data)
                reads[label] = dict(time=frames[name]["time"], sha256=sha256(data).hexdigest())
            path = work / "ledger-reads.json"
            path.write_bytes(compact(reads))
            self.assertEqual(books(work, frames, taps, True, 6, False)["after"]["balance"], 1)
            reads["before"]["time"] = taps["claim"]["up"]
            path.write_bytes(compact(reads))
            with self.assertRaisesRegex(ValueError, "ledger time"):
                books(work, frames, taps, True, 6, False)
            reads["before"]["time"] = frames["won"]["time"]
            path.write_bytes(compact(reads))
            (work / "ledger-after.json").write_bytes(ledger(7))
            with self.assertRaisesRegex(ValueError, "different ledger"):
                books(work, frames, taps, True, 6, False)

    def test_feedback_distinct_from_badge_or_repeated_image(self):
        # Region-only signal arrays. Use two displaced bars of equal brightness.
        baseline = bytes(128*128*3)
        def pulse(offset):
            row = bytearray(baseline)
            start = (128*64 + 64 + offset) * 3
            row[start:start+72] = bytes([250]) * 72
            return bytes(row)
        early, late = pulse(3), pulse(10)
        pressed = ("pressed", .25, "PRESSED", baseline)
        first = ("first", .31, "OWNED", early)
        expanded = ("second", .39, "OWNED", late)
        expired = ("clear", .52, "OWNED", baseline)
        end = ("owned", 1.22, "OWNED", baseline)
        result = feedback(baseline, [pressed, first, expanded, expired, end], False)
        self.assertEqual(result["feedback"][1]["pixels"], 24)
        self.assertEqual(result["ownedAfterSeconds"], .31)
        self.assertEqual(result["expiredAfterSeconds"], .52)
        feedback(baseline, [("initial", .08, "OWNED", baseline), expired, end], True)
        for case, samples, reopened in [
            ("repeat", [first, expanded, expired, end], True),
            ("locked", [pressed, expired, end], True),
            ("no visible motion", [pressed, expired, end], False),
            ("stationary", [first, ("still", .4, "OWNED", early), expired, end], False),
            ("no expiry", [first, expanded, end], False),
            ("reversed", [first, ("late", .35, "PRESSED", baseline), expanded, expired], False),
            ("second burst", [first, expanded, expired, ("second", .59, "OWNED", early), end], False),
            ("before receipt", [("orphan", .15, "PRESSED", early), first, expanded, expired], False),
            ("held forever", [pressed, ("pressed", 1.2, "PRESSED", baseline)], False),
        ]:
            with self.subTest(case=case), self.assertRaises(ValueError):
                feedback(baseline, samples, reopened)


if __name__ == "__main__":
    unittest.main()
