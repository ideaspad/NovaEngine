"""Pure operation-card and evidence tests. No process, GPU, candidate or signing required."""
from copy import deepcopy
import json
from pathlib import Path
import runpy
import sys
import unittest
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
try:
    import port_check as port
finally:
    sys.path.pop(0)
sequence = runpy.run_path(str(HERE / "run.py"))["_sequence"]


def step(version, label, case="normal"):
    return next(s for s in port.route(version, case).steps if s.name == label)


class Routes(unittest.TestCase):
    def test_equal_input_through_first_ground_and_click(self):
        a, b = [port.route(v).steps for v in ("A", "B")]
        self.assertEqual(a[:19], b[:19])
        for i in (19, 20):
            self.assertEqual((a[i].mouse, a[i].ns), (b[i].mouse, b[i].ns))
        self.assertEqual((a[20].height, b[20].height), (6, 0))

    def test_400_ms_switch_and_reversal(self):
        for case, name in (("normal", "switch-at-400"), ("reverse-stop", "reverse-at-400")):
            plan = port.route("B", case).steps
            at = next(i for i, row in enumerate(plan) if row.name == name)
            land = next(i for i, row in enumerate(plan) if row.name == "land-1")
            self.assertEqual(sum(r.ns for r in plan[land:at+1]), 400_000_000)
            self.assertEqual(plan[at].ns + plan[at-1].ns, 0)
            self.assertEqual(plan[at].height, 1)
            self.assertEqual(plan[at+1].height, 7 if case == "reverse-stop" else 0)

    def test_release_lifetime_and_second_landing(self):
        self.assertTrue(step("B", "resume").focus)
        self.assertEqual(step("B", "old-button-up").mouse, ("late", *port.LEFT))
        self.assertFalse(step("B", "still-locked").flying)
        self.assertFalse(step("B", "no-auto-launch").flying)
        self.assertFalse(step("B", "second-land-5").flying)
        self.assertTrue(step("B", "unrestricted").flying)
        self.assertEqual(port.route("B", "reverse-stop").steps[-1].mouse, ("down", *port.LEFT))
        self.assertEqual(step("B", "old-window-up", "restart").mouse, ("late", *port.LEFT))
        with self.assertRaises(ValueError):
            port.route("A", "restart")

    def test_repaired_release_requires_the_same_ground_switch(self):
        for case in ("normal", "quick", "reverse-stop", "restart"):
            with self.subTest(case=case):
                self.assertEqual(port.route("D", case), port.route("B", case))
        with self.assertRaises(ValueError):
            port.route("D", "language")
        for version in ("A", "B", "D"):
            short = port.route(version, "quick")
            self.assertTrue(short.steps[-1].flying)
            self.assertEqual(len([s for s in short.steps if s.name in port.DENIALS]), int(version != "A"))

    def test_unknown_business_is_not_assumed_to_be_b(self):
        for version in ("", "C", "d", "D2", "E", None):
            with self.subTest(version=version), self.assertRaisesRegex(ValueError, "expected A, B or D"):
                port.route(version, "quick")

    def test_matching_rules_and_hashes_do_not_substitute_b_for_d(self):
        # Feed the replay entry point a mismatched startup or first-frame
        # receipt. Identity must fail before any frame is trusted.
        module, manifest = "1" * 64, "2" * 64
        pins = dict(moduleSha256=module, manifestSha256=manifest)
        frames = [None] * len(port.route("D", "quick").steps)
        for start, health in (("B", "B"), ("D", "B"), ("B", "D")):
            data = dict(start=dict(version=start, host=pins, identity={}),
                        health=dict(version=health, **pins), frames=frames)
            with self.subTest(start=start, health=health), patch.object(
                    Path, "read_bytes", return_value=json.dumps(data).encode()), self.assertRaisesRegex(
                    ValueError, "wrong preview or business identity"):
                port.audit(HERE, ("D", module, manifest), case="quick")


