"""Build the same .NET 10 composition consumer against two reader profiles.

--ui-root accepts a signed-off RFUI-01 run containing package/summary.json.
Without it, install and relocate a fresh optional UI SDK first.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REFACTOR = HERE.parents[1]
ROOT = HERE.parents[3]
FX = ROOT / "sdk/presentation/vfx"
UI_SUMMARY = "a5ee7ecabb83ff142e17557dbff7efcefd21c2c1208a4899fca61020482a7bf0"

sys.path.insert(0, str(REFACTOR / "load"))
try:
    import prepare as reader
finally:
    sys.path.pop(0)

digest = reader.digest
LAYERS = {
    "Effects": (FX, ("Nova.Effects.cs", "Nova.Effects.props")),
    "Composition": (FX / "compose", ("Nova.Composition.cs", "Nova.Composition.props", "Nova.Glyphs.cs"))
}
LIBRARY = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <EnableDefaultItems>false</EnableDefaultItems>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  </PropertyGroup>
  <ItemGroup>
    <Reference Include="$(NovaDir)/Nova.Assets.dll" />
    <Reference Include="$(NovaDir)/Game.Types.dll" />
  </ItemGroup>
  <ItemGroup Condition="'$(AssemblyName)' == 'Nova.Composition'">
    <Reference Include="$(NovaDir)/Nova.Ui.dll" />
    <Reference Include="$(NovaDir)/Nova.Effects.dll" />
  </ItemGroup>
  <Import Project="$(LibraryProps)" />
</Project>
"""


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def ui_package(out, dotnet, types, ui):
    if ui is None:
        script = REFACTOR / "ui/binding/test_install.py"
        spec = importlib.util.spec_from_file_location("composition_ui_install", script)
        installer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(installer)
        directory = out / "ui"
        installer.prepare(directory, dotnet, types)
    else:
        directory = ui / "package"
        check(digest(directory / "summary.json") == UI_SUMMARY, "unrecognized RFUI-01 installation")

    summary = json.loads((directory / "summary.json").read_bytes())
    installed = directory / "retired SDK"
    binaries = directory / "relocated"
    check(summary["task"] == "RFUI-01-PACKAGE" and summary["catalog"] == reader.CATALOG and
          summary["bindings"] == reader.BINDINGS and inventory(installed) == summary["installed"] and
          inventory(binaries) == summary["files"], "incomplete or changed UI installation")
    check(set(summary["files"]) == {"Game.Types.dll", "Nova.Assets.dll", "Nova.Ui.dll"},
          "unexpected UI runtime files")
    shutil.copytree(binaries, out / "references/source")
    shutil.copytree(installed / "share/NovaAssets", out / "reader SDK")
    assets = {name.removeprefix("share/NovaAssets/"): value for name, value in summary["installed"].items()
              if name.startswith("share/NovaAssets/")}
    check(inventory(out / "references/source") == summary["files"] and inventory(out / "reader SDK") == assets,
          "UI dependencies changed during relocation")
    return digest(directory / "summary.json")


