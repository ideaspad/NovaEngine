"""CPU checks. The real player, timings and screen observations are separate."""
from pathlib import Path
import sys
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parent))
from review import movement, timeline
from scenarios import CASES, Event, cards, plan
from visual import View


class ControlTests(unittest.TestCase):
    def test_launch_and_land_cards_and_five_sizes(self):
        data = cards()
        self.assertEqual(len(data), 5)
        self.assertEqual(data[(1080, 1800)], ((270, 1530), (810, 1530)))
        for size, controls in data.items():
            left, right = controls
            for name in (*CASES, "restart", "second"):
                events = plan(name, controls)
                self.assertEqual(len(events), len({e.name for e in events}))
                self.assertEqual(events[0].value, ("en", False, "ground"))
                if name in ("route", "reverse"):
                    taps = [e.value for e in events if e.op == "up"]
                    suffix = [left, right] if name == "route" else [right]
                    self.assertEqual(taps, [left, right, left, right, *suffix], size)
                    self.assertEqual(next(e.delay for e in events if e.name == "late-down"), .36)

    def test_edge_binding(self):
        events = [Event("land-down", "down", (810, 1530)), Event("land-up", "up", (810, 1530)),
                  Event("late-down", "down", (270, 1530)), Event("late-up", "up", (270, 1530), "land-up", .4)]
        trace = {"ready": 0, "steps": [
            dict(op=event.op, name=event.name, start=t, time=t, point=event.value,
                 logical=event.value, client=tuple(n // 2 for n in event.value),
                 message=0x202 if event.op == "up" else 0x201, flags=int(event.op == "down"),
                 heldBefore=event.op == "up", heldAfter=event.op == "down")
            for event, t in zip(events, (0, .04, .40, .44), strict=True)
        ]}
        view = View(1080, 1800, 2)
        self.assertEqual(timeline(trace, events, view)["releaseMsAfterLandCommand"], 400)
        for key, value in (("logical", [270, 1531]), ("client", [135, 762]), ("message", 513),
                           ("heldAfter", True), ("time", .55), ("name", "repeated")):
            bad = {**trace, "steps": [*trace["steps"][:-1], {**trace["steps"][-1], key: value}]}
            with self.assertRaises(ValueError, msg=key):
                timeline(bad, events, view)
        with self.assertRaisesRegex(ValueError, "omitted"):
            timeline({**trace, "steps": trace["steps"][:1]}, events, view)

    def test_stationary_or_reversed_trajectory_is_not_a_success(self):
        poses = dict(descent=624, closing=785, liftoff=721)
        frames = {k: dict(centerY=y) for k, y in poses.items()}
        movement("route", frames, 1800)
        for y in (790, 785):
            with self.assertRaisesRegex(ValueError, "wrong direction"):
                movement("route", {**frames, "liftoff": {"centerY": y}}, 1800)

    def test_frozen_exhaust_and_repeat_picture_rejected(self):
        static = {f"air-{n}": dict(wings=(50, 51), sha256=str(n)) for n in range(1, 5)}
        for updates in ({}, dict(wings=(51, 51), sha256="2")):
            with self.assertRaisesRegex(ValueError, "frozen"):
                movement("instances", {**static, "air-1": {**static["air-1"], **updates}}, 1800)
        static["air-1"]["wings"] = (40, 51)
        movement("instances", static, 1800)

    def test_five_distinct_glyph_sets_survive_actual_scaling(self):
        for size, divisor in zip(cards(), (2, 3, 2, 2, 1), strict=True):
            view = View(*size, divisor)
            ink = [frozenset(index for index, color in view.labels(slot)[0]) for slot in range(7, 15)]
            self.assertEqual(len(set(ink)), 8, size)
            self.assertGreater(min(map(len, ink)), 100)

    def test_late_release_requires_visible_press_and_prior_recovery(self):
        for size, controls in cards().items():
            events = plan("focus", controls)
            for kind in ("capture", "focus"):
                hold = next(i for i, e in enumerate(events) if e.name == kind + "-hold")
                pressed, loss, cleared, late, final = events[hold + 1:hold + 6]
                self.assertEqual(pressed.value, ("en", False, "ground", True))
                self.assertEqual(loss.op, "cancel" if kind == "capture" else "minimize")
                self.assertEqual(cleared.value, ("en", False, "ground"))
                self.assertEqual(late.op, "up")
                self.assertEqual(final.value, cleared.value)
            view = View(*size, 1 if size[0] == 393 else 2)
            normal = bytearray(3 * view.size[0] * view.size[1])
            held = normal.copy()
            for mask in view.labels(11):
                for i, color in mask:
                    normal[i:i + 3] = bytes(color)
                    held[i:i + 3] = bytes(round(c * t / 255) for c, t in zip(color, (203, 210, 255)))
            self.assertTrue(view.label(held, 11, True)["pressed"])
            view.label(normal, 11)
            for pixels, pressed in ((normal, True), (held, False)):
                with self.assertRaisesRegex(ValueError, "wrong label"):
                    view.label(pixels, 11, pressed)

    def test_reject_blank_client_bad_header_or_geometry(self):
        view = View(393, 853, 1)
        image = b"P6\n393 853\n255\n" + bytes(393 * 853 * 3)
        with self.assertRaisesRegex(ValueError, "wrong label"):
            view.inspect(image, "en", False, "ground")
        with self.assertRaisesRegex(ValueError, "cockpit"):
            view.cockpit(view.rgb(image))
        with self.assertRaisesRegex(ValueError, "P6"):
            view.rgb(image[:-1])
        for args in ((393, 853, 2), (1080, 1800, 0), (1080, 1800, 2, 2, 0)):
            with self.assertRaises(ValueError):
                View(*args)
