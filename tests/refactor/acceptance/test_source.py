"""Independent preconditions and mutation tests for RFFLOW-01."""
from copy import deepcopy
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import source as audit
finally:
    del sys.path[0]


class Controls(unittest.TestCase):
    def test_adversarial_visibility(self):
        quads = [dict(row=5, rgba=255, x=660, y=238, width=80, height=64),
                 dict(row=6, rgba=128, x=668, y=246, width=24, height=24)]
        pick = dict(x=680, y=258, address=audit.RIGHT, occluded=False, contributors=[
            dict(quad=1, row=6, alpha=128, contribution=128 / 255),
            dict(quad=0, row=5, alpha=255, contribution=127 / 255)])
        original = dict(pick=pick, quads=quads)
        audit._pick(original, False, True)
        for key, value in (("address", None), ("occluded", True), ("contributors", [])):
            with self.subTest(key=key), self.assertRaises(ValueError):
                audit._pick(dict(original, pick={**pick, key: value}), False, True)
        quads.append(dict(row=4294967295, guid=0, slice=0, rgba=0x405878ff, x=676, y=254, width=8, height=8))
        with self.assertRaises(ValueError):
            audit._pick(original, False, True)
        pick.update(address=None, occluded=True)
        for item in pick["contributors"]:
            item["contribution"] = 0
        pick["contributors"].insert(0, dict(quad=2, row=4294967295, alpha=255, contribution=1))
        audit._pick(original, True, True)
        pick["contributors"][1]["contribution"] = .5
        with self.assertRaises(ValueError):
            audit._pick(original, True, True)

    def test_identity_and_authored_layers(self):
        game = dict(world=1, scene=1, requests=0, grants=0, bursts=0)
        for i, side in enumerate(("left", "right")):
            game[side] = dict(placements=[str(16+i), "4"], node="9", component="11",
                              typeGuid="d100000000000001", field="opacity", fieldId="2",
                              opacity=.5 if i else 1, instance=3+i*3, componentInstance=1,
                              layers=audit._layers(str(16+i), 1, True, False))
        audit._game(game, 1, True, False)
        for key, bad in (("instance", 3), ("componentInstance", 10), ("fieldId", 2), ("node", "8"),
                         ("placements", ["16", "4"]), ("layers", game["left"]["layers"]),
                         ("opacity", 1), ("opacity", True)):
            changed = deepcopy(game)
            changed["right"][key] = bad
            with self.subTest(key=key), self.assertRaises(ValueError):
                audit._game(changed, 1, True, False)
        with self.assertRaises(ValueError):
            audit._game(game, 0, True, False)
        with self.assertRaises(ValueError):
            audit._game(game, 1, True, True)

    def test_old_graph_cannot_hide_missing_or_extra_reads(self):
        files = {"assets/scene.json": b"{}"}
        sample = dict(sequence=4, action="reload", revision=audit.digest(files),
                      hashes=audit.pkg.hashes(files), fault={"code": "missing_node"},
                      reads=list(audit.CLOSURE))
        audit._reads(sample, files, sample["fault"], None)
        for reads in ([], sample["reads"][:-1], sample["reads"] * 3, ["types.json"] * 8):
            with self.subTest(reads=reads), self.assertRaises(ValueError):
                audit._reads(dict(sample, reads=reads), files, sample["fault"], None)

    def test_late_submission_and_recycled_fence(self):
        item = dict(frame=7, status=0, records=1, vendor=0x10DE, adapter=0x24C9, submitted=1,
                    readback=1, presented=1, mount=0, device=1, epoch=1, completion=9,
                    drawCalls=1, beginQpc=100, endQpc=120, texture=1)
        previous = dict(item, endQpc=80, completion=8, frame=6)
        sample = dict(mode="source", sequence=7, receipt=item, view={"quads": [{}]})
        audit._receipt(sample, previous)
        for key, value in (("frame", 6), ("beginQpc", 70), ("readback", 0), ("presented", 0),
                           ("device", 2), ("completion", 8), ("records", 2)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                audit._receipt(dict(sample, receipt={**item, key: value}), previous)


class RecordingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_REF_FLOW_" + k) for k in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("no independent client recording configured")
        if not root or not pin:
            raise ValueError("both capture and external pin required")
        cls.root = Path(root)
        cls.result = audit.verify(cls.root, pin=pin)
        cls.case = cls.root / "normal"
        cls.files = audit.snapshot(cls.case / "initial"), audit.snapshot(cls.case / "candidate")
        cls.faults = cls.result["faults"]

    def test_both_orders_and_package(self):
        trials = self.result["trials"]
        for name, offset in (("normal", 330), ("reordered", 217)):
            row = trials[name]
            self.assertEqual((row["offset"], row["inserted"]), (offset, 104))
            self.assertEqual(row["applied"], self.result["package"]["image"])
            self.assertNotEqual(row["initial"], row["applied"])
        self.assertNotEqual(trials["normal"]["right"], trials["reordered"]["right"])
        self.assertEqual({k: v["code"] for k, v in self.faults.items()},
                         {"broken": "missing_target", "stale": "missing_node"})

    def test_resealed_handshake_cannot_hide_wrong_source_or_submission(self):
        commands = self.case / "commands.jsonl"
        stream = self.case / "stdout.log"
        read = Path.read_bytes
        for seq, path, wrong in (
            (0, ("game", "left", "componentInstance"), 2), (1, ("fault", "offset"), 0),
            (2, ("reads",), []), (3, ("fault", "code"), "missing_target"),
            (4, ("game", "right", "layers", 0, "file"), "assets/scene.json"),
            (5, ("view", "pick", "address"), audit.RIGHT), (6, ("view", "hits", 0, "localId"), "16"),
            (7, ("game", "right", "opacity"), 1), (7, ("view", "origins", 6, "opacity", "layer"), "default"),
            (7, ("view", "submission"), 7), (7, ("receipt", "frame"), 7),
        ):
            rows = [audit.decode(line) for line in read(commands).splitlines()]
            file = self.case / "evidence" / rows[seq]["reply"]["file"]
            frame = audit.decode(read(file))
            target = frame
            for key in path[:-1]:
                target = target[key]
            self.assertNotEqual(target[path[-1]], wrong)
            target[path[-1]] = wrong
            data = audit.pkg.canonical(frame)
            rows[seq]["reply"]["sha256"] = audit.sha(data)
            changes = {file: data, commands: b"\n".join(map(audit.pkg.canonical, rows)),
                       stream: b"\n".join(audit.pkg.canonical(r["reply"]) for r in rows)}
            with self.subTest(seq=seq, path=path), patch.object(
                    Path, "read_bytes", lambda p: changes[p] if p in changes else read(p)):
                with self.assertRaises(ValueError):
                    audit._capture(self.case, audit.MAIN, self.files, 1, self.faults)

    def test_approval_does_not_follow_changed_ticket(self):
        frames, _ = audit._capture(self.case, audit.MAIN, self.files, 1, self.faults)
        path = self.case / "edit.json"
        read = Path.read_bytes
        for keys, wrong in ((("ticket", "sequence"), 1), (("proposal", "writesAuthorized"), True),
                            (("proposal", "writeSet"), {}), (("verified", "edit", "start"), 217),
                            (("rejected", "old", "code"), "accepted")):
            value = audit.decode(read(path))
            target = value
            for k in keys[:-1]:
                target = target[k]
            target[keys[-1]] = wrong
            with self.subTest(keys=keys), patch.object(
                    Path, "read_bytes", lambda p: audit.pkg.canonical(value) if p == path else read(p)):
                with self.assertRaises(ValueError):
                    audit._edit(self.case, frames, *self.files, 1)

    def test_delivery_rejects_wrong_source_or_content(self):
        build = audit.decode((self.root / "build.json").read_bytes())
        read = Path.read_bytes
        for name in ("normal/work/assets/sword.json", "delivery/data/onDemand.pack",
                     "delivery/content/startup.pack", "pack/bundle/sources.json"):
            path = self.root / name
            self.assertTrue(path.is_file())
            with self.subTest(name=name), patch.object(
                    Path, "read_bytes", lambda p: read(p) + b"!" if p == path else read(p)):
                with self.assertRaises(ValueError):
                    audit._delivery(self.root, build, self.result["trials"]["normal"])


if __name__ == "__main__":
    unittest.main()
