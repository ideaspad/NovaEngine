"""Compile the RFLOAD-01 preview host once, independently of the asset project."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
PREVIEW = ROOT / "engine/asset/preview"
HOST = (
    HERE / "Host.csproj", HERE / "Host.cs", HERE / "CardGame.cs",
    ROOT / "engine/bridges/resources/PreviewLoader.cs",
    *(PREVIEW / f"{name}.cs" for name in (
        "SourceStore", "SourceIdentity", "FieldCatalog", "AssetReader", "AssetGraph")),
    ROOT / "engine/reflection/managed/Nova.Declarations.cs",
    HERE.parent / "types/Health.cs", HERE.parent / "types/Sprite.cs",
)
SDK_FILES = tuple(f"language/share/NovaLanguage/Nova.{stem}.cs"
                  for stem in ("Game", "UI", "Language", "Language.g", "Spatial", "Vfx"))
# RFTYPE-03 full. Pin both files so changes to generated field values cannot
# pass by preserving the embedded Catalog.Digest string.
CATALOG = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
BINDINGS = "6811948e3e7294e2634c0ac461cf9d78bf6b40cc3a375123f58bf7bb3a9bd45d"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def _inputs(sdk, sdk_pin, types):
    raw = (sdk.parent / "sdk.json").read_bytes()
    if sha256(raw).hexdigest() != sdk_pin:
        raise ValueError("wrong SDK manifest")
    manifest = json.loads(raw)
    if not isinstance(manifest, dict):
        raise ValueError("invalid SDK manifest")
    bindings = types.with_name("Nova.Types.g.cs")
    pins = {types: CATALOG, bindings: BINDINGS}
    pins.update({sdk / key: manifest.get(key) for key in SDK_FILES})
    for path, pin in pins.items():
        if digest(path) != pin:
            raise ValueError(f"unexpected input: {path.name}")
    # Only the generated declaration table belongs to the binary. The loader
    # independently reads the project's types.json on each cold start.
    pins.pop(types)
    pins.update({path: digest(path) for path in HOST})
    return pins


def _environment(dotnet, tmp):
    root = str(dotnet.parent)
    return dict(os.environ, DOTNET_ROOT=root, DOTNET_ROOT_X64=root, DOTNET_CLI_HOME=str(tmp),
                DOTNET_ADD_GLOBAL_TOOLS_TO_PATH="false", DOTNET_PROCESSOR_COUNT="2",
                DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1",
                NUGET_PACKAGES=str(tmp / "packages"), NUGET_HTTP_CACHE_PATH=str(tmp / "http"),
                APPDATA=str(tmp / "Roaming"), LOCALAPPDATA=str(tmp / "Local"),
                TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))


def isolated(out, dotnet, sdk, types):
    out = out.resolve()
    dotnet, sdk, types = (p.resolve(strict=True) for p in (dotnet, sdk, types))
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, sdk, dotnet.parent, types.parent)):
        raise ValueError("expected a new isolated output directory")
    return out, dotnet, sdk, types


def prepare(out: Path, dotnet: Path, sdk: Path, sdk_pin: str, types: Path) -> Path:
    """Return Host.dll in a relocatable directory containing only runtime files."""
    out, dotnet, sdk, types = isolated(out, dotnet, sdk, types)
    pins = _inputs(sdk, sdk_pin, types)
    out.mkdir(parents=True)
    src, tmp, build, host = (out / name for name in ("src", "tmp", "build", "host"))
    src.mkdir()
    tmp.mkdir()
    for path, pin in pins.items():
        target = src / path.name
        with target.open("xb") as stream:
            stream.write(path.read_bytes())
        if digest(target) != pin:
            raise ValueError(f"input changed during staging: {path}")

    env = _environment(dotnet, tmp)
    version = subprocess.check_output([dotnet, "--version"], cwd=src, env=env, timeout=30, text=True).strip()
    if not version.startswith("10."):
        raise ValueError(f"expected .NET SDK 10, got {version}")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    command = [str(dotnet), "build", "Host.csproj", "--disable-build-servers", "--configuration", "Release",
               "--output", str(build), "-m:1", f"-p:RestoreConfigFile={config}", "-p:UseSharedCompilation=false",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
               f"-p:BaseIntermediateOutputPath={(out / 'obj').as_posix()}/"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(command, cwd=src, env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
    expected = {"Host.dll", "Host.deps.json", "Host.runtimeconfig.json"}
    if {p.name for p in build.iterdir()} != expected:
        raise ValueError("unexpected host output")
    runtime = json.loads((build / "Host.runtimeconfig.json").read_bytes())["runtimeOptions"]
    if runtime["tfm"] != "net10.0" or runtime["framework"]["name"] != "Microsoft.NETCore.App":
        raise ValueError("wrong preview runtime")
    inputs = {path.name: pin for path, pin in pins.items()}
    if inputs != {p.name: digest(p) for p in src.iterdir()} or pins != _inputs(sdk, sdk_pin, types):
        raise ValueError("source changed during compilation")
    report = dict(task="RFLOAD-01-PREP", sdk=sdk_pin, types=CATALOG, inputs=inputs,
                  dotnet=version, command=command, files={name: digest(build / name) for name in expected})
    (out / "prepare.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", "utf-8")
    build.rename(host)
    return host / "Host.dll"


def arguments(description):
    parser = argparse.ArgumentParser(description=description)
    for name in ("out", "dotnet", "sdk", "types"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--sdk-pin", required=True)
    return parser.parse_args()


if __name__ == "__main__":
    print(prepare(**vars(arguments(__doc__))))
