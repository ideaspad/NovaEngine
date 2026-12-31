"""Offline checks with real C# and guide text. The synthetic SDK is never run."""

from hashlib import sha256
import importlib.util
from pathlib import Path
import re
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("starlight_lesson", Path(__file__).with_name("lesson.py"))
lesson = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lesson)
kit = lesson.export


def tree(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class LessonTests(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.source = self.base / "中文 起点" / kit.FOLDER
        self.target = self.base / "新 练习"
        project = {name: name.encode() for name in kit.run.PROJECT}
        pins = {name: sha256(data).hexdigest() for name, data in project.items()}
        self.enterContext(patch.object(kit.portable, "PROJECT", sha256(kit.run.encode(pins)).hexdigest()))
        self.original = tree(kit.GAME) | kit.local_files() | {
            "project/" + name: data for name, data in project.items()
        } | {"sdk/" + name: name.encode() for name in kit.DLLS}

    def prepare(self, root=None, changes=None):
        root = root or self.source
        for name, data in (self.original | (changes or {})).items():
            if data is not None:
                path = root / name
                path.parent.mkdir(exist_ok=True, parents=True)
                with path.open("xb") as stream:
                    stream.write(data)
        return root

    def from_guide(self):
        guide = self.original["README.md"].decode("utf-8-sig")
        snippets = re.findall(r"```csharp\r?\n([^\r\n]+)\r?\n```", guide)
        self.assertEqual(len(snippets), 4)
        edited = {}
        for name, old, new in (("Shop.cs", *snippets[:2]), ("Play.cs", *snippets[2:])):
            self.assertEqual(self.original[name].count(old.encode()), 1)
            edited[name] = self.original[name].replace(old.encode(), new.encode())
        return edited

    def test_only_two_documented_edits(self):
        self.prepare()
        expected = self.from_guide()
        self.assertEqual(lesson.render(self.source), expected)
        self.assertIsNone(lesson.make(self.source, self.target))
        self.assertEqual(tree(self.target), self.original | expected)
        self.assertEqual(tree(self.source), self.original)
        self.assertEqual(expected["Play.cs"].count(b'Save("'), 10)

    def test_sequence_only_inserts_real_inputs_and_draws(self):
        self.prepare()
        lesson.make(self.source, self.target, sequence=True)
        edited = lesson.render(self.source, sequence=True)
        self.assertEqual(tree(self.target), self.original | edited)
        self.assertEqual(tree(self.source), self.original)
        plain = self.from_guide()
        self.assertEqual(edited["Shop.cs"], plain["Shop.cs"])
        prefix, reset = plain["Play.cs"].split(b"            Send(KeyDown, (int)Reset, 0);")
        self.assertTrue(prefix.rstrip().endswith(b'Save("expired", 375_000);'))
        suffix = b"            Send(KeyDown, (int)Reset, 0);" + reset
        sequence = edited["Play.cs"]
        self.assertTrue(sequence.startswith(prefix) and sequence.endswith(suffix))
        extra = sequence[len(prefix):-len(suffix)].decode()
        self.assertEqual([line.strip() for line in extra.splitlines()], [
            "Send(Down, 224, y);", 'Save("leftDown");', "Send(Up, 224, y);", "Draw(panel, 0, false);",
            'Save("left", 125_000);', 'Save("leftEnd", 375_000);',
            "Send(Down);", 'Save("rightDown");', "Send(Up);", "Draw(panel, 0, false);",
            'Save("right", 125_000);', 'Save("rightEnd", 375_000);',
            "Send(Down);", 'Save("repeatDown");', "Send(Up);", 'Save("repeat");',
        ])
        self.assertEqual(sequence.count(b'Save("'), 18)

    def test_render_can_check_built_original_but_make_needs_clean_input(self):
        self.prepare(changes={"bin/Counter.dll": b"compiled"})
        self.assertEqual(lesson.render(self.source), self.from_guide())
        with self.assertRaises(ValueError):
            lesson.make(self.source, self.target)
        self.assertFalse(self.target.exists())

    def test_stale_missing_and_extra_inputs_are_rejected_before_output(self):
        for i, (name, data) in enumerate([
            ("Play.cs", self.original["Play.cs"] + b"\n"), ("Shop.cs", self.from_guide()["Shop.cs"]),
            ("Panel.cs", b"different"), ("Counter.csproj", b"different"), ("Cards.cs", None),
            ("project/assets/scene.json", b"modified"), ("README.md", b"old"),
            ("Directory.Build.props", b"different"), ("sdk/NovaCounter.dll", b""),
            ("sdk/Counter.dll", b"prebuilt"), ("obj/cache", b"extra"), ("extra.cs", b"extra"),
        ]):
            with self.subTest(name=name):
                source = self.prepare(self.base / str(i), {name: data})
                before = tree(source)
                with self.assertRaises(ValueError):
                    lesson.make(source, self.target)
                self.assertFalse(self.target.exists())
                self.assertEqual(tree(source), before)

    def test_unexpected_empty_build_directory(self):
        self.prepare()
        (self.source / "obj").mkdir()
        with self.assertRaises(ValueError):
            lesson.make(self.source, self.target)
        self.assertFalse(self.target.exists())

    def test_new_build_artifact_during_preparation_never_reaches_output(self):
        self.prepare()
        render = lesson.render

        def racing_build(root, sequence):
            edited = render(root, sequence)
            with (root / "Counter.dll").open("xb") as stream:
                stream.write(b"simulated build output")
            return edited

        with patch.object(lesson, "render", racing_build), self.assertRaises(ValueError):
            lesson.make(self.source, self.target)
        self.assertFalse(self.target.exists())

    def test_shared_source_file_is_not_a_standalone_export(self):
        self.prepare()
        (self.base / "elsewhere.cs").hardlink_to(self.source / "Play.cs")
        with self.assertRaises(ValueError):
            lesson.make(self.source, self.target)
        self.assertFalse(self.target.exists())

    def test_output_must_be_new_and_separate(self):
        self.prepare()
        self.target.mkdir()
        checkout = self.base / "checkout"
        with patch.object(kit.run, "ROOT", checkout):
            for target in (self.target, self.source, self.source / "nested", checkout / "out"):
                with self.subTest(out=target), self.assertRaises(ValueError):
                    lesson.make(self.source, target)
        self.assertEqual(tree(self.source), self.original)
        self.assertFalse((self.source / "nested").exists())
        self.assertFalse(checkout.exists())
        self.assertEqual(list(self.target.iterdir()), [])

    def test_cannot_reuse_exercise_as_fresh_input_or_overwrite_it(self):
        self.prepare()
        lesson.make(self.source, self.target)
        before = tree(self.target)
        with self.assertRaises(ValueError):
            lesson.make(self.source, self.target, sequence=True)
        with self.assertRaises(ValueError):
            lesson.make(self.target, self.base / "again")
        self.assertEqual(tree(self.target), before)
        self.assertEqual(tree(self.source), self.original)


if __name__ == "__main__":
    unittest.main()