class Denials(unittest.TestCase):
    def setUp(self):
        self.step = step("B", "denied")
        self.decision = dict(accepted=False, target="flight", action="flight", request="",
                             reason="ground_switch_required", feedback=True, measure="launched", before=0, after=0)
        e = dict(pointer=1, gesture=15, x=810, y=1530, consumed=True, control=2, generation=4)
        self.before = dict(holding=2, routes=[dict(e, down=True, activated=False)], grounded=True,
                           landings=1, lastFlightRequest="grounded")
        self.current = dict(holding=0, clicked=2, routes=[dict(e, down=False, activated=True, action=2)],
                            decisions=[self.decision], lastFlightRequest="grounded")

    def check(self):
        port._rejected(self.step, dict(state=self.before, targets=[{}, dict(generation=4)]),
                       self.current, self.decision)

    def test_expired_input_cannot_explain_ground_lock(self):
        self.check()
        for delta in (dict(activated=False), dict(consumed=False), dict(x=270),
                      dict(generation=3), dict(gesture=16)):
            prior = self.current["routes"][0]
            self.current["routes"][0] = dict(prior, **delta)
            with self.subTest(delta=delta), self.assertRaisesRegex(ValueError, "paired click"):
                self.check()
            self.current["routes"][0] = prior

    def test_denying_does_not_replace_the_accepted_request(self):
        self.check()
        self.current["lastFlightRequest"] = "denied"
        with self.assertRaisesRegex(ValueError, "business denial"):
            self.check()

    def test_another_reason_or_unseen_denial_cannot_pass(self):
        for delta in (dict(accepted=True), dict(reason="binding_changed"), dict(feedback=False),
                      dict(request="issued"), dict(after=1), dict(action="language")):
            old = dict(self.decision)
            self.decision.update(delta)
            with self.subTest(delta=delta), self.assertRaisesRegex(ValueError, "business denial"):
                self.check()
            self.decision.update(old)

    def test_prompt_is_visible_and_in_the_requested_language(self):
        # A tiny crop fixture selected from the frozen English label.
        cells = [16399594449, 17466147857, 17466147857, 15385773087, 1427129361, 1427129361, 32388170705]
        rgba = bytearray(4*1080*1800)
        for row, bits in enumerate(cells):
            for col in range(35):
                idx = 4*((1360 + 6*row)*1080 + 168 + 6*col)
                rgba[idx:idx+3] = bytes((23, 36, 77)) if bits & 1 << (34-col) else bytes((76, 228, 202))
        self.assertEqual(port.prompt(rgba, False), "SWITCH")
        with self.assertRaisesRegex(ValueError, "switch prompt"):
            port.prompt(rgba, True)
        with self.assertRaisesRegex(ValueError, "switch prompt"):
            port.prompt(bytes(len(rgba)), False)


class Ordering(unittest.TestCase):
    def test_stage_and_restart_intervals(self):
        rows = {k: dict(session=k, launchNs=i*100, endNs=i*100+80, saveRoot="user", revision="same",
                        requests={k: True}, milestones={})
                for i, k in enumerate(("control", "stage", "candidate", "offline", "restart"))}
        rows["stage"]["milestones"] = {"rise-5": dict(observed=110), "air-en": dict(observed=130),
                                       "relaunch": dict(launched=True, landings=1)}
        rows["offline"]["milestones"] = {"denied": dict(picture=dict(prompt="SWITCH"))}
        for key in ("candidate", "restart"):
            rows[key]["milestones"] = {"switch-at-400": dict(aboveFloor=1.68, grounded=False),
                                        "first-ground": dict(grounded=True), "no-auto-launch": dict(grounded=True),
                                        "denied": dict(pixels="x"), "resume": dict(pixels="x"),
                                        "old-button-up": dict(pixels="x"), "still-locked": dict(picture=dict(prompt="切换")),
                                        "relaunch": dict(launched=True), "unrestricted": dict(landings=2)}
        ready = dict(beginNs=115, endNs=120)
        sequence(rows, ready)
        for key, delta in (("candidate", dict(launchNs=170)), ("restart", dict(session="candidate")),
                           ("offline", dict(saveRoot="other")), ("stage", dict(revision="changed"))):
            altered = deepcopy(rows)
            altered[key].update(delta)
            with self.subTest(delta=delta), self.assertRaises(ValueError):
                sequence(altered, ready)
        with self.assertRaisesRegex(ValueError, "stage"):
            sequence(rows, dict(ready, endNs=131))
        rows["restart"]["milestones"]["resume"]["pixels"] = "different"
        with self.assertRaisesRegex(ValueError, "suspension"):
            sequence(rows, ready)


if __name__ == "__main__":
    unittest.main()
