"""Negative controls for the Hangar verifier. No source writes or graphics device."""

from copy import deepcopy
from pathlib import Path
import sys
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(d) for d in (HERE, ROOT / "tools/qa_cli", ROOT / "tools/asset_baker",
                                 ROOT / "tools/binding_generator")]
try:
    from checks import (HANGAR, SHIP, THRUSTER, TUNED, address, check_motion, live_selection,
                        matching_instances, same_active)
    from inspect_impact import check_binding
    from nova_baker.placement_edit import validate_live
finally:
    del sys.path[:4]


def observation(name="a", world=1):
    items = [dict(placement=key, value=value, dx=value / 2, objectId=index, componentId=1,
                  rootGuid=HANGAR, assetGuid=SHIP, typeGuid=THRUSTER, field="1", component="11",
                  node="9", layers=[dict(layer="field", value=value)])
             for index, (key, value) in enumerate(TUNED.items(), 1)]
    return dict(session=name, process=1, world=world, instance=1, frame=1, generation=1,
                revision="a" * 64, catalog="b" * 64, ok=True, active=True, items=items)


class TestHangar(unittest.TestCase):
    def test_measure_both_transform_and_speed_in_sibling_order(self):
        items = observation()["items"]
        check_motion(items, TUNED)
        for change in (dict(dx=20), dict(value=40), dict(objectId=1), dict(componentId=True),
                       dict(node="10"), dict(field="2"), dict(placement="17/18"), dict(rootGuid=SHIP)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                check_motion(items[:-1] + [dict(items[-1], **change)], TUNED)
        for wrong in (items[:2], items + [items[-1]], [items[1], items[0], items[2]]):
            with self.assertRaises(ValueError):
                check_motion(wrong, TUNED)

    def test_same_matching_rule_as_screen_inspection(self):
        # Compare the counting rule independently. This synthetic binding has no presentation receipt.
        target = dict(address(), view="Scene", rect=[0, 0, 1, 1], contribution=1, dynamic=False,
                      generation=2, sourceDigest="b" * 64)
        selection = dict(contributors=[target], hits=[], point=[0, 0], generation=2, digest=target["sourceDigest"])
        fresh = dict(rootGuid=HANGAR, placements=["18"], dynamic=False)
        old = dict(fresh, generation=1, sourceDigest="a" * 64, visible=False)
        others = [dict(fresh, placements=["1", "18"]), dict(fresh, placements=["17"]),
                  dict(fresh, rootGuid=SHIP)]
        for expected in ([], [fresh], [fresh, old]):
            instances = others + expected
            reasons = set()
            count = check_binding(target, selection, instances, reasons)
            self.assertEqual(matching_instances(target, instances), expected)
            self.assertEqual(count, len(expected))
            self.assertEqual("shared_placement" in reasons, len(expected) > 1)
            self.assertEqual("missing_instance" in reasons, not expected)

    def test_instance_scope_and_old_versions(self):
        first, second = observation(), observation("b", 2)
        second["revision"] = "c" * 64
        live = live_selection([first, second])
        self.assertEqual(len(set(live.instances)), 2)
        validate_live(live)
        with self.assertRaisesRegex(ValueError, "shared_instance"):
            validate_live(live_selection([first, second], scope="instance"))
        with self.assertRaisesRegex(ValueError, "incomplete_instances"):
            validate_live(live_selection([first]))
        with self.assertRaisesRegex(ValueError, "duplicate World"):
            live_selection([first, dict(first, session="b")])

    def test_generation_and_identity_changes_invalidate_consent(self):
        first, second = observation(), observation("b", 2)
        before = live_selection([first, second])
        for key in ("process", "world", "instance", "frame", "generation", "objectId", "componentId"):
            changed = deepcopy(first)
            row = changed if key in changed else changed["items"][-1]
            row[key] += 100
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "stale_instance"):
                validate_live(before, live_selection([changed, second]))
            with self.assertRaises(ValueError):
                same_active(first, changed)
        same_active(first, dict(first, ok=False, code="field_out_of_range"))

    def test_equal_argument_still_masks(self):
        for layer in (dict(runtimeOverride=True), dict(dynamic=True), dict(value=70),
                      dict(layers=[dict(layer="argument", value=80)])):
            first, second = observation(), observation("b", 2)
            second["items"][-1].update(layer)
            with self.subTest(layer=layer), self.assertRaisesRegex(ValueError, "masked"):
                validate_live(live_selection([first, second]))


if __name__ == "__main__":
    unittest.main()
