"""RFFLOW-01. Install the public SDKs, then build Counter against relocated DLLs only."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from xml.etree import ElementTree

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SCENE = ROOT / "sdk/scene"
LIBRARY = HERE.parent / "instances/Rooms.csproj"
PACKAGES = {
    "Scene": (SCENE, ("Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs")),
    "SceneAssets": (SCENE / "assets", ("Nova.SceneAssets.props", "Nova.SceneAssets.cs", "Nova.Preview.cs")),
}
DLLS = {"Game.Types.dll", "Nova.Language.dll", "Nova.Scene.dll", "Nova.SceneAssets.dll",
        "Nova.Assets.dll", "Nova.Ui.dll", "Nova.Effects.dll", "Nova.Composition.dll"}


def load(script):
    spec = importlib.util.spec_from_file_location("counter_" + script.stem, script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


compose = load(HERE.parent / "effects/compose/managed.py")
language = load(HERE.parent / "scene/language.py")
digest, inventory, check = compose.digest, compose.inventory, compose.check


def game_sources(project):
    """Counter takes explicit project-local C# files and eight binary references."""
    xml = ElementTree.parse(project)
    check(xml.findtext("PropertyGroup/EnableDefaultItems") == "false" and
          all(xml.find(".//" + name) is None for name in ("ProjectReference", "PackageReference", "Import")),
          "expected a standalone client")
    refs = [entry.get("Include") for entry in xml.iter("Reference")]
    check(len(refs) == len(DLLS) and set(refs) == {"$(NovaDir)/" + name for name in DLLS},
          "expected the eight installed DLLs")
    names = [entry.get("Include", "") for entry in xml.iter("Compile")]
    check(names and len({n.casefold() for n in names}) == len(names) and
          all(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_.]*\.cs", n) for n in names),
          "expected explicit project-local C# files")
    return [project, *(project.with_name(n) for n in names)]


def verify_inputs(pins):
    for name, pin in pins.items():
        check(digest(ROOT / name) == pin, f"changed build input: {name}")


def write(path, report):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        print(json.dumps(report, sort_keys=True, indent=2), file=stream)


class Compiler:
    def __init__(self, out, dotnet):
        self.out = out
        self.dotnet = dotnet
        self.env = compose.reader._environment(dotnet, out / "temp")
        self.env.update(PYTHONUTF8="1", DOTNET_CLI_UI_LANGUAGE="en-US")

    def run(self, label, *args, expect=None):
        argv = list(map(str, args))
        proc = subprocess.run(argv, cwd=self.out, env=self.env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=180)
        log = self.out / (label + ".log")
        log.write_bytes(proc.stdout)
        with (self.out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=argv, log=log.name, exit=proc.returncode, expect=expect)), file=stream)
        text = proc.stdout.decode("utf-8-sig", "replace")
        check(proc.returncode == 0 if not expect else proc.returncode and expect in text, f"see {log}")
        return text

    def compile(self, label, project, name, pack=False, expect=None, **paths):
        target = self.out / "bin" / label
        flags = [f"-p:{key}={path.as_posix()}" for key, path in paths.items()]
        self.run(label, self.dotnet, "build", project, "-c", "Release", "--output", target,
                 "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false", "-p:DebugType=none",
                 "-p:DebugSymbols=false", "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                 f"-p:RestoreConfigFile={self.out / 'compose/NuGet.Config'}", f"-p:AssemblyName={name}",
                 f"-p:BaseIntermediateOutputPath={(self.out / 'obj' / label).as_posix()}/",
                 f"-p:NovaPackOnly={str(pack).lower()}", *flags, expect=expect)
        result = target / (name + ".dll")
        check(result.is_file() == (expect is None), f"unexpected output: {result}")
        return result


