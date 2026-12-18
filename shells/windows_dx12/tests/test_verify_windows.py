"""CPU-only regression checks for the DXGI presentation trace reader."""

import json
import unittest
from unittest.mock import Mock

from verify_windows import check_frames, trace


class PresentationTraceTests(unittest.TestCase):
    def setUp(self):
        first = dict(present=1, token=5, epoch=1, surface=1, draws=12, fatal=0, errors=0,
                     replay=1, before=0, tick=0, dpi=120, width=1280, height=768,
                     uiDraws=6, glyphs=33, font=4)
        normal = dict(first, present=2, token=9, tick=1, replay=0)
        resized = dict(normal, present=3, token=10, before=1, replay=1, surface=2, width=942, height=593)
        self.rows = [first, normal, resized]

    def test_reader_keeps_complete_records_only(self):
        frames = [b"NOVA_FRAME " + json.dumps(row).encode() for row in self.rows]
        path = Mock()
        path.read_bytes.return_value = b"\r\n".join([*frames, b"NOVA_HIDDEN 1", b"NOVA_FRAME {"])
        rows, lines = trace(path)
        self.assertEqual(lines[-1], b"NOVA_HIDDEN 1")
        self.assertEqual(rows, self.rows)
        check_frames(rows)

    def test_rejects_bad_present_or_redraw(self):
        for field, value in (("present", 4), ("token", 9), ("epoch", 2), ("surface", 0),
                             ("draws", 0), ("errors", 1), ("fatal", 1), ("width", 0),
                             ("height", 0), ("dpi", 0), ("replay", 0), ("before", 2)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                check_frames(self.rows[:-1] + [dict(self.rows[-1], **{field: value})])

    def test_rejects_missing_font_or_progress(self):
        for field, value in (("font", 0), ("uiDraws", 0), ("glyphs", 0)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                check_frames([dict(row, **{field: value}) for row in self.rows])
        with self.assertRaisesRegex(ValueError, "fixed step"):
            check_frames([dict(row, before=0, tick=0) for row in self.rows])
        with self.assertRaisesRegex(ValueError, "no observed"):
            check_frames([])


if __name__ == "__main__":
    unittest.main()
