"""RFSCENE-03. Compile a second RoomGame client using its original binding code and public DLLs."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("room_builder", HERE.parent / "build.py")
rooms = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rooms)
SOURCES = ("Reload.csproj", "Program.cs", "Refresh.cs", "Arguments.cs", "Rejected.cs")
LIBRARIES = ("Nova.Language.dll", "Nova.Scene.dll", "Game.Types.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll")


def build(out: Path, dotnet: Path, exporter_dotnet: Path) -> tuple[Path, Path]:
    client = rooms.Project(out, dotnet, exporter_dotnet)
    out = client.out
    client.track(Path(__file__).resolve())
    for path in [*(HERE / name for name in SOURCES), HERE.parent / "Bindings.cs"]:
        client.stage(path, client.app)

    provider = out / "provider"
    game, catalog = rooms.build(provider, client.dotnet, client.exporter)
    receipt = provider / "build.json"
    pin = rooms.digest(receipt)
    base = json.loads(receipt.read_bytes())
    libraries = {name: base["game"][name] for name in LIBRARIES}
    prefix = out / "sdk"
    prefix.mkdir()
    for name in libraries:
        shutil.copyfile(game.with_name(name), prefix / name)
    moved = prefix.rename(out / "moved SDK")
    if rooms.inventory(moved) != libraries:
        raise ValueError("unexpected installed DLLs")

    def compile_client(label, error=None):
        target = out / label
        return client.run(label, client.dotnet, "build", client.app / "Reload.csproj", "--output", target,
                          "-c", "Release", "-m:1", "--disable-build-servers", "-p:UseSharedCompilation=false",
                          "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                          f"-p:RestoreConfigFile={out / 'NuGet.Config'}", f"-p:NovaLibraries={moved.as_posix()}",
                          f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/", error=error)

    adapter = moved / "Nova.SceneAssets.dll"
    held = adapter.rename(out / "withheld")
    try:
        log = compile_client("without-adapter", "CS0246")
        if "SceneNode" not in log or (out / "without-adapter/Reload.dll").exists():
            raise ValueError("expected missing SceneNode in the original game bindings")
    finally:
        held.rename(adapter)
    compile_client("deploy")
    target = out / "deploy"
    files = rooms.inventory(target)
    expected = {*LIBRARIES, "Reload.dll", "Reload.runtimeconfig.json", "Reload.deps.json"}
    if set(files) != expected or any(files[name] != libraries[name] for name in libraries):
        raise ValueError("unexpected reload deployment")
    if (rooms.digest(receipt) != pin or rooms.digest(catalog) != base["types"] or rooms.inventory(moved) != libraries
            or any(rooms.digest(rooms.ROOT / p) != h for p, h in client.inputs.items())):
        raise ValueError("provider or client changed during build")
    record = dict(inputs=client.inputs, provider=pin, types=base["types"], versions=client.versions, files=files,
                  commands=rooms.digest(out / "commands.jsonl"), missingAdapter="CS0246")
    (out / "build.json").write_text(json.dumps(record, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    return target / "Reload.dll", catalog


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--exporter-dotnet", type=Path, required=True)
    args = parser.parse_args()
    print(*build(args.out, args.dotnet, args.exporter_dotnet), sep="\n")
