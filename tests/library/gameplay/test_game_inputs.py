"""TEST-010-09/13. Check the legacy cook and assembly commands for both tracked games."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from test_managed_cli import isolated_cli
finally:
    sys.path.pop(0)


class GameInputs(unittest.TestCase):
    def legacy(self, title):
        # Keep only the declaration in games/. No default assets, Scripts, .csproj or SDK.
        work = Path(self.enterContext(TemporaryDirectory())).resolve()
        checkout = work / "checkout"
        isolated_cli(checkout)
        script = Path(f"samples/library/cook_{title.lower()}.py")
        manifest = Path("games") / title / "nova.project.json"
        for relative in (script, Path("samples/library/cook_themes.py"), manifest):
            (checkout / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, checkout / relative)
        return work, checkout, checkout / manifest, [sys.executable, "-I", "-B", "-S", checkout / script]

    def test_header_only_uses_the_declaration_and_validates_ids(self):
        work, _, manifest, command = self.legacy("Starfall")
        header = work / "project.h"
        subprocess.run([*command, "--header-only", "--out", header], cwd=work, check=True, timeout=30)
        self.assertIn(b"0x5fa1100000000001ULL", header.read_bytes())
        data = json.loads(manifest.read_bytes())
        data["textures"]["previewGuid"] = data["textures"]["firstGuid"]
        manifest.write_text(json.dumps(data), encoding="utf-8")
        rejected = work / "invalid.h"
        result = subprocess.run([*command, "--header-only", "--out", rejected],
                                cwd=work, capture_output=True, timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"textures.previewGuid", result.stderr)
        self.assertFalse(rejected.exists())

    def test_art_override_needs_only_the_selected_images_and_bridge(self):
        work, checkout, _, command = self.legacy("Starport")
        bridge = Path("sdk/csharp/Nova.Game.cpp")
        (checkout / bridge).parent.mkdir(parents=True)
        shutil.copyfile(ROOT / bridge, checkout / bridge)
        art = ROOT / "games/Starport/Assets"
        out = work / "content"
        subprocess.run([*command, "--art", art, "--out", out, "--target", "windows", "--profile", "shipping"],
                       cwd=work, check=True, timeout=120)
        for theme in ("p", "q"):
            used = out / "source" / theme / "art/01.png"
            self.assertEqual(used.read_bytes(), (art / theme / "01.png").read_bytes())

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

            # Discover the expected sources independently of the new project reader.
            # Keep relative paths so equal basenames in distinct folders cannot collide.
            scripts = source / "Scripts"
            expected = {path.relative_to(scripts): path for path in scripts.rglob("*.cs")}
            self.assertIn(Path("Game.cs"), expected)
            language = ROOT / "sdk/csharp"
            for module in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
                expected[Path(module)] = language / module
            expected[Path("project.cpp")] = language / "Nova.Game.cpp"
            expected[Path("project.h")] = content / "project.h"
            output = {path.relative_to(game) for path in game.rglob("*") if path.is_file()}
            self.assertEqual(output, set(expected) | {Path(f"Game.{orientation}.cs")})
            self.assertNotIn("StarArt.cs", {path.name for path in output})
            for relative, original in expected.items():
                self.assertEqual((game / relative).read_bytes(), original.read_bytes(), relative)

    def test_starfall(self):
        self.check_game("Starfall", "windows", "shipping", "Landscape")

    def test_starport(self):
        self.check_game("Starport", "android", "development", "Portrait")


if __name__ == "__main__":
    unittest.main()
