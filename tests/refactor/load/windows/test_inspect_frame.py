"""Analytic controls and optional replay of an externally pinned Windows run."""
from copy import deepcopy
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import inspect_frame as check
finally:
    sys.path.pop(0)

f = check.f


def panel():
    rows = []
    for slot, x, width in (("16", 180, 120), ("17", 660, 80)):
        for view, rect in (("UI", [x, 238, width, 64]), ("Scene", [x + 8, 246, 24, 24])):
            sword = view == "Scene"
            rows.append(dict(rootGuid=f.SCENE_GUID if sword else f.UI_GUID, placements=[slot, "4"],
                             view=view, rect=rect, sourceDigest="active", generation=4,
                             tag=int(slot) + (1000 if sword else 0), dynamic=False,
                             runtime=.5 if sword else 1, authored=.5 if sword else 1,
                             color=0xffffff80 if sword else 0x60ffffff))
    return rows


def image():
    raw = bytearray(b"\0\0\0\xff" * (960 * 540))
    for x, w in ((180, 120), (660, 80)):
        for y in range(238, 302):
            offset = (y * 960 + x) * 4
            raw[offset:offset + w * 4:4] = bytes([96]) * w
            if 246 <= y < 270:
                raw[offset + 32:offset + 128:4] = bytes([176]) * 24
    return raw


