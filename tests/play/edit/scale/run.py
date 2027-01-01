"""PLEDIT-03. Pass both project_types --profile preview outputs and a fresh external --out."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import platform
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]

from cases import COUNTS, GAMES, Fixture, check, encode, verified
from measure import measure


def inputs():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("starfall", "starport", "dotnet", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--sdk", type=Path, help="use the matching installed SDK's Python reader")
    parser.add_argument("--counts", nargs="+", type=int, default=COUNTS)
    args = parser.parse_args()
    if len(set(args.counts)) != len(args.counts) or not all(0 <= n <= 4000 for n in args.counts):
        parser.error("counts must be distinct and in [0, 4000]")
    args.dotnet = args.dotnet.resolve(strict=True)
    out = args.out.resolve()
    games = {}
    for game in GAMES:
        build = getattr(args, game.name).resolve(strict=True)
        meta = json.loads((build / "build.json").read_bytes())
        check(meta["schema"] == "nova.project.types.v1" and meta["profile"] == "preview" and
              meta["namespace"] == game.name, f"wrong preview project: {build}")
        games[game] = (build, meta)
    sdk = args.sdk.resolve(strict=True) if args.sdk else None
    for path in (ROOT, sdk or ROOT, args.dotnet.parent, *(build for build, _ in games.values())):
        if out.is_relative_to(path):
            parser.error("--out must be outside checkout, SDK, dotnet and both input builds")
    for dll in ("bin/Nova.Scene.dll", "bin/Nova.Language.dll"):
        check(len({m["files"][dll] for _, m in games.values()}) == 1, f"SDK mismatch: {dll}")
    pins = {m["sdkPin"] for _, m in games.values()}
    check(len(pins) == 1, "SDK pins differ")
    if sdk:
        import project_sdk
        check(project_sdk.verify(sdk, pins.pop())["tools"], "SDK lacks Python tools")
        sys.path[:0] = [str(sdk / "tools/asset_baker"), str(sdk / "tools/binding_generator")]
    from nova_baker import incremental
    source = Path(incremental.__file__).resolve()
    check(source == (sdk or ROOT) / "tools/asset_baker/nova_baker/incremental.py", "reader path mismatch")
    out.mkdir(parents=True, exist_ok=False)
    reader = dict(origin="sdk" if sdk else "checkout", sha256=hashlib.sha256(source.read_bytes()).hexdigest())
    return args.dotnet, out, games, args.counts, reader


def prepare(dotnet, work, game, build, meta):
    # Reuse the project-type builder's isolated, offline .NET toolchain, once per game.
    import project_build
    (work / "lib").mkdir(parents=True)
    for name in ("Scale.csproj", "Probe.cs"):
        shutil.copyfile(HERE / name, work / name)
    for lib in project_build.LIBS:
        name = lib + ".dll"
        (work / "lib" / name).write_bytes(verified(build, meta, "bin/" + name))
    (work / "NuGet.Config").write_bytes(
        b"<configuration><packageSources><clear/></packageSources></configuration>")
    env = project_build._environment(work, dotnet)
    args = [dotnet, "build", "Scale.csproj", "-c", "Release", "--disable-build-servers", "-m:1",
            "--configfile", work / "NuGet.Config", "-p:Game=" + game.name.upper(), "-p:NuGetAudit=false",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false"]
    with (work / "build.log").open("xb") as log:
        status = subprocess.run(args, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    check(status.returncode == 0, f"see {work / 'build.log'}")
    env["PATH"] = ""
    return work / "bin/Release/net10.0/Scale.dll", env


def sample(dotnet, probe, env, work, game, count, build, meta, trace):
    work.mkdir()
    fixture = Fixture(work / "source", game, count, build, meta)
    args = [dotnet, probe, fixture.root, game.guid, game.field]
    with (work / "worker.log").open("xb") as log, subprocess.Popen(
            args, cwd=work, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            encoding="utf-8", stderr=log) as worker:
        try:
            result = measure(fixture, count, worker, trace)
            worker.stdin.close()
            check(worker.wait(timeout=30) == 0, f"see {work / 'worker.log'}")
        finally:
            if worker.poll() is None:
                worker.kill()
    ordinary = result["samples"][1]
    print(json.dumps(dict(game=game.name, unrelated=count, python=ordinary["python"],
                          csharp=ordinary["csharp"])), flush=True)
    return result, args


def main():
    dotnet, out, games, counts, reader = inputs()
    probes = {game: prepare(dotnet, out / game.name / "probe", game, *pair)
              for game, pair in games.items()}
    # Record all processes launched from Python during the experiment, including
    # any unexpected calls made by the readers. Only the persistent probes may run.
    launches = []

    def audit(event, args):
        if event == "subprocess.Popen":
            # Windows reports the native command line, POSIX an argument list.
            launches.append(args[1] if isinstance(args[1], str) else list(map(str, args[1])))
        elif event in ("os.system", "os.posix_spawn", "os.spawn", "os.exec"):
            raise AssertionError(f"unexpected process launch during measurement: {event}")

    sys.addaudithook(audit)
    summary = dict(python=platform.python_version(), reader=reader, counts=counts, builds={}, runs=[], launches=launches)
    for game, (build, meta) in games.items():
        summary["builds"][game.name] = dict(sdk=meta["sdkPin"], types=meta["digest"], dotnet=meta["dotnet"],
                                            build=hashlib.sha256((build / "build.json").read_bytes()).hexdigest())
    with gzip.open(out / "trace.jsonl.gz", "xb", compresslevel=2) as trace:
        for game, pair in games.items():
            for count in counts:
                work = out / game.name / str(count)
                result, command = sample(dotnet, *probes[game], work, game, count, *pair, trace)
                summary["runs"].append(result)
                check(len(launches) == len(summary["runs"]) and
                      launches[-1] in (list(map(str, command)), subprocess.list2cmdline(command)),
                      "unexpected tool launch")
                (work / "samples.json").write_bytes(encode(result) + b"\n")
    (out / "summary.json").write_bytes(encode(summary) + b"\n")


if __name__ == "__main__":
    main()
