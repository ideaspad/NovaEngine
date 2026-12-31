"""RFUI-01-PACKAGE: install, move and independently compile the UI package.

python -B tests/refactor/ui/binding/test_install.py --out <fresh-outside-repo>
    --dotnet <dotnet-10.exe> --types <RFTYPE-03-full/types.json>

The SDK's binding/run.py also uses prepare(). This test builds assemblies
only. It does not start a game or load the native UI bridge.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
UI = ROOT / "sdk/presentation/ui"
ASSETS = ROOT / "engine/asset/preview"
LOAD = HERE.parents[1] / "load"
sys.path.insert(0, str(LOAD))
try:
    import prepare as reader
finally:
    sys.path.pop(0)


# Installers are copied with only their declared inputs. No implicit directory
# glob may add application code or a native dependency to the managed SDK.
UI_FILES = (UI / "Nova.Ui.props", UI / "Nova.Ui.cs")
ASSET_FILES = (
    *(ASSETS / name for name in ("Nova.Assets.props", "SourceStore.cs", "SourceIdentity.cs",
                                "FieldCatalog.cs", "AssetReader.cs", "AssetGraph.cs", "PackReader.cs")),
    ROOT / "engine/bridges/resources/PreviewLoader.cs",
    ROOT / "engine/reflection/managed/Nova.Declarations.cs",
)
CLIENT = (LOAD / "install/Reader.csproj", HERE.parents[1] / "types/Health.cs",
          HERE.parents[1] / "types/Sprite.cs")

UI_PROJECT = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <EnableDefaultItems>false</EnableDefaultItems>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  </PropertyGroup>
  <ItemGroup>
    <Reference Include="$(NovaAssetsDll)" Condition="'$(NovaAssetsDll)' != ''" />
  </ItemGroup>
  <Import Project="$(NovaUiProps)" Condition="'$(AssemblyName)' == 'Nova.Ui'" />
  <ItemGroup Condition="'$(AssemblyName)' == 'Consumer'">
    <Reference Include="$(NovaUiDll)" Condition="'$(NovaUiDll)' != ''" />
    <Compile Include="Consumer.cs" />
  </ItemGroup>
</Project>
"""

CONSUMER = """public static class Consumer
{
    public static System.Type[] Bindings() =>
        [typeof(Nova.Ui.UiSession), typeof(Nova.Assets.AssetGraph)];
}
"""


def check(condition, detail):
    if not condition:
        raise ValueError(detail)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in folder.rglob("*") if p.is_file()}


def prepare(out: Path, dotnet: Path, types: Path) -> Path:
    return _compile(out, dotnet, types, controls=False)


