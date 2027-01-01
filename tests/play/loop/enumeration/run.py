"""PLLOOP-03. Compare the retained E3 loops with a caller-owned list in separate consumers."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    import project_build
finally:
    sys.path.pop(0)

LANGUAGE, SCENE = "Nova.Language.dll", "Nova.Scene.dll"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def libraries(folder):
    manifest = folder / "build.json"
    build = json.loads(manifest.read_bytes())
    require(build["schema"] == "nova.project.types.v1", f"unexpected project library build at {folder}")
    result = {}
    for name in (LANGUAGE, SCENE):
        relative = f"bin/{name}"
        result[name] = (folder / relative).read_bytes()
        require(sha256(result[name]).hexdigest() == build["files"][relative], f"mismatched {folder / relative}")
    return result, dict(build=digest(manifest), sdk=build["sdkPin"], profile=build["profile"])


def verify(report, baseline):
    require([run["count"] for run in report["runs"]] == [128, 512, 1024], "wrong workload")
    for run in report["runs"]:
        n = run["count"]
        strategies = ["once", "repeated"] if baseline else ["once", "repeated", "reuse"]
        require([a["strategy"] for a in run["attempts"]] == strategies, "missing traversal")
        for entry in run["attempts"]:
            strategy = entry["strategy"]
            calls = {"once": 1, "repeated": 2 * n + 1, "reuse": 0}[strategy]
            require(entry["propertyReads"] == calls and entry["refills"] == int(strategy == "reuse"),
                    "getter or refill count")
            require(entry["sum"] == n * (n + 1) // 2, "wrong ID sum")
            for key, median in (("bytes", "medianBytes"), ("milliseconds", "medianMilliseconds")):
                samples = entry[key]
                require(len(samples) == 5 and min(samples) >= 0 and statistics.median(samples) == entry[median],
                        f"invalid {key} series")
        single, repeated = run["attempts"][:2]
        require(single["medianBytes"] > 0 and repeated["medianBytes"] > single["medianBytes"] * n,
                "E3 allocation contrast changed")
        if not baseline:
            require(run["bufferBytes"] > 0 and not any(run["attempts"][2]["bytes"]),
                    "buffer allocation missing or refill allocated")
            edits = run["changes"]
            require(edits["growthBytes"] > 0 and edits["expandedCapacity"] >= n + 1, "unaccounted list growth")
            require(edits["afterRemove"] == n - 2 and edits["afterAdd"] == n - 1 and edits["nextCount"] == n,
                    "wrong member counts after mutations")
            require(edits["oldInstance"] != edits["nextInstance"] and
                    edits["removedId"] <= n < edits["replacementId"] < edits["rejectedCandidateId"] < edits["firstNewId"],
                    "stale scene or object identity")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "candidate", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=name != "candidate")
    args = parser.parse_args()
    out, dotnet = args.out.resolve(), args.dotnet.resolve(strict=True)
    old = args.baseline.resolve(strict=True)
    new = args.candidate.resolve(strict=True) if args.candidate else None
    if out.exists() or any(out.is_relative_to(path) for path in (ROOT, old, new or ROOT, dotnet.parent)):
        parser.error("choose a new directory outside the checkout, dotnet and project builds")
    baseline, old_info = libraries(old)
    out.mkdir(parents=True)
    commands = []
    env = project_build._environment(out, dotnet)
    env.update(DOTNET_TieredCompilation="0", DOTNET_PROCESSOR_COUNT="2")
    version = project_build._version(out, dotnet, target=True)
    config = out / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")

    def command(folder, name, *argv):
        log = folder / (name + ".log")
        process = subprocess.run(argv, cwd=folder, env=env, capture_output=True, timeout=180)
        log.write_bytes(process.stdout + process.stderr)
        commands.append(dict(args=list(map(str, argv)), cwd=str(folder), exit=process.returncode, log=str(log)))
        (out / "commands.json").write_text(json.dumps(commands, indent=2), encoding="utf-8")
        require(process.returncode == 0, f"see {log}")
        return process.stdout

    def compile_project(work, libs, *flags):
        (work / "lib").mkdir(parents=True)
        for name, data in libs.items():
            (work / "lib" / name).write_bytes(data)
        shutil.copyfile(HERE / "Enumeration.csproj", work / "Enumeration.csproj")
        command(work, "build", dotnet, "build", "Enumeration.csproj", "-c", "Release", "--disable-build-servers",
                "-m:1", "--configfile", config, "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
                "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                "-p:ImportDirectoryPackagesProps=false", *flags)
        return work / "bin/Release/net10.0"

    def consume(label, libs, info, is_old, *, reuse=None):
        work = out / label
        work.mkdir()
        if reuse is None:
            shutil.copyfile(HERE / "Program.cs", work / "Program.cs")
            binary = compile_project(work, libs, f"-p:Baseline={str(is_old).lower()}")
        else:
            # Exercise the original binary against the new library without
            # recompiling its getter calls, even when the assembly name matches.
            binary = work
            for name in ("Enumeration.dll", "Enumeration.deps.json", "Enumeration.runtimeconfig.json"):
                shutil.copyfile(reuse / name, binary / name)
            for name, data in libs.items():
                (binary / name).write_bytes(data)
        for name, data in libs.items():
            require((binary / name).read_bytes() == data, f"unexpected copy of {name}")
        report = json.loads(command(work, "run", dotnet, binary / "Enumeration.dll"))
        verify(report, is_old)
        print(label, [(r["count"], [a["medianBytes"] for a in r["attempts"]]) for r in report["runs"]])
        return dict(origin=info, libraries={name: sha256(data).hexdigest() for name, data in libs.items()},
                    executable=digest(binary / "Enumeration.dll"), **report)

    before = consume("baseline", baseline, old_info, True)
    if new:
        candidate, new_info = libraries(new)
        require(candidate[LANGUAGE] == baseline[LANGUAGE], "baseline and candidate need the same language runtime")
    else:
        work = out / "installed"
        work.mkdir()
        installer = ROOT / "sdk/scene/install.py"
        command(work, "install", sys.executable, "-I", "-B", "-S", "-X", "utf8", installer, "--prefix", work / "sdk")
        candidate = {LANGUAGE: baseline[LANGUAGE]}
        binary = compile_project(work, candidate, "-p:AssemblyName=Nova.Scene")
        candidate[SCENE] = (binary / SCENE).read_bytes()
        new_info = dict(installer=digest(installer), package={
            p.name: digest(p) for p in (work / "sdk/share/NovaScene").iterdir() if p.is_file()})
    after = consume("candidate", candidate, new_info, False)
    old_client = consume("old-client", candidate, new_info, True, reuse=out / "baseline/bin/Release/net10.0")
    require(old_client["executable"] == before["executable"], "legacy consumer was rebuilt")
    require(before["runtime"] == after["runtime"] == old_client["runtime"], "runtime mismatch")
    result = dict(sdk=version, python=platform.python_version(), platform=platform.platform(),
                  tieredCompilation=False, processorCount=2, baseline=before, candidate=after, oldClient=old_client,
                  inputs={p.name: digest(p) for p in (Path(__file__), HERE / "Enumeration.csproj",
                          HERE / "Program.cs", Path(project_build.__file__))})
    summary = out / "summary.json"
    summary.write_text(json.dumps(result, sort_keys=True, indent=2), encoding="utf-8", newline="\n")
    print("PLLOOP-03", digest(summary))


if __name__ == "__main__":
    main()
