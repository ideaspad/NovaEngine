"""CPU-only regression checks for the DXGI presentation trace reader."""

import json
import unittest
from unittest.mock import Mock

from verify_windows import check_audits, check_frames, check_timings, trace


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

    def recovery(self):
        fields = dict(held=False, manifestLoaded=1, rebindCount=0, presCatalogMounted=1, presRecords=7, presMaterials=3,
                      presSpine=1, presCompute=1)
        rows = [dict(r, **fields) for r in self.rows]
        redraw = dict(rows[-1], present=1, epoch=3, token=2, surface=3, rebindCount=1)
        resumed = dict(redraw, present=2, token=5, replay=0, tick=2, held=True)
        rows.extend([redraw, resumed, dict(resumed, present=3, token=6, held=False, tick=3)])
        retired = dict(epoch=1, presents=3, clean=1, validation=1, complete=1, errors=0, warnings=0,
                       leaks=0, blocks=0, allocations=0, suppressed=0, reason=-2005270523, dred=1,
                       breadcrumbHr=0, pageFaultHr=0)
        return rows, [retired, dict(retired, epoch=3, reason=0, dred=0)]

    @staticmethod
    def lines(audits):
        return [b"NOVA_AUDIT " + json.dumps(audit).encode() for audit in audits]

    def test_two_complete_generations(self):
        rows, audits = self.recovery()
        check_frames(rows, validation=True)
        self.assertEqual(check_audits(rows, self.lines(audits)), audits)
        with self.assertRaises(ValueError):
            check_frames(rows)
        with self.assertRaises(ValueError):
            check_frames(rows[:3], validation=True)

    def test_rejects_recovery_without_first_redraw_or_rebind(self):
        rows, _ = self.recovery()
        for key, value in (("present", 4), ("replay", 0), ("held", True), ("presRecords", 0),
                           ("presCatalogMounted", 0), ("presMaterials", 0), ("presCompute", 0),
                           ("presSpine", 0), ("tick", 0), ("manifestLoaded", 0), ("rebindCount", 0)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                check_frames(rows[:3] + [dict(rows[3], **{key: value})] + rows[4:], validation=True)
        with self.assertRaisesRegex(ValueError, "key press/release"):
            check_frames(rows[:-1], validation=True)
        with self.assertRaisesRegex(ValueError, "key press/release"):
            check_frames([dict(row, held=False) for row in rows], validation=True)

    def test_rejects_missing_partial_or_dirty_teardown(self):
        rows, audits = self.recovery()
        for invalid in (audits[:1], audits[1:], audits[::-1], audits + audits):
            with self.assertRaises(ValueError):
                check_audits(rows, self.lines(invalid))
        for i, entry in enumerate(audits):
            for key in entry:
                if i == 1 and key in ("dred", "breadcrumbHr", "pageFaultHr"):
                    continue
                with self.subTest(generation=i, key=key), self.assertRaises(ValueError):
                    bad = audits.copy()
                    bad[i] = dict(entry, **{key: int(not entry[key])})
                    check_audits(rows, self.lines(bad))

    def test_gpu_timings_require_two_real_query_results(self):
        first = dict(frame=2, readback=3, device=1, ticks=5432, frequency=10_000_000, ms=0.5432, available=1)
        second = dict(first, device=2)

        def parse(*samples):
            return check_timings([b"NOVA_GPU_TIME " + json.dumps(sample).encode() for sample in samples])

        self.assertEqual(parse(first, second)[2]["samples"], 1)
        with self.assertRaises(ValueError):
            parse(first, first, second)
        for key, value in (("frame", 0), ("readback", 2), ("device", 0), ("ticks", -1), ("frequency", 0),
                           ("ms", 0), ("available", 0)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                parse(first, dict(second, **{key: value}))


    def test_timings_match_complete_validation_trace(self):
        rows, _ = self.recovery()
        rows[2] = dict(rows[1], present=3, token=10)
        rows.insert(3, dict(rows[2], present=4, token=11))
        check_frames(rows, validation=True)
        first = dict(frame=2, readback=4, device=1, ticks=0, frequency=10_000_000, ms=0.0, available=1)
        missing = dict(frame=3, readback=4, device=1, available=0, reason="Dropped")
        second = dict(first, frame=6, readback=7, device=2, ticks=5432, ms=0.5432)

        def parse(a=first, b=missing, c=second):
            lines = []
            for i, row in enumerate(rows, 1):
                for item in ((a, b) if i == 4 else (c,) if i == 7 else ()):
                    lines.append(b"NOVA_GPU_TIME " + json.dumps(item).encode())
                lines.append(b"NOVA_FRAME " + json.dumps(row).encode())
            return check_timings(lines)

        measured = parse()
        self.assertEqual(measured[1]["samples"], 1)
        self.assertEqual(measured[1]["first"]["ms"], 0)
        self.assertEqual(measured[2]["samples"], 1)
        for change in (dict(a=dict(first, device=11), c=dict(second, device=12)),
                       dict(a=dict(first, readback=5)), dict(a=dict(first, frame=1)),
                       dict(c=dict(second, frame=4)), dict(a=dict(first, available=2)),
                       dict(a=dict(first, ticks=0.5, ms=0.00005)), dict(b=dict(missing, ms=0.0)),
                       dict(b=dict(missing, reason="None")), dict(b=dict(missing, frame=2))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                parse(**change)


if __name__ == "__main__":
    unittest.main()
