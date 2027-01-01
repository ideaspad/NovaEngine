"""Portable receipts must point at the same reviewed local frames and observations."""
import json
from html.parser import HTMLParser
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from handoff import HERE, FOLLOW, cards, digest, save_pixels, write_card


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.links = []

    def handle_starttag(self, tag, attrs):
        for key, value in attrs:
            if key in ("href", "src"):
                self.links.append(value)


class Handoff(unittest.TestCase):
    def test_landing_page_has_only_known_relative_destinations(self):
        parser = Links()
        parser.feed((HERE / "start.html").read_text(encoding="utf-8"))
        expected = ["handoff.json", "SHA256SUMS.txt", "Showcase.html", "Nova-S3-Inspect.zip"]
        for game in ("Starfall", "Starport"):
            expected.extend([game + "-S3-win-x64.zip", game + "/edited/screen.png"])
        self.assertCountEqual(parser.links, expected + [name + "/index.html" for name in FOLLOW])

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.target = self.root / "out"
        self.report = dict(game="Starport", manifest="a" * 64, mode="presented", ok=True, views=[])
        self.size = (2, 3)
        for n, (label, value) in enumerate(zip(("original", "edited", "custom"), (378, 420, 1))):
            source = self.root / label
            (source / "client").mkdir(parents=True)
            frame = b"P6\n2 3\n255\n" + bytes([n] * 18)
            file = source / "client/pick.ppm"
            file.write_bytes(frame)
            save_pixels(frame, self.size, source / "screen.png")
            placement = "16" if n == 0 else "18"
            pixel = dict(covered=n < 2, point=[.5, 1.5], rgb="#" + ("%02x" % n) * 3)
            event = dict(pixel=pixel, hostBound=False, screen=digest(file), runtime=value, point=[0, 1],
                         frame=3, submission=19, png="C:/never/package/this")
            self.report["views"].append(dict(placement=placement, field="width", path="/children/0",
                address=dict(placements=[placement], field="width"), layers=[], file="Assets/port.json", stage=label,
                value=value, presented=event))
        write_card(self.root, self.report)

    def collect(self, pin=None):
        path = self.root / "result.json"
        path.write_text(json.dumps(self.report), encoding="utf-8")
        with patch.dict("handoff.SIZES", {"Starport": self.size}):
            return cards(self.root, pin or digest(path), "Width-1", self.target, "a" * 64)

    def test_move_only_the_portable_card(self):
        record = self.collect()
        self.assertEqual(len(record["stages"]), 3)
        self.assertFalse(record["stages"][2]["pixel"]["covered"])
        self.assertNotIn("never/package", json.dumps(record))
        self.assertEqual(digest(self.target / "index.html"), digest(self.root / "index.html"))
        self.assertEqual(len(list(self.target.rglob("*.png"))), 3)
        self.assertFalse(list(self.target.rglob("*.json")))

    def test_wrong_pin_or_missing_pixel_evidence(self):
        with self.assertRaisesRegex(ValueError, "changed result"):
            self.collect("b" * 64)
        self.report["views"][0]["presented"]["pixel"]["covered"] = False
        with self.assertRaisesRegex(ValueError, "coverage"):
            self.collect()

    def test_reject_changed_window_or_png(self):
        capture = self.root / "original/client/pick.ppm"
        raw = capture.read_bytes()
        capture.write_bytes(raw[:-1])
        with self.assertRaisesRegex(ValueError, "pixels"):
            self.collect()
        capture.write_bytes(raw)
        (self.root / "original/screen.png").write_bytes(b"not the displayed frame")
        with self.assertRaisesRegex(ValueError, "PNG"):
            self.collect()


if __name__ == "__main__":
    unittest.main()
