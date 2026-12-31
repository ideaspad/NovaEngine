"""CPU-only checks. NOVA_REOPEN_PROJECT and NOVA_REOPEN_EVIDENCE enable actual recording replay."""

from copy import deepcopy
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch


spec = spec_from_file_location("reopen_verify", Path(__file__).with_name("verify.py"))
v = module_from_spec(spec)
spec.loader.exec_module(v)
PROJECT, EVIDENCE = os.environ.get("NOVA_REOPEN_PROJECT"), os.environ.get("NOVA_REOPEN_EVIDENCE")


def synthetic(original):
    """Attach synthetic process receipts to the schedule, without implying a real display."""
    frames = list(v._schedule(original))
    # Number 7 belongs to the failed UI candidate, never to an active game.
    worlds = [1, 1, 2, 2, 2, 3, 4, 4, 5, 6, 6, 8] + [9] * 9 + [10] * 6 + [11]
    for i, (f, world) in enumerate(zip(frames, worlds, strict=True), 1):
        f["game"]["world"] = world
        f["receipt"] = dict(frame=i, device=70, epoch=2, vendor=5, adapter=6, texture=10, mount=0,
                            records=120, drawCalls=5, completion=i + 1, beginQpc=i * 5, endQpc=i * 5 + 1,
                            status=0, submitted=1, presented=1, readback=1)
        f["sha256"] = sha256(f["name"].encode()).hexdigest()
    return dict(schema=1, pid=200, session="18d54f7a-61e3-41b0-811a-54255220449d",
                frequency=10000000, width=960, height=540, frames=frames)


