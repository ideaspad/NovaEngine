"""PLRACE. Check the independent application declaration and its compile inputs."""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[4]
SOURCE = ROOT / "sdk/packaging/application/source"
sys.path.insert(0, str(SOURCE))
from project_source import inspect_project


def inspect(path):
    return inspect_project(path, nova_sdk=ROOT)


def save(path, data):
    path.write_bytes(json.dumps(data, ensure_ascii=False, indent=2).encode() + b"\n")


class ApplicationInputs(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.game = self.work / "接手 单游戏"
        self.base = self.game / "Application"

    def copy(self, name="Starport"):
        return shutil.copytree(ROOT / "games" / name, self.game)

    def test_real_projects_have_their_own_assets_and_full_compile_set(self):
        for name, scene, size in (("Starfall", "hangar", (960, 540)), ("Starport", "port", (1080, 1800))):
            with self.subTest(name):
                source = ROOT / "games" / name
                info = inspect(source)
                self.assertEqual((info["width"], info["height"]), size)
                self.assertEqual(info["name"], name)
                self.assertEqual(info["namespace"], name.lower())
                self.assertEqual((info["business"], info["entry"]), ("A", "Project.Game"))
                self.assertEqual(info["application"]["startup"], name.lower() + ":" + scene)
                folders = ["Scripts", "Application/Game", "Application/Badge"]
                expected = sorted(p.relative_to(source).as_posix() for folder in folders
                                  for p in (source / folder).rglob("*.cs"))
                self.assertEqual(info["sources"], expected)
                self.assertEqual(sum(path.endswith(".png") for path in info["files"]), 32)
                self.assertNotIn("Assets/StarArt.cs", info["files"])
                copy = self.work / name
                for key, pin in info["files"].items():
                    dst = copy / key
                    dst.parent.mkdir(exist_ok=True, parents=True)
                    shutil.copyfile(source / key, dst)
                    self.assertEqual(sha256(dst.read_bytes()).hexdigest(), pin)
                self.assertEqual(inspect(copy), info)
                author = copy / "Application/Project"
                data = json.loads((author / f"Assets/{scene}.json").read_bytes())
                ledger = json.loads((author / "assets.ids.json").read_bytes())
                self.assertEqual(ledger["events"][-1], dict(addLocal=data["guid"], localId="18"))
                self.assertEqual([node["localId"] for node in data["children"]], ["16", "17", "18"])
                last = data["children"][-1]
                if name == "Starfall":
                    self.assertNotIn("overrides", last)
                else:
                    self.assertEqual({o["field"]: o["value"] for o in last["overrides"]},
                                     {"state": 1, "width": 378})

    def test_project_local_module_and_nested_files_are_included(self):
        initial = inspect(self.copy())
        added = ["Scripts/Features/Fuel.cs", "Application/Game/Input/Fuel.cs", "Application/Sound/Fuel.cs"]
        for rel in added:
            script = self.game / rel
            script.parent.mkdir(parents=True)
            script.write_text("// project-owned source\n", "utf-8")
        self.reject("unexpected application inputs")
        doc = self.base / "application.json"
        app = json.loads(doc.read_bytes())
        app["sourceRoots"].append("Sound")
        save(doc, app)
        changed = inspect(self.game)
        self.assertEqual(changed["sources"], sorted(initial["sources"] + added))
        self.assertNotEqual(changed["pin"], initial["pin"])

    def reject(self, message):
        with self.assertRaisesRegex(ValueError, message):
            inspect(self.game)

    def test_declaration_rejects_wrong_identity_grants_and_escaping_sources(self):
        original = inspect(self.copy())
        path = self.base / "application.json"
        before = path.read_bytes()
        for key, value in (("entry", "External.Game"), ("namespace", "starfall"),
                           ("business", ""), ("height", True), ("width", 2400),
                           ("height", 8193), ("title", "\U0001f680" * 81),
                           ("project", "../Another.csproj"), ("startup", "other:port"),
                           ("sourceRoots", ["Game", "../Scripts"]), ("sourceRoots", ["Game", "Game"]),
                           ("sourceRoots", ["Project"]), ("sourceRoots", ["obj"]),
                           ("permissions", dict(original["application"]["permissions"], publish=True)),
                           ("permissions", dict(original["application"]["permissions"], read=1)),
                           ("unknown", 1)):
            with self.subTest(key=key, value=value):
                save(path, dict(original["application"], **{key: value}))
                self.reject("wrong|invalid|mismatch|permissions|unknown")
        path.write_bytes(before.replace(b"{", b'{"entry":"unused",', 1))
        self.reject("duplicate JSON field")
        path.write_bytes(before)
        self.assertEqual(inspect(self.game), original)

    def test_canvas_budget_and_invalid_save_directories_are_rejected_before_signing(self):
        self.copy()
        app_path = self.base / "application.json"
        game_path = self.game / "nova.project.json"
        original, game = json.loads(app_path.read_bytes()), json.loads(game_path.read_bytes())
        save(app_path, dict(original, width=2048, height=8192))
        self.assertEqual(inspect(self.game)["height"], 8192)
        save(app_path, dict(original, width=2049, height=8192))
        self.reject("dimensions")
        for namespace in ("1app", "aux", "a" * 129):
            with self.subTest(namespace=namespace):
                save(game_path, dict(game, namespace=namespace))
                save(app_path, dict(original, namespace=namespace))
                self.reject("invalid application namespace")
        save(game_path, game)
        save(app_path, original)
        self.assertEqual(inspect(self.game)["application"], original)

    def test_missing_project_declaration_or_undeclared_build_extension(self):
        initial = inspect(self.copy("Starfall"))
        for filename in ("application.json", "Project/assets.ids.json", "Business.csproj"):
            path = self.base / filename
            original = path.read_bytes()
            path.unlink()
            self.reject("missing|incorrect")
            path.write_bytes(original)
        props = self.base / "Directory.Build.props"
        props.write_bytes(b"<Project/>")
        self.reject("unexpected application inputs")
        props.unlink()
        self.assertEqual(inspect(self.game), initial)

    def test_sdk_template_cannot_omit_sources_or_change_dependencies(self):
        initial = inspect(self.copy())
        path = self.base / "Business.csproj"
        before = path.read_bytes()
        for start, replacement in ((b"../Scripts/**/*.cs", b"../Scripts/Game.cs"),
                                   (b"*/**/*.cs", b"Game/Game.cs"),
                                   (b"$(HostBin)", b"../another/install"),
                                   (b"NOVA_PACK_ONLY", b"DIFFERENT_PROFILE")):
            with self.subTest(fragment=start):
                path.write_bytes(before.replace(start, replacement))
                self.reject("compile declaration")
        path.write_bytes(before)
        self.assertEqual(inspect(self.game), initial)

    def test_no_second_game_or_generated_reader_in_authoring_root(self):
        initial = inspect(self.copy())
        path = self.base / "Project/nova.project.json"
        before = path.read_bytes()
        other = ROOT / "games/Starfall/Application/Project/nova.project.json"
        path.write_bytes(other.read_bytes())
        self.reject("authoring namespace")
        save(path, dict(json.loads(before), assetRoots=["../Assets"]))
        self.reject("authoring root")
        path.write_bytes(before)
        extra = self.base / "Project/types.json"
        extra.write_bytes(b"{}")
        self.reject("incorrect authoring")
        extra.unlink()
        self.assertEqual(inspect(self.game), initial)

    def test_hard_link_is_not_a_project_owned_input(self):
        initial = inspect(self.copy())
        outside = self.work / "other.cs"
        outside.write_bytes(b"// foreign")
        link = self.base / "Game/External.cs"
        link.hardlink_to(outside)
        self.reject("independent file")
        link.unlink()
        self.assertEqual(inspect(self.game), initial)

    def test_redirected_directory_is_never_traversed(self):
        initial = inspect(self.copy())
        outside = self.work / "other"
        outside.mkdir()
        (outside / "External.cs").write_bytes(b"// foreign")
        link = self.base / "Game/External"
        try:
            link.symlink_to(outside, target_is_directory=True)
        except PermissionError:
            # Unprivileged Windows systems can still create a junction.
            import os
            if os.name != "nt":
                raise
            subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", link, outside],
                           capture_output=True, check=True)
            self.reject("linked|independent")
            link.rmdir()
        else:
            self.reject("linked|independent")
            link.unlink()
        self.assertEqual(inspect(self.game), initial)

    def test_misleading_readme_directory_cannot_hide_a_compile_input(self):
        initial = inspect(self.copy())
        path = self.base / "README.md"
        if path.exists():
            path.unlink()
        path.mkdir()
        extra = path / "Leaked.cs"
        extra.write_bytes(b"// compiled with */**/*.cs")
        self.reject("independent file")
        extra.unlink()
        path.rmdir()
        self.assertEqual(inspect(self.game), initial)

    def test_s1_name_and_appearance_checks_are_still_used(self):
        initial = inspect(self.copy())
        image = self.game / "Assets/q/00.png"
        original = image.read_bytes()
        image.unlink()
        self.reject("texture set mismatch")
        image.write_bytes(original)
        self.assertEqual(inspect(self.game), initial)

    def test_sdk_inspector_does_not_fall_back_to_a_checkout(self):
        initial = inspect(self.copy())
        prefix = self.work / "交付 SDK"
        sys.path.insert(0, str(ROOT))
        try:
            from tests.library.gameplay.test_managed_cli import isolated_cli
        finally:
            sys.path.pop(0)
        tool = isolated_cli(prefix / "NovaSDK")
        for name in ("Business.csproj", "project_source.py"):
            path = prefix / "source" / name
            path.parent.mkdir(exist_ok=True)
            shutil.copyfile(SOURCE / name, path)
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", prefix / "source/project_source.py",
               "--project", self.game.name]

        def cli(code):
            proc = subprocess.run(cmd, cwd=self.work, capture_output=True, timeout=120)
            self.assertEqual(proc.returncode, code, (proc.stdout, proc.stderr))
            return json.loads(proc.stderr if code else proc.stdout)

        self.assertEqual(cli(0), initial)
        data = tool.read_bytes()
        tool.unlink()
        self.assertIn("nova_game.py", cli(2)["reason"])
        tool.write_bytes(data)
        self.assertEqual(cli(0), initial)


if __name__ == "__main__":
    unittest.main()
