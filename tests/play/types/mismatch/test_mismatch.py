"""PLTYPE-01 verifier controls. These synthetic records never count as a Meadow run."""
import importlib.util
import json
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("meadow_e1", Path(__file__).with_name("run.py"))
e1 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(e1)


class AssemblyIdentity(unittest.TestCase):
    def setUp(self):
        self.shipped = {**e1.KIT, "Game.Types.dll": "types", "MeadowGame.dll": "game"}
        self.matched = {**self.shipped, "Nova.Assets.dll": "reader"}

    def test_only_reader_may_change(self):
        stable = e1.unchanged(self.shipped, self.matched)
        self.assertEqual(set(stable), {"MeadowGame.dll", "Game.Types.dll", "Nova.Language.dll",
                                       "Nova.Scene.dll", "Nova.SceneAssets.dll"})
        for name in stable:
            with self.subTest(name=name), self.assertRaises(ValueError):
                e1.unchanged(self.shipped, {**self.matched, name: "different"})

    def test_missing_or_extra_dll_even_on_both_sides(self):
        for add in (False, True):
            old, new = self.shipped.copy(), self.matched.copy()
            for group in (old, new):
                if add:
                    group["Other.dll"] = "extra"
                else:
                    del group["Game.Types.dll"]
            with self.subTest(add=add), self.assertRaises(ValueError):
                e1.unchanged(old, new)

    def test_reader_must_change_and_start_from_sample(self):
        with self.assertRaises(ValueError):
            e1.unchanged(self.shipped, self.shipped)
        with self.assertRaises(ValueError):
            e1.unchanged({**self.shipped, e1.READER: "unrelated"}, self.matched)


class TraceIdentity(unittest.TestCase):
    def setUp(self):
        self.folder = Path("same/app")
        self.header = dict(state="input", catalog=e1.CATALOG, version=1, reader="same/app/Nova.Assets.dll",
                           types="same/app/Game.Types.dll", adapter="same/app/Nova.SceneAssets.dll")
        self.failure = dict(step="initial", state="rejected", code="catalog_digest_mismatch",
                            file="nova.project.json", path="/declarations/sha256", active=None, speed=None, x=None)
        self.ctor = b"Meadow.Mover.ctor\n"
        field = dict(state="loaded", layer="field", type="d639000000000001", field="1",
                     file="assets/meadow.json", path="/children/0/components/0/fields/speed",
                     readerDigest=e1.CATALOG)
        invalid = dict(step="invalid", state="rejected", code="field_out_of_range", file=field["file"],
                       path=field["path"], active=True, speed=8, x=4)
        self.good = [dict(field, step="initial", speed=4, x=2), dict(field, step="changed", speed=8, x=4),
                     invalid, dict(field, step="repaired", speed=6, x=3),
                     dict(field, step="default", speed=1.5, x=0.75, layer="default", file="catalog:" + e1.CATALOG,
                          path="/types/d639000000000001/fields/1/defaultText")]

    def check(self, stage, events, stderr):
        data = "\n".join(json.dumps(row) for row in [self.header, *events]).encode()
        return e1.verify_trace(stage, self.folder, data, stderr, True)

    def test_expected_sequences(self):
        self.assertEqual(self.check("shipped", [self.failure], b""), [self.failure])
        self.assertEqual(self.check("restored", self.good, self.ctor * 4), self.good)

    def test_rejection_after_construction_is_too_late(self):
        with self.assertRaisesRegex(ValueError, "constructor"):
            self.check("rollback", [self.failure], self.ctor)

    def test_missing_positive_control_or_extra_constructor(self):
        for count in (0, 3, 5):
            with self.subTest(count=count), self.assertRaisesRegex(ValueError, "constructor"):
                self.check("restored", self.good, self.ctor * count)

    def test_missing_context_or_wrong_input(self):
        for change in (dict(active=False), dict(path=""), dict(file="types.json"), dict(speed=0),
                       dict(code="catalog_version_mismatch")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.check("shipped", [dict(self.failure, **change)], b"")
        self.header["reader"] = "elsewhere/Nova.Assets.dll"
        with self.assertRaisesRegex(ValueError, "unexpected reader"):
            self.check("shipped", [self.failure], b"")

    def test_failure_must_preserve_prior_state_and_recover(self):
        for index, change in ((2, dict(active=False)), (2, dict(path="/speed")), (2, dict(speed=-1)),
                              (3, dict(x=4)), (3, dict(readerDigest=e1.OLD_CATALOG)),
                              (4, dict(layer="field")), (4, dict(field="2"))):
            records = self.good.copy()
            records[index] = {**records[index], **change}
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.check("restored", records, self.ctor * 4)
        with self.assertRaises(ValueError):
            self.check("restored", self.good[:3], self.ctor * 4)

    def test_boundaries_and_rejected_upper_overflow(self):
        records = [dict(self.good[0], step="minimum", speed=0, x=0),
                   dict(self.good[1], step="maximum", speed=20, x=10),
                   dict(self.good[2], speed=20, x=10), self.good[3]]
        self.assertEqual(self.check("bounds", records, self.ctor * 3), records)
        records[2]["speed"] = 21
        with self.assertRaises(ValueError):
            self.check("bounds", records, self.ctor * 3)


if __name__ == "__main__":
    unittest.main()
