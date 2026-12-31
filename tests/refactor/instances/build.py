"""RFSCENE-01. Build a standalone .NET 10 game and export its declarations with SDK 11."""
import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
TOOLS = ROOT / "tools/binding_generator"
SCENE = ROOT / "sdk/scene"
ASSETS = ROOT / "engine/asset/preview"
spec = importlib.util.spec_from_file_location("scene_language", HERE.parent / "scene/language.py")
language = importlib.util.module_from_spec(spec)
spec.loader.exec_module(language)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


class Project:
    def __init__(self, out, dotnet, exporter_dotnet):
        self.out = out.resolve()
        self.dotnet, self.exporter = (p.resolve(strict=True) for p in (dotnet, exporter_dotnet))
        if any(self.out.is_relative_to(p) for p in (ROOT, self.dotnet.parent, self.exporter.parent)):
            raise ValueError("use a fresh directory outside the checkout and SDKs")
        self.out.mkdir(parents=True)
        self.app = self.out / "game"
        self.app.mkdir()
        self.libs = self.out / "bin"
        self.home = self.out / "temp"
        self.home.mkdir()
        (self.out / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        self.inputs = {}
        self.installed = {}
        self.track(Path(__file__).resolve(), Path(language.__file__))
        self.versions = {}
        for label, tool, major in (("sdk", self.dotnet, "10."), ("roslyn-sdk", self.exporter, "11.")):
            version = self.run(label, tool, "--version")
            if not version.startswith(major):
                raise ValueError(f"{label} requires .NET {major}x")
            self.versions[label] = version

    def track(self, *files):
        for path in files:
            self.inputs[path.relative_to(ROOT).as_posix()] = digest(path)

    def stage(self, source, directory):
        self.track(source)
        target = directory / source.name
        shutil.copyfile(source, target)
        if digest(target) != digest(source):
            raise ValueError(f"changed while staging {source.name}")
        return target

    def run(self, label, command, *args, error=None):
        root = command.parent if command == self.exporter else self.dotnet.parent
        home = str(self.home)
        env = dict(os.environ, TMP=home, TEMP=home, TMPDIR=home, DOTNET_ROOT=str(root), DOTNET_ROOT_X64=str(root),
                   DOTNET_CLI_HOME=home, DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                   NUGET_PACKAGES=str(self.home / "packages"), NUGET_HTTP_CACHE_PATH=str(self.home / "http"),
                   DOTNET_PROCESSOR_COUNT="2", PYTHONUTF8="1")
        argv = [str(a) for a in (command, *args)]
        result = subprocess.run(argv, cwd=self.out, env=env, timeout=180,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = self.out / (label + ".log")
        log.write_bytes(result.stdout)
        with (self.out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=argv, log=log.name, exit=result.returncode, error=error)), file=stream)
        output = result.stdout.decode("utf-8-sig", "replace").strip()
        if bool(result.returncode) != bool(error) or (error and error not in output):
            raise RuntimeError(f"unexpected result for {label}, see {log}")
        return output

    def install(self, name, directory, sources):
        script = directory / "install.py"
        self.track(script, *sources)
        prefix = self.out / (name + "-prefix")
        self.run("install-" + name, sys.executable, "-B", script, "--prefix", prefix)
        moved = prefix.rename(self.out / ("moved " + name))
        share = moved / "share" / name
        if inventory(moved) != {f"share/{name}/{p.name}": digest(p) for p in sources}:
            raise ValueError(f"unexpected installation for {name}")
        self.installed[name] = inventory(share)
        return share

    def compile(self, name, *, error=None, **paths):
        sdk = self.exporter if name == "ExportDeclarations" else self.dotnet
        label = name if not error else "without-adapter"
        dest = self.libs / label
        log = self.run(label, sdk, "build", self.app / "Rooms.csproj", "-c", "Release", "--output", dest,
                 "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
                 "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                 f"-p:RestoreConfigFile={self.out / 'NuGet.Config'}", f"-p:AssemblyName={name}",
                 f"-p:BaseIntermediateOutputPath={(self.out / 'obj' / label).as_posix()}/",
                 f"-p:Libraries={self.libs.as_posix()}", *(f"-p:{key}={p.as_posix()}" for key, p in paths.items()),
                 error=error)
        if error:
            if "SceneNode" not in log or (dest / (name + ".dll")).exists():
                raise ValueError("expected failure caused by the missing scene adapter")
            return None
        return (dest / (name + ".dll")).resolve(strict=True)

    def export(self):
        self.stage(HERE / "Rooms.csproj", self.app)
        devices = self.stage(HERE / "Devices.cs", self.app)
        language_dir = language.install(self.out / "language", self.dotnet)
        self.installed["NovaLanguage"] = inventory(language_dir)
        scene_dir = self.install("NovaScene", SCENE, [SCENE / n for n in (
            "Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs")])
        self.assets = self.install("NovaAssets", ASSETS, [
            *(ASSETS / n for n in ("Nova.Assets.props", "SourceIdentity.cs", "SourceStore.cs", "FieldCatalog.cs",
                                    "AssetReader.cs", "AssetGraph.cs", "PackReader.cs")),
            ROOT / "engine/bridges/resources/PreviewLoader.cs",
            ROOT / "engine/reflection/managed/Nova.Declarations.cs"])
        lang = self.compile("Nova.Language", NovaLanguageDir=language_dir)
        scene = self.compile("Nova.Scene", NovaSceneDir=scene_dir)

        tools = self.out / "tools"
        tools.mkdir()
        self.stage(TOOLS / "managed/ExportDeclarations.cs", tools)
        for name in ("declared_types.py", "declaration_bindings.py", "library_metadata.py"):
            self.stage(TOOLS / name, tools)
        exporter = self.compile("ExportDeclarations", ExporterDir=tools, NovaAssetsDir=self.assets)
        source = self.run("declarations", self.exporter, exporter, f"-r:{lang}", f"-r:{scene}", devices)
        raw = self.out / "managed.json"
        raw.write_text(source, encoding="utf-8")
        types = self.out / "types"
        pin = self.run("catalog", sys.executable, "-B", tools / "declared_types.py", "--managed", raw,
                       "--out", types)
        if digest(types / "types.json") != pin:
            raise ValueError("exported catalog digest mismatch")
        self.compile("Game.Types", NovaAssetsDir=self.assets, TypesDir=types)
        return types / "types.json"


    def game(self, catalog):
        self.compile("Nova.Assets", NovaAssetsDir=self.assets)
        for name in ("Program.cs", "Bindings.cs", "Failures.cs"):
            self.stage(HERE / name, self.app)
        # The ordinary scene and language SDKs must build before the adapter exists.
        self.compile("Rooms", error="CS0246")
        adapter = SCENE / "assets"
        share = self.install("NovaSceneAssets", adapter, [
            adapter / "Nova.SceneAssets.props", adapter / "Nova.SceneAssets.cs", adapter / "Nova.Preview.cs"])
        self.compile("Nova.SceneAssets", NovaSceneAssetsDir=share)
        game = self.compile("Rooms")
        names = ("Game.Types", "Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "Rooms")
        expected = {n + ".dll": digest(self.libs / n / (n + ".dll")) for n in names}
        if {p.name: digest(p) for p in game.parent.glob("*.dll")} != expected:
            raise ValueError("deployed game must contain exactly the six separately built assemblies")
        if any(digest(ROOT / p) != pin for p, pin in self.inputs.items()):
            raise ValueError("source changed during build")
        report = dict(versions=self.versions, inputs=self.inputs, installed=self.installed,
                      types=digest(catalog), exports=inventory(catalog.parent), game=inventory(game.parent),
                      commands=digest(self.out / "commands.jsonl"), missingAdapter="CS0246")
        (self.out / "build.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        return game


def build(out: Path, dotnet: Path, exporter_dotnet: Path) -> tuple[Path, Path]:
    project = Project(out, dotnet, exporter_dotnet)
    catalog = project.export()
    return project.game(catalog), catalog


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--exporter-dotnet", type=Path, required=True)
    args = parser.parse_args()
    print(*build(args.out, args.dotnet, args.exporter_dotnet), sep="\n")
