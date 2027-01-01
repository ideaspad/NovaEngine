"""CPU-only checks for the scaled player evidence reader."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pixels


class PixelTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Four distinct texels per cell make either axis error observable.
        top = bytes.fromhex("123456ff000102ff") * pixels.SIZE[0]
        bottom = bytes.fromhex("030405ff060708ff") * pixels.SIZE[0]
        cls.raw = (top + bottom) * pixels.SIZE[1]
        cls.screen = pixels.ppm(bytes.fromhex("123456") * (pixels.SIZE[0] * pixels.SIZE[1]))

    def test_first_texel(self):
        match = pixels.compare(self.raw, self.screen)
        self.assertEqual(match["differences"], 0)
        self.assertEqual(match["pixels"], 486000)
        self.assertEqual(len(set(match["rejectedPhaseRGB"])), 3)

    def test_wrong_phases(self):
        for x, y in ((1, 0), (0, 1), (1, 1)):
            with self.subTest(x=x, y=y), self.assertRaisesRegex(ValueError, "client pixel"):
                pixels.compare(self.raw, pixels.ppm(pixels.project(self.raw, x, y)))

    def test_last_pixel(self):
        with self.assertRaisesRegex(ValueError, "539, 899"):
            pixels.compare(self.raw, self.screen[:-1] + b"\0")

    def test_incomplete_or_ambiguous(self):
        with self.assertRaisesRegex(ValueError, "canvas"):
            pixels.compare(self.raw[:-4], self.screen)
        with self.assertRaisesRegex(ValueError, "screen shape"):
            pixels.compare(self.raw, self.screen[:-1])
        with self.assertRaisesRegex(ValueError, "phase insensitive"):
            pixels.compare(bytes(len(self.raw)), pixels.ppm(bytes(486000 * 3)))

    def test_receipt(self):
        good = dict(frame=1, device=1, epoch=1, completion=3, vendor=1, adapter=1, records=16,
                    drawCalls=16, submitted=1, readback=1, presented=1)
        pixels.check_receipt(dict(code=0, receipt=good), 2, 1, 16)
        for field, value in (("completion", 2), ("vendor", 0x1414), ("readback", 0), ("frame", 2),
                             ("presented", 0), ("records", 128), ("submitted", 0), ("drawCalls", 17)):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "receipt"):
                pixels.check_receipt(dict(code=0, receipt={**good, field: value}), 2, 1, 16)


if __name__ == "__main__":
    unittest.main()
