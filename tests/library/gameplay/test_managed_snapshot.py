"""PLPAIR-03. Detect transient edits even when the final input files look unchanged."""
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]
try:
    import nova_game as cli
    from nova_builder import game_content
finally:
    del sys.path[:2]


class ManagedSnapshotTests(unittest.TestCase):
    def setUp(self):
        work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(work.is_relative_to(ROOT), "use an external temporary directory")
        self.project = shutil.copytree(ROOT / "games/Starfall", work / "游戏 副本")
        self.out = work / "package"
        # Keep distinct themes without importing full-size skies on every attempt.
        for theme, texture in (("p", "gem.png"), ("q", "rock.png")):
            art = self.project / "Assets" / theme
            shutil.copyfile(art / texture, art / "sky.png")

    def prepare(self, expected):
        with redirect_stdout(StringIO()) as stream:
            status = cli.main(["prepare", "--project", str(self.project), "--target", "windows",
                               "--profile", "shipping", "--jobs", "2", "--out", str(self.out)])
        response = json.loads(stream.getvalue())
        self.assertEqual(status, expected, response)
        self.assertEqual(response["stage"], "prepare")
        self.assertIs(response["ok"], expected == 0)
        return response

    def check_transient_edit(self, module, name, source, replacement, published):
        original = source.read_bytes()
        self.assertNotEqual(original, replacement)
        stage = getattr(module, name)

        def while_edited(*args, **kwargs):
            # Let the real stage finish with the replacement, then restore the source
            # before the CLI performs its final checks. No polling or timing assumptions.
            try:
                source.write_bytes(replacement)
                return stage(*args, **kwargs)
            finally:
                source.write_bytes(original)

        with patch.object(module, name, side_effect=while_edited) as invoked:
            rejected = self.prepare(2)
            invoked.assert_called_once()
        self.assertEqual(rejected["error"]["code"], "source_changed")
        self.assertNotIn("result", rejected)
        self.assertFalse(self.out.exists())
        self.assertEqual(source.read_bytes(), original)
        self.prepare(0)
        self.assertEqual((self.out / published).read_bytes(), original)

    def test_texture_replaced_during_cook_then_restored(self):
        art = self.project / "Assets/p"
        self.check_transient_edit(game_content, "cook_project", art / "ship.png",
                                  (art / "gem.png").read_bytes(), "content/source/p/art/ship.png")

    def test_nested_script_replaced_during_assembly_then_restored(self):
        enemy = self.project / "Scripts/Gameplay/Enemy.cs"
        enemy.parent.mkdir(parents=True, exist_ok=True)
        enemy.write_bytes(b"internal class Enemy { public int Speed = 1; }\n")
        self.check_transient_edit(cli, "assemble", enemy,
                                  b"internal class Enemy { public int Speed = 2; }\n", "game/Gameplay/Enemy.cs")


if __name__ == "__main__":
    unittest.main()
