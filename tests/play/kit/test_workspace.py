"""PLKIT-02. Exercise the IDE path without opening VS Code or starting a game."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
PYTHON = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]
sys.path[:0] = [str(ROOT / p) for p in ("tools/cli/install", "tools/project_builder", "tools/asset_baker")]
try:
    from workspace import create_workspace
finally:
    del sys.path[:3]


def snapshot(root):
    return {p.relative_to(root): sha256(p.read_bytes()).digest() if p.is_file() else None
            for p in root.rglob("*")}


class WorkspaceTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.sdk = self.work / "安装 SDK"
        self.language = self.sdk / "kit/sdk/language/share/NovaLanguage"
        csharp = ROOT / "sdk/csharp"
        subprocess.run([*PYTHON, csharp / "generate.py", "--no-halo", "--platform", "windows",
                        "--build-id", "a" * 64, "--out", self.language], check=True, cwd=self.work, timeout=30)
        for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.Spatial.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
            shutil.copyfile(csharp / name, self.language / name)
        # Language fixture only. Inspect the installed CLI's task arguments without executing them.
        self.cli = self.sdk / "nova.py"
        self.cli.write_text("raise SystemExit('CLI must not run during generation')", encoding="utf-8")
        self.tools = self.work / "外部 工具"
        self.tools.mkdir()
        self.dotnet = self.tools / "dotnet.exe"
        self.dotnet.touch()
        self.out = self.work / "IDE 工作区"
        self.game = shutil.copytree(ROOT / "games/Starport", self.work / "游戏 & 副本")

    def generate(self, **options):
        args = dict(root=self.sdk, project=self.game, out=self.out, dotnet=self.dotnet)
        return create_workspace(**(args | options))

    def test_installed_tasks_use_the_selected_project_and_fresh_destinations(self):
        debugger = self.tools / "netcoredbg.exe"
        debugger.touch()
        before = snapshot(self.sdk), snapshot(self.game)
        for tool in (debugger, None):
            with self.subTest(debugger=tool):
                out = self.out / ("with" if tool else "prompt")
                result = self.generate(out=out, debugger=tool)
                self.assertEqual(snapshot(self.sdk), before[0])
                self.assertEqual(snapshot(self.game), before[1])
                self.assertEqual(Path(result["workspace"]), out / "Starport.code-workspace")
                self.assertEqual(Path(result["languageDir"]), self.language)
                self.assertEqual(Path(result["csproj"]), out / "ide/Starport.csproj")
                self.assertEqual(list(out.rglob("*.cs")), [])
                data = json.loads(Path(result["workspace"]).read_bytes())
                self.assertEqual({Path(f["path"]) for f in data["folders"]}, {out / "ide", self.game / "Scripts"})
                config = data["tasks"]
                self.assertEqual(Path(config["options"]["cwd"]), out)
                inputs = {i["id"]: i for i in config["inputs"]}
                self.assertEqual("debugger" in inputs, tool is None)
                self.assertEqual(inputs["breakpoint"]["default"], result["entry"] + ":")
                tasks = config["tasks"]
                self.assertTrue(all(task["type"] == "process" for task in tasks))
                for task in tasks:
                    if task["command"] == str(self.dotnet):
                        self.assertEqual(task["args"][:2], ["build", result["csproj"]])
                        continue
                    self.assertEqual([task["command"], *task["args"][:6]], [*PYTHON, str(self.cli)])
                project = ["--project", str(self.game)]
                package = ["--package", "${input:package}", "--pin", "${input:receipt}"]
                expected = [["inspect", *project], ["verify", *package], ["run", *package],
                            ["export", "--package", "${input:shippingPackage}", "--pin", "${input:receipt}",
                             "--out", "${input:player}"],
                            ["debug", *project, *package, "--debugger", str(tool) if tool else "${input:debugger}",
                             "--breakpoint", "${input:breakpoint}"]]
                for mode in ("development", "shipping"):
                    expected.append(["build", *project, "--profile", mode, "--out", "${input:" + mode + "}",
                                     "--dotnet", str(self.dotnet)])
                    self.assertFalse(Path(inputs[mode]["default"]).exists())
                self.assertCountEqual([t["args"][6:] for t in tasks if t["command"] == sys.executable], expected)

    def test_preserve_occupied_output_and_reject_invalid_inputs_before_writing(self):
        used = self.work / "occupied"
        used.mkdir()
        (used / "keep").write_bytes(b"previous")
        before = snapshot(self.work)
        for dest in (used, self.game / "nested", self.sdk / "nested", self.work / "${input:receipt}"):
            with self.subTest(dest=dest), self.assertRaises(ValueError):
                self.generate(out=dest)
        for arg in ("debugger", "dotnet"):
            with self.subTest(arg=arg), self.assertRaises(ValueError):
                self.generate(**{arg: self.tools})
        self.assertEqual(snapshot(self.work), before)
        for path in (self.language / "Nova.Language.g.cs", self.game / "Scripts/Game.cs", self.cli):
            with self.subTest(path=path):
                contents = path.read_bytes()
                path.unlink()
                with self.assertRaises((ValueError, OSError)):
                    self.generate()
                self.assertFalse(self.out.exists())
                path.write_bytes(contents)
        result = self.generate()
        self.assertTrue(Path(result["workspace"]).is_file())
        self.assertTrue(Path(result["csproj"]).is_file())

    @unittest.skipUnless(shutil.which("dotnet"), ".NET 10 SDK needed to compare and compile actual projects")
    def test_msbuild_sees_the_same_live_sources_as_inspect_for_both_games(self):
        dotnet = Path(shutil.which("dotnet")).resolve()
        env = dict(os.environ, DOTNET_CLI_HOME=str(self.work / "home"), NUGET_PACKAGES=str(self.work / "nuget"),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_NOLOGO="1")
        (self.work / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")

        def run(*command):
            proc = subprocess.run(command, cwd=self.work, env=env, capture_output=True, timeout=120)
            self.assertEqual(proc.returncode, 0, (command, proc.stdout, proc.stderr))
            return proc.stdout

        # A machine with only a newer SDK may lack the net10.0 reference
        # packs. Keep this integration test offline and select its prerequisite.
        if not any(line.startswith(b"10.") for line in run(dotnet, "--list-sdks").splitlines()):
            self.skipTest("Offline compilation requires an installed .NET 10 SDK")
        (self.work / "global.json").write_text(
            json.dumps({"sdk": {"version": "10.0.100", "rollForward": "latestFeature"}}), encoding="utf-8")
        sdk_before = snapshot(self.sdk)
        for name in ("Starfall", "Starport"):
            with self.subTest(game=name):
                game = shutil.copytree(ROOT / "games" / name, self.work / (name + " 工程 & 副本"))
                out = self.work / (name + " 工作区")
                result = self.generate(project=game, out=out, dotnet=dotnet)
                # The workspace must not inherit a consumer of another project.
                (out / "Directory.Build.targets").write_text(
                    '<Project><ItemGroup><Compile Include="WrongGame.cs" /></ItemGroup></Project>', encoding="utf-8")
                nested = game / "Scripts/Features/新 功能.cs"
                nested.parent.mkdir()
                nested.write_text("internal static class ExtraFeature {}", encoding="utf-8")
                (game / "Assets/Ignore.cs").write_text("#error must stay out of Compile", encoding="utf-8")
                before = snapshot(game)
                info = json.loads(run(*PYTHON, ROOT / "tools/project_builder/nova_game.py",
                                      "inspect", "--project", game))["result"]
                self.assertEqual(info["sources"], sorted(result["sources"] + ["Scripts/Features/新 功能.cs"]))
                expected = [game / src for src in info["sources"]] + list(self.language.glob("*.cs"))
                self.assertEqual(len(expected), len(info["sources"]) + 6)
                original = game / info["project"]
                ide = Path(result["csproj"])
                compiler = "TargetFramework,AllowUnsafeBlocks,Nullable,TreatWarningsAsErrors,NovaLanguageDir"
                settings = []
                for project in (original, ide):
                    properties = []
                    if project == original:
                        cache = (out / "reference").as_posix()
                        properties = [f"-p:NovaLanguageDir={self.language.as_posix()}",
                                      f"-p:BaseIntermediateOutputPath={cache}/obj/", f"-p:BaseOutputPath={cache}/bin/"]
                    data = json.loads(run(dotnet, "msbuild", project, "-nologo", "-getItem:Compile",
                                          f"-getProperty:{compiler}", *properties))
                    settings.append(data["Properties"])
                    self.assertEqual(Path(data["Properties"]["NovaLanguageDir"]), self.language)
                    self.assertCountEqual([Path(x["FullPath"]) for x in data["Items"]["Compile"]], expected)
                    run(dotnet, "build", project, "--nologo", "--disable-build-servers", *properties)
                self.assertEqual(settings[0], settings[1])
                self.assertTrue((ide.parent / "obj/project.assets.json").is_file())
                self.assertTrue((ide.parent / "bin/Debug/net10.0" / (name + ".dll")).is_file())
                self.assertEqual(snapshot(game), before)
                self.assertEqual(snapshot(self.sdk), sdk_before)


if __name__ == "__main__":
    unittest.main()
