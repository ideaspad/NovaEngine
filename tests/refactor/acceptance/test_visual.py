"""TEST-011-14. Unit checks and optional corruption replay against a recorded Windows run."""
import argparse
import base64
import json
from pathlib import Path
import shutil
import sys
import unittest

import visual as v


class PixelChecks(unittest.TestCase):
    def test_glyph_runs_and_position(self):
        coverage = bytes([0, 75, 75, 179, 0, 255]) + bytes(60 * 44 - 6)
        label = v.CARDS[1]._replace(glyph_hash=v.digest(coverage))
        glyph = dict(row=9, x=680, y=248, width=60, height=44, coverage=base64.b64encode(coverage).decode())
        self.assertEqual(list(v.strokes(glyph, label, 9)), [
            (9, 0, 0, 681, 248, 2, 1, 0xffc4344b),
            (9, 0, 0, 683, 248, 1, 1, 0xffc434b3),
            (9, 0, 0, 685, 248, 1, 1, 0xffc434ff),
        ])
        for bad in (dict(x=681), dict(coverage="AA=="), dict(row=4), dict(coverage=":")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                list(v.strokes(glyph | bad, label, 9))

    def test_color_order_and_bounds(self):
        panel = v.Quad(5, 0, 0, 0, 0, 3, 1, 0x203048ff)
        icon = v.Quad(6, v.BLADE, 7, 0, 0, 3, 1, 0xffffff80)
        ink = v.Quad(9, 0, 0, 1, 0, 1, 1, 0xffc434ff)
        partial = ink._replace(x=2, rgba=0xffc43480)
        screen = v.Reference([panel, icon, ink, partial])
        self.assertEqual(list(screen.image[:12]), [144, 24, 36, 255, 255, 196, 52, 255, 200, 110, 44, 255])
        self.assertNotIn(1, screen.bounds)
        with self.assertRaisesRegex(ValueError, "pixel"):
            screen.compare(v.Reference([panel, ink, icon, partial]).image)
        for channel, delta, passed in ((0, -1, True), (1, 1, True), (0, 2, False), (3, -1, False),
                                       (4, -1, False), (12, 1, False)):
            with self.subTest(channel=channel, delta=delta):
                actual = screen.image.copy()
                actual[channel] += delta
                if passed:
                    self.assertEqual(screen.compare(actual)["quantizedPixels"], 1)
                else:
                    with self.assertRaises(ValueError):
                        screen.compare(actual)

    def test_exclusive_area_and_opaque_ink(self):
        background = v.Quad(5, 0, 0, 660, 238, 80, 64, 0x203048ff)
        icon = v.Quad(6, v.BLADE, 7, *v.RIGHT, 0xffffffff)
        ink = [v.Quad(9, 0, 0, 689, 268, 2, 1, 0xffc434ff),
               v.Quad(9, 0, 0, 688, 268, 1, 1, 0xffc43480)]
        a = v.Reference([background, icon, *ink])
        b = v.Reference([background, icon._replace(rgba=0xffffff80), *ink])
        result = v.contrast(a.image, b.image, a, b)
        self.assertEqual(result["changedPixels"], 24 * 24 - 2)
        self.assertEqual(result["opaqueInk"], 2)
        self.assertEqual(result["partialInk"], 1)
        for x, y in ((689, 268), (692, 246), (668, 270), (188, 246), (0, 0)):
            wrong = b.image.copy()
            wrong[(y * v.WIDTH + x) * 4] ^= 1
            with self.subTest(x=x, y=y), self.assertRaisesRegex(ValueError, "outside visible"):
                v.contrast(a.image, wrong, a, b)
        with self.assertRaisesRegex(ValueError, "missing expected"):
            v.contrast(a.image, a.image, a, b)

    def test_batches_and_receipt(self):
        q = v.Quad(0, 0, 0, 180, 238, 120, 64, 0x183453ff)
        icon = v.Quad(1, v.BLADE, 7, 188, 246, 24, 24, 0xffffffff)
        quads = [q, icon, q, q]
        view = {"quads": [row._asdict() for row in quads]}
        receipt = dict(records=4, drawCalls=3, status=0, readback=1, presented=1, submitted=1)
        self.assertEqual(v.check_batch(view, quads, receipt), [1, 1, 2])
        for bad in (dict(records=3), dict(drawCalls=2), dict(readback=0), dict(presented=0),
                    dict(submitted=0), dict(readback=True)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                v.check_batch(view, quads, receipt | bad)
        for bad in (dict(slice=8), dict(row=6), dict(width=23), dict(rgba=0xffffff80)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                v.check_batch({"quads": [q._asdict(), icon._asdict() | bad, q._asdict(), q._asdict()]},
                              quads, receipt)

    def test_replay_must_match_even_inside_tolerance(self):
        screen = v.Reference([v.Quad(6, v.BLADE, 7, 0, 0, 1, 1, 0xffffff80)])
        alternate = screen.image.copy()
        alternate[0] -= 1
        screen.compare(alternate)
        with self.assertRaisesRegex(ValueError, "first change"):
            v.exact(screen.image, alternate, "restart")
        with self.assertRaises(ValueError):
            screen.compare(alternate[:-1])

    def test_json_and_size(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            json.loads('{"readback":0,"readback":1}', object_pairs_hook=v.unique)
        with self.assertRaisesRegex(ValueError, "invalid"):
            json.loads('{"scale":NaN}', parse_constant=v.invalid)
        with self.assertRaisesRegex(ValueError, "tightly packed"):
            list(v.differences(v.CLEAR, v.CLEAR[:-1]))


def overwrite(image, x, y, rgba):
    start = 4 * (v.WIDTH * y + x)
    image[start:start + len(rgba)] = rgba


def near_match(image):
    """Nudge one fractional pixel within tolerance. Its peer still must match exactly."""
    p = 4 * (v.WIDTH * 246 + 668)
    image[p] = 143 if image[p] == 144 else 144


def corruptions():
    # label, path relative to record, frame, change, expected rejection
    yield "left", "normal", "initial", lambda f, b: overwrite(b, 188, 246, b"\0"), "pixel (188, 246)"
    yield "right", "normal", "initial", lambda f, b: overwrite(b, 668, 246, b"\0"), "pixel (668, 246)"
    yield "outside", "normal", "initial", lambda f, b: overwrite(b, 692, 246, b"\xff"), "pixel (692, 246)"
    yield "alpha", "normal", "initial", lambda f, b: overwrite(b, 0, 0, bytes(4)), "pixel (0, 0)"
    yield "truncated", "normal", "initial", lambda f, b: b.pop(), "byte count"
    yield "glyph", "normal", "initial", lambda f, b: f["view"]["glyphs"].reverse(), "glyph"

    def wrong_mask(f, _):
        mask = f["view"]["glyphs"][1]
        raw = bytearray(base64.b64decode(mask["coverage"]))
        raw[0] ^= 1
        mask["coverage"] = base64.b64encode(raw).decode()

    yield "mask", "normal", "initial", wrong_mask, "A8"
    yield "clip", "normal", "initial", lambda f, b: f["view"]["rows"][8]["clip"].update(width=80), "clip"
    yield "transform", "normal", "initial", lambda f, b: f["view"]["rows"][1]["transform"].update(m02=189), "m02"
    yield "position", "normal", "initial", lambda f, b: f["view"]["quads"][2].update(y=100), "quad 2.y"
    yield "origin", "normal", "initial", lambda f, b: f["view"]["origins"][9].update(text="左卡"), "origin"
    yield "batch", "normal", "initial", lambda f, b: f["receipt"].update(drawCalls=1), "drawCalls"
    yield "readback", "normal", "initial", lambda f, b: f["receipt"].update(readback=0), "readback"
    yield "presentation", "normal", "initial", lambda f, b: f["receipt"].update(presented=0), "presented"
    yield "recovery", "normal", "repaired", lambda f, b: overwrite(b, 668, 246, b"\x90"), "pixel"
    yield "cover", "normal", "occluded", lambda f, b: overwrite(b, 680, 258, b"\xff"), "pixel"
    yield "clear", "normal", "clear", lambda f, b: overwrite(b, 680, 258, b"\x40"), "pixel"

    def flat_icon(_, image):
        # Old whole-rectangle predicate loses the label's foreground.
        for y in range(246, 270):
            overwrite(image, 668, y, bytes((144, 24, 36, 255)) * 24)

    yield "flat", "normal", "applied", flat_icon, "pixel"
    yield "preview", "normal/preview", "initial", lambda f, b: near_match(b), "preview must reproduce"
    yield "restart", "normal/restart", "initial", lambda f, b: near_match(b), "restart must reproduce"
    yield "reordered", "reordered", "applied", lambda f, b: f["view"]["rows"][6].update(opacity=1), "171.opacity"
    yield "sourceLeak", "pack", "initial", lambda f, b: f["reads"].append("assets/panel.json"), "source dependency"
    yield "package", "pack", "initial", lambda f, b: near_match(b), "source and pack B"


def corrupt(record, out):
    """Never modify a capture. Persist each corrupted pair and the associated diagnostic."""
    destination = v.output_folder(record, out)
    root = destination / "baseline"
    for folder in ("normal", "normal/preview", "normal/restart", "reordered",
                   "reordered/preview", "reordered/restart", "pack"):
        shutil.copytree(record / folder / "evidence", root / folder / "evidence")
    summary = v.verify(root)
    rejected = {}
    for label, folder, name, mutate, reason in corruptions():
        path = root / folder / "evidence"
        document = path / (name + ".json")
        image = path / (name + ".rgba")
        original, rgba = document.read_bytes(), image.read_bytes()
        frame, data = json.loads(original), bytearray(rgba)
        mutate(frame, data)
        frame["sha256"] = v.digest(data)
        pair = destination / label
        pair.mkdir()
        altered = json.dumps(frame, ensure_ascii=False, allow_nan=False).encode("utf-8")
        (pair / document.name).write_bytes(altered)
        (pair / image.name).write_bytes(data)
        try:
            document.write_bytes(altered)
            image.write_bytes(data)
            try:
                v.verify(root)
            except ValueError as exc:
                message = str(exc)
                (pair / "failure.txt").write_text(message + "\n", encoding="utf-8")
                if reason not in message:
                    raise AssertionError(f"{label}: wrong rejection {message}") from exc
                rejected[label] = dict(frame=document.relative_to(root).as_posix(), failure=message)
            else:
                raise AssertionError(f"{label}: bad capture was accepted")
        finally:
            document.write_bytes(original)
            image.write_bytes(rgba)
    if v.verify(root) != summary:
        raise AssertionError("restored evidence differs")
    result = dict(passed=True, frames=summary["frameCount"], rejected=rejected, restored=True)
    (destination / "summary.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    if "--record" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--record", type=Path, required=True)
        parser.add_argument("--out", type=Path, required=True)
        corrupt(**vars(parser.parse_args()))
    else:
        unittest.main()
