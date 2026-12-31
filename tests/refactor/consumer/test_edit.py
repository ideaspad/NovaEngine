"""RFFLOW-01 EDIT. Small CPU protocol fixtures, with separate real capture replay.

Set NOVA_REF_TYPES to the full RFTYPE-03 catalog. Optional NOVA_FLOW_EDIT_RECORD
points at the run root containing normal/ and reordered/. No window is opened.
"""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import tempfile
import unittest

import edit
import project


def load(path):
    return json.loads(path.read_bytes())


def files(path):
    return {p.relative_to(path).as_posix(): p.read_bytes() for p in path.rglob("*") if p.is_file()}


def sample(path, *, occluded=False):
    """Only the two button backgrounds and their images, without glyphs or a device."""
    hashes = {k: sha256(v).hexdigest() for k, v in files(path).items()}
    revision = sha256()
    for name in sorted(hashes):
        revision.update(name.encode() + b"\0" + bytes.fromhex(hashes[name]))
    game = dict(world=1, scene=2, requests=0, grants=0, bursts=0)
    rows, origins, bindings, quads = [], [], [], []
    root = 0xc300000000000024
    for i, side in enumerate(("left", "right")):
        pid = str(16 + i)
        x = (180, 660)[i]
        address = dict(rootGuid="c300000000000021", placements=[pid, "4"], node="9", component="11",
                       typeGuid="d100000000000001", stableId="2", field="opacity")
        source = dict(typeGuid=address["typeGuid"], stableId="2", placements=address["placements"],
                      chain=[address["rootGuid"], "c300000000000022", "c300000000000023"],
                      target=None, layer="default", value=1, runtime=1)
        declaration = dict(source, file="catalog:" + hashes["types.json"],
                           path="/types/d100000000000001/fields/2/defaultText")
        game[side] = dict(instance=i+7, componentInstance=1, placements=address["placements"],
                          node="9", component="11", typeGuid=address["typeGuid"],
                          fieldId="2", field="opacity", opacity=1, layers=[declaration])
        rows.extend([dict(rootGuid=root, kind="Button", input="Receive", action=1, localId=int(pid)),
                     dict(rootGuid=root, kind="Image", input="Pass", parent=2*i, localId=int(pid+"1"), opacity=1)])
        origins.extend([dict(localId=int(pid)), dict(localId=int(pid+"1"), file="assets/panel.json",
                        path=f"/children/{i}/children/0",
                        opacity=dict(source, file="assets/sword.json", path="/children/0/components/0"))])
        bindings.append(dict(row=2*i+1, localId=pid+"1", button=pid, instance=i+7, address=address))
        quads.extend([dict(row=2*i, x=x, y=238, width=80, height=64, rgba=0x203048ff, guid=0, slice=0),
                      dict(row=2*i+1, x=x+8, y=246, width=24, height=24, rgba=0xffffffff,
                           guid=0xc300000000000012, slice=7)])
    if occluded:
        quads.append(dict(row=0xffffffff, x=676, y=254, width=8, height=8, rgba=0x405878ff, guid=0, slice=0))
    pixels = bytearray(bytes.fromhex("000000ff") * (960 * 540))
    for q in quads:
        color = bytes.fromhex("ff0000ff") if q["guid"] else q["rgba"].to_bytes(4, "big")
        for y in range(q["y"], q["y"] + q["height"]):
            start = 4 * (960*y + q["x"])
            pixels[start:start + 4*q["width"]] = color * q["width"]
    weights = [dict(row=i if i < 4 else 0xffffffff, quad=i, alpha=255, contribution=int(i == len(quads)-1))
               for i in reversed(range(2, len(quads)))]
    view = dict(version=1, submission=1, rows=rows, origins=origins, bindings=bindings, quads=quads,
                pick=dict(x=680, y=258, occluded=occluded, contributors=weights,
                          address=None if occluded else deepcopy(bindings[-1]["address"])),
                hits=[dict(x=680, y=258, input="Receive", row=2, localId="17", action=1)])
    receipt = dict(frame=1, device=1, epoch=1, completion=1, texture=1, drawCalls=1, records=len(quads),
                   beginQpc=1, endQpc=2, mount=0, status=0, submitted=1, readback=1, presented=1)
    return dict(mode="source", schema=1, sequence=1, pid=1, session="eeeeeeee-0000-0000-0000-000000000001",
                name="test", action="frame", file="test.rgba", fault=None, game=game, view=view, receipt=receipt,
                revision=revision.hexdigest(), hashes=hashes, reads=list(hashes),
                width=960, height=540, sha256=sha256(pixels).hexdigest()), bytes(pixels)


