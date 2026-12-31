"""The Recorded checks use NOVA_REOPEN_PROJECT and NOVA_REOPEN_EVIDENCE."""

from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("reopen_examples", Path(__file__).with_name("examples.py"))
examples = importlib.util.module_from_spec(spec)
spec.loader.exec_module(examples)

EXPECTED = ("00-original", "01-scene", "02-prefab", "03-ui-text", "04-ui-width", "05-vfx", "06-keep-progress")
NAMES = {"scene.json", "sword.json", "panel.json", "stars.json"}


def read(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class Examples(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.source = self.root / "project"
        self.out = self.root / "练习 examples"
        (self.source / "art").mkdir(parents=True)
        (self.source / "assets").mkdir()
        for name in NAMES:
            (self.source / "assets" / name).write_bytes(b"{}\n")

    def test_only_good_states_and_cumulative_bytes(self):
        # Isolate the exporter from the pinned public project and save generator.
        original = read(self.source)
        changes = {key: {name: key.encode()} for key, name in examples.project.SAVES.items()}
        changes.update(sceneFixed=changes["scene"], prefabFixed=changes["prefab"], uiFixed=changes["label"])
        changes["restored"] = original
        with patch.object(examples.project, "variants", return_value=changes) as plan:
            examples.export(self.source, self.out)
            plan.assert_called_once_with(original)
        self.assertEqual(read(self.source), original)
        self.assertEqual(sorted(p.name for p in self.out.iterdir()), list(EXPECTED))
        expected = {name: b"{}\n" for name in NAMES}
        for profile, change in zip(EXPECTED, (None, "scene", "prefab", "label", "width", "vfx", "scoped"),
                                   strict=True):
            if change:
                expected[Path(examples.project.SAVES[change]).name] = change.encode()
            self.assertEqual(read(self.out / profile), expected)

    def test_modified_or_incomplete_input_produces_no_output(self):
        with self.assertRaises(ValueError):
            examples.export(self.source, self.out)
        self.assertFalse(self.out.exists())

    def test_existing_or_nested_destination(self):
        self.out.mkdir()
        (self.out / "keep").write_bytes(b"original")
        with patch.object(examples.project, "variants", side_effect=AssertionError("read before path checks")):
            for bad in (self.out, self.source / "new", examples.ROOT / "forbidden-output"):
                with self.subTest(path=bad), self.assertRaises(ValueError):
                    examples.export(self.source, bad)
        self.assertEqual(read(self.out), {"keep": b"original"})
        self.assertFalse((self.source / "new").exists())


SOURCE = os.environ.get("NOVA_REOPEN_PROJECT")
EVIDENCE = os.environ.get("NOVA_REOPEN_EVIDENCE")


@unittest.skipUnless(SOURCE and EVIDENCE, "provide the original A project and recorded evidence")
class Recorded(unittest.TestCase):
    def test_matches_active_bytes(self):
        source = Path(SOURCE)
        original = read(source)
        trace = json.loads((Path(EVIDENCE) / "assets.json").read_bytes())
        self.assertEqual(tuple(row["name"] for row in trace["frames"]), examples.project.STEPS)
        frames = {row["name"]: row for row in trace["frames"]}
        with TemporaryDirectory() as tmp:
            out = Path(tmp) / "examples"
            examples.export(source, out)
            self.assertEqual(set(read(out)), {f"{folder}/{name}" for folder in EXPECTED for name in NAMES})
            for key, folder in zip(("initial", "scene", "prefab", "label", "width", "vfx", "scoped"),
                                   EXPECTED, strict=True):
                files = original | {"assets/" + name: data for name, data in read(out / folder).items()}
                self.assertIsNone(frames[key]["error"], key)
                self.assertEqual({p: sha256(data).hexdigest() for p, data in files.items()},
                                 frames[key]["hashes"], key)
        self.assertEqual(read(source), original)


if __name__ == "__main__":
    unittest.main()
