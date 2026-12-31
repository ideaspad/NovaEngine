"""Run from a clean Python process, optionally with NOVA_FX_COMPARE pointing to a recording."""
from copy import deepcopy
import importlib.util
import os
from pathlib import Path
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location("quality", Path(__file__).with_name("quality.py"))
quality = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(quality)
ROOT = os.environ.get("NOVA_FX_COMPARE")


def comparison_row():
    row = {key: [] for key in ("states", "report", "leftStates", "leftReport", "particleDraws",
                                "quads", "rows", "glyphs", "hits", "fxQuads", "fxPixels")}
    row["particles"] = [dict(x=x, y=3, width=4, height=4, rgba=0xffffff80, age=.25,
                             localId=quality.pixels.STAR) for x in (20, 40)]
    return row


class Rules(unittest.TestCase):
    def test_boundaries(self):
        base = comparison_row()
        for key, limit in (("x", .00012), ("y", .000103), ("age", .000005)):
            other = deepcopy(base)
            other["particles"][0][key] += limit * .99
            quality.check_pair(base, other, key)
            other["particles"][0][key] += limit * .02
            with self.assertRaisesRegex(ValueError, key):
                quality.check_pair(base, other, key)

    def test_order_geometry_and_color(self):
        base = comparison_row()
        for key in ("localId", "width", "height", "rgba"):
            other = deepcopy(base)
            other["particles"][0][key] -= 1
            with self.assertRaisesRegex(ValueError, key):
                quality.check_pair(base, other, key)
        other = deepcopy(base)
        other["particles"].reverse()
        with self.assertRaisesRegex(ValueError, "particle 0"):
            quality.check_pair(base, other, "order")

    def test_evidence_json(self):
        for text in (b'{"age": 1, "age": 2}', b'[NaN]', b'[-Infinity]'):
            with patch.object(Path, "read_bytes", return_value=text), self.assertRaises(ValueError):
                quality._read(Path("ignored"))
        with self.assertRaises(ValueError):
            quality.fields({"live": True}, "id", live=1)

    def test_incomplete_draw(self):
        # A drawn row's own field name must be usable alongside the enclosing object.
        quality.fields({"row": 8}, "particle", row=8)
        frame = dict(particles=[{}], particleDraws=[])
        with self.assertRaisesRegex(ValueError, "attribution"):
            quality.check_draws(frame, "orphan")


@unittest.skipUnless(ROOT, "set NOVA_FX_COMPARE for the two real GPU traces")
class Replay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(ROOT)
        cls.folder = cls.root / "quality"
        cls.base = quality._read(cls.folder / "base/evidence.json")

    def test_recorded(self):
        report = quality.verify(self.root)
        self.assertTrue(quality.protocol.require_quality(report))
        self.assertEqual(report["fineTail"], {"fine-A": 12, "fine-B": 0})
        self.assertGreater(report["badDifference"], 0)

    def test_replay_step(self):
        for key, value in (("eventId", 0), ("deltaUs", 1000), ("phase", 0), ("leftLive", 12)):
            frame = dict(self.base["frames"][1], **{key: value})
            with self.assertRaisesRegex(ValueError, key):
                quality.check_step(frame, 1, "quality", "A")

    def test_reduced_as_candidate(self):
        bad = quality._read(self.folder / "bad/evidence.json")["frames"][0]
        quality.check_step(bad, 0, "bad", "B")
        with self.assertRaises(ValueError):
            quality.check_step(bad, 0, "quality", "B")
        with self.assertRaisesRegex(ValueError, "changed states"):
            quality.check_pair(self.base["frames"][0], bad, "reduced")

    def test_lost_draw_or_receipt(self):
        frame = self.base["frames"][3]
        for key in ("firstQuad", "quadCount", "generation"):
            altered = deepcopy(frame)
            altered["particleDraws"][0][key] += 1
            with self.assertRaisesRegex(ValueError, key):
                quality.check_draws(altered, "clip")
        altered = deepcopy(frame)
        altered["receipt"]["drawCalls"] += 1
        with self.assertRaisesRegex(ValueError, "drawCalls"):
            quality.check_draws(altered, "clip")

    def test_unrelated_query(self):
        spec = quality.protocol.quality_runs()[0]
        for key in ("frame", "device", "epoch", "completion"):
            altered = deepcopy(self.base)
            altered["queries"][0]["stamp"][key] += 1
            with self.assertRaisesRegex(ValueError, key):
                quality._check_run(self.folder / "base", spec, altered, self.base["frames"][0])
        altered = deepcopy(self.base)
        altered["queries"].pop()
        with self.assertRaisesRegex(ValueError, "query count"):
            quality._check_run(self.folder / "base", spec, altered, self.base["frames"][0])

    def test_fine_trace_is_separate(self):
        frames = quality._read(self.folder / "fine-A/evidence.json")["frames"]
        quality.check_step(frames[-1], 500, "fine", "A")
        with self.assertRaisesRegex(ValueError, "live"):
            quality.check_step(frames[-1], 500, "fine", "B")

    def test_restored_single_channel(self):
        read = Path.read_bytes

        def changed(path):
            raw = read(path)
            if path == self.folder / "restored/1.rgba":
                # Perturb just one translucent pixel, still inside the independent
                # renderer's tolerance. Cross-run comparison must reject it.
                frame = self.base["frames"][1]
                canvas, _, _ = quality.pixels.render(frame)
                index = next(i for i in range(len(raw)) if canvas.low[i] < raw[i])
                return raw[:index] + bytes([raw[index] - 1]) + raw[index + 1:]
            return raw
        with patch.object(Path, "read_bytes", changed), self.assertRaisesRegex(ValueError, "GPU pixel"):
            quality.verify(self.root)


if __name__ == "__main__":
    unittest.main()
