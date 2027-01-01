"""CPU-only unit tests for the Windows receipts. No interactive tests at discovery time."""
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest


def load_review():
    path = Path(__file__).with_name("review.py")
    spec = importlib.util.spec_from_file_location("desktop_review", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


review = load_review()


class DesktopReview(unittest.TestCase):
    def test_compare_visible_channels_and_scanlines(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            marker = dict(filename="001.rgba", file="split.ppm", name="split")
            raw = bytes(range(16))
            (root / marker["filename"]).write_bytes(raw)
            marker["sha256"] = sha256(raw).hexdigest()
            color = bytes([0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14])

            def pixels(rgb):
                data = b"P6\n2 2\n255\n" + rgb
                (root / marker["file"]).write_bytes(data)
                marker["screen"] = sha256(data).hexdigest()
                return review.visible(root, marker, 2, 2)

            self.assertEqual(pixels(color), color)
            for wrong in (color[6:] + color[:6], color[:-1], color + b"x", color[:-1] + b"X"):
                with self.assertRaises(ValueError):
                    pixels(wrong)
            marker["sha256"] = "1" * 64
            with self.assertRaisesRegex(ValueError, "GPU"):
                pixels(color)

    def test_isolate_visible_change(self):
        blank = bytes(18)
        image = blank[:12] + b"\xff" + blank[13:]
        result = review.delta(blank, image, 3, (1, 1, 2, 2))
        self.assertEqual(result, dict(changed=1, x=[1, 1], y=[1, 1]))
        with self.assertRaisesRegex(ValueError, "unrelated"):
            review.delta(blank, image, 3, (0, 1, 1, 2))
        with self.assertRaisesRegex(ValueError, "no visible"):
            review.delta(image, image, 3, (0, 0, 3, 2))

    def test_one_real_draw_at_the_exact_transform(self):
        geometry = [0, -96, 388, 96, 0, 78]
        row = list(struct.unpack("<6I", struct.pack("<6f", *geometry))) + [0xffffffff, 2016, 1, 16]
        frame = dict(rows=row, name="start-half")
        self.assertEqual(review.draw(frame, 2016, 1, geometry), row)
        for wrong in (dict(rows=row*2), dict(rows=[]), dict(rows=row[:8] + [7, 16])):
            with self.assertRaises(ValueError):
                review.draw(frame | wrong, 2016, 1, geometry)
        with self.assertRaises(ValueError):
            review.draw(frame, 2016, 1, [0, -96, 387, 96, 0, 78])

    def test_recording_must_be_sealed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "capture.json").write_text('{"files":{}}', encoding="ascii")
            (root / "leftover").touch()
            with self.assertRaisesRegex(ValueError, "inventory"):
                review.verify(root, "preview")

    def test_refuse_mixed_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            doc = {"files": {}, "profile": "preview", "frames": 0, "buildPin": "1", "sessionPin": "2"}
            values = {"observed": dict(closed=True, exit=0, start=dict(foregroundSeen=True),
                                       frames=[], game="Starfall", buildPin="0", sessionPin="2", profile="preview"),
                      "input": {}, "before": {}, "after": {}}
            for key, contents in values.items():
                path = root / (key + ".json")
                path.write_bytes(json.dumps(contents).encode("ascii"))
                doc["files"][path.name] = review.digest(path)
            doc["game"] = "Starfall"
            (root / "capture.json").write_text(json.dumps(doc), encoding="ascii")
            with self.assertRaisesRegex(ValueError, "incomplete"):
                review.verify(root, "preview")


if "NOVA_PLAY_EDIT_CAPTURES" in os.environ:
    class FinalReplay(unittest.TestCase):
        def test_replay_from_immutable_copies(self):
            root = Path(os.environ["NOVA_PLAY_EDIT_CAPTURES"])
            for game, numbers in [("Starfall", (23, 0, 2)), ("Starport", (87, 54, 26))]:
                with self.subTest(game=game):
                    expected = review.read(root / (game + ".json"))
                    runs = []
                    for part in ("preview", "cold", "pack"):
                        source, = [file.parent for file in root.glob(f"{part}-{game}-*/capture.json")
                                   if review.digest(file) == expected[part]["pin"]]
                        runs.append(source)
                    data = review.compare(*runs)
                    self.assertEqual((data["frames"], data["edges"], data["identical"]), numbers)
                    self.assertEqual(data, expected)


if __name__ == "__main__":
    unittest.main()
