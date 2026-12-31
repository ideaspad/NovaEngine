"""TEST-010-09/13. Exercise both tracked games without any external art or game sources."""
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]


class GameInputs(unittest.TestCase):
    def check_game(self, title, target, profile, orientation):
        source = ROOT / "games" / title
        name = title.lower()
        with TemporaryDirectory() as temp:
            work = Path(temp)
            content, game = work / "content", work / "game"
            # An external working directory exposes accidental relative paths.
            # Explicit --art would hide stale defaults after a project move.
            for script, args in (
                (ROOT / f"samples/library/cook_{name}.py",
                 ["--target", target, "--profile", profile, "--out", content]),
                (ROOT / f"tests/library/{name}/assemble.py",
                 ["--header", content / "project.h", "--out", game]),
            ):
                subprocess.run([sys.executable, "-I", "-B", "-S", script, *args],
                               cwd=work, check=True, timeout=120)

            for theme in ("p", "q"):
                images = list((source / "Assets" / theme).glob("*.png"))
                self.assertEqual(len(images), 16)
                for image in images:
                    used = content / "source" / theme / "art" / image.name
                    self.assertEqual(used.read_bytes(), image.read_bytes(), image.name)

            files = list(source.glob("*.cs"))
            self.assertIn(source / "Game.cs", files)
            for file in files:
                self.assertEqual((game / file.name).read_bytes(), file.read_bytes(), file.name)
            self.assertEqual({p.name for p in game.glob("Game.*.cs")}, {f"Game.{orientation}.cs"})
            self.assertEqual((game / "project.h").read_bytes(), (content / "project.h").read_bytes())
            self.assertFalse((game / "StarArt.cs").exists())

    def test_starfall(self):
        self.check_game("Starfall", "windows", "shipping", "Landscape")

    def test_starport(self):
        self.check_game("Starport", "android", "development", "Portrait")


if __name__ == "__main__":
    unittest.main()
