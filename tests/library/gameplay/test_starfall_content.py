"""TEST-010-09/13. Asset and package contracts for the Starfall sample."""
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[3]
SCRIPT = ROOT / "samples/library/cook_starfall.py"
NAMES = "white ship gem rock drone spark sky title start won lost retry pause resume heart paused".split()


def png(rgba):
    def chunk(key, data):
        return struct.pack(">I", len(data)) + key + data + struct.pack(">I", zlib.crc32(key + data))

    ihdr = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(b"\0" + rgba)) + chunk(b"IEND", b""))


class StarfallContent(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.art = self.work / "art"
        self.out = self.work / "content"
        for theme in ("p", "q"):
            folder = self.art / theme
            folder.mkdir(parents=True)
            for slot, name in enumerate(NAMES):
                (folder / f"{name}.png").write_bytes(png(self.pixel(theme, slot)))

    @staticmethod
    def pixel(theme, slot):
        return bytes([slot, ord(theme), 229, 128]) if slot else bytes([255] * 4)

    def invoke(self, *args, failure=None):
        result = subprocess.run(
            [sys.executable, "-I", "-B", "-S", str(SCRIPT), "--out", str(self.out),
             "--art", str(self.art), "--target", "windows", "--profile", "shipping", *args],
            cwd=self.work, capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        if failure:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(failure, result.stderr)
            self.assertFalse((self.out / "windows/shipping/pins.json").exists())
        else:
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_pack_pixels_match_game_slots_and_retain_straight_alpha(self):
        self.invoke("--jobs", "2")
        header = (self.out / "project.h").read_text(encoding="ascii")
        self.assertEqual(header.count("Kind::Texture"), 16)
        folder = self.out / "windows/shipping"
        pins = json.loads((folder / "pins.json").read_bytes())
        self.assertNotEqual(pins["p"], pins["q"])
        for theme in ("p", "q"):
            files = folder / theme
            self.assertEqual(set(p.name for p in files.iterdir()),
                             {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"})
            self.assertEqual(pins[theme], sha256((files / "delivery.json").read_bytes()).hexdigest())
            assets = json.loads((files / "catalog.json").read_bytes())["assets"]
            self.assertEqual(len(assets), 17)
            self.assertEqual(assets["5fa1100000000100"]["pack"], "onDemand")
            data = (files / "startup.pack").read_bytes()
            for slot, name in enumerate(NAMES):
                guid = f"{0x5FA1100000000001 + slot:016x}"
                self.assertIn(f"0x{guid}ULL", header.splitlines()[slot + 3])
                row = assets[guid]
                self.assertEqual(row["key"], "starfall:art/" + name)
                self.assertEqual(row["pack"], "startup")
                # NBL1 header, Texture table header, optional local-id slice records.
                offset = row["offset"] + 24 + 16 + 24 * len(row["slices"])
                self.assertEqual(data[offset:offset + 4], self.pixel(theme, slot))

    def test_extra_asset_rejected_before_cook(self):
        (self.art / "p/extra.png").write_bytes(png(self.pixel("p", 4)))
        self.invoke(failure="texture set mismatch")

    def test_missing_slot_rejected_before_cook(self):
        (self.art / "q/paused.png").unlink()
        self.invoke(failure="texture set mismatch")

    def test_ui_tint_requires_opaque_white(self):
        (self.art / "p/white.png").write_bytes(png(bytes([255, 255, 255, 254])))
        self.invoke(failure="single opaque white pixel")


if __name__ == "__main__":
    unittest.main()
