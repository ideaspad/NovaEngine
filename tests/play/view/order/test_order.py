"""Small verifier controls. No desktop, SDK or archived run required."""
from base64 import b64encode
import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("order_check", Path(__file__).with_name("check.py"))
judge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(judge)


class PixelTest(unittest.TestCase):
    def test_conflict_reports_both_origins_and_inclusive_bounds(self):
        origins = {164: {"localId": 164}, 17: {"localId": 17}}
        hits = {(238, 262): 16, (240, 264): 17, (252, 262): 17}
        self.assertEqual(judge.compare(set(hits), hits, origins), dict(
            code="caption_hit_conflict", total=3, hit17=2, bounds=[240, 262, 252, 264],
            caption=origins[164], button=origins[17]))
        self.assertEqual(judge.compare({(238, 262)}, hits, origins), dict(code="ok", total=1, hit17=0))

    def test_rgba_counts_one_pixel_not_channels(self):
        self.assertEqual(judge.changed(bytes(8), bytes.fromhex("00000000ffedc5ff")), {(1, 0)})

    def test_half_open_button(self):
        self.assertTrue(judge.inside(240, 238, 240))
        self.assertTrue(judge.inside(319, 301, 240))
        for xy in ((239, 262), (320, 262), (252, 237), (252, 302)):
            self.assertFalse(judge.inside(*xy, 240))


class ActionTest(unittest.TestCase):
    def setUp(self):
        self.initial = b"\x00" * 4
        self.draw = dict(restored=dict(frame=8), rightX=240,
                         labels=[dict(x=x, y=262, width=1, height=1, coverage=b64encode(b"\xff"))
                                 for x in (238, 284)])
        self.events = []
        for i, name in enumerate(("down16", "up16", "down17", "up17", "reset",
                                  "again-down16", "again-up16", "again-down17", "again-up17")):
            target = int(name[-2:]) if name != "reset" else 0
            count = (0, 1, 1, 2, 0, 0, 1, 1, 2)[i]
            message = (513, 514, 513, 514, 256, 513, 514, 513, 514)[i]
            self.events.append(dict(
                stage=name, expected=target, actual=target, source=judge.published(i + 2),
                published=judge.published(i + 3), requests=count, grants=count, bursts=count,
                left=count >= 1, right=count == 2,
                input=dict(message=message, injected=1, serial=i + 1, key=82, x=238 if target == 16 else 284, y=262),
                receipt=dict(frame=9 + i, status=0, submitted=1, readback=1, presented=1, records=1, drawCalls=1)))

    def verify(self):
        def frame(_, name):
            return self.initial if name in ("reset", "skin1") else name.encode()
        with patch.object(judge, "read", return_value=self.events), patch.object(judge, "frame", frame), \
                patch.object(judge, "color", return_value="ffedc5ff"):
            return judge.check_actions(Path("."), self.draw, self.initial)

    def test_valid(self):
        self.assertEqual(self.verify(), {16: [238, 262], 17: [284, 262]})

    def test_reset_without_followup(self):
        del self.events[5:]
        with self.assertRaisesRegex(ValueError, "after reset"):
            self.verify()

    def test_stale_capture(self):
        self.events[5]["source"] = judge.published(2)
        with self.assertRaisesRegex(ValueError, "stale UI"):
            self.verify()

    def test_unconfirmed_frame(self):
        self.events[1]["receipt"]["presented"] = 0
        with self.assertRaisesRegex(ValueError, "incomplete display"):
            self.verify()

    def test_duplicate_grant(self):
        self.events[-1]["grants"] += 1
        with self.assertRaisesRegex(ValueError, "business result"):
            self.verify()

    def test_fully_covered_text(self):
        self.draw["labels"][0]["coverage"] = b64encode(b"\x00")
        with self.assertRaisesRegex(ValueError, "visible opaque"):
            self.verify()


if __name__ == "__main__":
    unittest.main()
