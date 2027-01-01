"""CPU fixtures only. No player, desktop, real file lock or sleep."""
from contextlib import contextmanager
from pathlib import Path
from runpy import run_path
from threading import Event
from types import SimpleNamespace
from unittest.mock import patch
import unittest

APP = run_path(str(Path(__file__).resolve().with_name("run.py")))
REC = APP["record"]
assess = REC["timing"]["assess"]


def fixture(game="starfall", version="A"):
    first, action = ("hangar", "launch") if game == "starfall" else ("ground", "zh")
    steps = [dict(name=first + "-00", pixelStart=1.719, observedNs=1_720_000_000, time=1.721,
                  buffered=1.725, sha256="first"),
             dict(name=action + "-down", start=1.73, time=1.731),
             dict(name=action + "-up", start=1.78, time=1.781),
             dict(name="response-00", start=1.785, pixelStart=1.819, observedNs=1_820_000_000,
                  time=1.821, buffered=1.825, sha256="after")]
    health = dict(pid=5, application=game, version=version, submission=17, confirmUtc="2027-01-01T00:00:01.275Z")
    trace = dict(start=.4, windowAt=1., ready=1.35, readyKind="foreground-geometry", closeTime=4.,
                 health=health, pid=5, hwnd=10, steps=steps)
    rows = [dict(Start=t-10, Surface=t, Presented=t+1, End=t+2, Completion=17+i)
            for i, t in enumerate(range(1270, 2271, 20))]
    meter = dict(pid=5, frequency=1000, rows=rows,
                 edges=[dict(Down=True, FrameIndex=24), dict(Down=False, FrameIndex=27)])
    state = dict(pid=5, hwnd=10, acquired=.3, windowAt=1., slot=int(version == "B"), error=32,
                 releaseBegin=1.941, releaseEnd=1.942, releaseUtc="2027-01-01T00:00:01.941Z",
                 pollBegin=1.943, healthObserved=2.01,
                 witnesses=[dict(name="response-00", pid=5, foreground=10, absent=True, checked=1.826)])
    seen = dict(first=1.721, feedback=1.821, response=dict(name="response-00"))
    seen[first] = dict(name=first + "-00")
    return trace, meter, state, seen


class Tests(unittest.TestCase):
    def test_matched(self):
        for game in ("starfall", "starport"):
            for version in ("A", "B"):
                result = assess(*fixture(game, version))
                self.assertEqual(result["feedbackAfterUpNs"], 40_000_000)
                self.assertEqual(result["holdAfterPresentedNs"], 670_000_000)
                self.assertEqual(result["feedbackBeforeUnlockNs"], 120_000_000)
                self.assertEqual(result["upCompletion"], 44)

    def test_bad_lock_or_receipt(self):
        for key, value in (("error", 5), ("releaseBegin", 1.84), ("releaseEnd", 2.01), ("pollBegin", 1.92),
                           ("healthObserved", 1.92), ("pid", 4), ("slot", 1),
                           ("releaseUtc", "2027-01-01T00:00:01.251Z")):
            with self.subTest(key=key):
                args = fixture()
                args[2][key] = value
                with self.assertRaises(ValueError):
                    assess(*args)

    def test_missing_or_late_visible_sample(self):
        for edit in (lambda a: a[2]["witnesses"].clear(),
                     lambda a: a[2]["witnesses"][0].update(checked=1.95),
                     lambda a: a[2]["witnesses"][0].update(absent=False),
                     lambda a: a[2]["witnesses"][0].update(foreground=11),
                     lambda a: a[1]["edges"][1].update(FrameIndex=37),
                     lambda a: a[1]["rows"][0].update(End=1800),
                     lambda a: a[0]["steps"][-1].update(buffered=1.95)):
            args = fixture("starport", "B")
            edit(args)
            with self.assertRaises(ValueError):
                assess(*args)

    def test_timer_does_not_wait_for_pixels(self):
        events = []
        now = [1.]

        @contextmanager
        def guard(path):
            events.append("locked")
            yield 32
            events.append("released")

        def sleep(delay):
            now[0] += delay

        def health(*args, **kwargs):
            events.append("receipt")
            return dict(ok=True)

        window = SimpleNamespace(state=dict(windowAt=1.), visible=Event(), _child=None, save_root=None,
                                 work=None, expected_business=None)
        window.visible.set()
        acquired = Event()
        func = REC["hold_and_poll"]
        with patch.dict(REC["original"], hold=guard), patch.dict(func.__globals__, sleep=sleep,
                 monotonic=lambda: now[0]), patch.object(REC["player"].probe, "health", health):
            self.assertEqual(func(window, None, acquired), dict(ok=True))
        self.assertTrue(acquired.is_set())
        self.assertEqual(events, ["locked", "released", "receipt"])
        self.assertAlmostEqual(window.state["releaseEnd"], 1.94)


if __name__ == "__main__":
    unittest.main()
