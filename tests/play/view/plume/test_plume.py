"""Controls for the command meter and optional real desktop readbacks."""
from hashlib import sha256
import os
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from inspect_plume import meter, pixels, read_frame, window_frame
finally:
    sys.path.pop(0)


def word(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def commands(left=-15, alpha=64):
    # Analytic geometry tests only. No simulated images stand in for GPU captures.
    def sprite(tag, slot, x, y, w, h, tint=0xffffffff):
        return [word(w), 0, word(x), 0, word(h), word(y), tint, tag, slot, 0]
    rows = []
    for tag in (1, 2, 3):
        rows += sprite(tag, tag, 0, 0, 1080, 1800)
    for i, offset in enumerate((left, -35, -50, 15, 35, 50)):
        rows += sprite(100 + i, 6, 540 + offset - 14, 774, 28, 28, 0xffca7800 | (alpha if i == 0 else 64))
    return rows + sprite(5, 5, 504, 669, 72, 110) + sprite(4, 4, 420, 414, 240, 288)


def reply(rows):
    # One earlier rejected step makes the host and device numbers different.
    receipt = dict(frame=2, submitted=1, readback=1, presented=1, completion=8, records=len(rows) // 10)
    return dict(number=3, rows=rows, receipt=receipt, ok=True, sample=False, reject=False,
                lastTicket=8, filename=None, sha256=None)


class Controls(unittest.TestCase):
    def test_centers_and_opacity_are_independent(self):
        counts = meter(commands(), 1080, 1800)
        self.assertEqual((counts["left"], counts["right"]), (3, 3))
        for rows in (commands(left=-14), commands(left=0), commands(alpha=63)):
            with self.assertRaisesRegex(ValueError, "bilateral"):
                meter(rows, 1080, 1800)

    def test_identity_order_and_geometry(self):
        for index, value in ((9, 12), (7, 101), (5, word(669)), (0, word(0)), (8, 5), (2, word(-1000))):
            rows = commands()
            rows[30 + index] = value
            with self.subTest(index=index), self.assertRaises(ValueError):
                meter(rows, 1080, 1800)

    def test_input_size_or_missing_readback(self):
        with self.assertRaisesRegex(ValueError, "buffer size"):
            meter(commands()[:-1], 1080, 1800)
        with self.assertRaisesRegex(ValueError, "RGBA8"):
            pixels(b"", commands(), 1080, 1800)

    def test_s3_rejects_unsubmitted_stale_or_mixed_readbacks(self):
        frame = reply(commands() + [0] * (128 * 10))
        self.assertEqual(window_frame(None, frame, 1080, 1800)["live"], 6)
        for changes in (dict(reject=True), dict(lastTicket=7), dict(filename="0003.rgba"),
                        dict(receipt=dict(frame["receipt"], presented=0))):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                window_frame(None, dict(frame, **changes), 1080, 1800)


@unittest.skipUnless(os.environ.get("NOVA_PLUME_OBSERVED"), "supply the original S2 window record and pin")
class Recorded(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        record = Path(os.environ["NOVA_PLUME_OBSERVED"])
        pin = os.environ["NOVA_PLUME_PIN"]
        cls.gpu, cls.rows, cls.w, cls.h = read_frame(record, pin, "rising-4")
        cls.ground = read_frame(record, pin, "launch-up")[0]

    def test_real_readback_rejects_missing_left_or_right(self):
        checked = pixels(self.gpu, self.rows, self.w, self.h)
        self.assertGreater(min(checked["matched"]), 0)
        for side in (0, 1):
            changed = bytearray(self.gpu)
            for y in range(self.h):
                start = (y * self.w + side * (self.w // 2)) * 4
                end = start + 4 * (self.w // 2)
                changed[start:end] = self.ground[start:end]
            with self.subTest(side=side), self.assertRaisesRegex(ValueError, "readback mismatch"):
                pixels(changed, self.rows, self.w, self.h)

    def test_s3_file_binding_with_archived_s2_pixels(self):
        frame = dict(reply(self.rows), sample=True, filename="0003.rgba", sha256=sha256(self.gpu).hexdigest())
        with TemporaryDirectory() as folder:
            (Path(folder) / frame["filename"]).write_bytes(self.gpu)
            self.assertEqual(window_frame(folder, frame, self.w, self.h),
                             pixels(self.gpu, self.rows, self.w, self.h))
            for changes in (dict(filename="0002.rgba"), dict(sha256="0" * 64)):
                with self.subTest(changes=changes), self.assertRaises(ValueError):
                    window_frame(folder, dict(frame, **changes), self.w, self.h)

    def test_bad_digest_and_mismatched_tint(self):
        with self.assertRaisesRegex(ValueError, "observation digest"):
            read_frame(Path(os.environ["NOVA_PLUME_OBSERVED"]), "0" * 64, "rising-4")
        # The two archived themes share PNG slots 1..6. Only their unused
        # slot 15 differs, so changing the name cannot alter these probes.
        self.assertEqual(pixels(self.gpu, self.rows, self.w, self.h, theme="q"),
                         pixels(self.gpu, self.rows, self.w, self.h, theme="p"))
        changed = self.rows.copy()
        for i in range(0, len(changed), 10):
            if changed[i + 8] == 6:
                changed[i + 6] ^= 0xffffff00
        with self.assertRaisesRegex(ValueError, "readback mismatch"):
            pixels(self.gpu, changed, self.w, self.h)


if __name__ == "__main__":
    unittest.main()
