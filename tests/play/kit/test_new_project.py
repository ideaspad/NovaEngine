"""PLKIT-02. Generate, relocate and exercise a new managed project without a window."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
PYTHON = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]
sys.path[:0] = [str(ROOT / p) for p in ("sdk/packaging", "tools/cli/install", "tools/project_builder",
                                        "tools/asset_baker")]
try:
    from component_files import source_files
    import new_project
    from nova_baker.atlas import texture
    from nova_baker.registry import Asset
    from nova_builder.managed_game import load_project
finally:
    del sys.path[:4]


def snapshot(root):
    return {p.relative_to(root): sha256(p.read_bytes()).digest() if p.is_file() else None for p in root.rglob("*")}


class NewProjectTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.project = self.work / "新建 游戏"
        self.sdk = self.work / "安装 前缀"
        self.language = self.sdk / "kit/sdk/language/share/NovaLanguage"

    def execute(self, *args, env=None):
        result = subprocess.run(args, cwd=self.work, capture_output=True, env=env, timeout=120)
        self.assertEqual(result.returncode, 0, (args, result.stdout, result.stderr))
        return result.stdout

    def stage_language(self):
        csharp = ROOT / "sdk/csharp"
        self.execute(*PYTHON, csharp / "generate.py", "--no-halo", "--platform", "windows",
                     "--build-id", "1" * 64, "--out", self.language)
        for file in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.Spatial.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
            shutil.copyfile(csharp / file, self.language / file)

    def test_relocated_tools_create_inspect_and_cook_without_a_checkout_on_the_path(self):
        self.stage_language()
        for file in [*source_files(ROOT), "tools/cli/install/new_project.py"]:
            target = self.sdk / file
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / file, target)
        before = snapshot(self.sdk)
        new = """import sys, json
from pathlib import Path
sys.path[:0] = [str(Path(sys.argv[1]) / 'tools' / t) for t in ('cli/install', 'project_builder', 'asset_baker')]
from new_project import create_project
print(json.dumps(create_project(out=Path(sys.argv[2]), name='MyGame')))
"""
        result = json.loads(self.execute(*PYTHON, "-c", new, self.sdk, self.project.name))
        self.assertEqual(Path(result.pop("root")), self.project)
        self.assertEqual(result["project"], "MyGame.csproj")
        self.assertEqual(result["entry"], "Scripts/Game.cs")
        self.assertEqual(result["sources"], ["Scripts/Game.cs"])
        self.assertEqual(result["orientation"], "landscape")
        moved = self.project.rename(self.work / "移动 后")
        original = snapshot(moved)
        cli = self.sdk / "tools/project_builder/nova_game.py"
        inspected = json.loads(self.execute(*PYTHON, cli, "inspect", "--project", moved))
        self.assertEqual(inspected["result"], result)
        out = self.work / "准备 结果"
        cooked = json.loads(self.execute(*PYTHON, cli, "prepare", "--project", moved, "--language", self.language,
                                         "--target", "windows", "--profile", "shipping", "--out", out, "--jobs", "2"))
        pins = cooked["result"]["pins"]
        self.assertNotEqual(pins["p"], pins["q"])
        self.assertEqual((out / "game/Game.cs").read_bytes(), (moved / "Scripts/Game.cs").read_bytes())
        self.assertEqual(snapshot(moved), original)
        self.assertEqual(snapshot(self.sdk), before)

    def test_same_name_mints_distinct_identities_and_every_slot_decodes(self):
        other = self.work / "another"
        for dest in (self.project, other):
            new_project.create_project(out=dest, name="Studio.My-Game_2")
        game, second = map(load_project, (self.project, other))
        self.assertNotEqual(game.namespace, second.namespace)

        def guids(project):
            return {int(project.preview_guid, 16), *range(project.first_guid, project.first_guid + 16)}

        self.assertTrue(guids(game).isdisjoint(guids(second)))
        self.assertEqual(len(guids(game)), 17)
        self.assertEqual(len(game.slots), 16)
        self.assertEqual(len([p for p in game.root.rglob("*") if p.is_file()]), 35)
        for i, slot in enumerate(game.slots):
            images = []
            for theme in ("p", "q"):
                path = game.art / theme / (slot + ".png")
                raw = texture(Asset(f"{game.first_guid + i:016x}", path.name, "Texture", path.read_bytes(), (), {}))
                self.assertEqual(raw[:8], struct.pack("<4sHH", b"NRG1", 1, 1))
                self.assertEqual(raw[-1], 255)
                images.append(raw[8:])
            if i == 0:
                self.assertEqual(images, [b"\xff" * 4] * 2)
            else:
                self.assertNotEqual(*images)

    def test_bad_names_and_unsafe_outputs_leave_no_changes(self):
        for name in ("", ".", "..", "a..b", "a.", "../escape", "a\\b", "C:bad", "a b", "con", "lpt2.x", "A" * 65):
            with self.subTest(name=name), self.assertRaises(ValueError):
                new_project.create_project(out=self.project, name=name)
        self.assertFalse(self.project.exists())
        new_project.create_project(out=self.project, name="Valid")
        self.sdk.mkdir()
        before = snapshot(self.work)
        with patch.object(new_project, "_SDK", self.sdk):
            for dest in (self.project, self.project / "Scripts/child", self.work / "nul",
                         self.work / "bad.", self.sdk / "output", self.work / "other/../output"):
                with self.subTest(dest=dest), self.assertRaises(ValueError):
                    new_project.create_project(out=dest, name="Valid")
        self.assertEqual(snapshot(self.work), before)

    def test_failure_before_publication_allows_retry_and_preserves_concurrent_work(self):
        with patch.object(new_project, "_csproj", return_value="<Project/>"), self.assertRaises(ValueError):
            new_project.create_project(out=self.project, name="Broken")
        self.assertEqual(snapshot(self.work), {})

        def appear_during_validation(stage):
            game = load_project(stage)
            self.project.mkdir()
            (self.project / "keep").write_bytes(b"existing file")
            return game

        with patch.object(new_project.managed_game, "load_project", appear_during_validation), self.assertRaises(ValueError):
            new_project.create_project(out=self.project, name="Race")
        self.assertEqual([p.name for p in self.project.iterdir()], ["keep"])
        self.assertEqual((self.project / "keep").read_bytes(), b"existing file")
        self.project.rename(self.work / "previous")
        new_project.create_project(out=self.project, name="Retry")
        self.assertEqual(load_project(self.project).csproj.name, "Retry.csproj")

    @unittest.skipUnless(shutil.which("dotnet"), ".NET 10 SDK required for managed frame checks")
    def test_compiled_game_draws_and_switches_palette_on_positioned_capture(self):
        self.stage_language()
        result = new_project.create_project(out=self.project, name="MyGame")
        # A new nested script is compiled by the actual generated project. Exercise
        # the managed frame only, without invoking the native application or GPU.
        probe = self.project / "Scripts/Checks/Probe.cs"
        probe.parent.mkdir()
        probe.write_text("""using System;