def build_pair(data, destination):
    """Build the same isolated fixture used for independent packaging checks."""
    result = {}
    for variant in ("normal", "reordered"):
        original = data / variant / "project"
        frame, rgba = sample(original)
        ticket = edit.locate(original, frame, rgba, point=(680, 258))
        out = destination / variant
        proposal = edit.propose(original, frame, rgba, ticket, out)
        if proposal != edit.verify(original, frame, rgba, ticket, out):
            raise AssertionError("reloaded evidence differs")
        result[variant] = proposal
    return result


@unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "set NOVA_REF_TYPES to the public catalog")
class EditorTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        project.prepare(self.root / "data", Path(os.environ["NOVA_REF_TYPES"]), "1"*64)
        self.source = self.root / "data/normal/project"
        self.frame, self.raw = sample(self.source)
        self.out = self.root / "proposed"
        self.ticket = edit.locate(self.source, self.frame, self.raw)

    def reject(self, code, action, *args, **kwargs):
        with self.assertRaises(edit.EditError) as raised:
            action(*args, **kwargs)
        self.assertTrue(raised.exception.detail)
        if code:
            self.assertEqual(raised.exception.code, code)

    def test_right_only_in_both_orders(self):
        self.out.mkdir()
        reports = build_pair(self.root / "data", self.out)
        for name, index in (("normal", 1), ("reordered", 0)):
            old = files(self.root / "data" / name / "project")
            new = files(self.out / name)
            delta = reports[name]["edit"]
            self.assertEqual(delta["start"], delta["end"])
            pos = delta["start"]
            expected = old[edit.SCENE][:pos] + delta["replacement"].encode() + old[edit.SCENE][pos:]
            self.assertEqual(new, old | {edit.SCENE: expected})
            scene = json.loads(old[edit.SCENE])
            right = scene["children"][index]
            self.assertEqual(right["localId"], "17")
            right["overrides"] = [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]
            self.assertEqual(json.loads(new[edit.SCENE]), scene)
            self.assertIs(reports[name]["writesAuthorized"], False)

    def test_evidence_changes(self):
        cases = [
            ("not_source", ("mode",), "pack"),
            ("invalid_frame", ("receipt", "readback"), 0),
            ("invalid_frame", ("receipt", "presented"), 0),
            ("invalid_frame", ("receipt", "presented"), True),
            ("stale_source", ("reads",), []),
            ("invalid_frame", ("view", "submission"), 2),
            ("invalid_image", ("sha256",), "a"*64),
            ("ambiguous", ("game", "right", "instance"), 7),
            ("masked_value", ("game", "right", "layers", 0, "layer"), "argument"),
            ("wrong_address", ("game", "right", "fieldId"), "3"),
            ("wrong_address", ("view", "bindings", 1, "address", "rootGuid"), edit.UI),
            ("wrong_projection", ("view", "origins", 3, "opacity", "path"), "/stale"),
            ("wrong_hit", ("view", "hits", 0, "localId"), "16"),
            ("wrong_contribution", ("view", "pick", "contributors", 0, "contribution"), 0),
            ("wrong_slice", ("view", "quads", 3, "slice"), 8),
            ("stale_source", ("hashes", "types.json"), "0"*64),
        ]
        for code, path, value in cases:
            with self.subTest(path=path):
                f = deepcopy(self.frame)
                owner = f
                for key in path[:-1]:
                    owner = owner[key]
                owner[path[-1]] = value
                self.reject(code, edit.locate, self.source, f, self.raw)

    def test_obscured_frame_and_recovered_original(self):
        f, rgba = sample(self.source, occluded=True)
        self.reject("occluded", edit.locate, self.source, f, rgba)
        self.reject("wrong_point", edit.locate, self.source, self.frame, self.raw, point=(704, 262))
        self.assertEqual(self.ticket, edit.locate(self.source, self.frame, self.raw))
        self.assertEqual(self.ticket["hit"]["localId"], "17")
        self.assertEqual(self.ticket["address"]["placements"], ["17", "4"])
        self.assertNotEqual(self.ticket["hit"]["row"], self.ticket["contributor"]["row"])

    def test_changed_pixel_even_with_fresh_hash(self):
        pixels = bytearray(self.raw)
        pixels[(258*960 + 680)*4] = 0
        f = dict(self.frame, sha256=sha256(pixels).hexdigest())
        self.reject("wrong_pixel", edit.locate, self.source, f, bytes(pixels))

    def test_ticket_recheck_and_relocation(self):
        for f in (dict(self.frame, sequence=3), dict(self.frame, pid=3),
                  dict(self.frame, session="aaaaaaaa-0000-0000-0000-000000000001")):
            self.reject("stale_ticket", edit.propose, self.source, f, self.raw, self.ticket, self.out)
        other = self.root / "data/reordered/project"
        self.reject("stale_ticket", edit.propose, other, self.frame, self.raw, self.ticket, self.out)
        self.assertFalse(self.out.exists())
        f, raw = sample(other)
        ticket = edit.locate(other, f, raw)
        self.assertNotEqual(self.ticket["ticketId"], ticket["ticketId"])
        self.assertEqual(self.ticket["address"], ticket["address"])
        edit.propose(other, f, raw, ticket, self.out)

    def test_tampered_ticket_never_creates_files(self):
        for key in self.ticket:
            with self.subTest(key=key):
                broken = dict(self.ticket, **{key: None})
                self.reject("stale_ticket", edit.propose, self.source, self.frame, self.raw, broken, self.out)
                self.assertFalse(self.out.exists())

    def test_faults_and_repair(self):
        for variant in ("broken", "stale"):
            other = self.root / "data" / variant / "project"
            f, raw = sample(other)
            self.reject(None, edit.locate, other, f, raw)
            f["fault"] = dict(code=variant, file=edit.SCENE, path="/children/1", offset=1)
            self.reject("faulted_frame", edit.locate, other, f, raw)
        self.assertEqual(self.ticket, edit.locate(self.source, self.frame, self.raw))

    def test_isolation_and_repeat(self):
        args = (self.source, self.frame, self.raw, self.ticket)
        original = files(self.source)
        self.reject("unsafe_path", edit.propose, *args, self.source / "unsafe")
        self.reject("unsafe_path", edit.propose, *args, self.source)
        report = edit.propose(*args, self.out)
        self.reject("destination_exists", edit.propose, *args, self.out)
        self.assertEqual(report, edit.verify(*args, self.out))
        self.assertEqual(original, files(self.source))
        self.assertFalse((self.source / "unsafe").exists())

    def test_verify_recomputes_the_complete_candidate(self):
        args = (self.source, self.frame, self.raw, self.ticket, self.out)
        report = edit.propose(*args)
        for name, raw in files(self.out).items():
            with self.subTest(file=name):
                target = self.out / name
                target.write_bytes(raw + b" ")
                self.reject("unexpected_edit", edit.verify, *args)
                target.write_bytes(raw)
        self.assertEqual(report, edit.verify(*args))


