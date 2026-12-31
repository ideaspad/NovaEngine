"""TEST-011-14. Unit cases and repeatable mutations of an external exercise capture."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys
import unittest

import stars as s


def fake_birth():
    def player(generation, count):
        return dict(report=dict(generation=generation, tick=17, clockUs=1000, live=count, duplicate=False),
                    states=[dict(localId=s.EMITTER, requested=count, accepted=count, dropped=0, live=count)],
                    particles=[dict(localId=s.EMITTER, x=40, y=20, width=8, height=8, age=0, rgba=0xffffffff)
                               for _ in range(count)])
    return dict(source="birth", deltaUs=1000, rightEvent=2, leftEvent=0, left=player(16, 0), right=player(17, 12))


class StarChecks(unittest.TestCase):
    def test_surface_order_alpha_and_bounds(self):
        base = s.Quad(s.v.NONE, 0, 0, 0, 0, 960, 540, 0x203048ff)._asdict()
        over = s.Quad(s.v.NONE, s.v.BLADE, 7, 959, 539, 1, 1, 0xffffff80)._asdict()
        image = s.full_screen([base, over])
        self.assertEqual(image[:-4], bytes((32, 48, 72, 255)) * (960 * 540 - 1))
        self.assertEqual(list(image[-4:]), [144, 24, 36, 255])
        self.assertEqual(list(s.full_screen([over, base])[-4:]), [32, 48, 72, 255])
        for change in (dict(x=-1), dict(y=-1), dict(x=960), dict(y=540), dict(width=2), dict(height=2),
                       dict(height=0), dict(width=True), dict(row=-1), dict(rgba=2**32), dict(slice=8)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "screen quad 0"):
                s.full_screen([over | change])

    def test_burst_requires_independent_particle_rows(self):
        r = fake_birth()
        self.assertEqual(len(s.snapshots(r, "birth", 17)), 12)
        for row in ("generation", "clockUs", "tick", "live", "duplicate"):
            bad = deepcopy(r)
            bad["right"]["report"][row] = 0
            with self.subTest(row=row), self.assertRaises(ValueError):
                s.snapshots(bad, "birth", 17)
        for field in ("requested", "accepted", "dropped", "localId", "live"):
            bad = deepcopy(r)
            bad["right"]["states"][0][field] = 1
            with self.subTest(field=field), self.assertRaises(ValueError):
                s.snapshots(bad, "birth", 17)
        r["right"]["particles"].pop()
        with self.assertRaisesRegex(ValueError, "actual live"):
            s.snapshots(r, "birth", 17)

    def test_replay_cannot_emit(self):
        r = fake_birth()
        r.update(source="duplicate", deltaUs=0, rightEvent=0)
        with self.assertRaisesRegex(ValueError, "requested"):
            s.snapshots(r, "duplicate", 17)
        r["right"]["states"][0].update(requested=0, accepted=0)
        self.assertEqual(len(s.snapshots(r, "duplicate", 17)), 12)
        r["rightEvent"] = 2
        with self.assertRaisesRegex(ValueError, "rightEvent"):
            s.snapshots(r, "duplicate", 17)

    def test_star_and_shield(self):
        particle = fake_birth()["right"]["particles"][0]
        commands, clipped, hidden = s.stars(particle, set())
        self.assertEqual((len(commands), clipped, hidden), (21, 0, 0))
        self.assertEqual(commands[0], (8, 0, 0, 704, 258, 1, 1, 0xffb632ff))
        self.assertEqual(commands[10], (8, 0, 0, 704, 262, 1, 1, 0xfffff0ff))
        self.assertEqual(commands[11].rgba, 0xffe28aff)
        guard = {(x, y) for x in range(703, 706) for y in range(261, 264)}
        filtered, _, hidden = s.stars(particle, guard)
        self.assertEqual((len(filtered), hidden), (12, 9))
        self.assertFalse(guard.intersection((q.x, q.y) for q in filtered))

    def test_clipped_and_empty_projection(self):
        points = [dict(x=x, y=y, width=2, height=2, rgba=0xffffff40) for x, y in s.CENTRES[375000]]
        result = [s.raw_particle(p) for p in points]
        self.assertEqual([(i, q.width * q.height) for i, q in enumerate(result) if q],
                         [(0, 4), (3, 4), (4, 2), (6, 4)])
        self.assertEqual([len(s.stars(p, set())[0]) for p in points], [5, 0, 0, 5, 4, 0, 5, 0, 0, 0, 0, 0])
        item = dict(row=8, generation=17, tick=20, emitter=s.EMITTER, particle=0, firstQuad=163, quadCount=0)
        s.check_map([item], 20, 0, 163, 0)
        for key in ("particle", "row", "tick", "emitter", "firstQuad", "quadCount", "generation"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                s.check_map([item | {key: 1}], 20, 0, 163, 0)

    def test_no_early_sample(self):
        receipt = dict(beginQpc=250002, endQpc=250003)
        frame = dict(name="sample", elapsedUs=125000, targetUs=125000, waitStartQpc=200000, originQpc=125000,
                     qpc=250000, render=dict(beginQpc=250001, receipt=receipt, endQpc=250004))
        args = (s.NAMES.index("sample"), 1_000_000, 125000, 199999)
        s.timeline(frame, *args)
        frame["qpc"] -= 1
        with self.assertRaisesRegex(ValueError, "predates"):
            s.timeline(frame, *args)

    def test_expiry_and_wrong_pixels(self):
        images, lit = {}, {}
        for name in ("birth", "duplicate", "sample", "second", "retry", "fade", "boundary", "expired"):
            images[name] = bytearray(s.v.CLEAR)
            lit[name] = set()
            if name not in ("boundary", "expired"):
                images[name][4] = 254
                lit[name].add(1)
        s.appearance(images, lit)
        images["fade"][8] = 254
        with self.assertRaisesRegex(ValueError, "coverage"):
            s.appearance(images, lit)
        images["boundary"][0] = 1
        with self.assertRaisesRegex(ValueError, "lifetime boundary"):
            s.appearance(images, lit)


def patches(frames):
    """Paths start at the named frame. Preserve every replacement with its reason."""
    yield "offscreen", "initial", "render.quads.0.x", -1, "outside the target"
    yield "off-edge", "initial", "render.quads.0.width", 961, "outside the target"
    yield "non-integer", "initial", "render.quads.0.y", False, "integer fields"
    yield "wrong-batches", "pending", "render.receipt.drawCalls", 1, "drawCalls"
    yield "extra-burst", "duplicate", "render.right.states.0.accepted", 12, "accepted"
    yield "repeat-event", "retry", "render.rightEvent", 2, "rightEvent"
    yield "wrong-owner", "birth", "render.leftEvent", 2, "leftEvent"
    yield "wrong-event", "birth", "render.rightEvent", 1, "rightEvent"
    yield "forged-counter", "birth", "render.right.report.live", 11, "live"
    yield "no-spawn", "birth", "render.right.states.0.requested", 0, "requested"
    yield "wrong-generation", "sample", "render.right.report.generation", 16, "generation"
    yield "second-advance", "second", "render.right.report.tick", 20, "tick"
    yield "short-advance", "short", "render.deltaUs", 1, "deltaUs"
    yield "retry-advance", "retry", "render.right.report.clockUs", 126001, "clockUs"
    yield "incorrect-life", "sample", "render.right.particles.0.age", 0.126, "age"
    yield "wrong-target-time", "fade", "targetUs", 374999, "targetUs"
    yield "early-reclaim", "fade", "render.right.particles", [], "actual live"
    yield "expired-remainder", "boundary", "render.right.report.live", 1, "live"
    yield "late-respawn", "expired", "render.right.states.0.accepted", 12, "accepted"
    yield "spurious-denial", "denied", "render.right.states.0.requested", 12, "requested"
    yield "disabled", "disabled", "render.right.report.live", 12, "live"
    yield "raw-indices", "sample", "render.view.particles.1.particle", 0, "particle"
    yield "raw-clip", "fade", "render.view.rows.8.clip.width", 80, "clip"
    yield "zero-projection", "fade", "render.stars.1.quadCount", 1, "quadCount"
    yield "label", "sample", "render.labels.1.text", "左卡", "text"
    yield "coverage", "sample", "render.labels.1.coverage", "AA==", "A8"
    sample = frames["sample"]["render"]
    particles = sample["right"]["particles"]
    yield "swapped", "sample", "render.right.particles", [particles[1], particles[0], *particles[2:]], "seed/order"
    yield "vanished", "sample", "render.right.particles", particles[:-1], "actual live"
    star, glyph = sample["stars"][0]["firstQuad"], sample["labels"][1]["firstQuad"]
    yield "gold", "sample", f"render.quads.{star}.rgba", 0xff0000bf, "display quad"
    yield "moved-to-ink", "sample", f"render.quads.{star}", sample["quads"][glyph], "display quad"
    yield "paint-over-label", "sample", f"render.quads.{glyph}", sample["quads"][star], "display quad"


def mutate_record(document, root, output):
    frames = {f["name"]: f for f in document["frames"]}
    rejected = {}
    for label, name, path, replacement, expected in patches(frames):
        node = frames[name]
        keys = [int(token) if token.isdigit() else token for token in path.split(".")]
        for key in keys[:-1]:
            node = node[key]
        field = keys[-1]
        old = node[field]
        item = dict(frame=name, path=path, old=old, replacement=replacement)
        node[field] = replacement
        try:
            s.check(root, document)
        except ValueError as exc:
            item["failure"] = str(exc)
            if expected not in str(exc) or not str(exc).startswith(name + ":"):
                raise AssertionError(f"{label}: wrong rejection {exc}") from exc
        else:
            raise AssertionError(f"{label}: altered record passed")
        finally:
            node[field] = old
            (output / (label + ".json")).write_text(json.dumps(item, indent=2) + "\n", encoding="utf-8")
        rejected[label] = item["failure"]
    return rejected


def mutate_images(document, root, output):
    frames = {f["name"]: f for f in document["frames"]}
    sample = frames["sample"]["render"]
    actual = (root / "sample.rgba").read_bytes()
    baseline = (root / "expired.rgba").read_bytes()
    glyph = sample["quads"][sample["labels"][1]["firstQuad"]]
    covered = bytearray(actual)
    index = (glyph["x"] + glyph["y"] * s.v.WIDTH) * 4
    covered[index:index + 4] = b"\xff\xb6\x32\xff"
    wrong = bytearray(actual)
    star = sample["quads"][sample["stars"][0]["firstQuad"]]
    index = (star["x"] + star["y"] * s.v.WIDTH) * 4
    wrong[index:index + 4] = b"\xff\0\0\xff"
    rejected = {}
    for label, name, pixels in (("erased-stars", "sample", baseline), ("expired-glow", "expired", actual),
                                ("ink-pixel", "sample", covered), ("red-stars", "sample", wrong)):
        folder = output / label
        folder.mkdir()
        (folder / (name + ".rgba")).write_bytes(pixels)
        frame = frames[name]
        # Re-hash the forged readback so a digest check alone cannot catch it.
        render = {**frame["render"], "sha256": s.v.digest(pixels)}
        try:
            s.frame_result(folder, {**frame, "render": render}, name, render["view"]["version"])
        except ValueError as exc:
            if "pixel (" not in str(exc):
                raise AssertionError(f"{label}: wrong rejection {exc}") from exc
            rejected[label] = str(exc)
        else:
            raise AssertionError(f"{label}: bad RGBA accepted")
        result = dict(frame=name, sha256=render["sha256"], failure=rejected[label])
        (folder / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return rejected


def mutate_screens(document, root, output):
    """Preserve real images and tamper only with a detached copy of the readbacks."""
    baseline = output / "screens"
    baseline.mkdir()
    for source in root.glob("*.rgba"):
        shutil.copyfile(source, baseline / source.name)
    frames = {f["name"]: f for f in document["frames"]}
    pending = (baseline / "pending.rgba").read_bytes()
    covered = bytearray(pending)
    for y in range(36, 56):
        start = (y * s.v.WIDTH + 830) * 4
        covered[start:start + 120] = bytes((0, 0, 0, 255)) * 30
    corner = bytearray(pending)
    corner[-4] ^= 1
    stale = (baseline / "expired.rgba").read_bytes()
    rejected = {}
    render = frames["pending"]["render"]
    original_hash = render["sha256"]
    for label, altered in (("premature-success", stale), ("counter-covered", covered), ("corner", corner)):
        # All three used to pass: both primary buttons still agree exactly.
        if s.button_pixels(pending) != s.button_pixels(altered):
            raise AssertionError(f"{label}: invalid outside-button test")
        (output / (label + ".rgba")).write_bytes(altered)
        try:
            (baseline / "pending.rgba").write_bytes(altered)
            render["sha256"] = s.v.digest(altered)
            s.check(baseline, document)
        except ValueError as exc:
            if "pending: full screen: first change" not in str(exc):
                raise AssertionError(f"{label}: wrong rejection {exc}") from exc
            rejected[label] = str(exc)
            result = dict(frame="pending", sha256=render["sha256"], failure=str(exc))
            (output / (label + ".json")).write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        else:
            raise AssertionError(f"{label}: stale or obscured screen passed")
        finally:
            render["sha256"] = original_hash
            (baseline / "pending.rgba").write_bytes(pending)
    return rejected


def corrupt(record, out):
    destination = s.v.output_folder(record, out)
    root = record / "exercise/evidence"
    original = (root / "interaction.json").read_bytes()
    document = json.loads(original, object_pairs_hook=s.v.unique, parse_constant=s.v.invalid)
    baseline = s.check(root, document)
    failures = mutate_record(document, root, destination)
    failures.update(mutate_images(document, root, destination))
    failures.update(mutate_screens(document, root, destination))
    expected = {**baseline, "interactionSha256": s.v.digest(original)}
    if s.check(root, document) != baseline or s.verify(record) != expected:
        raise AssertionError("original frames did not recover")
    summary = dict(passed=True, interactionSha256=s.v.digest(original), restored=True,
                   count=len(failures), rejected=failures)
    (destination / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    if "--record" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--record", type=Path, required=True)
        parser.add_argument("--out", type=Path, required=True)
        corrupt(**vars(parser.parse_args()))
    else:
        unittest.main()
