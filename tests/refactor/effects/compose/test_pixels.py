"""Unit tests for the pixel oracle. Optional --evidence verifies a real capture without rewriting it."""
import argparse
import base64
import json
from pathlib import Path
import shutil
import sys
import unittest

import pixels as px


class PixelChecks(unittest.TestCase):
    def test_rounding_and_channel_bounds(self):
        canvas = px.Canvas()
        canvas.draw((0, 0, 0, 0, 0, 1, 1, 0x203048ff))
        canvas.draw((6, px.RED, 7, 0, 0, 1, 1, 0xffffff80))
        self.assertEqual(canvas.cpu[:4], bytes((144, 24, 36, 255)))
        self.assertEqual(canvas.maximum, 1)
        test = canvas.cpu.copy()
        test[:3] = bytes((145, 23, 35))
        result = px.compare(canvas, test, "rounding")
        self.assertEqual(result["maxChannelError"], [1, 1, 1, 0])
        test[2] = 34
        with self.assertRaisesRegex(ValueError, "1 out-of-bound"):
            px.compare(canvas, test, "rounding")
        canvas.draw((7, 0, 0, 0, 0, 1, 1, 0xffffffff))
        self.assertEqual(canvas.low[:4], bytes([255] * 4))

    def test_alpha_and_uncovered_pixels_are_exact(self):
        canvas = px.Canvas()
        canvas.draw((5, 0, 0, 3, 5, 2, 1, 0xff00ff00))
        self.assertEqual(canvas.cpu, px.CLEAR)
        for i in (0, (5 * px.WIDTH + 3) * 4, len(px.CLEAR) - 1):
            image = canvas.cpu.copy()
            image[i] ^= 1
            with self.assertRaisesRegex(ValueError, "out-of-bound"):
                px.compare(canvas, image, "clear")
        with self.assertRaisesRegex(ValueError, "tightly packed"):
            px.compare(canvas, px.CLEAR[:-4], "truncated")

    def test_mask_runs_and_partial_coverage(self):
        mask = bytearray(60 * 44)
        mask[58:63] = bytes((128, 128, 128, 255, 0))
        glyph = dict(row=9, x=680, y=248, width=60, height=44, coverage=base64.b64encode(mask))
        self.assertEqual(list(px.glyph_runs(glyph, 9, 680)), [
            (9, 0, 0, 738, 248, 2, 1, 0xffc43480),
            (9, 0, 0, 680, 249, 1, 1, 0xffc43480),
            (9, 0, 0, 681, 249, 1, 1, 0xffc434ff)])
        glyph["coverage"] = "AA=="
        with self.assertRaisesRegex(ValueError, "invalid glyph"):
            list(px.glyph_runs(glyph, 9, 680))

    def test_pixel_centres_and_nested_clip(self):
        dots = [dict(localId=px.STAR, x=x, y=y, width=2, height=2, rgba=0xffffffff)
                for x, y in ((8, 0), (77, 1), (.5, .5), (76, 52))]
        self.assertEqual([q[3:7] for q in px.particles(dots, True)],
                         [(671, 242, 2, 1), (664, 242, 1, 1), (739, 293, 1, 1)])
        self.assertEqual([q[3:7] for q in px.particles(dots, False)],
                         [(671, 241, 2, 2), (740, 242, 2, 2), (663, 241, 2, 2), (739, 293, 2, 2)])

    def test_clip_uses_distinct_pixels(self):
        dots = [dict(localId=px.STAR, x=x-663, y=y-241, width=2, height=2, rgba=0xffffff40)
                for x, y in px.CLIP_ORIGINS]
        all_pixels = {p for q in px.particles(dots, False) for p in px.indices(q[3:7])}
        clipped = {p for q in px.particles(dots, True) for p in px.indices(q[3:7])}
        self.assertEqual((len(clipped), len(all_pixels - clipped)), (14, 32))
        self.assertIn(241 * 960 + 671, all_pixels - clipped)
        self.assertIn(264 * 960 + 740, all_pixels - clipped)
        self.assertIn(242 * 960 + 671, clipped)

    def test_difference_requires_coverage_and_reports_first_pixel(self):
        image = bytearray(px.CLEAR)
        image[-4] = 100
        image[4 * (px.WIDTH + 77)] = 150
        delta = px.contrast("wrong", px.CLEAR, image, {px.WIDTH + 77, px.WIDTH * px.HEIGHT - 1})
        self.assertEqual((delta["first"]["x"], delta["first"]["y"], delta["changed"]), (77, 1, 2))
        with self.assertRaisesRegex(ValueError, "outside coverage"):
            px.contrast("wrong", px.CLEAR, image, {px.WIDTH + 77})
        with self.assertRaisesRegex(ValueError, "no visible"):
            px.contrast("wrong", image, image, set())

    def test_first_channel_at_overlap_changes_with_order(self):
        star = (8, px.RED, 7, 705, 255, 2, 1, 0xffffff80)
        text = (9, 0, 0, 706, 255, 2, 1, 0xffc434ff)
        a, b = px.Canvas(), px.Canvas()
        a.draw(star)
        a.draw(text)
        b.draw(text)
        b.draw(star)
        result = px.contrast("wrong", a.cpu, b.cpu, {255 * px.WIDTH + 706})
        self.assertEqual(result["first"]["expected"], [255, 196, 52, 255])
        self.assertEqual(result["first"]["actual"], [255, 98, 26, 255])

    def test_probe_must_hit_ink_over_particles(self):
        def hit(x, y, row):
            if row is None:
                return dict(x=x, y=y, row=0xffffffff, input="Pass", action=0)
            return dict(x=x, y=y, row=row, input="Receive", action=1)
        frame = dict(name="sample", hits=[hit(704, 262, 5), hit(224, 262, 0), hit(739, 262, 5),
                                          hit(740, 262, None), hit(704, 293, 5), hit(704, 294, 5),
                                          hit(704, 302, None), hit(710, 271, 5)])
        overlap = {271 * px.WIDTH + 710}
        px.check_hits(frame, overlap)
        with self.assertRaisesRegex(ValueError, "extra probe"):
            px.check_hits(frame, set())
        frame["hits"][-1]["row"] = 9
        with self.assertRaisesRegex(ValueError, "hit at"):
            px.check_hits(frame, overlap)


