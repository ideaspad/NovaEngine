"""Offline counterexamples for the Starport A reviewer. No device or application launch."""
from copy import deepcopy
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from itinerary import CASES, MS100, SIZES, Route, Step, group, load
from review import Flight, _input, _ownership, _timeline, draw_pin
from screen import project, verify_pixels


class RouteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.inputs = load()

    def test_frozen_routes_and_addressable_points(self):
        plans = [route for case in CASES for route in group(case, self.inputs)]
        self.assertEqual(len(set(r.key for r in plans)), 19)
        self.assertEqual(sum(len(r.steps) for r in plans), 1729)
        self.assertEqual(sum(s.sample for r in plans for s in r.steps), 178)
        self.assertEqual(sum(bool(s.action) for r in plans for s in r.steps), 81)
        for route in plans:
            self.assertEqual(len(route.steps), len(set(s.name for s in route.steps)))
            for step in route.steps:
                if step.mouse:
                    self.assertTrue(all(i % SIZES[route.size] == 0 for i in step.mouse[1:]))

    def test_expired_or_wrong_card(self):
        with tempfile.TemporaryDirectory() as folder:
            for name in ("actions.json", "expected.json"):
                (Path(folder) / name).write_text("{}", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "original PLCASE"):
                load(Path(folder))
        changed = deepcopy(self.inputs)
        changed[1][0]["steps"][1]["tap"][0] -= 1
        with self.assertRaisesRegex(ValueError, "card drift"):
            group("1080x1800", changed)

    def test_late_actions_do_not_advance_time(self):
        for size in SIZES:
            for route in group(size, self.inputs):
                frames = route.steps
                step = next(i for i, s in enumerate(frames) if s.name.endswith("-at-400"))
                land = next(i for i, s in enumerate(frames) if s.name == "land-1")
                self.assertEqual(sum(s.ns for s in frames[land:step+1]), 400_000_000)
                self.assertEqual(frames[step].ns + frames[step-1].ns, 0)
                self.assertEqual(frames[step].height, 1)
                self.assertEqual(frames[step+1].height, 7 if frames[step].flying else 0)
                self.assertEqual(frames[step+1].ns, MS100)

    def test_exact_airborne_schedule(self):
        for case in ("steady", "plume"):
            for route in group(case, self.inputs):
                intervals = [s.ns for s in route.steps if s.name.startswith("hz120-")]
                self.assertEqual(intervals, [8333333, 8333333, 8333334]*80)
                self.assertEqual(sum(intervals), 2_000_000_000)

    def test_stale_release_and_injected_input(self):
        late = Step("old", 0, False, False, mouse=("late", 810, 1530))
        event = dict(kind=3, code=1, hasPosition=True, injected=False, x=810, y=1530)
        with self.assertRaisesRegex(ValueError, "expired"):
            _input(late, [event], False)
        ok = Step("valid", 0, False, False, mouse=("up", 810, 1530))
        _input(ok, [event], False)
        for changed in (dict(injected=True), dict(x=799), dict(hasPosition=False), dict(kind=2)):
            with self.assertRaisesRegex(ValueError, "wrong input edge"):
                _input(ok, [dict(event, **changed)], False)

    def test_a_missing_release_is_not_a_successful_rejection(self):
        route = Route("focus", "1080x1800", (Step("restore", 0, False, False, focus=True),
                      Step("old", 0, False, False, mouse=("late", 810, 1530), sample=True)))
        trace = dict(launchNs=1, endNs=12, steps=[
            dict(action="focus", beginNs=2, endNs=3, message=8),
            dict(action="late", beginNs=5, endNs=6, x=810, y=1530, clientX=405, clientY=765),
            dict(action="capture", beginNs=8, observedNs=9, endNs=10, file="old.ppm", sha256="s")],
            frames=[dict(mouse=None, clientMouse=None, observed=4),
                    dict(mouse=["late", 810, 1530], clientMouse=["late", 405, 765], observed=7,
                         file="old.ppm", screen="s")])
        _timeline(trace, route, 2)
        for index, change in ((0, dict(message=0)), (1, dict(clientY=764)), (1, dict(endNs=8)),
                              (2, dict(observedNs=2)), (2, dict(sha256="other"))):
            altered = deepcopy(trace)
            altered["steps"][index].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                _timeline(altered, route, 2)
        del trace["steps"][1]
        with self.assertRaisesRegex(ValueError, "misordered late"):
            _timeline(trace, route, 2)


