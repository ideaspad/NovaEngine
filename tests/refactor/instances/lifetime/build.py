"""RFSCENE-02. Build an external lifetime consumer from the five relocated SDK and project DLLs."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("room_builder", HERE.parent / "build.py")
rooms = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rooms)
LIBRARIES = ("Nova.Language.dll", "Nova.Scene.dll", "Game.Types.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll")
SOURCES = ("Lifetime.csproj", "Program.cs", "Ownership.cs", "AsyncFaults.cs", "Readers.cs")


def build(out: Path, dotnet: Path, exporter_dotnet: Path) -> tuple[Path, Path]:
    out = out.resolve()
    dotnet, exporter_dotnet = (p.resolve(strict=True) for p in (dotnet, exporter_dotnet))
    if any(out.is_relative_to(p) for p in (rooms.ROOT, dotnet.parent, exporter_dotnet.parent)):
        raise ValueError("use a new directory outside the checkout and both SDKs")
    inputs = {name: rooms.digest(HERE / name) for name in (*SOURCES, "build.py")}
    out.mkdir(parents=True)
    provider = out / "provider"
    game, catalog = rooms.build(provider, dotnet, exporter_dotnet)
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
        raise ValueError("relocated DLLs differ from the public RoomGame outputs")

    app = out / "app"
    app.mkdir()
    for name in SOURCES:
        shutil.copyfile(HERE / name, app / name)
    if rooms.inventory(app) != {name: inputs[name] for name in SOURCES}:
        raise ValueError("unexpected compilation input")
    feed = out / "NuGet.Config"
    feed.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    temp = out / "temp"
    temp.mkdir()
    env = dict(os.environ, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), DOTNET_CLI_HOME=str(temp),
               DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1", DOTNET_PROCESSOR_COUNT="2",
               NUGET_PACKAGES=str(temp / "packages"), NUGET_HTTP_CACHE_PATH=str(temp / "http"))

    def compile_client(label, missing=False):
        target = out / label
        command = [str(dotnet), "build", str(app / "Lifetime.csproj"), "--output", str(target),
                   "-c", "Release", "-m:1", "--disable-build-servers", "-p:UseSharedCompilation=false",
                   "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                   f"-p:RestoreConfigFile={feed}", f"-p:NovaLibraries={moved.as_posix()}",
                   f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/"]
        result = subprocess.run(command, cwd=app, env=env, capture_output=True, timeout=120)
        log = out / (label + ".log")
        log.write_bytes(result.stdout + result.stderr)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as file:
            print(json.dumps(dict(argv=command, exit=result.returncode, log=log.name)), file=file)
        if missing:
            if (result.returncode == 0 or b"CS0246" not in result.stdout or b"SceneDefinition" not in result.stdout
                    or (target / "Lifetime.dll").exists()):
                raise RuntimeError(f"expected an unresolved scene type, see {log}")
        elif result.returncode:
            raise RuntimeError(f"client build failed, see {log}")
        return target

    # Hide the contract in the relocated copy, leaving the producer intact.
    scene = moved / "Nova.Scene.dll"
    held = scene.rename(out / "withheld")
    try:
        compile_client("without-scene", missing=True)
    finally:
        held.rename(scene)
    target = compile_client("deploy")
    files = rooms.inventory(target)
    expected = {*LIBRARIES, "Lifetime.dll", "Lifetime.runtimeconfig.json", "Lifetime.deps.json"}
    if set(files) != expected or any(files[name] != libraries[name] for name in libraries):
        raise ValueError("unexpected lifetime deployment")
    if (rooms.digest(receipt) != pin or rooms.digest(catalog) != base["types"]
            or rooms.inventory(moved) != libraries or any(rooms.digest(HERE / n) != h for n, h in inputs.items())):
        raise ValueError("provider or client inputs changed during compilation")
    record = dict(inputs=inputs, provider=pin, types=base["types"], versions=base["versions"], files=files,
                  commands=rooms.digest(out / "commands.jsonl"), missingScene="CS0246")
    (out / "build.json").write_text(json.dumps(record, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    return target / "Lifetime.dll", catalog


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--exporter-dotnet", type=Path, required=True)
    args = parser.parse_args()
    print(*build(args.out, args.dotnet, args.exporter_dotnet), sep="\n")