def rejections(source, out, baseline):
    """Retain the four altered copies and the first rejection for each outside the project."""
    out = out.resolve()
    if out.is_relative_to(Path(__file__).resolve().parents[4]) or out.is_relative_to(source.resolve()):
        raise ValueError("use a new negative-output directory outside checkout and evidence")
    out.mkdir(parents=True)
    rejected = {}
    cases = {"missing-swap": "wrong: ", "clip-leak": "clip: ",
             "wrong-hit": "sample: hit at", "changed-redraw": "restore: not a byte-identical redraw"}
    for case, message in cases.items():
        target = out / case
        target.mkdir()
        for name in ("evidence.json", *(n + ".rgba" for n in px.FRAMES)):
            shutil.copyfile(source / name, target / name)
        if case == "missing-swap":
            shutil.copyfile(target / "sample.rgba", target / "wrong.rgba")
        elif case == "clip-leak":
            frame = next(f for f in json.loads((target / "evidence.json").read_bytes())["frames"]
                         if f["name"] == "clip")
            model, _, _ = px.render(frame, clipped=False)
            (target / "clip.rgba").write_bytes(model.cpu)
        elif case == "wrong-hit":
            path = target / "evidence.json"
            doc = json.loads(path.read_bytes())
            sample = next(f for f in doc["frames"] if f["name"] == "sample")
            sample["hits"][-1]["row"] = 9
            path.write_text(json.dumps(doc), "utf-8")
        else:
            # One LSB at the translucent sword passes blending tolerance, but must fail replay identity.
            path = target / "restore.rgba"
            image = bytearray(path.read_bytes())
            pos = 4 * (246 * px.WIDTH + 668)
            image[pos] += -1 if image[pos] >= 144 else 1
            path.write_bytes(image)
        try:
            px.verify(target)
        except ValueError as exc:
            if not str(exc).startswith(message) or (
                    case in ("missing-swap", "clip-leak") and "out-of-bound pixels" not in str(exc)):
                raise
            rejected[case] = str(exc)
        else:
            raise AssertionError(f"accepted {case}")
    if px.verify(source) != baseline:
        raise AssertionError("clean replay did not recover")
    (out / "reject.json").write_text(json.dumps(rejected, indent=2), "utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--evidence", type=Path)
    parser.add_argument("--negative-out", type=Path)
    options, rest = parser.parse_known_args()
    if options.negative_out and not options.evidence:
        parser.error("--negative-out requires --evidence")
    if not unittest.main(argv=[sys.argv[0], *rest], exit=False).result.wasSuccessful():
        sys.exit(1)
    if options.evidence:
        report = px.verify(options.evidence)
        if options.negative_out:
            rejections(options.evidence, options.negative_out, report)
        print(json.dumps(report, sort_keys=True))
