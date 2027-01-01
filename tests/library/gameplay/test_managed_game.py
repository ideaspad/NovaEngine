"""PLAY PLPAIR. Check managed input discovery and assembly without invoking MSBuild."""
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from xml.etree import ElementTree


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
try:
    from nova_builder.managed_game import assemble, load_project
finally:
    sys.path.pop(0)


class ManagedGameTests(unittest.TestCase):
    def setUp(self):
        temp = self.enterContext(TemporaryDirectory())
        self.work = Path(temp).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.root = shutil.copytree(ROOT / "games/Starport", self.work / "迁移 copy")
        self.manifest = self.root / "nova.project.json"
        self.csproj = self.root / "Starport.csproj"
        self.header = self.work / "project.h"
        self.header.write_bytes(b"// assembly input\n")
        self.language = self.work / "sdk"
        self.language.mkdir()
        for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
            shutil.copyfile(ROOT / "sdk/csharp" / name, self.language / name)
        self.out = self.work / "game"

    def test_checked_in_projects(self):
        fall = "white ship gem rock drone spark sky title start won lost retry pause resume heart paused"
        for name, orientation, slots, prefix in (
            ("Starfall", "landscape", tuple(fall.split()), "5fa110000000"),
            ("Starport", "portrait", tuple(f"{i:02d}" for i in range(16)), "57a270000000"),
        ):
            with self.subTest(name=name):
                root = ROOT / "games" / name
                game = load_project(root)
                self.assertEqual(game.root, root)
                self.assertEqual(game.csproj, root / (name + ".csproj"))
                self.assertEqual(game.entry, root / "Scripts/Game.cs")
                self.assertEqual(game.art, root / "Assets")
                self.assertEqual(game.namespace, name.lower())
                self.assertEqual(game.orientation, orientation)
                self.assertEqual(game.slots, slots)
                self.assertEqual(game.first_guid, int(prefix + "0001", 16))
                self.assertEqual(game.preview_guid, prefix + "0100")
                self.assertEqual(set(game.sources), set((root / "Scripts").rglob("*.cs")))

    def test_new_sources_in_a_relocated_project_keep_their_relative_names(self):
        data = json.loads(self.manifest.read_bytes())
        data["namespace"] = "courier"
        data["application"]["project"] = "Courier.csproj"
        self.csproj.rename(self.root / "Courier.csproj")
        self.manifest.write_text(json.dumps(data), encoding="utf-8")
        original = load_project(self.root)
        self.assertEqual(original.namespace, "courier")
        added = ["Enemy.cs", "地图 A/Item.cs", "地图 B/Item.cs"]
        for name in ["Scripts/" + n for n in added] + ["Assets/Art.cs", "Tests/Enemy.cs"]:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("// " + name, encoding="utf-8")
        game = load_project(self.root)
        expected = [*original.sources, *(self.root / "Scripts" / n for n in added)]
        self.assertEqual(game.sources, tuple(sorted(expected, key=lambda p: p.as_posix())))
        # A stale discovery result would silently omit Enemy.cs.
        with self.assertRaises(ValueError):
            assemble(original, self.header, self.language, self.out)
        self.assertFalse(self.out.exists())
        self.assertEqual(assemble(game, self.header, self.language, self.out), self.out)
        for src in expected:
            copy = self.out / src.relative_to(self.root / "Scripts")
            self.assertEqual(copy.read_bytes(), src.read_bytes())
        self.assertFalse((self.out / "Assets").exists())
        self.assertFalse((self.out / "Tests").exists())
        self.assertEqual((self.out / "project.cpp").read_bytes(), (self.language / "Nova.Game.cpp").read_bytes())
        self.assertEqual((self.out / "project.h").read_bytes(), self.header.read_bytes())

    def test_reject_ambiguous_manifest(self):
        valid = self.manifest.read_text(encoding="utf-8")
        for extra in ('"namespace":"starport"', '"extra":1'):
            with self.subTest(extra=extra):
                self.manifest.write_text("{" + extra + "," + valid.lstrip()[1:], encoding="utf-8")
                with self.assertRaises(ValueError):
                    load_project(self.root)

    def test_project_paths_and_texture_ids_are_unambiguous(self):
        valid = self.manifest.read_bytes()
        shutil.copyfile(self.csproj, self.work / "Elsewhere.csproj")
        for section, key, value in (
            ("application", "project", "../Elsewhere.csproj"),
            ("application", "entry", "Scripts/../Scripts/Game.cs"),
            ("application", "sources", "."),
            ("application", "orientation", "both"),
            ("textures", "slots", ["00"] * 16),
            ("textures", "firstGuid", "fffffffffffffff1"),
            ("textures", "previewGuid", "57a2700000000010"),
            ("textures", "themes", ["p", "p"]),
        ):
            with self.subTest(key=key):
                data = json.loads(valid)
                data[section][key] = value
                self.manifest.write_text(json.dumps(data), encoding="utf-8")
                with self.assertRaises(ValueError):
                    load_project(self.root)

    def test_ide_source_list_must_match_the_game(self):
        valid = self.csproj.read_text(encoding="utf-8")
        for pattern in ("Scripts/Game.cs", "**/*.cs", "../Other/*.cs"):
            with self.subTest(pattern=pattern):
                changed = valid.replace("Scripts/**/*.cs", pattern)
                self.assertNotEqual(changed, valid)
                self.csproj.write_text(changed, encoding="utf-8")
                with self.assertRaises(ValueError):
                    load_project(self.root)

    def test_ide_requires_the_same_compiler_settings_as_the_windows_host(self):
        valid = self.csproj.read_bytes()
        for name, other in (("TargetFramework", "net9.0"), ("AllowUnsafeBlocks", "false"),
                            ("Nullable", "disable"), ("TreatWarningsAsErrors", "false")):
            for value in (other, None):
                with self.subTest(name=name, value=value):
                    xml = ElementTree.fromstring(valid)
                    group = xml.find("PropertyGroup")
                    if value is None:
                        group.remove(group.find(name))
                    else:
                        group.find(name).text = value
                    self.csproj.write_bytes(ElementTree.tostring(xml, encoding="utf-8"))
                    with self.assertRaisesRegex(ValueError, name):
                        load_project(self.root)

    def test_spatial_is_required_once_in_the_ide_but_supplied_by_the_platform(self):
        include = "$(NovaLanguageDir)/Nova.Spatial.cs"
        for title in ("Starfall", "Starport"):
            with self.subTest(title=title):
                project = load_project(ROOT / "games" / title)
                items = ElementTree.parse(project.csproj).findall("ItemGroup/Compile")
                self.assertEqual(sum(item.get("Include") == include for item in items), 1)
        shutil.copyfile(ROOT / "sdk/csharp/Nova.Spatial.cs", self.language / "Nova.Spatial.cs")
        assemble(load_project(self.root), self.header, self.language, self.out)
        self.assertFalse((self.out / "Nova.Spatial.cs").exists())
        valid = self.csproj.read_bytes()
        for count in (0, 2):
            with self.subTest(references=count):
                xml = ElementTree.fromstring(valid)
                group = xml.find("ItemGroup")
                spatial = next(item for item in group if item.get("Include") == include)
                group.remove(spatial)
                group.extend([spatial] * count)
                self.csproj.write_bytes(ElementTree.tostring(xml, encoding="utf-8"))
                with self.assertRaisesRegex(ValueError, "Compile items"):
                    load_project(self.root)

    def test_reject_collisions_with_sdk_and_host_sources_even_in_subdirectories(self):
        folder = self.root / "Scripts/extra"
        folder.mkdir()
        for name in ("nova.ui.cs", "Nova.Language.g.cs", "nova.spatial.cs",
                     "Game.Landscape.cs", "Game.TouchTrace.cs"):
            with self.subTest(name=name):
                file = folder / name
                file.touch()
                with self.assertRaises(ValueError):
                    load_project(self.root)
                file.unlink()

    def test_reject_linked_source_outside_project(self):
        outside = self.work / "Outside.cs"
        outside.touch()
        try:
            (self.root / "Scripts/External.cs").symlink_to(outside)
        except (NotImplementedError, OSError) as exc:
            self.skipTest(f"Cannot create symbolic links on this host: {exc}")
        with self.assertRaises(ValueError):
            load_project(self.root)

    def test_incomplete_theme_fails_before_export(self):
        slot = self.root / "Assets/q/15.png"
        copy = slot.rename(self.work / slot.name)
        with self.assertRaises((OSError, ValueError)):
            load_project(self.root)
        copy.rename(slot)
        self.assertEqual(load_project(self.root).slots[-1], "15")

    def test_no_output_inside_inputs_or_over_an_existing_directory(self):
        game = load_project(self.root)
        for out in (self.root / "build", self.language / "build"):
            with self.subTest(out=out), self.assertRaises(ValueError):
                assemble(game, self.header, self.language, out)
            self.assertFalse(out.exists())
        self.out.mkdir()
        sentinel = self.out / "keep"
        sentinel.write_bytes(b"existing")
        with self.assertRaises((OSError, ValueError)):
            assemble(game, self.header, self.language, self.out)
        self.assertEqual(list(self.out.iterdir()), [sentinel])
        self.assertEqual(sentinel.read_bytes(), b"existing")

    def test_installed_sdk_prefix_stays_read_only(self):
        game = load_project(self.root)
        sdk = self.work / "安装 目录"
        language = shutil.copytree(self.language, sdk / "language/share/NovaLanguage")
        with self.assertRaises(ValueError):
            assemble(game, self.header, language, sdk / "artifacts")
        self.assertFalse((sdk / "artifacts").exists())
        assemble(game, self.header, language, self.out)
        self.assertEqual((self.out / "Nova.UI.cs").read_bytes(), (language / "Nova.UI.cs").read_bytes())

    def test_missing_input_leaves_no_partial_project_and_can_retry(self):
        game = load_project(self.root)
        for path in (self.header, self.language / "Nova.UI.cs", game.entry):
            with self.subTest(path=path):
                backup = path.rename(self.work / "backup")
                with self.assertRaises((OSError, ValueError)):
                    assemble(game, self.header, self.language, self.out)
                self.assertFalse(self.out.exists())
                backup.rename(path)

        # Exercise a real partial write after all input files passed preflight.
        def interrupt_copy(src, dst):
            dst.write_bytes(src.read_bytes()[:1])
            raise OSError("interrupted copy")

        with (
            patch.object(shutil, "copyfile", side_effect=interrupt_copy),
            self.assertRaisesRegex(OSError, "interrupted copy"),
        ):
            assemble(game, self.header, self.language, self.out)
        self.assertFalse(self.out.exists())
        assemble(game, self.header, self.language, self.out)
        self.assertEqual((self.out / "Game.cs").read_bytes(), game.entry.read_bytes())

    def test_edit_during_copy_preserves_author_change_without_publishing_stale_sources(self):
        game = load_project(self.root)
        copy = shutil.copyfile
        edit = game.entry.read_bytes() + b"\n// concurrent edit\n"

        def save_after_copy(src, dst):
            result = copy(src, dst)
            if src == game.entry:
                src.write_bytes(edit)
            return result

        with patch.object(shutil, "copyfile", side_effect=save_after_copy), self.assertRaises(ValueError):
            assemble(game, self.header, self.language, self.out)
        self.assertFalse(self.out.exists())
        self.assertEqual(game.entry.read_bytes(), edit)
        assemble(load_project(self.root), self.header, self.language, self.out)
        self.assertEqual((self.out / "Game.cs").read_bytes(), edit)


if __name__ == "__main__":
    unittest.main()
