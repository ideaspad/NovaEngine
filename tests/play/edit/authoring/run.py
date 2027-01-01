"""Stage the two untouched game projects and one published SDK, then leave the checkout."""
import argparse
from hashlib import file_digest
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(folder):
    return {item.relative_to(folder).as_posix(): digest(item)
            for item in sorted(folder.rglob("*")) if item.is_file()}


def stage(source, destination):
    baseline = inventory(source)
    shutil.copytree(source, destination, copy_function=shutil.copyfile)
    if not baseline or inventory(destination) != baseline:
        raise ValueError(f"Copy differs from {source}")
    return baseline


def runtime_only(dotnet, out):
    """Use the same .NET version with no SDK, reference packs or compilers for read."""
    source = dotnet.parent
    target = out / "runtime"
    target.mkdir()
    for name in ("dotnet.exe", "LICENSE.txt", "ThirdPartyNotices.txt"):
        shutil.copyfile(source / name, target / name)
    for name in ("host/fxr/10.0.16", "shared/Microsoft.NETCore.App/10.0.16"):
        stage(source / name, target / name)
    return inventory(target)


def environment(out, dotnet):
    """Never inherit Python search paths, .NET startup hooks, NuGet feeds or the caller's PATH."""
    system = ("SystemRoot", "WINDIR", "COMSPEC", "PATHEXT", "PROCESSOR_ARCHITECTURE", "SystemDrive",
              "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432", "ProgramData", "ALLUSERSPROFILE")
    env = {name: os.environ[name] for name in system if name in os.environ}
    windows = Path(env["SystemRoot"])
    env.update(PATH=os.pathsep.join(map(str, (dotnet.parent, windows / "System32", windows))),
               DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               DOTNET_CLI_USE_MSBUILD_SERVER="0", MSBUILDDISABLENODEREUSE="1",
               NUGET_CERT_REVOCATION_MODE="offline")
    for name in ("TEMP", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "DOTNET_CLI_HOME",
                 "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH"):
        folder = out / "cache" / name
        folder.mkdir(parents=True)
        env[name] = str(folder)
    env["TMP"] = env["TMPDIR"] = env["TEMP"]
    env["HOME"] = env["USERPROFILE"]
    return env


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--dotnet", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    sdk = args.sdk.resolve(strict=True)
    dotnet = args.dotnet.resolve(strict=True)
    out = args.out.resolve()
    if os.name != "nt" or out.drive.upper() != "C:":
        parser.error("Use a fresh C: directory for the local NTFS transaction tests")
    if any(p.is_relative_to(ROOT) for p in (sdk, dotnet, out, Path(sys.executable).resolve())):
        parser.error("The published SDK, external tools and output must be outside the checkout")
    if out.exists() or out.is_relative_to(sdk) or not (sdk / "nova.py").is_file() or not dotnet.is_file():
        parser.error("Expected a published SDK, dotnet executable and an unused output directory")

    out.mkdir(parents=True)
    originals = {game: ROOT / "games/authoring" / game for game in ("Starfall", "Starport")}
    games = {game: stage(folder, out / "work" / game / "原稿") for game, folder in originals.items()}
    installed = out / "统一 SDK"
    sdk_inputs = stage(sdk, installed)
    script = out / "verify.py"
    shutil.copyfile(HERE / "verify.py", script)
    inputs = dict(installPin=args.pin, installation=sdk_inputs, games=games, runtime=runtime_only(dotnet, out),
                  runner=digest(Path(__file__)), worker=digest(script), python=sys.version, dotnet=digest(dotnet))
    (out / "inputs.json").write_text(json.dumps(inputs, ensure_ascii=False, indent=2), encoding="utf8")
    try:
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", script, dotnet, args.pin]
        result = subprocess.run(command, cwd=out, env=environment(out, dotnet))
    finally:
        if inventory(sdk) != sdk_inputs or inventory(installed) != sdk_inputs:
            raise ValueError("Installation changed while running the authoring workflow")
        if inventory(out / "runtime") != inputs["runtime"]:
            raise ValueError("Runtime inputs changed during verification")
        for game, folder in originals.items():
            if inventory(folder) != games[game]:
                raise ValueError(f"Original authoring project changed during test: {game}")
    if result.returncode:
        raise SystemExit(result.returncode)
    print("PASS", out / "summary.json", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