class Exercise(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        names = set(v.PINS) | set(v.project.SAVES.values()) | {
            "assets/card.json", "assets/health.json", "art/blade.png", "art/blade.png.meta"}
        cls.original = {k: k.encode() for k in names}
        saves = {phase: {k: phase.encode()} for phase, k in v.project.SAVES.items()}
        for key, prior in (("sceneFixed", "scene"), ("prefabFixed", "prefab"), ("uiFixed", "label")):
            saves[key] = saves[prior]
        saves["restored"] = {k: cls.original[k] for k in set(v.project.SAVES.values())}
        cls.enterClassContext(patch.object(v.project, "variants", return_value=saves))
        cls.trace = synthetic(cls.original)

    def test_schedule(self):
        report = v.verify(None, self.original, self.trace)
        self.assertEqual(report, dict(frames=28, reopens=9, rewards=3, finalWorld=11,
                                      rejected=["sceneBad", "prefabBad", "uiBad", "vfxBad"]))
        f = {row["name"]: row for row in self.trace["frames"]}
        self.assertEqual(f["scene"]["revision"], f["sceneFixed"]["revision"])
        self.assertEqual(f["initial"]["hashes"], f["restored"]["hashes"])
        self.assertEqual([len(f[k]["reads"]) for k in ("scene", "sceneBad", "uiBad", "scoped")], [33, 11, 22, 24])
        self.assertEqual([f[k]["live"] for k in ("beforeSample", "oldBirth", "afterSample", "afterEnd")], [12, 12, 6, 0])
        self.assertEqual(f["oldBirth"]["game"]["grants"], 2)
        self.assertEqual(f["scoped"]["right"]["report"]["clockUs"], 501000)
        self.assertEqual(f["restored"]["input"]["serial"], 22)

    def reject(self, mutations):
        for name, address, value in mutations:
            with self.subTest(name=name, path=address):
                doc = deepcopy(self.trace)
                obj = doc if not name else next(row for row in doc["frames"] if row["name"] == name)
                *parents, last = [int(p) if p.isdigit() else p for p in address.split(".")]
                for key in parents:
                    obj = obj[key]
                obj[last] = value
                with self.assertRaises(ValueError):
                    v.verify(None, self.original, doc)

    def test_recording(self):
        self.reject([("", "session", ""), ("", "schema", True), ("", "frames", self.trace["frames"][:-1]),
                     ("initial", "file", "held.rgba"), ("held", "sha256", "x" * 64),
                     ("held", "input.serial", 3), ("scene", "input.key", 116), ("oldDown", "input.x", 704),
                     ("scene", "receipt.frame", 4), ("prefab", "receipt.presented", True),
                     ("label", "receipt.readback", 0), ("vfx", "receipt.device", 80),
                     ("scoped", "receipt.completion", 26), ("restored", "receipt.beginQpc", 1),
                     ("vfx", "receipt.drawCalls", 2**32), ("scoped", "receipt.texture", 11)])

    def test_rejected_bytes_are_not_the_active_revision(self):
        for name in ("sceneBad", "prefabBad", "uiBad", "vfxBad"):
            with self.subTest(name=name):
                doc = deepcopy(self.trace)
                frame = next(row for row in doc["frames"] if row["name"] == name)
                hashes = frame["hashes"].copy()
                hashes[frame["error"]["file"]] = frame["ack"]
                frame["hashes"] = hashes
                frame["revision"] = sha256(b"".join(k.encode() + b"\0" + bytes.fromhex(hashes[k])
                                                    for k in sorted(hashes))).hexdigest()
                with self.assertRaises(ValueError):
                    v.verify(None, self.original, doc)

    def test_identity_and_sources(self):
        self.reject([("scene", "game.world", 1), ("sceneFixed", "game.world", 2),
                     ("sceneBad", "ack", None), ("sceneBad", "error.code", "invalid_json"),
                     ("prefabBad", "error.file", "assets/panel.json"), ("uiBad", "error.path", ""),
                     ("uiFixed", "game.right.instance", 3), ("prefab", "game.left.layers.1.value", .5),
                     ("prefabFixed", "game.right.layers.1.path", "/wrong"),
                     ("uiFixed", "game.world", 7), ("vfx", "revision", "0" * 64),
                     ("scoped", "reads.3", "assets/stars.json"), ("scoped", "game.right.opacity", .5),
                     ("restored", "game.left.opacity", .75), ("restored", "game.world", 12)])

    def test_input_and_rewards(self):
        self.reject([("held", "pressed", 0), ("scene", "pressed", 17), ("released", "game.requests", 1),
                     ("uiFixed", "hits.2", 17), ("label", "label", "右卡"), ("width", "hits.2", 0),
                     ("beforeDown", "width", 80), ("beforeBirth", "hits.0", 17),
                     ("vfxBad", "rightClaimed", False), ("oldBirth", "game.bursts", 1),
                     ("oldEnd", "game.grants", 1), ("vfx", "rightClaimed", True),
                     ("scoped", "game.world", 11), ("scoped", "game.grants", 0),
                     ("scoped", "rightClaimed", False), ("restored", "feedback", "")])

    def test_effect_players(self):
        self.reject([("beforeBirth", "right.states.0.accepted", 6), ("beforeSample", "elapsedUs", 0),
                     ("beforeEnd", "live", 1), ("vfxBad", "count", 6),
                     ("oldBirth", "left.states.0.requested", 6), ("oldEnd", "left.report.live", 12),
                     ("vfx", "right.report.clockUs", 501000), ("afterBirth", "right.particles.2.age", .125),
                     ("afterSample", "right.particles.0.x", float("nan")), ("afterSample", "right.particles", []),
                     ("afterEnd", "right.states.0.localId", 0), ("scoped", "left.report.tick", 1)])


@unittest.skipUnless(PROJECT and EVIDENCE, "provide public A project and recorded evidence")
class Actual(unittest.TestCase):
    def test_record(self):
        root, source = Path(EVIDENCE), Path(PROJECT)
        original = {p.relative_to(source).as_posix(): p.read_bytes() for p in source.rglob("*") if p.is_file()}
        trace = json.loads((root / "assets.json").read_bytes())
        self.assertEqual(v.verify(root, original, trace)["reopens"], 9)
        trace["frames"][-2]["game"]["grants"] = 0
        with self.assertRaises(ValueError):
            v.verify(root, original, trace)


if __name__ == "__main__":
    unittest.main()
