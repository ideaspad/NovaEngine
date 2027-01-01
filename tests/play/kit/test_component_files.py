"""PLKIT-01. Check the managed game tools without a checkout on the import path."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from sdk.packaging.component_files import source_files


class ComponentFiles(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.sdk = self.work / "安装 副本"
        self.names = source_files(ROOT)
        for name in self.names:
            self.assertEqual(Path(name).as_posix(), name)
            self.assertFalse(Path(name).anchor or ".." in Path(name).parts)
            path = self.sdk / name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, path)

    def test_inventory_is_closed_and_missing_files_cannot_fall_back(self):
        self.assertEqual(self.names, sorted(set(self.names)))
        for extra in ("tools/project_builder/nova_builder/local.py",
                      "tools/asset_baker/nova_baker/test_fixture.py",
                      "tools/binding_generator/unrelated.py"):
            (self.sdk / extra).write_text("raise AssertionError", encoding="utf-8")
        self.assertEqual(source_files(self.sdk), self.names)
        for name in self.names:
            with self.subTest(name=name):
                path = self.sdk / name
                held = path.rename(self.work / "held")
                try:
                    with self.assertRaises(FileNotFoundError) as error:
                        source_files(self.sdk)
                    self.assertEqual(Path(error.exception.filename), path)
                finally:
                    held.rename(path)
        self.assertEqual(source_files(self.sdk), self.names)

    def test_empty_or_non_file_generator_is_rejected(self):
        generator = self.sdk / "engine/bridges/registration/generate.py"
        generator.write_bytes(b"")
        with self.assertRaisesRegex(ValueError, r"generate\.py"):
            source_files(self.sdk)
        generator.unlink()
        generator.mkdir()
        with self.assertRaisesRegex(ValueError, r"generate\.py"):
            source_files(self.sdk)

    def test_generator_directory_cannot_redirect_to_another_install(self):
        path = self.sdk / "engine/bridges/registration"
        elsewhere = path.rename(self.work / "elsewhere")
        try:
            path.symlink_to(elsewhere, target_is_directory=True)
        except (NotImplementedError, OSError) as error:
            self.skipTest(f"Directory symlinks unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "registration"):
            source_files(self.sdk)

    def invoke(self, project, stage, *options):
        cli = self.sdk / "tools/project_builder/nova_game.py"
        result = subprocess.run(
            [sys.executable, "-I", "-B", "-S", "-X", "utf8", cli, stage,
             "--project", project, *options],
            cwd=self.work, capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
        return json.loads(result.stdout)["result"]

    def test_relocated_cli_prepares_both_projects(self):
        # A separate language prefix keeps this test independent of a native SDK build.
        language = self.work / "语言 组件"
        language.mkdir()
        for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
            shutil.copyfile(ROOT / "sdk/csharp" / name, language / name)
        for game in ("Starfall", "Starport"):
            with self.subTest(game=game):
                project = shutil.copytree(ROOT / "games" / game, self.work / game)
                out = self.work / (game + " 输出")
                info = self.invoke(project, "inspect")
                ready = self.invoke(project, "prepare", "--target", "windows", "--profile", "shipping",
                                    "--language", language, "--out", out, "--jobs", "2")
                self.assertEqual(info["namespace"], game.lower())
                self.assertEqual(ready["sources"], info["sources"])
                self.assertEqual(set(ready["pins"]), {"p", "q"})
                self.assertEqual((out / "game/Game.cs").read_bytes(), (project / info["entry"]).read_bytes())
        self.assertEqual(sorted(p.relative_to(self.sdk).as_posix() for p in self.sdk.rglob("*")
                                if p.is_file()), self.names)


if __name__ == "__main__":
    unittest.main()
