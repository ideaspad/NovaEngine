"""RFSDK-01/02. Exercise public object and transform APIs with the installed language SDK."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

if __package__:
    from . import language
else:
    import language

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SCENE = ROOT / "sdk" / "scene"
SOURCES = ("Nova.Scene.cs", "Nova.Transform.cs", "Nova.Scene.props")
TESTS = ("Lifecycle.cs", "Faults.cs", "Hierarchy.cs", "Matrices.cs")
LANGUAGE = ("Nova.Language.cs", "Nova.Language.g.cs", "Nova.Game.cs", "Nova.Spatial.cs")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fingerprints():
    paths = [Path(__file__).resolve(), HERE / "language.py", SCENE / "install.py"]
    paths.extend(SCENE / name for name in SOURCES)
    paths.extend(HERE / name for name in TESTS)
    return {path.relative_to(ROOT).as_posix(): digest(path.read_bytes()) for path in paths}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="new directory outside the checkout")
    parser.add_argument("--dotnet", default=shutil.which("dotnet"), help="path to the .NET SDK executable")
    parser.add_argument("--language", type=Path, help="reuse an installed share/NovaLanguage directory")
    args = parser.parse_args()
    if not args.dotnet:
        parser.error("dotnet SDK is required")
    dotnet = Path(args.dotnet).resolve(strict=True)
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        parser.error("use a new output directory outside the checkout")
    out.mkdir(parents=True)
    project = out / "consumer"
    project.mkdir()
    home = out / "home"
    home.mkdir()
    env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(home),
               DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", NUGET_PACKAGES=str(home / "packages"),
               NUGET_HTTP_CACHE_PATH=str(home / "http"), MSBUILDDISABLENODEREUSE="1")
    pins = fingerprints()

    def run(name, *cmd):
        with (out / "commands.jsonl").open("a", encoding="utf-8") as log:
            print(json.dumps([str(x) for x in cmd]), file=log)
        log = out / (name + ".log")
        with log.open("wb") as stream:
            result = subprocess.run(cmd, cwd=project, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                    timeout=180, check=False)
        if result.returncode:
            raise RuntimeError(f"{name} returned {result.returncode}, see {log}")
        return log.read_text(encoding="utf-8-sig", errors="replace").strip()

    version = run("sdk", dotnet, "--version")
    major = int(version.split(".")[0])
    if major < 10:
        raise RuntimeError("The scene fixture targets .NET SDK 10 or later.")
    framework = f"net{major}.0"
    sdk = language.verify(args.language) if args.language else language.install(out / "language", dotnet)
    if sdk.resolve().is_relative_to(ROOT):
        raise RuntimeError("Use an installed language SDK outside the checkout.")
    language_pins = {name: digest((sdk / name).read_bytes()) for name in LANGUAGE}
    prefix = out / "prefix"
    run("install", sys.executable, "-B", SCENE / "install.py", "--prefix", prefix)
    destination = out / "moved SDK"
    prefix.rename(destination)
    installed = destination / "share/NovaScene"
    for name in SOURCES:
        if digest((installed / name).read_bytes()) != pins["sdk/scene/" + name]:
            raise RuntimeError(f"Installed source changed: {name}")
    for name in TESTS:
        shutil.copyfile(HERE / name, project / name)

    (project / "Program.cs").write_text("".join(f"{Path(file).stem}.Run();\n" for file in TESTS),
                                        encoding="utf-8")
    (project / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>\n", encoding="utf-8")
    (project / "SceneTests.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>{framework}</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <UseSharedCompilation>false</UseSharedCompilation>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="$(NovaLanguageDir)/Nova.Language.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Language.g.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Game.cs" />
    <Compile Include="$(NovaLanguageDir)/Nova.Spatial.cs" />
  </ItemGroup>
  <Import Project="../moved SDK/share/NovaScene/Nova.Scene.props" />
</Project>
""", encoding="utf-8")
    run("build", dotnet, "build", "SceneTests.csproj", "-c", "Release", "--disable-build-servers",
        f"-p:NovaLanguageDir={sdk.as_posix()}",
        "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
    assembly = project / "bin" / "Release" / framework / "SceneTests.dll"
    lines = run("callbacks", dotnet, assembly).splitlines()
    if (len(lines) != 4 or lines[:2] != [
            "Lifecycle activationUpdates=3 add=next-step destroy=deferred paused=drained",
            "Faults failedStepEffects=2 stages=6 cleanup=drained"] or
            not lines[2].startswith("Hierarchy ") or not lines[3].startswith("Matrices ")):
        raise RuntimeError(f"Unexpected callback report: {lines!r}")
    if fingerprints() != pins or any(digest((sdk / name).read_bytes()) != language_pins[name] for name in LANGUAGE):
        raise RuntimeError("Source changed during execution. Repeat with a stable source tree.")
    result = {"test": "TEST-011-06", "steps": ["RFSDK-01", "RFSDK-02"], "platform": platform.platform(),
              "language": language_pins, "language_install": str(sdk),
              "python": platform.python_version(), "sdk": version,
              "inputs": pins, "assembly": digest(assembly.read_bytes()), "observed": lines}
    data = json.dumps(result, sort_keys=True, indent=2).encode("utf-8") + b"\n"
    (out / "summary.json").write_bytes(data)
    print(*lines, f"{version} {digest(data)}", sep="\n")


if __name__ == "__main__":
    main()