def build(out: Path, dotnet: Path, types: Path, ui: Path | None = None) -> dict:
    out = out.resolve()
    dotnet, types = dotnet.resolve(strict=True), types.resolve(strict=True)
    if ui is not None:
        ui = ui.resolve(strict=True)
        check(not out.is_relative_to(ui), "keep the frozen UI installation separate")
    check(not os.path.lexists(out) and not any(out.is_relative_to(d) for d in (ROOT, dotnet.parent, types.parent)),
          "expected a new external output")
    generated = types.with_name("Nova.Types.g.cs")
    check(digest(types) == reader.CATALOG and digest(generated) == reader.BINDINGS,
          "expected RFTYPE-03 full declarations")
    game = HERE / "game"
    client = [game / name for name in ("Consumer.csproj", "Game.cs", "Display.cs")]
    client.append(REFACTOR / "load/install/Reader.csproj")
    paths = [*client, Path(__file__).resolve(), Path(reader.__file__)]
    for directory, names in LAYERS.values():
        paths.extend(directory / name for name in (*names, "install.py"))
    pins = {path.relative_to(ROOT).as_posix(): digest(path) for path in paths}

    out.mkdir(parents=True)
    temp, src = out / "temp", out / "client"
    temp.mkdir()
    src.mkdir()
    env = reader._environment(dotnet, temp)
    env["PYTHONUTF8"] = "1"
    nuget = out / "NuGet.Config"
    nuget.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")

    def run(label, *args):
        command = list(map(str, args))
        result = subprocess.run(command, cwd=out, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=180)
        log = out / (label + ".log")
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as f:
            print(json.dumps(dict(argv=command, cwd=str(out), log=log.name, exit=result.returncode)), file=f)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig", "replace").strip()

    def compile_project(label, project, name, *flags):
        dest = out / "bin" / label
        run(label, dotnet, "build", src / project, "--disable-build-servers", "-m:1", "-c", "Release",
            "--output", dest, "-p:UseSharedCompilation=false", "-p:Deterministic=true",
            "-p:DebugType=none", "-p:DebugSymbols=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", f"-p:RestoreConfigFile={nuget}",
            f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/",
            f"-p:AssemblyName={name}", *flags)
        return dest / (name + ".dll")

    version = run("dotnet", dotnet, "--version")
    check(version.startswith("10."), "use the .NET 10 SDK")
    ui_pin = ui_package(out, dotnet, types, ui)
    source, package = (out / "references" / name for name in ("source", "package"))
    for path in client:
        shutil.copyfile(path, src / path.name)
    (src / "Library.csproj").write_text(LIBRARY, "utf-8")
    # Install and move both optional components before compiling. They depend
    # on the graph API shared by the two reader profiles.
    installed = {}
    for name, (folder, expected) in LAYERS.items():
        prefix = out / name
        run("install-" + name, sys.executable, "-B", folder / "install.py", "--prefix", prefix)
        moved = prefix.rename(out / f"{name} SDK")
        share = moved / "share" / ("Nova" + name)
        files = {"share/Nova" + name + "/" + item: digest(folder / item) for item in expected}
        check(inventory(moved) == files, f"unexpected {name} SDK bytes or files")
        installed[name] = files
        props = share / ("Nova." + name + ".props")
        dll = compile_project(name, "Library.csproj", "Nova." + name,
                              f"-p:NovaDir={source.as_posix()}", f"-p:LibraryProps={props.as_posix()}")
        shutil.copyfile(dll, source / dll.name)
        check(inventory(moved) == files, f"{name} SDK changed")

    # Build the package-only reader from exactly the installed reader sources.
    # It has the same shared graph interface and contains no project scanner.
    package.mkdir()
    for path in source.glob("*.dll"):
        if path.name != "Nova.Assets.dll":
            shutil.copyfile(path, package / path.name)
    pack_reader = compile_project(
        "pack-reader", "Reader.csproj", "Nova.Assets",
        f"-p:NovaAssetsDir={(out / 'reader SDK').as_posix()}",
        f"-p:NovaTypesDll={(package / 'Game.Types.dll').as_posix()}", "-p:NovaPackOnly=true")
    shutil.copyfile(pack_reader, package / pack_reader.name)
    files = {}
    for name, references in (("source", source), ("package", package)):
        pack = name == "package"
        reader_raw = (references / "Nova.Assets.dll").read_bytes()
        check((b"PackReader\x00" in reader_raw) == pack, f"wrong {name} asset profile")
        consumer = compile_project(name, "Consumer.csproj", "Consumer",
                                   f"-p:NovaDir={references.as_posix()}",
                                   f"-p:NovaPackOnly={str(pack).lower()}")
        expected = inventory(references)
        expected.update({p.name: digest(p) for p in (consumer, consumer.with_suffix(".deps.json"),
                                                     consumer.with_suffix(".runtimeconfig.json"))})
        check(inventory(consumer.parent) == expected, f"incorrect {name} consumer closure")
        app = out / "app" / name
        shutil.copytree(consumer.parent, app)
        files[name] = inventory(app)
        check(files[name] == expected, f"{name} deployment changed")
    diff = {p for p in files["source"] if files["package"].get(p) != files["source"][p]}
    check(diff == {"Nova.Assets.dll", "Consumer.dll"}, f"unexpected profile differences: {diff}")
    check(all(digest(ROOT / p) == pin for p, pin in pins.items()) and
          digest(types) == reader.CATALOG and digest(generated) == reader.BINDINGS, "build inputs changed")
    report = dict(task="RFFX-02-BUILD", dotnet=version, buildId=files["package"]["Consumer.dll"],
                  catalog=reader.CATALOG, bindings=reader.BINDINGS, ui=ui_pin, inputs=pins,
                  installed=installed, files=files, commands=digest(out / "commands.jsonl"))
    (out / "summary.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", "utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--ui-root", type=Path, dest="ui")
    print(json.dumps(build(**vars(parser.parse_args()))))
