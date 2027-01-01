"""CPU schedule and rejection tests. Virtual actions do not produce capture files."""
from pathlib import Path
from runpy import run_path
from types import SimpleNamespace
import unittest
from unittest.mock import patch


module = run_path(str(Path(__file__).with_name("workload.py")))
drive, verify = module["drive"], module["verify"]


class ClockWindow:
    size, divisor = (960, 540), 1

    def __init__(self):
        self.now = 50.
        self.trace = dict(size=self.size, divisor=self.divisor, steps=[])
        self.pauses = 0

    def until(self, instant):
        self.now = max(self.now, instant)

    def wait(self, duration):
        self.now += duration

    def action(self, name, op, **extra):
        self.trace["steps"].append(dict(name=name, op=op, start=self.now, time=self.now + .01, **extra))
        self.now += .01
        return self.now

    def read(self, name):
        return SimpleNamespace(name=name, time=self.action(name, "capture", file=name + ".ppm"))

    def tap(self, name, point):
        for op in ("down", "up"):
            if op == "up":
                self.wait(.04)
            self.action(name + "-" + op, op, point=point, logical=point, client=point,
                        heldBefore=op == "up", heldAfter=op == "down")
        return self.now

    def minimize(self, seconds):
        self.pauses += 1
        self.action(f"minimize-{self.pauses}", "minimize", minimized=True, foreground=False, heldBefore=False)
        self.wait(seconds)
        self.action(f"restore-{self.pauses}", "restore", minimized=False, foreground=True, heldAfter=False)


class Schedule(unittest.TestCase):
    def setUp(self):
        self.window = ClockWindow()
        self.state = "CLAIM"
        self.enterContext(patch.dict(drive.__globals__, monotonic=lambda: self.window.now))
        self.enterContext(patch.dict(module["pixels"],
                                     Frame=lambda path, step, size: SimpleNamespace(name=step["name"]),
                                     hangar=lambda image: self.assertEqual(image.name, "hangar"),
                                     marker=lambda image: 1.1, flight=lambda *args: {},
                                     result=self.result, badge_state=lambda image: self.state,
                                     badge=lambda image, status: status))

    def result(self, image, won, gems):
        stage = "8" if image.name == "owned" else image.name.split("-")[1]
        self.assertEqual(gems, 0 if stage == "death" else int(stage))
        self.assertEqual(won, gems >= 6)

    def trial(self, seconds):
        deadline = self.window.now + seconds
        drive(self.window, deadline, None)
        output = verify(".", self.window.trace, None)
        self.assertGreaterEqual(output["foreground"][-1]["end"], deadline)
        self.assertLess(self.window.now, deadline + 32)
        self.assertEqual(output["restores"], len(output["pauses"]))
        self.assertEqual(output["restores"] + 1, len(output["foreground"]))
        for i, pause in enumerate(output["pauses"]):
            self.assertEqual(pause["start"], output["foreground"][i]["end"])
            self.assertEqual(pause["end"], output["foreground"][i+1]["start"])
        self.assertEqual(output["captures"] + 2 * (output["taps"] + output["restores"]),
                         len(self.window.trace["steps"]))
        self.assertEqual(output["rounds"][0]["button"], self.state)
        self.assertEqual(output["rounds"][0]["after"], "OWNED")
        return output

    def test_short(self):
        data = self.trial(30)
        self.assertEqual(data["restores"], 1)
        self.assertEqual(data["rounds"][0]["route"], "8")

    def test_warm(self):
        self.state = "OWNED"
        data = self.trial(150)
        self.assertEqual(data["restores"], 1)
        self.assertEqual([row["route"] for row in data["rounds"]], ["8", "death", "8", "7", "6", "5"])

    def test_half_hour(self):
        data = self.trial(1800)
        self.assertLessEqual(data["cycles"], 73)
        self.assertLessEqual(data["captures"], 84)
        self.assertLess(data["captures"] * (960*540*3 + 15), 128 << 20)
        for a, b in zip(data["pauses"], data["pauses"][1:]):
            self.assertTrue(180 <= b["start"] - a["start"] <= 300)
        self.assertEqual(data["restores"], 8)

    def test_wrong_actions(self):
        self.trial(150)
        for name, edits in [
            ("r2-death-lane-1-down", dict(point=(336, 446))),
            ("r2-death-lane-1-up", dict(heldAfter=True)),
            ("minimize-1", dict(foreground=True)),
            ("restore-1", dict(foreground=False)),
            ("r1-8-result", dict(file="other.ppm")),
            ("r2-death-result", dict(time=0)),
            ("owned", dict(error="missing")),
            ("r3-8-start-down", dict(name="r2-death-start-down")),
        ]:
            item = next(s for s in self.window.trace["steps"] if s["name"] == name)
            with self.subTest(name=name), patch.dict(item, edits), self.assertRaises(ValueError):
                verify(".", self.window.trace, None)
        self.window.trace["steps"].pop()
        with self.assertRaises(ValueError):
            verify(".", self.window.trace, None)

    def test_reject_unresolved(self):
        self.state = "PRESSED"
        with self.assertRaisesRegex(ValueError, "unsettled"):
            drive(self.window, 80, None)

    def test_duration_guard(self):
        with self.assertRaises(ValueError):
            drive(self.window, self.window.now + 1801, None)
        self.assertFalse(self.window.trace["steps"])


if __name__ == "__main__":
    unittest.main()
