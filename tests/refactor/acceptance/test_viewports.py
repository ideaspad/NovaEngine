"""Run directly or set NOVA_REF_INTERACTION_ROOT to exercise a real recording.

All corruption takes place in memory. The original evidence is checked before
and after the tests. No game, graphics driver or external project is opened.
"""
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

if __package__:
    from . import viewports as views
else:
    import viewports as views


def brush(x, y, width, height, rgba, row=6):
    return dict(x=x, y=y, width=width, height=height, guid=0, slice=0, rgba=rgba, row=row)


class ViewGeometry(unittest.TestCase):
    def test_partial_and_touching_edges(self):
        # The second and fourth brush only touch a half-open edge.
        commands = [brush(635, 211, 2, 2, 0xabcdefab),
                    brush(635, 212, 1, 1, 255),
                    brush(763, 323, 17, 15, 0x76543210, 8),
                    brush(764, 212, 20, 1, 255)]
        viewport, result, clipped = views.projection(commands)
        self.assertEqual(viewport["rows"], [0, 2])
        self.assertEqual(result, commands + [
            brush(8, 8, 256, 224, 255, 0xffffffff), brush(8, 8, 2, 2, 0xabcdefab),
            brush(262, 230, 2, 2, 0x76543210, 8)])
        self.assertEqual([(q.x, q.y, q.width, q.height) for q in clipped],
                         [(636, 212, 1, 1), (763, 323, 1, 1)])

    def test_bad_commands(self):
        q = brush(640, 218, 16, 8, 255)
        for override in (dict(x=-1), dict(y=539), dict(width=0), dict(height=True),
                         dict(row=2**32), dict(slice=7), dict(guid=1), dict(rgba=-1),
                         dict(x=1, y=1), dict(extra=1)):
            with self.subTest(override=override), self.assertRaises(ValueError):
                views.projection([q | override])

    def test_exact_copy_and_source_color(self):
        q = brush(636, 212, 128, 112, 0x112233ff)
        _, _, region = views.projection([q])
        sample = bytearray(views.SIZE)
        for y in range(212, 324):
            offset = 4 * (y * 960 + 636)
            sample[offset:offset+512] = bytes.fromhex("112233ff") * 128
        second = sample.copy()
        for y in range(8, 232):
            offset = 4 * (y * 960 + 8)
            second[offset:offset+1024] = bytes.fromhex("112233ff") * 256
        views.compare_pixels(region, sample, second)
        with self.assertRaisesRegex(ValueError, "exact 2x"):
            views.compare_pixels(region, sample, sample)
        with self.assertRaisesRegex(ValueError, "source pixel"):
            views.compare_pixels([region[0]._replace(rgba=255)], sample, second)


def changed(source, keys, value):
    """Replace one field without copying tens of thousands of unrelated rows."""
    if not keys:
        return value
    clone = source.copy()
    clone[keys[0]] = changed(source[keys[0]], keys[1:], value)
    return clone


