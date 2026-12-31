"""Set NOVA_REOPEN_PROJECT to the unedited public StarlightShop/project directory."""

import importlib.util
import json
import os
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("reopen_project", Path(__file__).with_name("project.py"))
project = importlib.util.module_from_spec(spec)
spec.loader.exec_module(project)


class SavePlan(unittest.TestCase):
    def test_schedule(self):
        self.assertEqual(len(project.STEPS), 28)
        self.assertEqual(len(set(project.STEPS)), 28)
        self.assertEqual(tuple(name for name in project.STEPS if name in project.SAVES), tuple(project.SAVES))
        self.assertEqual(len(project.SAVES), 14)
        self.assertEqual(project.SAVES["restored"], "assets/scene.json")

    def test_wrong_input(self):
        for invalid in (None, {}, [], {1: b""}, {"bad": None}, {"bad": "text"}, {"bad": bytearray()}):
            with self.assertRaises(ValueError):
                project.variants(invalid)


@unittest.skipUnless(os.environ.get("NOVA_REOPEN_PROJECT"), "requires the public 11-file A project")
class Original(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = Path(os.environ["NOVA_REOPEN_PROJECT"])
        cls.original = {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}

    def test_exact_edits_and_restoration(self):
        working = self.original.copy()
        changes = project.variants(working)
        self.assertEqual(self.original, working)
        self.assertEqual(tuple(changes), tuple(project.SAVES))
        # Independently reconstruct each expected document from the last save.
        scope = ["children", 1, "overrides"]
        field = ["children", 0, "components", 0, "fields", "opacity"]
        label = ["children", 1, "children", 2, "text"]
        count = ["emitters", 0, "count"]
        expected = {
            "scene": ("scene", scope, [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]),
            "sceneBad": ("scene", scope + [0, "node"], "99"),
            "sceneFixed": ("scene", scope + [0, "node"], "9"),
            "prefab": ("sword", field, .75), "prefabBad": ("sword", field, True),
            "prefabFixed": ("sword", field, .75),
            "label": ("panel", label, "星尘"), "uiBad": ("panel", label, ""), "uiFixed": ("panel", label, "星尘"),
            "width": ("panel", ["children", 1, "layout", "width"], 120),
            "vfxBad": ("stars", count, -1), "vfx": ("stars", count, 6),
            "scoped": ("scene", scope + [0, "value"], .3),
        }
        self.assertEqual(list(changes)[:-1], list(expected))
        for phase, (asset, path, value) in expected.items():
            name = f"assets/{asset}.json"
            self.assertEqual(project.SAVES[phase], name)
            doc = parent = json.loads(working[name])
            for key in path[:-1]:
                parent = parent[key]
            parent[path[-1]] = value
            raw = (json.dumps(doc, indent=2, ensure_ascii=False) + "\n").encode()
            self.assertEqual(changes[phase], {name: raw}, phase)
            self.assertNotEqual(raw, working[name])
            working.update(changes[phase])
        modified = {name for name in working if working[name] != self.original[name]}
        self.assertEqual(modified, {"assets/" + n + ".json" for n in ("scene", "sword", "panel", "stars")})
        self.assertEqual(changes["restored"].keys(), modified)
        working.update(changes["restored"])
        self.assertEqual(working, self.original)

    def test_inventory_is_exact_and_no_aliases(self):
        for name, raw in self.original.items():
            with self.subTest(name=name), self.assertRaises(ValueError):
                project.variants(self.original | {name: raw + b" "})
        for bad in (self.original | {"unused": b""}, {k: v for k, v in self.original.items() if k != "types.json"}):
            with self.assertRaises(ValueError):
                project.variants(bad)
        changes = project.variants(self.original)
        changes["label"].clear()
        retry = project.variants(dict(reversed(self.original.items())))
        self.assertEqual(changes["uiFixed"], retry["label"])
        self.assertEqual(retry["uiFixed"], retry["label"])


if __name__ == "__main__":
    unittest.main()
