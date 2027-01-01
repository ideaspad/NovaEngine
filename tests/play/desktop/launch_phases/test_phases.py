"""No desktop, compiler or signed package needed."""
import copy
from pathlib import Path
import unittest

import build
from phases import split, visible


class Launch(unittest.TestCase):
    def setUp(self):
        self.trace = {"pid": 987}
        self.row = dict(Start=90, Update=100, Submit=130, Draw=170, Surface=175, Presented=180, Completion=75)
        self.meter = dict(pid=987, startUtc="time", frequency=1000, rows=[self.row])
        self.clock = dict(schema="nova.starfall.launch-clock.v1", pid=987, startUtc="time",
                          frequency=1000, completion=75, position=18, stamps=[*range(102, 119), 178])

    def test_anchors_preserve_publication_guard(self):
        src = (build.HERE.parents[3] / "games/Starfall" / build.SOURCE).read_bytes()
        tagged = build.instrument(src)
        for ref in (b"if (ReadHangar().Revision != prepared.Revision)", b"world.EndFrame();",
                    b"mission.Draw(ref frame);", b"world.Scenes.RequestLoadScene("):
            self.assertEqual(tagged.count(ref), 1)
        with self.assertRaises(ValueError):
            build.instrument(src + b"world.Advance(0);")
        with self.assertRaises(ValueError):
            build.instrument(src.replace(b"Handoff();", b"Handoff2();"))

    def test_nested_intervals(self):
        frame = split(self.clock, self.meter, self.trace, 0)
        self.assertEqual(sum(frame["segmentsNs"].values()), frame["spansNs"]["update"])
        self.assertEqual(frame["spansNs"]["endFrame"], 6_000_000)
        self.assertEqual(frame["spansNs"]["verify"], 3_000_000)
        self.assertEqual(frame["spansNs"]["missionDraw"], 1_000_000)

    def test_unrelated_or_partial_probe(self):
        for key, value in (("pid", 123), ("completion", 76), ("position", -1),
                           ("frequency", 1), ("startUtc", "later")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                split(dict(self.clock, **{key: value}), self.meter, self.trace, 0)

    def test_inverted_or_unbound_clock(self):
        for key, value in ((0, 99), (8, 120), (16, 131), (17, 173), (17, 181)):
            clock = copy.deepcopy(self.clock)
            clock["stamps"][key] = value
            with self.subTest(index=key), self.assertRaises(ValueError):
                split(clock, self.meter, self.trace, 0)

    def test_observation_is_not_submission(self):
        steps = {"launch-up": dict(time=.080), "response-00": dict(op="capture", start=.095, time=.120),
                 "tail-04": dict(op="capture", start=1.10, time=1.12)}
        self.assertIsNone(visible(steps, None, self.row, 1000))
        with self.assertRaises(ValueError):
            visible(steps, "response-00", self.row, 1000)
        self.assertEqual(visible(steps, "tail-04", self.row, 1000)["afterReleaseNs"], 1_040_000_000)