class RecordedViews(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = os.environ.get("NOVA_REF_INTERACTION_ROOT")
        if not root:
            raise unittest.SkipTest("Set NOVA_REF_INTERACTION_ROOT to a recorded RFFLOW-02 run")
        cls.root = Path(root)
        cls.report = views.verify(cls.root)
        cls.folder = cls.root / "exercise" / "evidence"
        cls.document = json.loads((cls.folder / "interaction.json").read_bytes())
        cls.frames = cls.document["frames"]

    @classmethod
    def tearDownClass(cls):
        if views.verify(cls.root) != cls.report:
            raise AssertionError("Recording changed during corruption tests")

    def reject(self, document):
        with self.assertRaises(ValueError):
            views.inspect_capture(self.folder, document)

    def test_false_receipt_or_advance(self):
        saved = self.frames[18]["render"]["receipt"]
        for name, field, invalid in (
            ("sample", "render.right.report.generation", 16),
            ("sample", "render.view.bindings.1.address.placements.0", "16"),
            ("second", "render.receipt.frame", 19),
            ("second", "render.receipt.completion", saved["completion"]),
            ("second", "render.receipt.adapter", saved["adapter"] + 1),
            ("second", "render.receipt.beginQpc", saved["beginQpc"]),
            ("second", "render.receipt.records", saved["records"]),
            ("second", "render.receipt.drawCalls", 0),
            ("second", "render.receipt.texture", saved["texture"] + 1),
            ("second", "render.view.bindings.1.instance", 0),
            ("second", "render.view.submission", 20),
            ("second", "render.stars.0.particle", 1),
            ("second", "render.stars.0.firstQuad", 0),
            ("second", "render.leftEvent", 2),
            ("second", "game.grants", 2),
            ("second", "live", 24),
            ("second", "targetUs", 125001),
            ("second", "request", 3),
            ("short", "render.capacity", 0),
            ("short", "render.capacity", views.SIZE),
            ("short", "render.receipt.status", 0),
            ("short", "render.receipt.readback", False),
            ("short", "render.receipt.readback", 1),
            ("short", "render.receipt.submitted", 0),
            ("short", "render.receipt.presented", 0),
            ("short", "render.file", "sample.rgba"),
            ("short", "render.sha256", self.frames[18]["render"]["sha256"]),
            ("short", "render.quads.0.row", 42),
            ("short", "render.source", "second"),
            ("retry", "render.file", "sample.rgba"),
            ("retry", "render.receipt.frame", 21),
            ("retry", "render.receipt.presented", 0),
            ("retry", "render.receipt.readback", 0),
            ("retry", "render.receipt.status", 3),
            ("retry", "render.quads.0.rgba", 0),
            ("retry", "render.right.report.clockUs", 126001),
            ("retry", "render.deltaUs", 1),
            ("retry", "game.bursts", 2),
            ("retry", "inputCount", 15),
            ("retry", "eventCount", 11),
            ("retry", "render.rightEvent", 2),
            ("retry", "elapsedUs", 1),
            ("fade", "render.view.version", 23),
        ):
            index = next(i for i, f in enumerate(self.frames) if f["name"] == name)
            keys = [int(k) if k.isnumeric() else k for k in field.split(".")]
            with self.subTest(name=name, field=field, invalid=invalid):
                self.reject(changed(self.document, ["frames", index, *keys], invalid))

    def test_bad_projection(self):
        second = self.frames[19]["render"]
        original = second["viewport"]["original"]
        first = original + 1
        for keys, value in (
            (["viewport", "source", "x"], 637), (["viewport", "source", "height"], 111),
            (["viewport", "target", "x"], 7), (["viewport", "target", "width"], 255),
            (["viewport", "scale"], 1), (["viewport", "original"], original - 1),
            (["viewport", "projected"], 0), (["viewport", "background"], 0),
            (["viewport", "rows", 0], -1), (["viewport", "rows", 1], second["viewport"]["rows"][0]),
            (["quads", original, "row"], 8), (["quads", first, "width"], 3),
            (["quads", first, "x"], 9), (["quads", first, "rgba"], 0),
            (["quads", first, "slice"], 7), (["quads", first, "row"], 5),
            (["quads"], second["quads"][:-1]), (["quads"], second["quads"][:original]),
        ):
            with self.subTest(path=keys):
                self.reject(changed(self.document, ["frames", 19, "render", *keys], value))

    def test_unreported_capture_and_extra_input(self):
        physical = Path.exists
        with patch.object(Path, "exists", lambda p: p.name == "short.rgba" or physical(p)):
            self.reject(self.document)
        for key in ("inputs", "events", "frames"):
            items = self.document[key]
            with self.subTest(key=key):
                self.reject(self.document | {key: items + [items[-1]]})
        for path, value in ((["inputs", 13, "x"], 144), (["inputs", 12, "serial"], 14),
                            (["events", 8, "request"], 1), (["events", 9, "applied"], True),
                            (["events", 9, "qpc"], self.frames[20]["qpc"])):
            with self.subTest(path=path):
                self.reject(changed(self.document, path, value))

    def test_rehashed_bad_pixels(self):
        # Alter the readback AND reported SHA, so a digest-only check would pass.
        physical = Path.read_bytes
        sample = physical(self.folder / "sample.rgba")
        second = physical(self.folder / "second.rgba")

        def flipped(data, x, y):
            copy = bytearray(data)
            copy[(960*y+x)*4] ^= 128
            return bytes(copy)

        for index, label, fake in (
            (19, "same image", sample),
            (19, "first magnified texel", flipped(second, 8, 8)),
            (19, "last magnified texel", flipped(second, 263, 231)),
            (19, "outside left", flipped(second, 7, 8)),
            (19, "outside bottom", flipped(second, 263, 232)),
            (19, "original star area", flipped(second, 704, 262)),
            (21, "mismatched retry", flipped(sample, 704, 262)),
            (21, "second as retry", second),
        ):
            frame = self.frames[index]
            path = self.folder / frame["render"]["file"]
            doc = changed(self.document, ["frames", index, "render", "sha256"], views.visual.digest(fake))
            with self.subTest(label=label), patch.object(Path, "read_bytes", lambda p: fake if p == path else physical(p)):
                self.reject(doc)

        # A consistent but fabricated replacement for all three images, with
        # a matching magnification, must still disagree with the source commands.
        x, y = 636, 212
        modified = flipped(sample, x, y)
        enlarged = flipped(second, x, y)
        for px in (8, 9):
            for py in (8, 9):
                enlarged = flipped(enlarged, px, py)
        doc = self.document
        files = {}
        for index, fake in ((18, modified), (19, enlarged), (21, modified)):
            files[self.folder / self.frames[index]["render"]["file"]] = fake
            doc = changed(doc, ["frames", index, "render", "sha256"], views.visual.digest(fake))
        with patch.object(Path, "read_bytes", lambda p: files[p] if p in files else physical(p)):
            with self.assertRaisesRegex(ValueError, "source pixel"):
                views.inspect_capture(self.folder, doc)


if __name__ == "__main__":
    unittest.main()
