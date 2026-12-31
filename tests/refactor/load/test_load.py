"""Fault checks on CPU load receipts. The real-process test is run.py."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from run import fixture, snapshot_id, verify_open, verify_tap
finally:
    sys.path.pop(0)


class Receipts(unittest.TestCase):
    def test_inventory_includes_names_and_contents(self):
        a, b = "01" * 32, "02" * 32
        self.assertEqual(snapshot_id({"b": b, "a": a}), snapshot_id({"a": a, "b": b}))
        self.assertNotEqual(snapshot_id({"a": a}), snapshot_id({"b": a}))
        self.assertNotEqual(snapshot_id({"a": a}), snapshot_id({"a": b}))

    def test_first_load_needs_read_and_recheck(self):
        hashes = {fixture.UI_PATH: "01" * 32}
        good = dict(op="open", error=None, data=dict(hashes=hashes), reads=list(hashes) * 2,
                    source=snapshot_id(hashes))
        verify_open(good, hashes, None, True)
        for reads in ([], list(hashes), [*good["reads"], "content.bin"]):
            with self.assertRaisesRegex(ValueError, "capture"):
                verify_open(good | dict(reads=reads), hashes, None, True)
        with self.assertRaisesRegex(ValueError, "snapshot"):
            verify_open(good | dict(source="stale"), hashes, None, True)

    def test_missing_slice_must_not_publish(self):
        bad = dict(op="open", data=None, source="old", error=dict(
            chain=[fixture.UI_GUID, fixture.CARD_GUID, fixture.SWORD_GUID],
            code="missing_slice", file=fixture.SWORD_PATH, path="/children/0/components/1/fields/texture/localId"))
        verify_open(bad, {}, "old", False)
        with self.assertRaisesRegex(ValueError, "reference chain"):
            verify_open(bad | dict(error=bad["error"] | dict(chain=None)), {}, "old", False)
        with self.assertRaisesRegex(ValueError, "diagnostic"):
            verify_open(bad | dict(error=bad["error"] | dict(path="/")), {}, "old", False)
        with self.assertRaisesRegex(ValueError, "leaked"):
            verify_open(bad | dict(source="new"), {}, "old", False)

    def test_capture_release_routing_and_generation(self):
        down = dict(tick=3, clicked=0, clicks=1)
        up = dict(tick=4, clicked=17, clicks=2)
        tap = dict(op="tap", error=None, reads=[], source="current", generation=3,
                   data=dict(down=down, up=up))
        verify_tap(tap, 17, 3, "current")
        for change in (dict(source="previous"), dict(generation=2)):
            with self.assertRaisesRegex(ValueError, "wrong view"):
                verify_tap(tap | change, 17, 3, "current")
        for change in (dict(clicked=16), dict(tick=5), dict(clicks=3)):
            with self.assertRaisesRegex(ValueError, "wrong card"):
                verify_tap(tap | dict(data=dict(down=down, up=up | change)), 17, 3, "current")


if __name__ == "__main__":
    unittest.main()