def install(out: Path, dotnet: Path, types: Path, ui: Path | None = None) -> dict:
    out, dotnet, types = out.resolve(), dotnet.resolve(strict=True), types.resolve(strict=True)
    roots = [ROOT, dotnet.parent, types.parent]
    if ui is not None:
        roots.append(ui.resolve(strict=True))
    check(not os.path.lexists(out) and not any(out.is_relative_to(p) for p in roots), "expected a fresh external SDK")
    generated = types.with_name("Nova.Types.g.cs")
    check(digest(types) == compose.reader.CATALOG and digest(generated) == compose.reader.BINDINGS,
          "wrong RFTYPE-03 declarations")
    providers = [Path(__file__).resolve(), LIBRARY, Path(compose.__file__), Path(language.__file__)]
    for folder, names in PACKAGES.values():
        providers.extend(folder / name for name in ("install.py", *names))
    pins = {p.relative_to(ROOT).as_posix(): digest(p) for p in providers}
    out.mkdir(parents=True)
    (out / "temp").mkdir()
    compiler = Compiler(out, dotnet)

    # Rebuild both signed-off composition profiles. Never stage their sample
    # game or source trees alongside Counter.
    baseline = out / "compose"
    prior = compose.build(baseline, dotnet, types, ui)
    for name, pin in prior["inputs"].items():
        check(pins.setdefault(name, pin) == pin, f"changed input: {name}")
    if ui is None:
        detail = json.loads((baseline / "ui/summary.json").read_bytes())
        for name, pin in detail["inputs"].items():
            check(pins.setdefault(name, pin) == pin, f"changed input: {name}")

    sdk = language.install(out / "language", dotnet)
    packages = {"Language": inventory(sdk)}
    shares = {}
    for name, (folder, names) in PACKAGES.items():
        prefix = out / name
        compiler.run("install-" + name, sys.executable, "-B", folder / "install.py", "--prefix", prefix)
        moved = prefix.rename(out / ("moved " + name))
        shares[name] = moved / "share" / ("Nova" + name)
        files = {file: pins[(folder / file).relative_to(ROOT).as_posix()] for file in names}
        check(inventory(moved) == {f"share/Nova{name}/{file}": pin for file, pin in files.items()},
              f"unexpected {name} installation")
        packages[name] = files

    # The library project compiles only the installed public language and
    # scene sources. The reader-specific adapter is the sole scene rebuild.
    project = out / LIBRARY.name
    shutil.copyfile(LIBRARY, project)
    common = compiler.compile("Nova.Language", project, "Nova.Language", NovaLanguageDir=sdk)
    scene = compiler.compile("Nova.Scene", project, "Nova.Scene", Libraries=common.parent.parent,
                             NovaSceneDir=shares["Scene"])
    installed = {}
    for profile, previous in (("source", "source"), ("pack", "package")):
        refs = baseline / "references" / previous
        files = {n: h for n, h in prior["files"][previous].items() if not n.startswith("Consumer.")}
        check(inventory(refs) == files, "composition SDK changed")
        root = out / profile
        libraries, stage = root / "dependencies", root / "stage"
        shutil.copytree(refs, stage)
        for path in (common, scene):
            shutil.copyfile(path, stage / path.name)
            files[path.name] = digest(path)
        for name in ("Nova.Language", "Nova.Scene", "Nova.Assets", "Game.Types"):
            target = libraries / name / (name + ".dll")
            target.parent.mkdir(parents=True)
            shutil.copyfile(stage / target.name, target)
        adapter = compiler.compile("adapter-" + profile, project, "Nova.SceneAssets", pack=profile == "pack",
                                   Libraries=libraries, NovaSceneAssetsDir=shares["SceneAssets"])
        shutil.copyfile(adapter, stage / adapter.name)
        files[adapter.name] = digest(adapter)
        moved = stage.rename(root / "sdk")
        check(set(files) == DLLS and inventory(moved) == files, f"unexpected {profile} SDK")
        installed[profile] = files
    diff = {n for n in DLLS if installed["source"][n] != installed["pack"][n]}
    check(diff == {"Nova.Assets.dll", "Nova.SceneAssets.dll"}, f"unexpected profile differences: {diff}")
    verify_inputs(pins)
    report = dict(task="RFFLOW-01-SDK", dotnet=prior["dotnet"], ui=prior["ui"], catalog=prior["catalog"],
                  bindings=prior["bindings"], compose=digest(baseline / "summary.json"), packages=packages,
                  inputs=pins, installed=installed, languageCommands=digest(out / "language/commands.jsonl"))
    write(out / "sdk.json", report)
    return report


def build(out: Path, dotnet: Path, types: Path, ui: Path | None = None) -> dict:
    out, dotnet = out.resolve(), dotnet.resolve(strict=True)
    sources = game_sources(HERE / "game/Counter.csproj")
    pins = {p.relative_to(ROOT).as_posix(): digest(p) for p in sources}
    report = install(out, dotnet, types, ui)
    report["inputs"].update(pins)
    compiler = Compiler(out, dotnet)
    app = out / "client"
    app.mkdir()
    for path in sources:
        shutil.copyfile(path, app / path.name)
        check(digest(app / path.name) == pins[path.relative_to(ROOT).as_posix()], f"changed source: {path}")

    files = {}
    for profile, expected in report["installed"].items():
        root = out / profile
        refs = root / "sdk"
        client = compiler.compile("client-" + profile, app / "Counter.csproj", "Counter",
                                  pack=profile == "pack", NovaDir=refs)
        deploy = client.parent.rename(root / "app")
        closure = {**expected, **{"Counter." + ext: digest(deploy / ("Counter." + ext))
                                  for ext in ("dll", "runtimeconfig.json", "deps.json")}}
        check(inventory(refs) == expected and inventory(deploy) == closure, f"unexpected {profile} deployment")
        files[profile] = closure
    diff = {n for n in files["source"] if files["source"][n] != files["pack"][n]}
    check(diff == {"Nova.Assets.dll", "Nova.SceneAssets.dll", "Counter.dll"}, f"profile differences: {diff}")
    verify_inputs(report["inputs"])
    report.update(files=files, buildId=files["pack"]["Counter.dll"], commands=digest(out / "commands.jsonl"))
    write(out / "summary.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--ui-root", type=Path, dest="ui")
    parser.add_argument("--sdk-only", action="store_true")
    args = vars(parser.parse_args())
    operation = install if args.pop("sdk_only") else build
    print(json.dumps(operation(**args)))
