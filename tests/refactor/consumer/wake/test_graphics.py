"""Synthetic rejection controls. No recording, graphics library or device needed."""
from hashlib import sha256
import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("wake_graphics", Path(__file__).with_name("graphics.py"))
g = importlib.util.module_from_spec(spec)
spec.loader.exec_module(g)


class Controls(unittest.TestCase):
    def test_schedule(self):
        self.assertEqual((len(g.CASES), sum(len(k) for k, v in g.CASES.values()),
                          sum(len(v) for k, v in g.CASES.values())), (24, 61, 33))
        self.assertEqual(g.CASES["startup"], ("LlFRrTE", "I"))
        self.assertEqual(g.CASES["cancel-press"], ("LlFlE", "IPIH"))
        with self.assertRaises(ValueError):
            g.unique([("inputs", []), ("inputs", [])])
        with self.assertRaises(ValueError):
            g.check_trace("close", {"inputs": [], "frames": []}, "C", "")

    def test_window_input(self):
        row = dict(Message=256, X=0, Y=0, Key=117, Serial=1, Injected=1)
        doc = dict(inputs=[row], frames=[])
        g.check_trace("key", doc, "F", "")
        for k, value in (("Key", 116), ("Serial", 2), ("Injected", 0), ("Injected", True),
                         ("X", 224), ("Extra", 0)):
            with self.subTest(k=k, value=value), self.assertRaises(ValueError):
                g.check_trace("key", dict(doc, inputs=[dict(row, **{k: value})]), "F", "")

    def test_real_receipts(self):
        first = dict(Frame=1, Device=3, Epoch=2, Completion=3, Mount=0, Texture=4,
                     Vendor=4318, Adapter=9417, Records=9403, DrawCalls=49, Submitted=1,
                     Readback=1, Presented=1, Status=0, BeginQpc=12, EndQpc=18)
        next_frame = dict(first, Frame=2, Completion=4, BeginQpc=19, EndQpc=22, Records=9235)

        def check(*rows):
            g.check_trace("retry", dict(inputs=[], frames=list(rows)), "", "IN")

        check(first, next_frame)
        for key, value in dict(Frame=1, Completion=3, BeginQpc=17, EndQpc=19, Device=4,
                               Texture=5, Vendor=0, Adapter=2**32, Epoch=0, DrawCalls=0, Mount=2,
                               Submitted=0, Presented=0, Readback=0, Status=5, Records=9403).items():
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(first, dict(next_frame, **{key: value}))
        with self.assertRaises(ValueError):
            check(first)
        with self.assertRaises(ValueError):
            check(first, first, next_frame)

    def test_image_substitution(self):
        blank = bytes(960*540*4)
        for state in "IPHGNSF":
            with self.subTest(state=state), self.assertRaises(ValueError):
                g.check_image(state, blank, blank, 9430, "blank")
        with self.assertRaises(ValueError):
            g.check_image("I", blank[:-1], None, 9403, "short")
        card = bytes(260*272*4)
        with patch.dict(g.REFERENCE, H=(9409, sha256(card).hexdigest())):
            g.check_image("H", blank, blank, 9409, "hover")
            with self.assertRaises(ValueError):
                g.check_image("H", blank[:-1]+b"1", blank, 9409, "outside left")

    def test_f5_effect_boundary(self):
        # The 21 birth pixels are opaque spark colours, all other pixels black.
        birth = bytearray(b"\0\0\0\xff" * (960*540))
        for y in range(-4, 5):
            for x in range(-4, 5):
                if not x*y or max(abs(x), abs(y)) == 1:
                    i = ((262+y)*960 + 224+x)*4
                    birth[i:i+4] = b"\xff\xff\xff\xff"
        # Black image with just the five button, three highlight and thirteen
        # shadow texels exposed beneath the birth cross.
        pin = "778d9a2a586a6f1da0bb0b05e00f04325d78ab1f3b0b2a9aaf948ef32c36cd6e"
        with patch.dict(g.REFERENCE, F=(9359, pin)):
            g.check_image("F", birth, birth, 9611, "F5")
            with self.assertRaisesRegex(ValueError, "spark count"):
                g.check_image("F", birth, birth, 9379, "F5")
            for x, y in ((183, 242), (264, 242), (184, 241), (184, 294), (470, 425)):
                moved = birth.copy()
                moved[(960*y+x)*4] = 255
                with self.subTest(x=x, y=y), self.assertRaisesRegex(ValueError, "image"):
                    g.check_image("F", moved, birth, 9611, "F5")


if __name__ == "__main__":
    unittest.main()
