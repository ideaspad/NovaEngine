"""Check screen evidence, workload duration and observer cleanup."""
from contextlib import ExitStack
from pathlib import Path
from runpy import run_path
import unittest
from unittest.mock import Mock


run = run_path(str(Path(__file__).with_name("run.py")))
proof = run["visible_proof"]
check = run["check_proof"]
business = run["check_visible_business"]
coverage = run["coverage"]
finish_observer = run["finish_observer"]


class Cleanup(unittest.TestCase):
    def test_interrupted_player_retains_both_cleanup_errors(self):
        display, output = Mock(), Mock()
        display.finish.side_effect = ValueError("invalid player capture")
        output.finish.side_effect = OSError("missing output")
        original = ValueError("external desktop input detected")
        with self.assertRaises(ValueError) as raised, ExitStack() as stack:
            stack.push(finish_observer(display))
            stack.push(finish_observer(output))
            raise original
        self.assertIs(raised.exception, original)
        self.assertEqual(original.__notes__, ["Mock.finish: OSError: missing output",
                                              "Mock.finish: ValueError: invalid player capture"])
        display.finish.assert_called_once_with()
        output.finish.assert_called_once_with()

    def test_cleanup_failure_alone_still_fails_the_trial(self):
        display = Mock()
        display.finish.side_effect = ValueError("invalid player capture")
        with self.assertRaisesRegex(ValueError, "invalid player capture"), ExitStack() as stack:
            stack.push(finish_observer(display))

    def test_successful_observer_result_cannot_suppress_error(self):
        display = Mock()
        display.finish.return_value = {"ok": True}
        with self.assertRaisesRegex(ValueError, "lost focus"), ExitStack() as stack:
            stack.push(finish_observer(display))
            raise ValueError("lost focus")
        display.finish.assert_called_once_with()


class Screen(unittest.TestCase):
    def setUp(self):
        here = Path(__file__).resolve().parent
        self.visible = proof(here, "1" * 64, here.parent, "2" * 64)
        self.plan = dict(route="port_pack", kind="release",
                         visible=dict(buildPin="1" * 64, pixelsPin="2" * 64))
        self.entry = dict(build=dict(pin="1" * 64), package=dict(profile="pack"))

    def test_complete(self):
        check(self.plan, self.visible, self.entry)
        self.assertEqual(self.visible["build"], Path(__file__).resolve().parent)

    def test_old_reports(self):
        self.assertIsNone(proof(None, None, None, None))
        check(dict(route="port_pack", kind="release"), None, self.entry)
        with self.assertRaises(ValueError):
            check(dict(route="port_pack", kind="release"), self.visible, self.entry)

    def test_partial_args(self):
        values = [self.visible[k] for k in ("build", "pin", "out", "pixels_pin")]
        for i in range(1, 15):
            with self.subTest(mask=i), self.assertRaises(ValueError):
                proof(*(arg if (i & (1 << n)) else None for n, arg in enumerate(values)))

    def test_missing_or_wrong_proof(self):
        for supplied in (None, dict(self.visible, pin="2"*64), dict(self.visible, pixels_pin="1"*64)):
            with self.subTest(value=supplied), self.assertRaises(ValueError):
                check(self.plan, supplied, self.entry)
        with self.assertRaises(ValueError):
            check(self.plan, self.visible, dict(self.entry, build=dict(pin="3"*64)))

    def test_preview_requires_its_own_build(self):
        plan = dict(self.plan, route="port_play")
        preview = dict(self.entry, package=dict(profile="preview"))
        check(plan, self.visible, preview)
        with self.assertRaises(ValueError):
            check(self.plan, self.visible, preview)

    def test_only_starport_player(self):
        for change in (dict(route="port_play"), dict(route="fall_pack"), dict(kind="diagnostic")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                check({**self.plan, **change}, self.visible, self.entry)

    def test_running_business(self):
        inputs = dict(profile="pack", application="starport")
        for key in ("sdkPin", "trustPin", "baselinePin", "exePin", "hostPin"):
            inputs[key] = "0" * 64
        for letter, marker in (("A", "1"), ("B", "2")):
            inputs[letter] = dict(version=letter, modulePin=marker*64, manifestPin=marker*64,
                                  signaturePin=marker*64)
        for version, other in (("A", "B"), ("B", "A")):
            active = {k: inputs[version][k] for k in ("version", "modulePin", "manifestPin")}
            business(dict(visible=dict(business=active)), inputs, version)
            for key in active:
                changed = {**active, key: inputs[other][key]}
                with self.subTest(version=version, key=key), self.assertRaises(ValueError):
                    business(dict(visible=dict(business=changed)), inputs, version)


class Duration(unittest.TestCase):
    def test_measured_coverage(self):
        activity = dict(cycles=1, restores=1, taps=1, captures=1, pauses=[{}])
        for window, (warmup, duration) in run["WINDOWS"].items():
            end = 10 + warmup + duration
            trace = dict(ready=9, closeTime=end+2, steps=[dict(start=11), dict(time=end)])
            interval = dict(start=10, end=end+1)
            self.assertEqual(coverage(trace, interval, window, activity),
                             dict(interval, warmup=warmup, duration=duration))
            with self.assertRaises(ValueError):
                coverage(trace, interval, window, dict(activity, pauses=[]))
            trace["steps"][-1]["time"] -= .001
            with self.assertRaises(ValueError):
                coverage(trace, interval, window, activity)


if __name__ == "__main__":
    unittest.main()
