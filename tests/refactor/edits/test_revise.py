"""Public RFEDIT-02 pair plus source-projected test doubles, without a device.

Set NOVA_REF_PAIR_ROOT and NOVA_REF_PAIR_PIN. Real second-pass presentation,
approval and disk reloading belong to revise_live.py.
"""

from contextlib import contextmanager
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parents[2] / "tools/qa_cli")]
try:
    import test_proposal as fixture
    from placement_intent import PlacementMenu
    import preview_override as preview
finally:
    del sys.path[:2]


def select(host):
    menu = PlacementMenu(host, host.observe(), locate=fixture.frame.locate)
    return menu, [i for i in menu.items if i["address"] == fixture.ADDRESS]


def prepare(host):
    return preview.prepare_request(host, host.observe(), point=list(fixture.POINT),
                                   address=fixture.ADDRESS, value=host.policy["write"])


def revise(host, old=.3):
    host.policy.update(expected=dict(effective=old, overrideExists=True), replaceLocal=True, write=.25)


class Revise(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_REF_PAIR_" + key) for key in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("requires the public RFEDIT-02 pair")
        if not root or not pin:
            raise ValueError("expected pair and independent pin")
        cls.root = Path(root)
        data = (cls.root / "summary.json").read_bytes()
        if sha256(data).hexdigest() != pin:
            raise ValueError("different public pair")
        cls.cases = json.loads(data)["cases"]
        cls.proofs = {name: fixture.frame.inspect_trace(cls.root / name / "a", pin=pins["a"])
                      for name, pins in cls.cases.items()}

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.stage = Path(folder.name)
        self.original("normal")

    def original(self, name):
        self.a = fixture.Recorded(self.root / name / "a", self.proofs[name])
        self.a.policy["write"] = .3
        self.source = fixture.frame.snapshot(self.a.project)

    def projected(self, value=b"0.3", *, sequence=1):
        # Keep all graphics synthetic for the new values. Project the real source
        # through the same typed graph and validate the simulated pixel buffer.
        files, _ = fixture.plan_patch(self.source, fixture.ADDRESS, expected=fixture.OLD, raw_value=value)
        revision = fixture.frame.digest(files)
        proof = self.a.observe()
        row = proof["frames"][1]
        proof.update(session=f"test-{sequence}", sourceDigest=revision, projectDigest=revision)
        draws = [dict(item, generation=1, dynamic=False, sourceDigest=revision)
                 for item in fixture.frame.projection(files)]
        row.update(session=proof["session"], pid=row["pid"] + sequence, activeDigest=revision,
                   projectDigest=revision, draws=draws, instances=deepcopy(draws))
        row["receipt"]["presentQpc"] += sequence
        pixels = bytearray((self.a.root / "readbacks/1.rgba").read_bytes())
        x, y = fixture.POINT
        red = 0
        for part in reversed(fixture.frame.contributions(draws, x, y)):
            alpha = part["color"] & 255
            red = round(((part["color"] >> 24) * alpha + red * (255 - alpha)) / 255)
        left, top, right, bottom = self.a.policy["region"]
        for line in range(top, bottom):
            start = 4 * (line * fixture.frame.WIDTH + left)
            pixels[start:start + 4 * (right - left):4] = bytes([red]) * (right - left)
        fixture.frame.check_pixels(draws, bytes(pixels))
        row["readback"] = sha256(pixels).hexdigest()
        work = self.stage / str(sequence)
        (work / "readbacks").mkdir(parents=True)
        (work / "readbacks/1.rgba").write_bytes(pixels)
        for name, data in files.items():
            path = work / "work" / name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_bytes(data)
        return fixture.Recorded(work, proof), red

    def test_two_edits_both_orders(self):
        for index, name in enumerate(("normal", "reordered")):
            self.original(name)
            b, middle = self.projected(sequence=index * 2 + 1)
            c, final = self.projected(b"0.25", sequence=index * 2 + 2)
            self.a.policy["red"] = [255, middle]
            revise(b)
            b.policy["red"] = [middle, final]
            for host, other, old, new in ((self.a, b, 1, .3), (b, c, .3, .25)):
                @contextmanager
                def display(files):
                    self.assertEqual(files, fixture.frame.snapshot(other.project))
                    yield other

                menu, candidates = select(host)
                self.assertEqual(len(candidates), 1)
                self.assertEqual(candidates[0]["current"], old)
                request = menu.prepare(dict(action="propose", id=candidates[0]["id"], value=new))
                self.assertEqual(request, prepare(host))
                report = preview.propose(host, host.observe(), request, display)
                self.assertIs(report["writesAuthorized"], False)
                self.assertEqual(report["edit"]["before"]["overrideExists"], host is b)
                self.assertEqual(report["edit"]["after"]["effective"], new)
                self.assertEqual(report["comparison"]["changedPixels"], 576)
            self.assertEqual(fixture.frame.snapshot(self.a.project), self.source)

    def test_public_value_does_not_disclose_permission(self):
        b, _ = self.projected()
        menu, candidates = select(b)
        self.assertEqual(len(candidates), 1)
        self.assertEqual(candidates[0]["current"], .3)
        source = fixture.frame.snapshot(b.project)
        self.assertEqual(preview.impact.analyze_source(source, fixture.ADDRESS)["runtime"], .30000001192092896)
        with self.assertRaises(ValueError):
            prepare(b)
        revise(b)
        self.assertEqual(select(b)[0].items, menu.items)
        with self.assertRaises(ValueError):
            menu.prepare(dict(action="propose", id=candidates[0]["id"], value=.25))
        self.assertTrue(prepare(b)["expected"]["overrideExists"])

    def test_rounded_old_value_remains_read_only(self):
        b, _ = self.projected(b"0.3000000000000000000000001")
        revise(b)
        self.assertEqual(select(b)[1], [])
        with self.assertRaises(ValueError):
            prepare(b)

    def test_distinct_source_with_same_runtime(self):
        b, _ = self.projected()
        for wrong in (.30000001192092896, .30000000000000004, True, ".3"):
            revise(b, wrong)
            with self.subTest(old=wrong), self.assertRaises(ValueError):
                prepare(b)

    def test_source_rewrite_same_number_needs_new_observation(self):
        b, _ = self.projected(b"0.300")
        revise(b)
        original = prepare(b)
        menu, candidates = select(b)
        self.assertEqual(candidates[0]["current"], .3)
        path = b.project / fixture.SCENE
        data = path.read_bytes()
        changed = data.replace(b"0.300", b"0.3")
        self.assertNotEqual(data, changed)
        path.write_bytes(changed)
        with self.assertRaises(ValueError):
            menu.prepare(dict(action="propose", id=candidates[0]["id"], value=.25))
        with self.assertRaises(ValueError):
            preview.propose(b, b.observe(), original, lambda _: self.fail("stale preview"))
        self.assertEqual(path.read_bytes(), changed)

    def test_revoke_replacement_before_preview(self):
        b, _ = self.projected()
        revise(b)
        request = prepare(b)
        b.policy["replaceLocal"] = False
        with self.assertRaises(ValueError):
            preview.propose(b, b.observe(), request, lambda _: self.fail("unapproved preview"))

    def test_strict_replace_permission_and_expected_shape(self):
        b, _ = self.projected()
        revise(b)
        valid = deepcopy(b.policy)
        for replace in (None, False, 1, "true", []):
            b.policy = dict(valid, replaceLocal=replace)
            with self.assertRaises(ValueError):
                prepare(b)
        b.policy = dict(valid)
        del b.policy["replaceLocal"]
        with self.assertRaises(ValueError):
            prepare(b)
        for changes in (dict(overrideExists=1), dict(overrideExists=False), dict(extra=True)):
            b.policy = dict(valid, expected=dict(valid["expected"], **changes))
            with self.assertRaises(ValueError):
                prepare(b)
        revise(self.a, 1)
        with self.assertRaises(ValueError):
            prepare(self.a)

    def test_no_boolean_or_false_numeric_equality(self):
        initial = deepcopy(self.a.policy)
        for changes in (dict(write=True), dict(expected=dict(fixture.OLD, effective=True)),
                        dict(expected=dict(fixture.OLD, overrideExists=0)), dict(replaceLocal=True)):
            self.a.policy = dict(initial, **changes)
            with self.subTest(change=changes), self.assertRaises(ValueError):
                prepare(self.a)

    def test_runtime_must_match_catalog_projection(self):
        b, _ = self.projected()
        revise(b)
        for key in ("draws", "instances"):
            for item in b.proof["frames"][1][key]:
                if item["placements"] == ["17", "4"] and item["view"] == "Scene":
                    item["runtime"] = .3
        with self.assertRaises(ValueError):
            prepare(b)
        self.assertEqual(select(b)[1], [])


if __name__ == "__main__":
    unittest.main()
