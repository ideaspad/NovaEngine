"""Independent regression for the Starport input table and rejected command traces."""
import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from starport.routes import routes
from starport.verify import check_frame, verify


def sample(event, *, center_y=918, slots=(7, 9, 11), offsets=(), alpha=255):
    """Small hand-built 1080 x 1800 samples for checker failures, never game evidence."""
    def sprite(tag, x, y, w, h, texture=None, a=255):
        return dict(tag=tag, slot=texture or tag, x=x, y=y, w=w, h=h, alpha=a)

    sprites = [
        sprite(1, 0, 0, 1080, 1800), sprite(2, 61, 516, 288, 192), sprite(3, 240, 1191, 600, 84),
        *(sprite(100 + i, 530 + dx, center_y + 150, 20, 20, 6, alpha) for i, dx in enumerate(offsets)),
        sprite(5, 504, center_y + 111, 72, 25), sprite(4, 420, center_y - 144, 240, 288),
        sprite(7, 216, 167, 648, 109, slots[0]), sprite(9, 81, 1454, 378, 152, slots[1]),
        sprite(11, 621, 1454, 378, 152, slots[2]),
    ]
    return {"input": dict(event), "sprites": sprites}


class StarportCases(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.plan = routes()
        cls.index = {(row["input"]["session"], row["input"]["step"]): row for row in cls.plan["frames"]}

    def row(self, case, step, size="1080x1800"):
        return self.index[f"{size}/{case}/1", step]

    def test_centers_and_boundary_pixels(self):
        cards = self.plan["cards"]
        self.assertEqual([(c["left"], c["right"]) for c in cards],
                         [([270, 1530], [810, 1530]), ([270, 2040], [810, 2040]),
                          ([180, 1360], [540, 1360]), ([192, 870], [576, 870]), ([98, 725], [295, 725])])
        self.assertEqual(self.row("hits", "right-miss-1")["input"]["x"], 999)
        self.assertEqual(self.row("hits", "recover-land")["input"]["x"], 998)
        self.assertEqual(self.row("hits", "unchanged-width", "393x853")["input"]["x"], 368)
        self.assertEqual(len(self.index), 1620)

    def test_landing_is_independent_of_the_action_label(self):
        heights = [307.74528, 190.79424, 68.86656, 1.68192]
        for i, px in enumerate(heights, 1):
            row = self.row("round-trip", f"land-{i}")
            self.assertEqual(row["labels"], ["STARPORT", "中文", "LAUNCH"])
            self.assertEqual(row["input"]["dtNs"], 100_000_000)
            self.assertEqual(row["phase"], "descending")
            self.assertAlmostEqual(row["aboveFloorPx"], px)
        for case, step, phase in (("late-switch", "switch-at-400", "descending"),
                                  ("late-reverse", "reverse-at-400", "ascending")):
            row = self.row(case, step)
            self.assertEqual((row["input"]["dtNs"], row["phase"]), (0, phase))
            self.assertAlmostEqual(row["aboveFloorPx"], 1.68192)
        self.assertEqual(self.row("late-switch", "first-ground")["labels"], ["星港", "EN", "升空"])
        self.assertEqual(self.row("round-trip", "first-ground")["aboveFloorPx"], 0)
        self.assertEqual(self.row("round-trip", "relaunch")["labels"][-1], "LAND")

    def test_trial_changes_only_lift(self):
        trial = routes(trial=True)
        self.assertEqual((self.plan["cards"][0]["airY"], trial["cards"][0]["airY"]), (558, 594))
        for base, changed in zip(self.plan["frames"], trial["frames"], strict=True):
            for key in ("input", "slots", "phase", "plume"):
                self.assertEqual(base[key], changed[key])
            self.assertAlmostEqual(base["aboveFloorPx"] * .9, changed["aboveFloorPx"])
            self.assertAlmostEqual(base["centerY"] + base["aboveFloorPx"],
                                   changed["centerY"] + changed["aboveFloorPx"])

    def test_reject_ground_one_tick_early_then_recover(self):
        row = self.row("round-trip", "land-4")
        good = sample(row["input"], center_y=918.88236, offsets=[10], alpha=23)
        bad = copy.deepcopy(good)
        bad["sprites"][-4]["y"] += 1.68192
        with self.assertRaisesRegex(ValueError, "rocket Y.*descending"):
            check_frame(row, bad)
        check_frame(row, good)

    def test_reject_stale_release_and_frame_reuse(self):
        for step in ("drag-across", "gap", "late-release", "new-layout-release"):
            row = self.row("hits", step)
            with self.assertRaisesRegex(ValueError, "wrong labels"):
                check_frame(row, sample(row["input"], slots=(7, 9, 12)))
        row = self.row("hits", "late-release")
        with self.assertRaisesRegex(ValueError, "frame order"):
            check_frame(row, sample(self.row("hits", "press")["input"]))
        check_frame(row, sample(row["input"]))

    def test_reject_wrong_game_variant_and_short_trace(self):
        trace = dict(format="starport.commands.v1", game="starport", baseline="1dcaa0d",
                     liftPercent=20, frames=[])
        for field, value in (("game", "starfall"), ("baseline", "new"), ("liftPercent", 18)):
            with self.assertRaisesRegex(ValueError, field):
                verify({**trace, field: value})
        with self.assertRaisesRegex(ValueError, "1620 frames"):
            verify(trace)

    def test_check_centers_threshold_and_timing(self):
        rows = [self.row("exhaust", f"hz120-{n}") for n in range(1, 241)]
        self.assertEqual(sum(r["input"]["dtNs"] for r in rows), 2_000_000_000)
        self.assertEqual([r["plume"] for r in rows], ["live"] * 120 + ["steady"] * 120)
        row = rows[-1]
        good = sample(row["input"], center_y=563.628, slots=(8, 10, 14),
                      offsets=[-15] * 3 + [15] * 3, alpha=64)
        self.assertEqual(check_frame(row, good), [3, 3])
        for field, value in (("x", 516), ("alpha", 63), ("y", 670)):
            bad = copy.deepcopy(good)
            bad["sprites"][3][field] = value
            with self.assertRaisesRegex(ValueError, "exhaust"):
                check_frame(row, bad)


if __name__ == "__main__":
    unittest.main()
