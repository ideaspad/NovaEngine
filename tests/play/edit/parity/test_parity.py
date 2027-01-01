"""Controls for the parity assertions. Only run.py consumes the actual C# assemblies."""
from copy import deepcopy
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("play_parity", Path(__file__).with_name("run.py"))
parity = importlib.util.module_from_spec(spec)
spec.loader.exec_module(parity)


def scenario(title, name):
    game = parity.GAMES[title]
    case, = [case for case in parity.CASES[game] if case.name == name]
    return game, case


def view(title, name):
    rows = parity.expected(*scenario(title, name), "catalog")
    return dict(ok=True, active=True, session="main", process=8, world=1, generation=2, instance=2, frame=2,
                catalog="catalog", revision="revision",
                items=[dict(row, objectId=i, componentId=1, runtimeOverride=False)
                       for i, row in enumerate(rows, 1)])


def check(actual, title="starfall", name="reordered", paths=None):
    expected = parity.expected(*scenario(title, name), "catalog")
    return parity.check_loaded(actual, None, "revision", "catalog", expected, paths)


class Controls(unittest.TestCase):
    def test_build_id_follows_the_verified_factory(self):
        factory = b"pack factory"
        build_id = sha256(factory).hexdigest()
        receipt = json.dumps({"files": {"bin/Game.Factory.dll": build_id}}).encode()
        pin = sha256(receipt).hexdigest()
        self.assertEqual(parity.factory_build_id(receipt, pin, factory), build_id)
        self.assertNotEqual(build_id, pin)
        with self.assertRaisesRegex(ValueError, "receipt changed"):
            parity.factory_build_id(receipt + b"\n", pin, factory)
        with self.assertRaisesRegex(ValueError, "factory differs"):
            parity.factory_build_id(receipt, pin, b"other factory")

    def test_alias_motion_and_identity(self):
        good = view("starfall", "reordered")
        self.assertEqual([(row["placement"], row["value"], row["dx"], row["sourceName"])
                          for row in check(good)], [("18", 60, 30, "velocity"),
                                                    ("16", 40, 20, "speed"), ("17", 40, 20, "speed")])
        for change in (dict(placement="16"), dict(dx=20), dict(field="2"), dict(sourceName="speed"),
                       dict(runtimeOverride=True), dict(dynamic=True),
                       dict(objectId=2), dict(componentId=0), dict(path="/children/2/overrides/0/value")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                wrong = deepcopy(good)
                wrong["items"][0].update(change)
                check(wrong)

    def test_preserve_shadowed_layers_when_the_value_is_unchanged(self):
        for target, source in (("default", "split"), ("equal-override", "inherit")):
            with self.subTest(case=target), self.assertRaises(ValueError):
                check(view("starport", source), "starport", target)
        missing = view("starfall", "reordered")
        del missing["items"][0]["layers"][1]
        with self.assertRaises(ValueError):
            check(missing)

    def test_wrong_button_role_fails_despite_equal_width(self):
        wrong = view("starport", "default")
        self.assertEqual([row["state"] for row in check(wrong, "starport", "default")], [0, 2, 1])
        wrong["items"][0]["state"] = 1
        with self.assertRaises(ValueError):
            check(wrong, "starport", "default")

    def test_only_virtual_filenames_may_change(self):
        good = view("starfall", "reordered")
        game = parity.GAMES["starfall"]
        names = {game.scene: f"assets/{game.root}.json", game.template: f"assets/{game.prefab}.json"}
        paths = {v: k for k, v in names.items()}
        packed = deepcopy(good)
        for row in packed["items"]:
            for layer in [row, *row["layers"]]:
                if layer["layer"] != "default":
                    layer["file"] = names.get(layer["file"], layer["file"])
        self.assertEqual(check(good), check(packed, paths=paths))
        packed["items"][0]["layers"][1]["file"] = names[game.scene]
        with self.assertRaises(ValueError):
            check(packed, paths=paths)

    def test_failed_replacement_cannot_touch_the_previous_world(self):
        good = view("starfall", "reordered")
        failed = dict(good, ok=False, code="duplicate_field")
        parity.check_rejected(failed, good, "duplicate_field")
        for name in good.keys() - {"ok"}:
            with self.subTest(field=name), self.assertRaises(ValueError):
                parity.check_rejected(failed | {name: None}, good, "duplicate_field")

    def test_disabled_redirect_changes_only_the_ledger_bit(self):
        for title in ("Starfall", "Starport"):
            source = parity.read(parity.REPO / "games/authoring" / title)
            enabled = parity.variant(source, *scenario(title.lower(), "redirect"))
            disabled = parity.variant(source, *scenario(title.lower(), "retired-key"))
            self.assertNotEqual(parity.revision(enabled), parity.revision(disabled))
            self.assertEqual(enabled.pop("assets.ids.json").replace(b'"redirect": true', b'"redirect": false'),
                             disabled.pop("assets.ids.json"))
            self.assertEqual(enabled, disabled)


if __name__ == "__main__":
    unittest.main()
