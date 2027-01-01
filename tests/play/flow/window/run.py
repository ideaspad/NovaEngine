"""Offline checks for the Windows client. Never opens a window or GPU."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def digest(path: Path) -> str:
    return sha256(path.read_bytes()).hexdigest()


def check(dotnet: Path, binaries: Path, out: Path, profile: str, native: Path | None) -> dict:
    out.mkdir()
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_CLI_HOME=str(out), DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
               DOTNET_SKIP_FIRST_TIME_EXPERIENCE="1", NUGET_PACKAGES=str(out / "packages"),
               TEMP=str(out), TMP=str(out))
    command = [dotnet, "build", HERE / "WindowChecks.csproj", "-c", "Release", "--output", out / "bin",
               "--configfile", config, "--disable-build-servers", "-p:UseSharedCompilation=false",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
               "-p:ImportDirectoryPackagesProps=false", f"-p:BaseIntermediateOutputPath={out / 'obj'}/",
               f"-p:TypeBin={binaries}", f"-p:Profile={profile}"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(command, check=True, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    dll = out / "bin/WindowChecks.dll"
    pin = digest(binaries / "Nova.Language.dll")
    if digest(out / "bin/Nova.Language.dll") != pin:
        raise RuntimeError("wrong SDK language input")
    cli = [dotnet, dll]
    libraries = {}
    if native is not None:
        for file in ("NovaSurface.dll", "NovaDirectPreview.dll") if profile == "preview" else ("NovaSurface.dll",):
            source = native / profile / file
            target = out / "bin" / file
            libraries[file] = digest(source)
            shutil.copyfile(source, target)
            if digest(target) != libraries[file]:
                raise RuntimeError("native copy changed")
        cli.append("--native")
    response = subprocess.run(cli, cwd=out, env=env, stdout=subprocess.PIPE, check=True, timeout=90)
    result = json.loads(response.stdout)
    if result.get("profile") != profile or result.get("ok") is not True or result.get("native") != bool(native):
        raise RuntimeError("unexpected result")
    return {**result, "checks": digest(dll), "language": pin, "libraries": libraries}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "preview", "pack", "out"):
        parser.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--native", type=lambda s: Path(s).resolve())
    args = parser.parse_args()
    if args.out.is_relative_to(ROOT) or args.out.exists():
        parser.error("use a new external output")
    args.out.mkdir(parents=True)
    files = [*(ROOT / "hosts/windows/application/window").glob("*.cs"), HERE / "WindowChecks.csproj",
             HERE / "WindowChecks.cs", Path(__file__).resolve()]
    before = {file.relative_to(ROOT).as_posix(): digest(file) for file in files}
    results = [check(args.dotnet, getattr(args, profile), args.out / profile, profile, args.native)
               for profile in ("preview", "pack")]
    if before != {file.relative_to(ROOT).as_posix(): digest(file) for file in files}:
        raise RuntimeError("inputs changed")
    data = dict(ok=True, inputs=before, results=results)
    report = args.out / "report.json"
    report.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(dict(ok=True, report=digest(report), results=results)))


if __name__ == "__main__":
    main()
