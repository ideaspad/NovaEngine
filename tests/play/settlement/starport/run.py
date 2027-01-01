"""Run the Starport first-landing observer on two installed CPU profiles."""
import argparse
import hashlib
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
PLAY = HERE.parents[1]
LOOP = PLAY / "loop/port"
sys.path[:0] = [str(HERE), str(PLAY / "view/starport")]
from scenarios import plan
from stage import stage

# Reuse the verified RuntimeSDK receipt checks and isolated build environment.
spec = spec_from_file_location("port_loop", LOOP / "run.py")
loop = module_from_spec(spec)
spec.loader.exec_module(loop)
RUNTIME = "1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42"


def play(args, env, profile, table):
    origin, presentation, identity = loop.runtime_inputs(args, env, profile)
    work = args.out / profile
    src = work / "src"
    stage(src, ui_source=False)
    for name in ("Program.cs", "Session.cs"):
        shutil.copyfile(HERE / name, src / name)
    project = shutil.copyfile(LOOP / "View.csproj", src / "View.csproj")
    branch = "project" if profile == "preview" else "delivery"
    shutil.copytree(origin / branch, work / branch)
    shutil.copyfile(origin / "session.json", work / "session.json")
    loop.invoke(env, work / "build.log", args.dotnet, "build", project, "-c", "Release",
                "-o", work / "app", "--artifacts-path", work / "obj", "--disable-build-servers",
                "--configfile", args.out / "NuGet.Config", "-p:UseSharedCompilation=false",
                "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                "-p:ImportDirectoryPackagesProps=false", "-p:NuGetAudit=false", "-p:UseAppHost=false",
                "-p:OutputType=Exe", f"-p:TypeBin={origin / 'client'}",
                f"-p:Presentation={presentation}", f"-p:Profile={profile}")
    for library in [*(origin / "client").glob("*.dll"), presentation / "Nova.Ui.dll"]:
        loop.require(loop.digest(work / "app" / library.name) == loop.digest(library), library.name)
    log = work / "frames.jsonl"
    loop.invoke(env, log, args.dotnet, work / "app/View.dll", data=table)
    rows = [json.loads(line) for line in log.read_bytes().splitlines()]
    files = loop.inventory(origin / branch)
    loop.require(files == loop.inventory(work / branch), "Changed scene under test")
    if profile == "preview":
        read_set = hashlib.sha256()
        for name in sorted(files, key=lambda key: key.encode("utf-16be")):
            if name.endswith(".json"):
                read_set.update(name.encode("utf-8") + b"\0" + bytes.fromhex(files[name]))
        revision = read_set.hexdigest()
    else:
        revision = files["catalog.json"]
    loop.require(all(row["activeRevision"] == revision for row in rows), "Wrong scene revision")
    return rows, dict(profile=identity, revision=revision, trace=loop.digest(log), sources=loop.inventory(src),
                      application=loop.digest(work / "app/View.dll"))


def main(args):
    from facts import check
    for origin in (loop.ROOT, args.dotnet.parent, args.candidate):
        loop.require(not args.out.is_relative_to(origin), "Choose a new isolated output")
    args.sdk_pin = loop.SDK_PIN
    args.out.mkdir(parents=True)
    env = loop.settings(args.out, args.dotnet)
    loop.save(args.out / "global.json", dict(sdk=dict(version="10.0.405", rollForward="disable")))
    (args.out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    script = args.out / "events.json"
    loop.save(script, plan())
    result = dict(cpuOnly=True, events=loop.digest(script), files=loop.inventory(HERE),
                  game=loop.digest(loop.GAME / "Scripts/Game.cs"), controls=loop.digest(LOOP / "cases.py"),
                  stage=loop.digest(PLAY / "view/starport/stage.py"))
    traces = []
    for profile in ("preview", "pack"):
        rows, info = play(args, env, profile, script.read_bytes())
        info.update(check(rows))
        result[profile] = info
        traces.append(rows)
    loop.require(result["preview"]["sources"] == result["pack"]["sources"], "Mixed fixture versions")
    for a, b in zip(*traces, strict=True):
        a.pop("activeRevision")
        b.pop("activeRevision")
        loop.require(a == b, f"Profile divergence at {a['step']['name']}")
    result["matched"] = len(traces[0])
    loop.save(args.out / "result.json", result)
    print(json.dumps(dict(ok=True, matched=result["matched"], pin=loop.digest(args.out / "result.json"))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("dotnet", "candidate", "out"):
        parser.add_argument("--" + name, type=lambda raw: Path(raw).resolve(), required=True)
    parser.add_argument("--runtime-pin", default=RUNTIME)
    main(parser.parse_args())
