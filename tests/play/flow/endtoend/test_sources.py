"""The S4 handoff contains all game sources and only the accepted attachments."""
from pathlib import Path
import json
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sources


class GameExport(unittest.TestCase):
    """Use the actual source reader. Only the separately tested full SDK inventory is stubbed."""

    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.sdk = self.tmp / "kit"
        self.sdk.mkdir()
        self.enterContext(patch.object(sources, "verify"))
        self.original = sources.ROOT / "games"
        self.game = self.tmp / "输入" / "Starfall"
        shutil.copytree(self.original / "Starfall", self.game)
        self.addCleanup(self._locations)
        self.get = self.enterContext(patch.object(sources, "describe", side_effect=self.read))

    def _locations(self):
        self.assertFalse((self.game / "bin").exists())
        self.assertFalse((self.game / "obj").exists())

    def read(self, sdk, game):
        sys.path.insert(0, str(sources.ROOT / "sdk/packaging/application/source"))
        try:
            import project_source
            return project_source.inspect_project(game, nova_sdk=sources.ROOT)
        finally:
            sys.path.pop(0)

    def test_relocated_source_and_original_equal(self):
        for game in (self.game, self.original / "Starport"):
            with self.subTest(game=game.name):
                a, b = [self.tmp / (game.name + suffix) for suffix in (" A", " B")]
                first = sources.export(self.sdk, "a" * 64, game, a)
                second = sources.export(self.sdk, "a" * 64, game, b)
                self.assertEqual(first, second)
                self.assertEqual(json.loads((b / "source.json").read_bytes()), second)
                with ZipFile(a / first["archive"]) as z:
                    self.assertEqual(set(z.namelist()),
                                     {game.name + "/" + name for name in sources.inventory(game)})
                self.assertEqual(sources.inventory(game), sources.inventory(b / "project" / game.name))

    def test_unlisted_art_script_never_enters_the_archive(self):
        (self.game / "Assets" / "private.cs").write_text("// not an accepted attachment", encoding="utf-8")
        with self.assertRaises(ValueError):
            sources.export(self.sdk, "b" * 64, self.game, self.tmp / "out")

    def test_overlapping_or_preexisting_output_is_rejected(self):
        for target in (self.sdk / "out", self.game / "out", self.tmp):
            with self.subTest(target=target), self.assertRaises(ValueError):
                sources.export(self.sdk, "b" * 64, self.game, target)

    def test_edit_between_read_and_archive_never_issues_a_receipt(self):
        def edit(kit, root):
            original = self.read(kit, root)
            with (root / "Application" / "README.md").open("a", encoding="utf-8") as stream:
                stream.write("\nchanged\n")
            return original

        self.get.side_effect = edit
        out = self.tmp / "out"
        with self.assertRaises(ValueError):
            sources.export(self.sdk, "c" * 64, self.game, out)
        self.assertFalse((out / "source.json").exists())


if __name__ == "__main__":
    unittest.main()
