"""Pure checks, plus optional replay with NOVA_REVISE_ROOT and NOVA_REVISE_PIN."""
from pathlib import Path
import os
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import revise_live as live
finally:
    del sys.path[0]


def image(red):
    data = bytearray(960 * 540 * 4)
    for y in range(246, 270):
        i = (960 * y + 668) * 4
        data[i:i + 96] = bytes((red, 0, 0, 255)) * 24
    return data


class Revision(unittest.TestCase):
    def test_permission_and_projection(self):
        first, second = live.policy(False, 255), live.policy(True, 143)
        self.assertNotIn("replaceLocal", first)
        self.assertIs(second["replaceLocal"], True)
        self.assertEqual(second["expected"], dict(effective=first["write"], overrideExists=True))
        self.assertEqual(live.frame.single(first["write"]), 0.30000001192092896)
        self.assertNotEqual(second["expected"]["effective"], live.frame.single(first["write"]))
        with self.assertRaises(ValueError):
            live.policy(True, 176)

    def test_boundaries_and_wrong_pixels(self):
        a, b, c = image(255), image(143), image(136)
        self.assertEqual(live._pixels(a, b, live.policy(False, 255)), 143)
        self.assertEqual(live._pixels(b, c, live.policy(True, 143)), 136)
        for pixel in (0, 960 * 258 + 200, 960 * 246 + 668, 960 * 269 + 691, 960 * 270 + 691):
            changed = c.copy()
            changed[4 * pixel] = 255
            with self.subTest(pixel=pixel), self.assertRaises(ValueError):
                live._pixels(b, changed, live.policy(True, 143))

    def test_only_single_token_may_change(self):
        scene = b'{"children":[{"localId":"16"},{"localId":"17","overrides":[{"value":0.3}]}]}'
        source = {str(i): b"0.3" for i in range(10)}
        source[live.SCENE] = scene
        revised = source | {live.SCENE: scene.replace(b"0.3", b"0.25")}
        edit = live._delta(source, revised, True)
        self.assertEqual(scene[edit["start"]:edit["end"]], b"0.3")
        for candidate in (revised | {"1": b"0.25"}, revised | {live.SCENE: revised[live.SCENE] + b" "}):
            with self.assertRaises(ValueError):
                live._delta(source, candidate, True)
        rounded = source | {live.SCENE: scene.replace(b"0.3", b"0.30000001192092896")}
        with self.assertRaisesRegex(ValueError, "old literal"):
            live._delta(rounded, revised, True)

    def test_wrong_report_is_preserved_without_launch(self):
        with tempfile.TemporaryDirectory() as folder:
            here = Path(folder).resolve()
            build, out = here / "build", here / "run"
            build.mkdir()
            report = build / "report.json"
            report.write_bytes(b"{}")
            with self.assertRaisesRegex(ValueError, "unexpected build report"):
                live.run(build, "0" * 64, report, out)
            failure = live.frame.decode((out / "failure.json").read_bytes())
            self.assertEqual(failure["stage"], "setup")
            self.assertFalse((out / "summary.json").exists())
            with self.assertRaises(ValueError):
                live.run(build, "0" * 64, report, out)

    @unittest.skipUnless(os.environ.get("NOVA_REVISE_ROOT"), "provide a sealed live recording to replay")
    def test_eight_displays_and_two_commits(self):
        root = Path(os.environ["NOVA_REVISE_ROOT"])
        path = root / "summary.json"
        self.assertEqual(live.digest(path), os.environ["NOVA_REVISE_PIN"])
        summary = live.frame.decode(path.read_bytes())
        self.assertEqual(summary["task"], live.TASK)
        self.assertEqual(live.inventory(root), summary["files"] | {"summary.json": live.digest(path)})
        sessions = set()
        previous = None
        for name in ("create", "denied", "replace"):
            here = root / name
            def read(key):
                return live.frame.decode((here / (key + ".json")).read_bytes())
            def replay(role):
                view = live.frame.inspect_trace(here / role, pin=summary["files"][f"{name}/{role}/summary.json"])
                sessions.add(view["session"])
                return view
            a, b = replay("a"), replay("b")
            review = read("review")
            base = (live.frame.snapshot(here / "a/work"), review["versions"])
            if previous:
                self.assertEqual(base, previous)
            live._inspect(here, review, read("policy"), base, a, b)
            self.assertEqual(read("query")["operation"], summary["operations"][name])
            if name == "denied":
                self.assertEqual(read("query")["state"], "missing")
                self.assertEqual(read("rejection")["preserved"], previous[1])
                self.assertFalse((here / "result.json").exists())
                continue
            p = replay("p")
            self.assertEqual(p["frames"][1]["readback"], b["frames"][1]["readback"])
            self.assertEqual(p["frames"][1]["instances"], b["frames"][1]["instances"])
            self.assertEqual(read("query"), read("result"))
            self.assertEqual(read("repeat"), read("result"))
            previous = live.frame.snapshot(here / "p/work"), read("result")["after"]
        self.assertEqual(len(sessions), 8)
        self.assertEqual(live.frame.snapshot(root / "p/work"), previous[0])


if __name__ == "__main__":
    unittest.main()
