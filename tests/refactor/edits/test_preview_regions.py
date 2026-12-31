"""Synthetic region checks. No renderer, test recordings or write access needed."""

from itertools import product
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/qa_cli"))
try:
    from preview_regions import compare_rgba
finally:
    del sys.path[0]


class Regions(unittest.TestCase):
    def setUp(self):
        self.options = dict(width=3, height=2, regions={"剑": (0, 0, 2, 1), "gem": (2, 0, 3, 2)},
                            allowed=("剑",))
        self.blank = bytes(24)

    def test_every_changed_subset(self):
        # Independent expected sets for adjacent rectangles and two unnamed pixels.
        cells = {"剑": {0, 1}, "gem": {2, 5}}
        choices = [("剑",), ("gem",), ("gem", "剑")]
        for mask, allowed in product(range(64), choices):
            changed = {i for i in range(6) if mask & (1 << i)}
            pixels = b"".join(b"\x01\x02\x03\x04" if i in changed else bytes(4) for i in range(6))
            forbidden = changed.difference(*(cells[name] for name in allowed))
            missing = [name for name in allowed if changed.isdisjoint(cells[name])]
            with self.subTest(mask=mask, allowed=allowed):
                result = compare_rgba(self.blank, pixels, **dict(self.options, allowed=allowed))
                self.assertIs(result["matches"], not missing and not forbidden)
                self.assertEqual(result["changedPixels"], len(changed))
                self.assertEqual(result["byRegion"], {k: len(s & changed) for k, s in cells.items()})
                self.assertEqual(result["outsideChanges"], len(forbidden))
                first = min(forbidden) if forbidden else None
                self.assertEqual(result["firstOutside"], None if first is None else [first % 3, first // 3])
                self.assertEqual(result["missing"], missing)

    def test_alpha_and_each_color_channel(self):
        # Compare RGB even when both alpha bytes are zero.
        for channel in range(4):
            pixel = bytearray(4)
            pixel[channel] = 1
            result = compare_rgba(bytes(pixel), bytes(4), width=1, height=1,
                                  regions={"only": (0, 0, 1, 1)}, allowed=("only",))
            self.assertIs(result["matches"], True)
            self.assertEqual(result["changedPixels"], 1)

    def test_half_open_edges_and_independent_results(self):
        regions = {"top": (0, 0, 3, 1), "lower": (0, 1, 3, 2)}
        args = dict(self.options, regions=regions, allowed=("top",))
        image = bytes(8) + bytes([1] * 8) + bytes(8)
        result = compare_rgba(self.blank, image, **args)
        self.assertEqual(result["byRegion"], {"top": 1, "lower": 1})
        self.assertEqual(result["firstOutside"], [0, 1])
        result["byRegion"].clear()
        self.assertEqual(compare_rgba(image, self.blank, **args)["byRegion"], {"top": 1, "lower": 1})

    def test_incomplete_or_nonbyte_evidence(self):
        for invalid in (None, "", b"", self.blank[:-1], self.blank + b"\0", bytearray(self.blank),
                        memoryview(self.blank), [0] * 24):
            for images in ((invalid, self.blank), (self.blank, invalid)):
                with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                    compare_rgba(*images, **self.options)

    def test_strict_dimensions_and_names(self):
        for key in ("width", "height"):
            for value in (0, -1, 3.0, None, True, "2"):
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    compare_rgba(self.blank, self.blank, **{**self.options, key: value})
        for allowed in (None, (), ["剑"], "剑", ("missing",), ("剑", "剑"), (True,), ([],)):
            with self.subTest(allowed=allowed), self.assertRaises(ValueError):
                compare_rgba(self.blank, self.blank, **dict(self.options, allowed=allowed))

    def test_invalid_rectangles_even_when_not_allowed(self):
        for rect in (None, (0, 0, 1), (0, 1, 2, 2, 3), [0, 1, 1, 2], (False, 1, 1, 2),
                     (0, 1, 1.0, 2), (-1, 1, 1, 2), (0, -1, 2, 2), (0, 1, 4, 2),
                     (0, 1, 1, 3), (1, 1, 1, 2), (1, 1, 2, 1), (2, 1, 1, 2),
                     (1, 0, 3, 1), (0, 0, 3, 2), (2, 1, 3, 2)):
            with self.subTest(rect=rect), self.assertRaises(ValueError):
                regions = self.options["regions"] | {"other": rect}
                compare_rgba(self.blank, self.blank, **dict(self.options, regions=regions))
        for bad in (None, {}, [], *({"剑": (0, 0, 1, 1), k: (1, 1, 2, 2)} for k in (True, 4, "", "  "))):
            with self.subTest(regions=bad), self.assertRaises(ValueError):
                compare_rgba(self.blank, self.blank, **dict(self.options, regions=bad))


if __name__ == "__main__":
    unittest.main()
