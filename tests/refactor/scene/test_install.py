"""RFSDK-01/02: consume the relocated public SDK with and without the scene package."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

if __package__:
    from . import language
else:
    import language

ROOT = Path(__file__).resolve().parents[3]
SDK = ROOT / "sdk/scene"
SHARE = Path("share/NovaScene")
PROPS = "Nova.Scene.props"
SOURCE = "Nova.Scene.cs"
TRANSFORM = "Nova.Transform.cs"

PROJECT = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net{major}.0</TargetFramework>
    <Nullable>enable</Nullable>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <DefineConstants Condition="'$(UseScene)' == 'true'">USE_SCENE</DefineConstants>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="$(NovaLanguageDir)/Nova.Language.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Language.g.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Game.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Spatial.cs" />
  </ItemGroup>
  <Import Project="../Moved SDK/share/NovaScene/Nova.Scene.props" Condition="'$(UseScene)' == 'true'" />
</Project>
"""

PROGRAM = """using System;
using Nova.Gameplay;
var pose = Affine2D.Local(7, 11);
#if USE_SCENE
using var world = new World();
var actor = world.Create("Installed");
actor.Transform.LocalMatrix = pose;
pose = actor.Transform.WorldMatrix;
if (world.Count != 1) throw new Exception("Expected one object");
Console.WriteLine("enabled 1");
#else
if (typeof(Program).Assembly.GetType("Nova.Gameplay.World") != null)
    throw new Exception("The framework leaked into an independent consumer");
Console.WriteLine("disabled");
#endif
pose.Map(3, 5, out float x, out float y);
if (x != 10 || y != 16) throw new Exception("Installed transform mismatch");
Console.WriteLine(Nova.Language.Native.BuildId);
"""


def inputs():
    paths = [Path(__file__).resolve(), Path(language.__file__).resolve(),
             SDK / "install.py", SDK / PROPS, *sorted(SDK.glob("Nova.*.cs"))]
    return {path.relative_to(ROOT).as_posix(): sha256(path.read_bytes()).hexdigest() for path in paths}


