"""Analytic fixtures and malformed evidence for RFLOAD-03-SURFACE."""
from collections import Counter
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest


SPEC = importlib.util.spec_from_file_location("delivery_pixels", Path(__file__).with_name("pixels.py"))
p = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(p)


def rgba(red):
    raw = bytearray(b"\0\0\0\xff" * (960 * 540))
    raw[::4] = red
    return bytes(raw)


def card_b():
    # Manually composed, including B's default 0.75 opacity and the right
    # sword's 0.5 override. Independent of the particle and blending model.
    red = bytearray(960 * 540)
    for x, sword in ((180, 209), (660, 164)):
        for y in range(238, 302):
            start = 960 * y + x
            red[start:start + 120] = bytes([72]) * 120
            if 246 <= y < 270:
                red[start + 8:start + 32] = bytes([sword]) * 24
    return rgba(red)


class Pixels(unittest.TestCase):
    def test_frozen_projection(self):
        for version, count in (("A", 12), ("B", 8)):
            with self.subTest(version=version):
                steps = [list(p.expected(version, s)) for s in range(13)]
                self.assertEqual(steps[0], steps[12])
                self.assertEqual(len(steps[2]), 4 if version == "A" else 4 + count)
                self.assertEqual(len(steps[8]), 4 + 2 * count)
                self.assertEqual([q.tag for q in steps[8][4:]],
                                 list(range(2000, 2000 + count)) + list(range(3000, 3000 + count)))
                for age in range(4):
                    q = steps[8 + age][-count]
                    self.assertEqual((q.width, q.height, q.rgba & 255),
                                     (8 - 2 * age, 8 - 2 * age, (255, 191, 128, 64)[age]))
        ring = list(p.expected("A", 9))[16:]
        self.assertEqual(min(ring[0].pixels()), 283 * 960 + 684)
        self.assertEqual(min(ring[1].pixels()), 277 * 960 + 686)
        self.assertEqual(len(set(ring[1].pixels())), 36)

    def test_original_offset_hides_same_red(self):
        quads = list(p.expected("A", 9))
        base, _ = p.reference(quads[:4])
        current, _ = p.reference(quads)
        samples = p.witnesses(base, current, quads[4:], 10)
        self.assertEqual(len(samples), 12)
        self.assertEqual(samples[1], dict(tag=3001, frame=10, x=686, y=277, before=96, after=215))
        original = [q._replace(y=q.y - 16) for q in quads[4:]]
        hidden, _ = p.reference(quads[:4] + original)
        covered = next(q for q in original if q.tag == 3001)
        self.assertTrue(all(hidden[i] == base[i] == 255 for i in covered.pixels()))
        with self.assertRaisesRegex(ValueError, "tag 3001"):
            p.witnesses(base, hidden, original, 10)
        current[0] = 1
        with self.assertRaisesRegex(ValueError, "outside particle"):
            p.witnesses(base, current, quads[4:], 10)

    def test_masked_or_missing_particles(self):
        quads = list(p.expected("B", 3))
        base = card_b()[::4]
        red, _ = p.reference(quads)
        self.assertEqual(len(p.witnesses(base, red, quads[4:], 69)), 8)
        for missing in range(4, len(quads)):
            rest = quads[:missing] + quads[missing + 1:]
            bad, _ = p.reference(rest)
            with self.assertRaisesRegex(ValueError, "no independent contribution"):
                p.witnesses(base, bad, quads[4:], 69)
            with self.assertRaisesRegex(ValueError, "red mismatch"):
                p.check_image(rgba(bad), quads, "both archives")
        with self.assertRaisesRegex(ValueError, "no independent contribution"):
            p.witnesses(base, red, quads[4:] + [quads[4]], 69)

    def test_every_channel_and_blend_tolerance(self):
        quads = list(p.expected("B", 0))
        correct = card_b()
        reference = p.check_image(correct, quads, "B")
        i = 4 * (250 * 960 + 190)
        self.assertEqual(reference[i // 4], 209)
        for offset, delta in ((0, 1), (i, -2), (i + 1, 1), (i + 2, 1), (i + 3, -1), (-1, -1)):
            raw = bytearray(correct)
            raw[offset] += delta
            with self.assertRaises(ValueError):
                p.check_image(raw, quads, "B")
        for raw in (correct[:-1], correct + b"0"):
            with self.assertRaises(ValueError):
                p.check_image(raw, quads, "B")
        close = bytearray(correct)
        close[i] -= 1
        p.check_image(close, quads, "B")
        with self.assertRaisesRegex(ValueError, "source/package"):
            p.compare([correct], [close])

    def test_native_projection_precision_and_identity(self):
        quads = list(p.expected("A", 7))
        rows = [dict(q._asdict(), slot=0, x=float(f"{q.x:.9g}"), y=float(f"{q.y:.9g}")) for q in quads]
        p.check_draws(rows, quads, "A")
        for bad in (rows[::-1], rows[:-1], rows + rows[-1:]):
            with self.assertRaises(ValueError):
                p.check_draws(bad, quads, "A")
        for key, value in (("slot", False), ("slot", 1), ("tag", 16), ("x", float("nan")), ("y", 270),
                           ("width", float("inf")), ("height", 1), ("rgba", 0xffffffff)):
            bad = rows[:-1] + [dict(rows[-1], **{key: value})]
            with self.assertRaises(ValueError):
                p.check_draws(bad, quads, "A")

    def test_full_schedule(self):
        def frames():
            for version in p.VERSIONS:
                for step in range(13):
                    red, _ = p.reference(p.expected(version, step))
                    yield rgba(red)
        report = p.compare(frames(), frames())
        self.assertEqual((report["frames"], report["particleFrames"], report["particleDraws"],
                          report["visibleAt125ms"]), (91, 46, 672, 168))
        self.assertEqual(report["pixels"], 47174400)
        self.assertEqual(report["baseRed"], dict(A=[255, 255, 96, 0, 0], B=[209, 164, 72, 72, 0]))
        with self.assertRaisesRegex(ValueError, "incomplete"):
            p.compare([], [])

    @unittest.skipUnless(os.environ.get("NOVA_REF_PACK_ROOT"), "requires RFLOAD-03 recording")
    def test_each_recorded_particle_contributes(self):
        root = Path(os.environ["NOVA_REF_PACK_ROOT"])
        raw = (root / "summary.json").read_bytes()
        self.assertEqual(sha256(raw).hexdigest(), os.environ["NOVA_REF_PACK_PIN"])
        pins = json.loads(raw)["pins"]
        for mode in ("source", "package"):
            self.assertEqual(sha256((root / mode / "summary.json").read_bytes()).hexdigest(), pins[mode])
        frames = zip(p.captures(root / "source"), p.captures(root / "package"), strict=True)
        checked = 0
        for n, (source, package) in enumerate(frames, 1):
            self.assertTrue(source == package, f"frame {n}")
            segment, step = divmod(n - 1, 13)
            current = source[::4]
            if step == 0:
                baseline = current
            effects = list(p.expected(p.VERSIONS[segment], step))[4:]
            samples = p.witnesses(baseline, current, effects, n)
            coverage = Counter(i for q in effects for i in q.pixels())
            for sample in samples:
                # Remove only this particle's independent changes in a copy.
                # The check must identify the missing tag even in a busy frame.
                tag = sample["tag"]
                q = next(q for q in effects if q.tag == tag)
                masked = bytearray(current)
                for i in q.pixels():
                    if coverage[i] == 1:
                        masked[i] = baseline[i]
                with self.assertRaisesRegex(ValueError, f"no independent contribution for tag {tag}$"):
                    p.witnesses(baseline, masked, effects, n)
                checked += 1
        self.assertEqual(checked, 168)

    def test_reject_untrusted_archive(self):
        with TemporaryDirectory() as folder:
            root = Path(folder)
            with self.assertRaisesRegex(ValueError, "independent"):
                p.verify(root, root)
            raw = b'{}\n'
            (root / "events.jsonl").write_bytes(raw)
            for expected, reason in ((sha256(raw).hexdigest(), "event count"), ("0" * 64, "changed events")):
                info = dict(session="A", records={"events.jsonl": expected})
                (root / "summary.json").write_text(json.dumps(info))
                with self.assertRaisesRegex(ValueError, reason):
                    next(p.captures(root))
            (root / "summary.json").write_bytes(b'{"session":"1","session":"2"}')
            with self.assertRaisesRegex(ValueError, "duplicate"):
                next(p.captures(root))

    def test_capture_requires_real_receipt_and_pinned_bytes(self):
        # Exercise only the first event pair. Later slots exist for the set
        # check. They cannot satisfy a full read of the generator.
        with TemporaryDirectory() as folder:
            root = Path(folder)
            images = root / "readbacks"
            images.mkdir()
            for n in range(1, 92):
                (images / f"{n}.rgba").touch()
            raw = rgba(p.reference(p.expected("A", 0))[0])
            (images / "1.rgba").write_bytes(raw)
            pins = {name.name: sha256(raw).hexdigest() if name.name == "1.rgba" else "" for name in images.iterdir()}
            ids = dict(session="A", seq=1, frame=1)
            game = dict(**ids, segment=0, step=0, drawn=[0, 0])
            gpu = dict(**ids, gameFrames=1, width=960, height=540, file="1.rgba", timeNs=0, elapsedNs=0,
                       vendor=0x10de, adapter=0x24c9, submitted=True, readback=True, presented=True,
                       submission=1, present=1, device=1, target=1, targetGeneration=1, textureGeneration=1,
                       epoch=1, value=2, draws=[dict(q._asdict(), slot=0) for q in p.expected("A", 0)])

            def capture(**changed):
                lines = [json.dumps(dict(seq=1, raw=kind + " " + json.dumps(data))) for kind, data in
                         (("RF_GAME", game), ("RF_FRAME", dict(gpu, **changed)))]
                events = "\n".join(lines + ["{}"] * 181).encode()
                (root / "events.jsonl").write_bytes(events)
                info = dict(session="A", records={"events.jsonl": sha256(events).hexdigest()}, readbacks=pins)
                (root / "summary.json").write_text(json.dumps(info))
                return next(p.captures(root))

            self.assertEqual(capture(), raw)
            for changed in (dict(readback=False), dict(value=0), dict(submitted=1), dict(adapter=0),
                            dict(targetGeneration=0), dict(session="B"), dict(file="../1.rgba")):
                with self.assertRaises(ValueError):
                    capture(**changed)
            (images / "1.rgba").write_bytes(raw[:-1] + b"\0")
            with self.assertRaisesRegex(ValueError, "digest"):
                capture()
            (images / "1.rgba").write_bytes(raw[4:])
            with self.assertRaisesRegex(ValueError, "invalid readback"):
                capture()


if __name__ == "__main__":
    unittest.main()
