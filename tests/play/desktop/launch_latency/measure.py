"""Compare cold CoreCLR launch work in fresh processes, with identical commands."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import sys
from threading import Timer
from time import perf_counter_ns


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starfall/Scripts"
SDK = ROOT / "sdk/csharp"
WARM = ROOT / "games/updates/Starfall/B/Application/Game/FlightStartup.cs"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def build(dst, warmed, dotnet, env):
    dst.mkdir()
    for source in [HERE / "Program.cs", *sorted(GAME.glob("*.cs")),
                   *(SDK / f"Nova.{name}.cs" for name in ("Game", "UI", "Vfx"))]:
        shutil.copyfile(source, dst / source.name)
    if warmed:
        shutil.copyfile(WARM, dst / WARM.name)
    subprocess.run([sys.executable, "-B", SDK / "generate.py", "--no-halo", "--platform", "windows",
                    "--build-id", digest(SDK / "abi.json"), "--out", dst],
                   env=env, cwd=dst, check=True, timeout=30)
    (dst / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf8")
    (dst / "Cold.csproj").write_text("""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net10.0</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  </PropertyGroup>
</Project>
""", encoding="utf8")
    subprocess.run([dotnet, "build", "Cold.csproj", "-c", "Release", "--disable-build-servers"],
                   env=env, cwd=dst, check=True, timeout=180)
    return dst / "bin/Release/net10.0/Cold.dll"


def run(dotnet, assembly, env, *args):
    start = perf_counter_ns()
    with subprocess.Popen([dotnet, assembly, *args], env=env, cwd=assembly.parent,
                          stdout=subprocess.PIPE) as process:
        deadline = Timer(30, process.kill)
        deadline.start()
        try:
            if process.stdout.readline().strip() != b"ready":
                raise ValueError("missing startup observation")
            ready = perf_counter_ns()
            tail = process.communicate(timeout=30)[0]
        except BaseException:
            process.kill()
            raise
        finally:
            deadline.cancel()
    if process.returncode:
        raise ValueError(f"{assembly} failed with {process.returncode}")
    return ready - start, json.loads(tail)


def environment(dotnet, out):
    out.mkdir(parents=True)
    temp = out / "temp"
    temp.mkdir()
    return dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(out / "home"),
                DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
                NUGET_PACKAGES=str(out / "packages"), TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pairs", type=int, default=12)
    args = parser.parse_args()
    dotnet = args.dotnet.resolve(strict=True)
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.exists() or args.pairs < 2:
        parser.error("use a new directory outside the checkout and at least two pairs")
    env = environment(dotnet, out)
    names = ("original", "precompiled")
    assemblies = {name: build(out / name, name == names[1], dotnet, env) for name in names}
    inputs = {n: {p.name: digest(p) for p in (out / n).glob("*.cs")} for n in names}
    if inputs[names[1]] != {**inputs[names[0]], WARM.name: digest(WARM)}:
        raise ValueError("paired inputs diverged")
    series = {name: [] for name in names}
    with (out / "samples.jsonl").open("x", encoding="utf8") as stream:
        for pair in range(args.pairs):
            for name in (names[::-1] if pair % 2 else names):
                ready, row = run(dotnet, assemblies[name], env)
                row["processToTitleNs"] = ready
                print(json.dumps(dict(pair=pair, name=name, **row)), file=stream, flush=True)
                series[name].append(row)
    commands = {r["commands"] for group in series.values() for r in group}
    if len(commands) != 1:
        raise ValueError("flight command stream changed")
    keys = ("processToTitleNs", "launchNs", "launchJitNs", "launchMethods")
    stats = {n: {key: dict(median=median(r[key] for r in rows), worst=max(r[key] for r in rows))
                 for key in keys} for n, rows in series.items()}
    result = dict(inputs=inputs, commands=commands.pop(), assemblies={n: digest(a) for n, a in assemblies.items()},
                  samples=digest(out / "samples.jsonl"), stats=stats, pairs=args.pairs, gpu=False)
    (out / "report.json").write_text(json.dumps(result, indent=2), encoding="utf8")
    print(json.dumps(dict(pin=digest(out / "report.json"), stats=stats)))


if __name__ == "__main__":
    main()