class Installation(unittest.TestCase):
    output = None
    dotnet = shutil.which("dotnet")
    reuse = None

    def setUp(self):
        if self.output is None:
            temporary = tempfile.TemporaryDirectory()
            self.addCleanup(temporary.cleanup)
            self.work = Path(temporary.name)
        else:
            self.work = self.output / self._testMethodName
            self.work.mkdir()
        self.src = self.work / "source"
        self.src.mkdir()
        for source in [SDK / "install.py", SDK / PROPS, *SDK.glob("Nova.*.cs")]:
            shutil.copyfile(source, self.src / source.name)
        self.prefix = self.work / "original SDK"
        temp = self.work / "temp"
        temp.mkdir()
        self.env = dict(os.environ, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), PYTHONUTF8="1",
                        DOTNET_CLI_HOME=str(temp), NUGET_PACKAGES=str(temp / "packages"),
                        NUGET_HTTP_CACHE_PATH=str(temp / "http"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1",
                        DOTNET_GENERATE_ASPNET_CERTIFICATE="false", VSLANG="1033")

    def invoke(self, label, args, error=None):
        command = [str(arg) for arg in args]
        result = subprocess.run(command, cwd=self.work, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (self.work / (label + ".log")).write_bytes(result.stdout)
        with (self.work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(case=label, argv=command, error=error, exit=result.returncode)), file=stream)
        output = result.stdout.decode("utf-8", "replace")
        if error:
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn(error, output)
        else:
            self.assertEqual(result.returncode, 0, output)
        return output.strip()

    def install(self, label="install", error=None):
        self.invoke(label, [sys.executable, "-B", self.src / "install.py", "--prefix", self.prefix], error)

    def test_explicit_inventory_and_no_overwrite(self):
        (self.src / "Nova.Unlisted.cs").write_text("#error unexpected inclusion", encoding="utf-8")
        self.install()
        expected = {SHARE / path.name: path.read_bytes() for path in [SDK / PROPS, *SDK.glob("Nova.*.cs")]}
        self.install("overwrite", "prefix already exists")
        self.assertEqual(expected, {p.relative_to(self.prefix): p.read_bytes()
                                    for p in self.prefix.rglob("*") if p.is_file()})

    def test_missing_input_is_not_published(self):
        for name in (SOURCE, TRANSFORM, PROPS):
            source = self.src / name
            saved = source.rename(self.work / name)
            self.install("missing-" + name, name)
            self.assertFalse(self.prefix.exists())
            saved.rename(source)
        self.install("retry")
        self.assertTrue((self.prefix / SHARE / SOURCE).is_file())

    def add_source(self, name):
        text = (SDK / PROPS).read_text(encoding="utf-8")
        item = f'<Compile Include="$(MSBuildThisFileDirectory){name}" />'
        (self.src / PROPS).write_text(text.replace("</ItemGroup>", item + "</ItemGroup>", 1), encoding="utf-8")

    def test_new_explicit_source_is_required_and_copied(self):
        extra = "Nova.Example.cs"
        self.add_source(extra)
        self.install("missing-example", extra)
        self.assertFalse(self.prefix.exists())
        (self.src / extra).write_bytes(b"class Example {}")
        self.install("retry")
        self.assertEqual((self.prefix / SHARE / extra).read_bytes(), b"class Example {}")

    def test_invalid_manifest(self):
        for label, path, error in [("escape", "../External.cs", "explicit sibling"),
                                   ("glob", "*.cs", "explicit sibling"),
                                   ("duplicate", SOURCE, "more than once")]:
            self.add_source(path)
            self.install(label, error)
            self.assertFalse(self.prefix.exists())
        for label, props, error in [("empty", "<Project/>", "must include Nova.Scene.cs"),
                                    ("external", '<Project><Import Project="other.props"/></Project>',
                                     "self-contained")]:
            (self.src / PROPS).write_text(props, encoding="utf-8")
            self.install(label, error)
            self.assertFalse(self.prefix.exists())

    def test_relocation(self):
        self.assertTrue(self.dotnet, "A local .NET SDK is required")
        major = int(self.invoke("sdk", [self.dotnet, "--version"]).split(".")[0])
        sdk = (language.verify(self.reuse) if self.reuse
               else language.install(self.work / "language", Path(self.dotnet)))
        build_id = json.loads((sdk / "manifest.json").read_bytes())["buildId"]
        names = (*language.SOURCES, "manifest.json", "abi.json")
        pins = {name: sha256((sdk / name).read_bytes()).hexdigest() for name in names}
        record = dict(path=str(sdk), buildId=build_id, inputs=pins)
        (self.work / "language.json").write_text(json.dumps(record, indent=2), encoding="utf-8")
        game = self.work / "Game"
        game.mkdir()
        project = game / "Game.csproj"
        project.write_text(PROJECT.format(major=major), encoding="utf-8")
        (game / "Program.cs").write_text(PROGRAM, encoding="utf-8")
        offline = self.work / "empty-feed"
        offline.mkdir()

        def build(label, enabled=True, error=None, language_dir=sdk):
            # Separate outputs prevent an old DLL from hiding missing inputs.
            out = self.work / (label + "-build")
            output = self.invoke(label, [self.dotnet, "build", project, "--disable-build-servers",
                                         "-c", "Release", "--artifacts-path", out, "--source", offline,
                                         "-p:NuGetAudit=false", "-p:ImportDirectoryBuildProps=false",
                                         "-p:ImportDirectoryBuildTargets=false",
                                         f"-p:NovaLanguageDir={language_dir.as_posix()}",
                                         f"-p:UseScene={str(enabled).lower()}"], error)
            if error:
                self.assertIn("MSB4019" if error == PROPS else "CS2001", output)
            else:
                dll = out / "bin/Game/release/Game.dll"
                self.assertEqual(self.invoke(label + "-run", [self.dotnet, dll]).splitlines(),
                                 ["enabled 1" if enabled else "disabled", build_id])

        build("independent", enabled=False)
        self.install()
        moved = self.prefix.rename(self.work / "Moved SDK")
        self.src.rename(self.work / "archived")
        build("moved")
        for name in (SOURCE, TRANSFORM, PROPS):
            path = moved / SHARE / name
            saved = path.rename(self.work / name)
            build("without-" + name, error=name)
            saved.rename(path)
        # Keep missing and stale files isolated from the read-only --language input.
        partial = self.work / "incomplete" / language.SHARE
        partial.mkdir(parents=True)
        for name in names:
            if name != "Nova.Spatial.cs":
                shutil.copyfile(sdk / name, partial / name)
        with self.assertRaises(FileNotFoundError):
            language.verify(partial)
        build("without-spatial", error="Nova.Spatial.cs", language_dir=partial)
        (partial / "Nova.Spatial.cs").write_bytes(b"// stale")
        with self.assertRaisesRegex(ValueError, "Nova.Spatial.cs"):
            language.verify(partial)
        build("repaired")
        for name, pin in pins.items():
            self.assertEqual(sha256((sdk / name).read_bytes()).hexdigest(), pin, name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="fresh output outside the repository")
    parser.add_argument("--dotnet", type=Path, help="local SDK executable, defaults to dotnet on PATH")
    parser.add_argument("--language", type=Path, help="reuse an installed share/NovaLanguage directory")
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or ROOT.is_relative_to(out):
        parser.error("choose an independent output directory")
    if args.dotnet:
        Installation.dotnet = str(args.dotnet.resolve(strict=True))
    Installation.reuse = args.language
    Installation.output = out
    out.mkdir(parents=True)
    before = inputs()
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(Installation))
    after = inputs()
    changed = sorted(name for name in before.keys() | after.keys() if before.get(name) != after.get(name))
    if changed:
        print("Inputs changed during the run:", *changed, file=sys.stderr)
    passed = result.wasSuccessful() and not result.skipped and not changed
    summary = dict(task="RFSDK-02-LANGUAGE", host=platform.platform(), python=sys.version, inputs=before,
                   dotnet=Installation.dotnet, ran=result.testsRun, changed=changed, passed=passed)
    record = out / "test_relocation/language.json"
    if record.is_file():
        summary["language"] = json.loads(record.read_bytes())
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    sys.exit(0 if passed else 1)