class FrameTests(unittest.TestCase):
    def setUp(self):
        self.draws = panel()
        self.row = dict(session="s", readback="sha", activeDigest="active", layout=4,
                        draws=self.draws, instances=deepcopy(self.draws), receipt={})
        self.trace = dict(frames={3: self.row}, latest=3, layout=4, projectDigest="active")

    def pick(self, x=670, y=250, **options):
        return check.locate(self.trace, 3, x, y, **options)

    def test_distinct_roots_contribution_hit_and_half_open_edges(self):
        picked = self.pick()
        self.assertTrue(picked["writable"])
        self.assertEqual(picked["hits"][0]["rootGuid"], f.UI_GUID)
        self.assertEqual(picked["address"]["rootGuid"], f.SCENE_GUID)
        self.assertEqual(picked["address"]["placements"], ["17", "4"])
        self.assertEqual([p["tag"] for p in picked["contributors"]], [1017, 17])
        self.assertAlmostEqual(picked["contributors"][0]["contribution"], 128 / 255)
        self.assertAlmostEqual(picked["contributors"][1]["contribution"], 127 / 255)
        self.assertEqual([p["tag"] for p in self.pick(739, 270)["hits"]], [17])
        self.assertEqual(self.pick(740, 270)["hits"], [])
        self.assertIsNone(self.pick(720, 270)["address"])
        with self.assertRaises(check.ObservationError):
            self.pick(-1, 250)

    def test_stale_and_loss_of_evidence(self):
        for opts in (dict(session="other"), dict(generation=3), dict(digest="before")):
            self.assertIn("stale", self.pick(**opts)["reasons"])
        self.trace["latest"] = 4
        self.assertFalse(self.pick()["writable"])
        self.trace["latest"] = 3
        self.row["readback"] = None
        self.assertEqual(self.pick()["contributors"], [])
        self.assertIn("unpresented", self.pick()["reasons"])

    def test_old_binding_masked_duplicate_ambiguous_and_hidden(self):
        sword = self.draws[-1]
        sword["sourceDigest"] = "old"
        self.assertIn("old_binding", self.pick()["reasons"])
        sword["sourceDigest"] = "active"
        sword["dynamic"] = True
        self.assertIn("masked", self.pick()["reasons"])
        sword["dynamic"] = False
        self.row["instances"].append(dict(sword))
        self.assertIn("shared_placement", self.pick()["reasons"])
        self.draws.append(dict(sword))
        self.assertIn("ambiguous", self.pick()["reasons"])
        self.draws[-1] = dict(self.draws[2])
        self.assertIn("occluded", self.pick()["reasons"])
        self.assertFalse(self.pick()["writable"])

    def test_checks_whole_image_not_just_probe_points(self):
        raw = image()
        check.check_pixels(self.draws, raw)
        for index in [0, -1, (251 * 960 + 683) * 4, (240 * 960 + 663) * 4 + 2]:
            bad = raw.copy()
            bad[index] ^= 4
            with self.assertRaisesRegex(check.ObservationError, "pixel mismatch"):
                check.check_pixels(self.draws, bad)
        with self.assertRaisesRegex(check.ObservationError, "truncated"):
            check.check_pixels(self.draws, raw[:-1])

    def test_wrong_order_duplicate_record_and_spurious_input(self):
        wrong = dict(tag=17, slot=0, x=180, y=238, width=120, height=64, rgba=0x60ffffff)
        with self.assertRaises(check.ObservationError):
            check.check_draws([wrong] * 4, self.draws)
        with self.assertRaises(check.ObservationError):
            check.decode(b'{"frame":1,"\\u0066rame":2}')
        edge = dict(message=513, serial=1, generation=1, code=1, kind=2, x=760, y=270,
                    hasPosition=True, injected=True, result="game")
        pointer = check.Pointer()
        game = dict(hit=0, consumed=False, clicks=0, clicked=0)
        pointer.route(edge, game, ["DOWN", "760", "270"], self.draws)
        with self.assertRaisesRegex(check.ObservationError, "replayed"):
            pointer.route(edge, game, ["DOWN", "760", "270"], self.draws)
        with self.assertRaisesRegex(check.ObservationError, "spurious"):
            pointer.route(edge, game, ["RELOAD"], self.draws)

    @unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires RFTYPE-03 full types")
    def test_reordered_scene_does_not_rebind_ui_and_source_errors(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "project"
            f.make_project(path, Path(os.environ["NOVA_REF_TYPES"]))
            files = check.snapshot(path)
            model = check.projection(files)
            self.assertEqual(model[3]["authored"], 0.5)
            self.assertEqual(model[2]["authored"], 1)
            scene = json.loads(files[f.SCENE_PATH])
            scene["children"].reverse()
            files[f.SCENE_PATH] = json.dumps(scene).encode()
            moved = check.projection(files)
            self.assertEqual(moved[3]["path"], "/children/0/overrides/0/value")
            self.assertEqual(moved[3]["placements"], ["17", "4"])
            self.assertEqual(moved[2]["layer"], "default")
            original = files[f.UI_PATH]
            files[f.UI_PATH] = original.replace(b'"width": 80', b'"width": 0')
            self.assertIsNone(check.candidate(files, "RELOAD", dict(code="empty_preview_control",
                              file=f.UI_PATH, path="/children/1/layout/width")))
            files[f.UI_PATH] = original[:100]
            self.assertIsNone(check.candidate(files, "RELOAD", dict(code="invalid_json", file=f.UI_PATH)))
            files[f.UI_PATH] = original
            self.assertEqual(check.candidate(files, "RELOAD", None), moved)


@unittest.skipUnless(os.environ.get("NOVA_REF_FRAME_ROOT"), "requires Windows DRIVE archive")
class RecordingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(os.environ["NOVA_REF_FRAME_ROOT"])
        cls.pin = os.environ["NOVA_REF_FRAME_PIN"]
        cls.trace = check.inspect_trace(cls.root, pin=cls.pin)

    def test_accepted_failed_and_recovered_presentations(self):
        frames = list(self.trace["frames"].values())
        self.assertEqual([item["error"]["code"] for item in frames if item["error"]],
                         ["invalid_json", "missing_slice", "empty_preview_control", "stale_request",
                          "upload_failed", "present_failed"])
        self.assertEqual([r["layout"] for r in frames if r["published"]], [1, 2, 3, 4])
        self.assertEqual([t["label"] for t in self.trace["timings"]], ["resize", "scene", "stars"])
        rejected, = [f for f in frames if not f["receipt"]["presented"]]
        self.assertNotEqual(rejected["layout"], rejected["drawLayout"])
        self.assertIsNone(rejected["readback"])
        self.assertEqual(rejected["instances"][2]["rect"][2], 80)
        self.assertEqual(rejected["draws"][2]["rect"][2], 120)
        self.assertEqual(frames[rejected["frame"]]["inputFrame"], rejected["inputFrame"])

    def test_cancel_old_press_on_width_and_identity_only_changes(self):
        for timing in self.trace["timings"][:2]:
            index = timing["frame"]
            down, current, up = [self.trace["frames"][k] for k in (index - 1, index, index + 1)]
            self.assertEqual((down["input"]["kind"], up["input"]["kind"]), (2, 3))
            self.assertEqual((down["hit"], up["hit"]), (17, 17))
            self.assertEqual(down["instances"][2]["rect"] == current["instances"][2]["rect"],
                             timing["label"] == "scene")
            self.assertEqual(down["layout"] + 1, up["inputLayout"])
            self.assertTrue(up["consumed"])
            self.assertEqual(up["clicked"], 0)
            self.assertEqual(down["clicks"], up["clicks"])

    def test_original_frame_cannot_authorize_current_edit(self):
        old = check.locate(self.trace, 1, 680, 258)
        self.assertIn("stale", old["reasons"])
        self.assertEqual(old["address"]["runtime"], 1)
        current = check.inspect_frame(self.root, self.trace["latest"], 680, 258, pin=self.pin)
        self.assertTrue(current["writable"])
        self.assertEqual(current["address"]["runtime"], .5)
        self.assertEqual(current["address"]["placements"], ["17", "4"])
        self.assertEqual(current["hits"][0]["view"], "UI")
        self.assertEqual(current["address"]["view"], "Scene")
        self.assertEqual(current["override"]["file"], f.SCENE_PATH)
        self.assertTrue(current["override"]["supplied"])
        self.assertIsNone(old["override"])
        self.assertAlmostEqual(current["rgba"][0], 176, delta=1)
        self.assertFalse(check.locate(self.trace, self.trace["latest"], 720, 270)["writable"])
        with self.assertRaisesRegex(check.ObservationError, "changed summary"):
            check.inspect_trace(self.root, pin="0" * 64)

    def test_mismatches_are_detected_after_archive_digest_checks(self):
        # Inject errors after reading the immutable archive, exercising the
        # semantic checks rather than relying on byte-level mismatches.
        original = check.events
        mutations = [
            (0, ("draws", 3, "placements"), ["16", "4"]),
            (0, ("instances", 2, "rootGuid"), f.SCENE_GUID),
            (0, ("instances", 3, "dynamic"), True),
            (0, ("instances", 1, "textureGuid"), f.SWORD_GUID),
            (0, ("instances", 1, "generation"), 2),
            (0, ("reads", 0), "not-an-input"),
            (0, ("bursts", 1, "requested"), 12),
            (1, ("draws", 3, "x"), 669),
            (1, ("draws", 1, "slot"), 1),
            (1, ("submitted",), False),
            (1, ("inputLayout",), 1),
            (1, ("presentQpc",), 0),
        ]
        for index, path, value in mutations:
            def changed(*args):
                events = original(*args)
                item = events[1][index][1]
                for key in path[:-1]:
                    item = item[key]
                item[path[-1]] = value
                return events

            with self.subTest(path=path), patch.object(check, "events", changed):
                with self.assertRaises(check.ObservationError):
                    check.inspect_trace(self.root, pin=self.pin)


if __name__ == "__main__":
    unittest.main()