def initial():
    # A tiny command fixture, never counted as a submitted frame.
    rows = []
    for slot in (1, 2, 3, 5, 4, 7, 9, 11):
        x, y, width, height = {5: (504, 1029, 72, 25), 4: (420, 774, 240, 288)}.get(slot, (0, 0, 1, 1))
        matrix = struct.unpack("<6I", struct.pack("<6f", width, 0, x, 0, height, y))
        rows.extend([*matrix, 0xffffffff, slot, slot, 0])
    targets = [dict(id=k, action=k, x=x, y=1454, width=378, height=152, generation=1)
               for k, x in (("language", 81), ("flight", 621))]
    targets[1]["source"] = dict(address=dict(placements=["16"]))
    active = dict(placement="16", state=0, width=378)
    counters = dict(live=0, steps=0, emitted=0, requested=0, dropped=0, elapsedNs=0, capacity=48)
    state = dict(chinese=False, language="en", launched=False, grounded=True, height=0, lastLanding=0,
                 lastFlightRequest=None, lastLanguageRequest=None, measures=dict(chinese=0, launched=0), holding=0,
                 landings=0, time=0, rocketX=540, rocketY=918, nozzle=1029, inputVersion=0,
                 presentedVersion=1, presentedSubmission=17, active=active, clicked=0, routes=[],
                 decisions=[], plume=counters)
    return Step("initial", 0, False, False), dict(state=state, targets=targets, decision=None), rows


class EvidenceTests(unittest.TestCase):
    def test_tag_equality_alone_cannot_certify_drawing(self):
        _, _, rows = initial()
        moved = list(rows)
        moved[2] ^= 1
        self.assertEqual(moved[7::10], rows[7::10])
        self.assertNotEqual(draw_pin(moved), draw_pin(rows))

    def test_rows_and_presentation_must_agree(self):
        step, obs, rows = initial()
        Flight((1080, 1800)).check(1, step, obs, rows, 17)
        for changed in (dict(presentedSubmission=18), dict(inputVersion=1), dict(grounded=False),
                        dict(lastLanding=1, landings=1), dict(rocketY=650), dict(launched=True),
                        dict(active=dict(placement="18", state=1, width=378))):
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                Flight((1080, 1800)).check(1, step, dict(obs, state=dict(obs["state"], **changed)), rows, 17)
        # Changing just the on-screen label must also fail.
        rows[-2] = 12
        with self.assertRaisesRegex(ValueError, "texture"):
            Flight((1080, 1800)).check(1, step, obs, rows, 17)

    def test_ledger_preserves_capacity_pressure(self):
        game = Flight((1080, 1800), clock=533_333_333, burning=533_333_333, steps=9)
        game.sparks = [(100_000_000, i+1) for i in range(48)]
        game.requested = 48
        missing_drop = dict(steps=9, elapsedNs=533_333_333, live=48, requested=49,
                            emitted=49, dropped=0, capacity=48)
        with self.assertRaisesRegex(ValueError, "emission count"):
            game.exhaust(missing_drop, [], {})
        self.assertEqual(game.drops, [533_333_333])

    def test_stale_binding_cannot_be_reported_as_a_hit(self):
        step = Step("hit", 6, False, True, MS100, ("up", 810, 1530), "flight")
        hit = dict(pointer=1, gesture=4, x=810, y=1530, consumed=True, control=2, generation=1)
        down = dict(hit, down=True, activated=False)
        up = dict(hit, down=False, activated=True, action=2)
        decision = dict(accepted=True, target="flight", action="flight", request="r",
                        reason="accepted", feedback=True, measure="launched", before=0, after=1)
        game = Flight((1080, 1800))
        game.previous = initial()[1]
        game.previous["state"].update(holding=2, routes=[down])
        now = dict(holding=0, routes=[up], launched=True, decisions=[decision], clicked=2, lastFlightRequest="r")
        game.interaction(step, now, decision)
        with self.assertRaisesRegex(ValueError, "reused request"):
            game.interaction(step, now, decision)
        up["generation"] = 2
        with self.assertRaisesRegex(ValueError, "stale binding"):
            game.interaction(step, now, decision)

    def test_language_cannot_take_ownership_of_descent(self):
        step = Step("switch-at-400", 1, True, False, action="language")
        before = initial()[1]
        before["state"]["lastFlightRequest"] = "land"
        current = dict(before["state"], measures=dict(chinese=1, launched=0), lastLanguageRequest="change")
        _ownership(step, current, before)
        for alteration in (dict(lastFlightRequest="change"), dict(holding=1), dict(measures={"launched": 1})):
            with self.subTest(alteration=alteration), self.assertRaises(ValueError):
                _ownership(step, dict(current, **alteration), before)

    def test_solid_fill_is_not_a_game_screenshot(self):
        with self.assertRaisesRegex(ValueError, "texture slot"):
            verify_pixels(bytes(4*393*853), (393, 853), (7, 9, 11), .51*853)

    def test_projection_uses_rows_columns_and_no_alpha(self):
        rgba = bytes(range(4*6*4))
        pixels = b"".join(rgba[i:i+3] for i in (0, 8, 32, 40, 64, 72))
        self.assertEqual(project(rgba, (4, 6), 2), b"P6\n2 3\n255\n" + pixels)
        with self.assertRaisesRegex(ValueError, "canvas"):
            project(rgba, (4, 6), 3)


if __name__ == "__main__":
    unittest.main()