using Nova.Gameplay;

var game = new Desktop.Pulse();
var input = new uint[9 + 64 * 4];
var commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
input[0] = commands[0] = 0x4e470002;
input[1] = 960;
input[2] = 540;
input[4] = input[10] = 1;
input[11] = 480;
input[12] = 270;
void Check(EdgeKind kind, bool positioned, uint expected)
{
    input[9] = (uint)kind | (positioned ? 256u : 0u);
    if (!GameHost.ValidInput(input)) throw new Exception("Invalid input");
    commands[2] = 0;
    var frame = new GameFrame(default, 0, 0, input, commands);
    game.Update(ref frame);
    if (frame.ContentVersion != expected || frame.SpriteCount != 15) throw new Exception("Unexpected frame");
    for (int i = 0; i < frame.SpriteCount; ++i)
    {
        int start = GameFrame.HeaderWords + i * GameFrame.SpriteWords;
        if (commands[start + 8] != i + 1) throw new Exception("Unexpected texture slot");
    }
}
Check(EdgeKind.Capture, false, 0);
Check(EdgeKind.Capture, true, 1);
Check(EdgeKind.Uncapture, true, 1);
Check(EdgeKind.Capture, true, 0);
""", encoding="utf-8")
        env = dict(os.environ, DOTNET_CLI_HOME=str(self.work / "home"), NUGET_PACKAGES=str(self.work / "nuget"),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_NOLOGO="1")
        (self.work / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        binary = self.work / "binary"
        self.execute("dotnet", "build", self.project / result["project"], "-c", "Release", "-o", binary,
                     "--artifacts-path", self.work / "artifacts", f"-p:NovaLanguageDir={self.language}",
                     "-p:UseSharedCompilation=false", "-p:OutputType=Exe", "-p:UseAppHost=false", env=env)
        self.execute("dotnet", binary / "MyGame.dll", env=env)


if __name__ == "__main__":
    unittest.main()
