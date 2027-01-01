"""Pure checks on the additional, zero-argument preview observer."""
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import TestCase
from unittest.mock import patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import realtime


class Realtime(TestCase):
    def test_parked_motion_does_not_hide_button_or_background(self):
        for divisor in (1, 2):
            with self.subTest(divisor=divisor):
                view = realtime.View(1080, 1800, divisor)
                w, h = view.size
                image = bytearray(w * h * 3)
                for x, y in ((420, 768), (658, 1066), (540, 918),
                             (418, 768), (660, 1066), (540, 1068), (1010, 1530)):
                    image[(y // divisor * w + x // divisor) * 3] = 245
                result = realtime.stationary(image, view)
                self.assertEqual(sum(result), 4 * 245)
                self.assertEqual(result[(1530 // divisor * w + 1010 // divisor) * 3], 245)
                self.assertEqual(sum(image), 7 * 245)
                with self.assertRaisesRegex(ValueError, "raster"):
                    realtime.stationary(image[:-1], view)

    def test_missing_receipt_and_bad_report_never_launch(self):
        with TemporaryDirectory() as tmp, patch.object(realtime, "actions") as start:
            root = Path(tmp)
            delivery, out = root / "delivery", root / "out"
            delivery.mkdir()
            with self.assertRaises((OSError, ValueError)):
                realtime.run(delivery, "f" * 64, out)
            self.assertFalse(out.exists())
            out.mkdir()
            (out / "report.json").write_text("{}", encoding="utf-8")
            with patch.object(realtime, "saved", return_value=b'{"entries":[]}'):
                for bad_pin in ("", "a" * 64):
                    with self.assertRaisesRegex(ValueError, "report changed"):
                        realtime.run(delivery, "f" * 64, out, bad_pin)
            start.assert_not_called()

    def test_output_must_not_overlap_either_input(self):
        with TemporaryDirectory() as tmp, patch.object(realtime, "saved") as verify:
            delivery = Path(tmp)
            for folder in (delivery, delivery / "trial", delivery.parent, realtime.FLOW / "trial"):
                with self.subTest(folder=folder):
                    with self.assertRaisesRegex(ValueError, "external output"):
                        realtime.run(delivery, "f" * 64, folder)
            verify.assert_not_called()

    def test_old_release_cannot_replace_the_first_observation(self):
        for game in ("Starfall", "Starport"):
            with self.subTest(game=game):
                trace = dict(canvas=[960, 540] if game == "Starfall" else [1080, 1800],
                             divisor=1, steps=[{"op": "up", "name": "old"}])
                trace["size"] = trace["canvas"]
                with self.assertRaisesRegex(ValueError, "original|english"):
                    realtime.pictures(None, game, trace, b"")
