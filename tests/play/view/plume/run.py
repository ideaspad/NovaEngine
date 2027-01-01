"""Run the two real Starport updates against one installed SDK, recording their CPU commands."""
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
sys.path[:0] = [str(HERE), str(HERE.parent / "starport")]
try:
    from stage import stage_plume
    from verify_plume import inputs, spike_inputs, verify, verify_spike
finally:
    del sys.path[:2]


PROJECT = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <OutputType>Exe</OutputType>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <RestoreSources>$(MSBuildThisFileDirectory)</RestoreSources>
  </PropertyGroup>
  <ItemGroup>
    <Reference Include="Nova.Language"><HintPath>Nova.Language.dll</HintPath></Reference>
  </ItemGroup>
</Project>
"""


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_bytes((json.dumps(value, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode())


def run(sdk, dotnet, out):
    if out.is_relative_to(ROOT) or out.is_relative_to(sdk):
        raise ValueError("use a fresh output outside the checkout and SDK")
    out.mkdir(parents=True)
    build = out / "project"
    build.mkdir()
    game = ROOT / "games/Starport/Scripts/Game.cs"
    manifest = sdk / "project-sdk.json"
    language = sdk / "Nova.Language.dll"
    sources = [game, HERE.parent / "starport/stage.py", *HERE.glob("*.py"), *HERE.glob("*.cs")]
    pins = {p: digest(p) for p in (*sources, manifest, language)}
    lock = json.loads(manifest.read_bytes())
    if digest(language) != lock["files"][language.name]:
        raise ValueError("installed SDK language digest differs from its manifest")
    original = game.read_text("utf-8")
    if original.count("namespace Desktop;") != 1:
        raise ValueError("expected the Starport entry namespace")
    (build / "Original.cs").write_bytes(original.replace("namespace Desktop;", "namespace Original;").encode())
    (build / "Game.cs").write_bytes(stage_plume(original).encode())
    (build / "Probe.csproj").write_bytes(PROJECT.encode())
    for source in (language, HERE / "Capture.cs", HERE / "Plume.cs"):
        shutil.copyfile(source, build / source.name)
    for directory in ("tmp", "home", "nuget"):
        (out / directory).mkdir()
    env = dict(os.environ, DOTNET_CLI_HOME=str(out / "home"), NUGET_PACKAGES=str(out / "nuget"),
               TEMP=str(out / "tmp"), TMP=str(out / "tmp"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_NOLOGO="1", DOTNET_SKIP_FIRST_TIME_EXPERIENCE="1")
    version = subprocess.check_output([dotnet, "--version"], cwd=build, env=env, text=True).strip()
    if version != lock["dotnet"]:
        raise ValueError(f"SDK requires dotnet {lock['dotnet']}, found {version}")
    with (out / "build.log").open("xb") as log:
        subprocess.run([dotnet, "build", "Probe.csproj", "-c", "Release", "--disable-build-servers",
                        "-p:UseSharedCompilation=false"], cwd=build, env=env,
                       stdout=log, stderr=subprocess.STDOUT, check=True)
    binary = build / "bin/Release/net10.0/Probe.dll"
    if digest(binary.with_name(language.name)) != lock["files"][language.name]:
        raise ValueError("staged language DLL changed")
    write(out / "inputs.json", list(inputs()))
    with (out / "inputs.json").open("rb") as source, (out / "frames.jsonl").open("xb") as log:
        subprocess.run([dotnet, binary], cwd=build, env=env, stdin=source, stdout=log, check=True)
    with (out / "spike.jsonl").open("xb") as log:
        subprocess.run([dotnet, binary], cwd=build, env=env, input=json.dumps(spike_inputs()).encode(),
                       stdout=log, check=True)
    with (out / "metrics.jsonl").open("x", encoding="utf-8", newline="\n") as trace:
        checked = verify(out, trace)
    checked["spike"] = verify_spike(out / "spike.jsonl")
    if any(digest(path) != pin for path, pin in pins.items()):
        raise ValueError("source or SDK changed during replay")
    write(out / "summary.json", dict(scope="CPU commands", dotnet=version, **checked,
          sdk={manifest.name: pins[manifest], language.name: pins[language]},
          sources={p.relative_to(ROOT).as_posix(): pins[p] for p in sources},
          files={p.relative_to(out).as_posix(): digest(p) for p in
                 (out / "inputs.json", out / "frames.jsonl", out / "spike.jsonl", out / "metrics.jsonl",
                  binary, build / "Game.cs", build / "Original.cs")}))
    print(json.dumps(checked, ensure_ascii=False))
    print("summary.json", digest(out / "summary.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    run(args.sdk.resolve(strict=True), args.dotnet.resolve(strict=True), args.out.resolve())
