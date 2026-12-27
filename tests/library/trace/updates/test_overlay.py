"""TEST-010-12 / V07. Check overlapping update evidence without a graphics device.

NOVA_UPDATE_DATA supplies the original projects and deliveries. Draw records and
the deliberately altered evidence below are fixtures, never hardware receipts.
"""

from copy import deepcopy
import os
from pathlib import Path
import unittest

from test_assignments import BLADE, GREEN, Publication, TARGETS, scene, submission
import verify


pixels = verify.module(verify.HERE / "pixels.py", "nova_trace_update_pixels")


def record(data, index):
    ui = index == 3
    left = 16 if data.version in "PQ" else 0
    draw = scene(data, index if index < 2 else 0)
    draw.update(opacity=1, depth=0, opacityField="0", rgba=0xffffffff,
                group=dict(canvas="1", canvasCreation="1", canvasOrder=0, sortingLayer=0,
                           zIndex=0, groupOrder=0, mode="painter"))
    if index >= 2:
        draw.update(index=index, view=int(ui), span=0 if ui else 2, kind="ui" if ui else "direct",
                    source="unknown", component=None, origin=None, batch="7", field="0", localId="0",
                    viewport="2" if ui else "1", order="1" if ui else "3", tag="102" if ui else "101",
                    rgba=128 if ui else 0x80808080,
                    transform=[16, 0, -4, 0, 16, -4] if ui else [12, 0, left + 2, 0, 12, 2])
    if ui:
        draw.update(clip=dict(x=left + 4, y=4, width=8, height=8))
    return draw


def page(data, point=False):
    sample = submission(data)
    frame = dict(sample["frame"], records=4)
    nested = data.version in "PQ"
    area = [24 if nested else 8, 8, 1, 1] if point else [0, 0, 32, 16]
    indices = (int(nested), 2, 3) if point else range(4)
    step = dict(frames=[frame])
    reply = dict(step, truncated=False, next=4, rgba=None, project=sample["project"],
                 records=[record(data, i) for i in indices])
    wire = " ".join(["Q"] * 19 + list(map(str, area)) + ["0", "16"])
    return dict(reply=reply, wire=wire), verify.Snapshot(step, data.version, "overlay", 0), area


class Overlay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        data = Path(os.environ["NOVA_UPDATE_DATA"]).resolve(strict=True)
        cls.projects = [Publication(data, t, v) for t in TARGETS for v in "ABPQ"]

    def test_colors_are_per_channel_and_per_version(self):
        # Expected RGBA8 from the independent tint and black HUD layers.
        for version, origin, edge, middle in (("A", 0, "bf0000ff", "5f0000ff"),
                                             ("B", 0, "00bf00ff", "005f00ff"),
                                             ("P", 16, "bf0000ff", "5f0000ff"),
                                             ("Q", 16, "407f00ff", "203f00ff")):
            with self.subTest(version=version):
                plain = pixels._reference(version, "both")
                want = bytearray(plain)
                for x in range(2, 14):
                    for y in range(2, 14):
                        offset = (64 * y + x + origin) * 4
                        color = middle if 4 <= x < 12 and 4 <= y < 12 else edge
                        want[offset:offset + 4] = bytes.fromhex(color)
                ref = pixels._reference(version, "overlay")
                self.assertEqual(ref, want)
                with self.assertRaises(ValueError):
                    pixels._compare(plain, ref, "missing layers")
                start = (64 * 8 + 8 + origin) * 4
                for offset in (start, start + 1, start + 2, start + 3, 0):
                    for delta in (1, 2):
                        bad = bytearray(want)
                        bad[offset] += -delta if bad[offset] == 255 else delta
                        if delta == 1 and 0 < want[offset] < 255:
                            pixels._compare(bad, ref, "rounding")
                        else:
                            with self.assertRaises(ValueError):
                                pixels._compare(bad, ref, "wrong channel")

    def test_queries_and_retained_candidates(self):
        for data in self.projects:
            with self.subTest(version=data.version, target=data.identity["platform"]):
                pages = []
                for point in (False, True):
                    row, saved, area = page(data, point)
                    actual = verify.region(row, data, saved)
                    self.assertEqual(len(actual), 3 if point else 4)
                    for source in actual[-2:]:
                        self.assertEqual(source["texture"], data.texture(BLADE))
                        self.assertEqual(source["candidates"], [])
                        self.assertNotIn("assignment", source)
                    expected = GREEN if data.version == "Q" else BLADE
                    self.assertEqual(actual[-3]["texture"], data.texture(expected))
                    pages.append(dict(historical=False, area=area, sources=actual))
                image = dict(historical=False, rgbaSha256="f" * 64)
                receipt = dict(version=data.version, images=[image], regions=pages)
                self.assertFalse(verify.check_overlay(receipt))
                pages.extend([dict(deepcopy(p), historical=True) for p in pages])
                receipt["images"].append(dict(image, historical=True))
                self.assertTrue(verify.check_overlay(receipt))
                for change in ("image", "point", "full", "old", "missing"):
                    bad = deepcopy(receipt)
                    if change == "image":
                        bad["images"][-1]["rgbaSha256"] = "e" * 64
                    elif change == "point":
                        bad["regions"][1]["area"][0] += 16
                    elif change == "full":
                        bad["regions"][0]["sources"].pop(2)
                    elif change == "old":
                        for item in bad["regions"][2:]:
                            item["sources"][-1]["owner"]["tag"] = "103"
                    else:
                        bad["regions"].pop()
                    with self.assertRaises(ValueError, msg=change):
                        verify.check_overlay(bad)
                    self.assertTrue(verify.check_overlay(receipt))

    def test_bad_layers_and_batch_assignment_are_rejected(self):
        for data in self.projects:
            row, saved, _ = page(data)
            expected = verify.region(row, data, saved)
            for index, key, value in ((2, "tag", "102"), (3, "span", 1), (2, "batch", "8"),
                                      (3, "field", "1"), (2, "component", {}), (3, "origin", {}),
                                      (2, "index", 1), (3, "rgba", 192), (2, "kind", "scene"),
                                      (3, "texture", dict(guid=GREEN, localId="8", variant=0)),
                                      (2, "transform", [12, 0, 3, 0, 12, 2]),
                                      (3, "clip", dict(x=5, y=4, width=8, height=8))):
                with self.subTest(version=data.version, target=data.identity["platform"], key=key, index=index):
                    bad = deepcopy(row)
                    bad["reply"]["records"][index][key] = value
                    with self.assertRaises(ValueError):
                        verify.region(bad, data, saved)
                    self.assertEqual(verify.region(row, data, saved), expected)


if __name__ == "__main__":
    unittest.main()