def _compile(out, dotnet, types, *, controls):
    out = out.resolve()
    dotnet, types = dotnet.resolve(strict=True), types.resolve(strict=True)
    check(not os.path.lexists(out) and not any(
        out.is_relative_to(p) for p in (ROOT, dotnet.parent, types.parent)), "use a new external output")
    bindings = types.with_name("Nova.Types.g.cs")
    check(digest(types) == reader.CATALOG and digest(bindings) == reader.BINDINGS, "wrong RFTYPE-03 inputs")
    installer = UI / "install.py"
    inputs = (installer, ASSETS / "install.py", *UI_FILES, *ASSET_FILES)
    files = (*inputs, *CLIENT, Path(__file__).resolve(), Path(reader.__file__))
    pins = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}

    out.mkdir(parents=True)
    temp, producer, app = (out / name for name in ("temp", "producer", "app"))
    temp.mkdir()
    app.mkdir()
    env = reader._environment(dotnet, temp)
    env.update(PYTHONUTF8="1", DOTNET_CLI_UI_LANGUAGE="en-US")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    rejected = {}

    def run(label, *args, expect=None):
        argv = list(map(str, args))
        log = out / f"{label}.log"
        result = subprocess.run(argv, cwd=out, env=env, timeout=120,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=argv, exit=result.returncode, log=log.name, expect=expect)), file=stream)
        text = result.stdout.decode("utf-8-sig", "replace")
        check((result.returncode == 0) if not expect else (result.returncode and expect in text), str(log))
        if expect:
            rejected[label] = expect
        return text.strip()

    version = run("sdk", dotnet, "--version")
    check(version.startswith("10."), "use the .NET 10 SDK")
    for source in inputs:
        dest = producer / source.relative_to(ROOT)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
        check(digest(dest) == pins[source.relative_to(ROOT).as_posix()], f"input changed: {source}")
    prefix = out / "prefix"
    script = producer / installer.relative_to(ROOT)
    command = (sys.executable, "-B", script, "--prefix", prefix)
    (script.parent / "Ignored.cs").write_text("#error unrelated source", "utf-8")
    run("install-assets", sys.executable, "-B", producer / (ASSETS / "install.py").relative_to(ROOT),
        "--prefix", prefix)
    installed = {"share/NovaAssets/" + p.name: digest(p) for p in ASSET_FILES}
    check(inventory(prefix) == installed, "unexpected reader package before UI opt-in")
    ui_files = {"share/NovaUi/" + p.name: digest(p) for p in UI_FILES}
    if controls:
        standalone = out / "standalone"
        run("standalone", *command[:-1], standalone)
        check(inventory(standalone) == ui_files, "unexpected standalone UI package contents")
        for path in UI_FILES:
            staged = script.parent / path.name
            saved = staged.rename(out / path.name)
            run("missing-" + path.suffix[1:], *command, expect=path.name)
            check(inventory(prefix) == installed, "incomplete UI or overwritten reader")
            staged.write_bytes(b"")
            run("empty-" + path.suffix[1:], *command, expect="empty UI input")
            check(inventory(prefix) == installed, "empty UI installation was published")
            staged.rename(out / ("empty-" + path.name))
            saved.rename(staged)
    run("install-ui", *command)
    if controls:
        run("duplicate", *command, expect="UI package already exists")
    installed.update(ui_files)
    moved = prefix.rename(out / "moved SDK")
    producer.rename(out / "retired producer")
    check(inventory(moved) == installed, "installed file set or bytes differ")
    for path in (*CLIENT, bindings):
        shutil.copyfile(path, app / path.name)
    project = app / "UI.csproj"
    project.write_text(UI_PROJECT, "utf-8")
    (app / "Consumer.cs").write_text(CONSUMER, "utf-8")
    (app / "Ignored.cs").write_text("#error unrelated application source", "utf-8")

    def build(label, name, *flags, expect=None):
        dest = out / "bin" / label
        source = project if name in ("Nova.Ui", "Consumer") else app / "Reader.csproj"
        run(label, dotnet, "build", source, "--disable-build-servers", "-c", "Release",
            "-p:Deterministic=true", "-p:DebugType=none", "-p:DebugSymbols=false",
            "-m:1", "--output", dest, "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", f"-p:RestoreConfigFile={config}",
            f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/",
            f"-p:AssemblyName={name}", *flags, expect=expect)
        binary = dest / (name + ".dll")
        check(binary.is_file() == (expect is None), f"unexpected build result: {label}")
        return binary

    assets = moved / "share/NovaAssets"
    ui = moved / "share/NovaUi"
    sdk = f"-p:NovaAssetsDir={assets.as_posix()}"
    declarations = build("types", "Game.Types", sdk)
    library = build("assets", "Nova.Assets", sdk, f"-p:NovaTypesDll={declarations.as_posix()}",
                    "-p:NovaPackOnly=false")
    props = f"-p:NovaUiProps={(ui / 'Nova.Ui.props').as_posix()}"
    reference = f"-p:NovaAssetsDll={library.as_posix()}"
    if controls:
        build("old-prefix", "Nova.Ui", reference,
              f"-p:NovaUiProps={(prefix / 'share/NovaUi/Nova.Ui.props').as_posix()}", expect="MSB4019")
        saved = (ui / "Nova.Ui.cs").rename(out / "missing.cs")
        build("incomplete", "Nova.Ui", props, reference, expect="CS2001")
        saved.rename(ui / "Nova.Ui.cs")
        build("without-reader", "Nova.Ui", props, expect="CS0234")
    library_ui = build("ui", "Nova.Ui", props, reference)
    # The consumer sees only precompiled DLLs. Move every build directory out
    # of its earlier path before resolving the references again.
    stage = out / "stage"
    stage.mkdir()
    for dll in (declarations, library, library_ui):
        shutil.copyfile(dll, stage / dll.name)
    binaries = {p.name: digest(p) for p in (declarations, library, library_ui)}
    (out / "bin").rename(out / "retired binaries")
    moved.rename(out / "retired SDK")
    relocated = stage.rename(out / "relocated")
    from_reader = f"-p:NovaAssetsDll={(relocated / 'Nova.Assets.dll').as_posix()}"
    if controls:
        build("without-ui", "Consumer", from_reader, expect="CS0234")
        build("consumer", "Consumer", from_reader, f"-p:NovaUiDll={(relocated / 'Nova.Ui.dll').as_posix()}")
    check(inventory(relocated) == binaries, "DLLs changed after relocation")
    check(inventory(out / "retired SDK") == installed, "SDK changed during compilation")
    check(all(digest(ROOT / p) == pin for p, pin in pins.items()), "build inputs changed")
    check(digest(types) == reader.CATALOG and digest(app / bindings.name) == digest(bindings) == reader.BINDINGS,
          "declarations changed")
    report = dict(task="RFUI-01-PACKAGE", dotnet=version, inputs=pins, catalog=reader.CATALOG,
                  bindings=reader.BINDINGS, installed=installed, files=binaries, controls=controls,
                  rejected=rejected, commands=digest(out / "commands.jsonl"))
    (out / "summary.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", "utf-8")
    return relocated


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types"):
        parser.add_argument("--" + key, required=True, type=Path)
    folder = _compile(**vars(parser.parse_args()), controls=True)
    print(json.dumps(dict(folder=str(folder), pin=digest(folder.parent / "summary.json"))))