@unittest.skipUnless(os.environ.get("NOVA_FLOW_EDIT_RECORD"), "set NOVA_FLOW_EDIT_RECORD to the capture")
class CaptureReplay(unittest.TestCase):
    def test_replay_original_device_frames(self):
        for order in ("normal", "reordered"):
            folder = Path(os.environ["NOVA_FLOW_EDIT_RECORD"]) / order
            result = load(folder / "edit.json")
            original = folder / "initial"

            def read(name):
                evidence = folder / "evidence"
                return load(evidence / (name + ".json")), (evidence / (name + ".rgba")).read_bytes()

            for name, code in (("broken", "faulted_frame"), ("stale", "faulted_frame"), ("occluded", "occluded")):
                with self.assertRaises(edit.EditError) as error:
                    edit.locate(original, *read(name))
                self.assertEqual(error.exception.code, code)
            self.assertEqual(edit.locate(original, *read("initial")), result["original"])
            for name in ("repaired", "restored", "clear"):
                ticket = edit.locate(original, *read(name))
                self.assertEqual(ticket["address"], result["original"]["address"])
            self.assertEqual(ticket, result["ticket"])
            verified = edit.verify(original, *read("clear"), ticket, folder / "candidate")
            self.assertEqual(verified, result["proposal"])
            self.assertEqual(verified, result["verified"])


if __name__ == "__main__":
    unittest.main()
