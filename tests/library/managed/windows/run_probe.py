"""LBPORT-01. Build in an empty external directory and run the native CoreCLR host."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[4]
PROJECT = ROOT / "probes/library_managed/windows"
SUCCESS = "V04 OK vectors=22 staleCallbacks=0 callbacks=1"


def run(log, args, *, code=0, marker="", success=False):
    command = [str(arg) for arg in args]
    print(subprocess.list2cmdline(command), file=log, flush=True)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            cwd=Path(log.name).parent, encoding="utf-8", errors="replace", timeout=600)
    print(result.stdout, file=log)
    print(f"exit={result.returncode}", file=log, flush=True)
    if (result.returncode != code or marker not in result.stdout or
            result.stdout.count(SUCCESS) != int(success)):
        raise RuntimeError(f"Expected exit {code}, {marker!r} and success={success}. See {log.name}")
    if success and ("CoreCLR loaded" not in result.stdout or "Managed .NET 10." not in result.stdout):
        raise RuntimeError(f"Missing execution backend evidence in {log.name}")
    return result.stdout


def generator_args(ninja):
    if not ninja:
        return ["-G", "Visual Studio 17 2022", "-A", "x64"]
    # Keep the existing Release/ layout and use the active x64 developer environment.
    options = ["-G", "Ninja Multi-Config"]
    for binary, key in (("cl.exe", "CMAKE_CXX_COMPILER"), ("ninja.exe", "CMAKE_MAKE_PROGRAM")):
        path = shutil.which(binary)
        if not path or ";" in path:
            raise RuntimeError(f"--ninja requires {binary} on PATH in an MSVC x64 developer environment")
        options.append(f"-D{key}:FILEPATH={Path(path).resolve(strict=True).as_posix()}")
    return options


def build(log, where, sdk, *, ninja=False):
    generator = generator_args(ninja)
    dotnet = Path(shutil.which("dotnet") or "dotnet.exe").resolve(strict=True)
    runtimes = run(log, [dotnet, "--list-runtimes"])
    versions = re.findall(r"^Microsoft.NETCore.App (10\.0\.\d+) ", runtimes, re.MULTILINE)
    packs = dotnet.parent / "packs/Microsoft.NETCore.App.Host.win-x64"
    fxr = dotnet.parent / "host/fxr"
    for version in sorted(versions, key=lambda v: int(v.split(".")[-1]), reverse=True):
        headers = packs / version / "runtimes/win-x64/native"
        hostfxr = fxr / version / "hostfxr.dll"
        if hostfxr.is_file() and (headers / "hostfxr.h").is_file() and (headers / "coreclr_delegates.h").is_file():
            break
    else:
        raise RuntimeError("Need a matching .NET 10 Windows x64 runtime, hostfxr and host pack")
    native = where / "native"
    app = native / "Release"
    run(log, ["cmake", "--version"])
    run(log, [dotnet, "--version"])
    run(log, ["cmake", "-S", PROJECT, "-B", native, *generator,
              f"-DNovaRuntime_DIR={sdk / 'lib/cmake/NovaRuntime'}", f"-DHOSTFXR_INCLUDE={headers}"])
    run(log, ["cmake", "--build", native, "--config", "Release", "--verbose"])
    run(log, [dotnet, "build", PROJECT / "Probe.csproj", "-c", "Release", "--artifacts-path",
              where / "managed", "--output", app, "--disable-build-servers"])
    for path in [hostfxr, sdk / "lib/nova_runtime.lib", *sorted(app.glob("*")),
                 *sorted((PROJECT.parent / "shared").glob("*.*")),
                 ROOT / "tests/library/embed/contract/vectors.h"]:
        if path.is_file():
            with path.open("rb") as source:
                digest = hashlib.file_digest(source, "sha256").hexdigest()
            print(f"{path} bytes={path.stat().st_size} sha256={digest}", file=log)
    return app, hostfxr


def verify(log, app, hostfxr):
    host = app / "nova_win_host.exe"
    config = app / "Probe.runtimeconfig.json"
    assembly = app / "Probe.dll"
    good = [host, hostfxr, config, assembly, "Enter"]
    run(log, good, marker="Host completed", success=True)
    missing = app / "absent"
    isolated = app.parent / "without-transport"
    isolated.mkdir()
    for item in (host, config, assembly, app / "Probe.deps.json"):
        shutil.copy2(item, isolated)
    failures = [
        ([host, missing, config, assembly, "Enter"], 2, "hostfxr load"),
        ([host, hostfxr, missing, assembly, "Enter"], 3, "runtime config"),
        ([host, hostfxr, config, missing, "Enter"], 5, "entry lookup"),
        ([host, hostfxr, config, assembly, "MissingEntry"], 5, "entry lookup"),
        ([isolated / host.name, hostfxr, isolated / config.name, isolated / assembly.name, "Enter"],
         6, "DllNotFoundException"),
    ]
    for args, code, marker in failures:
        run(log, args, code=code, marker=marker)
        # A new host process owns its CoreCLR lifetime. No unload/restart claim.
        run(log, good, marker="Host completed", success=True)
    print("LBPORT-01 PASS 6 fresh host successes, 5 rejected launches, 5 retries", file=log)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path, help="Installed NovaRuntime prefix")
    parser.add_argument("--run", required=True, type=Path, help="New directory outside the source tree")
    parser.add_argument("--ninja", action="store_true",
                        help="Use Ninja Multi-Config in a configured x64 MSVC v143 developer environment")
    args = parser.parse_args()
    where = args.run.resolve()
    if os.name != "nt" or where.is_relative_to(ROOT):
        parser.error("Use Windows x64 and an external --run directory")
    where.mkdir(parents=True, exist_ok=False)
    os.environ["DOTNET_CLI_HOME"] = str(where / "dotnet-home")
    os.environ["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    os.environ["DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE"] = "true"
    os.environ["NUGET_PACKAGES"] = str(where / "packages")
    with (where / "probe.log").open("x", encoding="utf-8") as log:
        print(platform.platform(), platform.machine(), file=log)
        app, hostfxr = build(log, where, args.sdk.resolve(strict=True), ninja=args.ninja)
        verify(log, app, hostfxr)
    print(f"LBPORT-01 PASS {log.name}")


if __name__ == "__main__":
    main()
