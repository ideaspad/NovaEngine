"""Set NOVA_REF_PAIR_ROOT and NOVA_REF_PAIR_PIN for the Windows dual-host evidence."""
from copy import deepcopy
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import compare_preview as check
finally:
    del sys.path[0]


class PredicateTests(unittest.TestCase):
    def setUp(self):
        # A synthetic image exercises the crop predicate only. Full comparison
        # below always takes the independently replayed hardware readbacks.
        self.a = b"\xff\0\0\xff" * (960 * 540)
        self.b = bytearray(self.a)
        for y in range(246, 270):
            pos = (y * 960 + 668) * 4
            self.b[pos:pos + 24 * 4:4] = bytes([176] * 24)

    def test_tolerance_and_other_channels(self):
        pos = (258 * 960 + 680) * 4
        for red in (175, 176, 177):
            self.b[pos] = red
            result = check._image_delta(self.a, self.b)
            self.assertEqual((result["pixelB"], result["changedPixels"]), ([red, 0, 0, 255], 576))
        for channel, value in ((0, 174), (0, 178), (0, 255), (1, 1), (2, 1), (3, 254)):
            altered = self.b.copy()
            altered[pos + channel] = value
            with self.subTest(channel=channel, value=value), self.assertRaises(ValueError):
                check._image_delta(self.a, altered)

    def test_half_open_edges(self):
        for x, y in ((667, 246), (692, 246), (668, 245), (668, 270), (959, 539), (200, 258)):
            altered = self.b.copy()
            altered[(y * 960 + x) * 4] = 176
            with self.subTest(x=x, y=y), self.assertRaisesRegex(ValueError, "outside"):
                check._image_delta(self.a, altered)
        with self.assertRaises(ValueError):
            check._image_delta(self.a, self.b[:-1])

    def test_pair_lifetime_edges(self):
        # Boundary cases for QPC order. Real jobs are replayed below.
        a = dict(build="app", buildId="1", sdk="sdk", types="types", fixture="fixture", scripts={},
                 reordered=False, qpcFrequency=100, session="a", pid=1, candidatePin="b", livePin="a",
                 duringQpc=9)
        b = dict(a, session="b", pid=2, parentPin="a")
        first = [1, 2, 3, 4, 12, 13, 14]
        second = [4, 5, 6, 7, 9, 10, 12]
        check._pair(a, b, "b", first, second)
        for index, value in ((0, 3), (3, 10), (4, 8), (5, 8), (5, 12), (6, 13)):
            edited = second.copy()
            edited[index] = value
            with self.subTest(index=index, value=value), self.assertRaises(ValueError):
                check._pair(a, b, "b", first, edited)


def pair():
    root, pin = (os.environ.get("NOVA_REF_PAIR_" + key) for key in ("ROOT", "PIN"))
    if not root and not pin:
        raise unittest.SkipTest("no sealed dual-host run configured")
    if not root or not pin:
        raise ValueError("expected trial root and independent pin")
    return Path(root), check._summary(Path(root), pin)["cases"]


class ComparisonTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root, cls.pins = pair()

    def evidence(self, case):
        data = self.pins[case]
        trial = self.root / case
        return trial / "a", trial / "b", data["a"], data["b"]

    def test_both_scene_orders(self):
        offsets = []
        for case, right in (("normal", 1), ("reordered", 0)):
            a, b, ap, bp = self.evidence(case)
            result = check.compare(a, b, a_pin=ap, b_pin=bp)
            self.assertEqual(result["path"], f"/children/{right}/overrides/0/value")
            self.assertEqual(result["rect"], [668, 246, 692, 270])
            self.assertEqual(result["pixelA"], [255, 0, 0, 255])
            self.assertLessEqual(abs(result["pixelB"][0] - 176), 1)
            self.assertEqual((result["instances"], result["changedPixels"]), (4, 576))
            self.assertEqual(len(set(result["pids"])), 2)
            self.assertEqual(len(set(result["sessions"])), 2)
            self.assertNotEqual(result["before"], result["after"])
            offsets.append(result["offset"])
        self.assertGreater(offsets[0], offsets[1])

    def test_swapped_and_crossed_trials(self):
        a, b, ap, bp = self.evidence("normal")
        _, other, _, op = self.evidence("reordered")
        for trial in ((a, a, ap, ap), (b, a, bp, ap), (a, other, ap, op), (a, b, ap, op)):
            with self.subTest(trial=trial), self.assertRaises(ValueError):
                check.compare(trial[0], trial[1], a_pin=trial[2], b_pin=trial[3])

    def test_scope_and_text_checked_independently_of_digest(self):
        for case in ("normal", "reordered"):
            a, b, _, _ = self.evidence(case)
            source, candidate = check._files(a), check._files(b)
            scene = check.f.SCENE_PATH
            body = candidate[scene]
            for altered in (body + b" ", body.replace(b"0.5", b"0.50"), body.replace(b"0.5", b"0.4"),
                            body.replace(b"LeftCard", b"Left"),
                            body.replace(b'"placements": ["4"]', b'"placements": ["5"]')):
                self.assertNotEqual(altered, body)
                with self.assertRaises(ValueError):
                    check._source_delta(source, {**candidate, scene: altered}, case == "reordered")
            with self.assertRaises(ValueError):
                check._source_delta(source, {**candidate, "extra.json": b"{}"}, case == "reordered")

    def test_wrong_interval_pid_identity_and_host_pin(self):
        a, b, ap, bp = self.evidence("normal")
        ma, _, _, _, ta = check._recording(a, ap, "a")
        mb, _, _, _, tb = check._recording(b, bp, "b")
        for k, v in (("pid", ma["pid"]), ("session", ma["session"]), ("parentPin", ap),
                     ("buildId", ""), ("qpcFrequency", 1)):
            with self.subTest(key=k), self.assertRaises(ValueError):
                check._pair(ma, {**mb, k: v}, bp, ta, tb)
        for time in (tb[0], tb[-1], True):
            with self.subTest(time=time), self.assertRaises(ValueError):
                check._pair({**ma, "duringQpc": time}, mb, bp, ta, tb)

    def test_gameplay_and_layer_must_stay_bound(self):
        a, b, ap, bp = self.evidence("normal")
        first = check._recording(a, ap, "a")[1]
        second = check._recording(b, bp, "b")[1]
        for path, value in ((("clicks",), 1), (("bursts", 0, "requested"), 12),
                            (("instances", 1, "runtime"), .5), (("instances", 2, "tag"), 1017),
                            (("draws", 3, "dynamic"), True), (("draws", 3, "stableId"), "3")):
            altered = deepcopy(second)
            parent = altered["frames"][1]
            for key in path[:-1]:
                parent = parent[key]
            parent[path[-1]] = value
            with self.subTest(path=path), self.assertRaises(ValueError):
                check._semantics(first, altered, "/children/1/overrides/0/value")

    def test_late_changes_to_readback_and_job(self):
        a, b, ap, bp = self.evidence("normal")
        read = Path.read_bytes
        for target in (a / "readbacks/1.rgba", b / "processes.jsonl", a / "events.jsonl", b / "work/assets/scene.json"):
            def altered(path):
                raw = read(path)
                return raw + b" " if path == target else raw
            with self.subTest(file=target), patch.object(Path, "read_bytes", altered), self.assertRaises(ValueError):
                check.compare(a, b, a_pin=ap, b_pin=bp)


if __name__ == "__main__":
    unittest.main()
