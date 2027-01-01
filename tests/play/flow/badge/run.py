"""Run the actual local badge component against both installed presentation profiles, CPU only."""
import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path
from hashlib import sha256

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
sys.path.insert(0, str(HERE))
try:
    from project_build import TARGET_SDK, _environment
    from faults import exercise
finally:
    del sys.path[:2]


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def files(path):
    return {p.relative_to(path).as_posix(): digest(p) for p in sorted(path.rglob("*")) if p.is_file()}


def write(path, obj):
    path.write_bytes((json.dumps(obj, ensure_ascii=False, allow_nan=False, indent=2) + "\n").encode())


def execute(out, name, dotnet, *args):
    proc = subprocess.run(list(map(str, args)), cwd=out, env=_environment(out, dotnet),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = out / f"{name}.log"
    log.write_bytes(proc.stdout)
    with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
        print(json.dumps(dict(arguments=proc.args, code=proc.returncode, log=log.name)), file=stream)
    require(proc.returncode == 0, f"see {log}")
    return proc.stdout.decode("utf-8-sig").strip()


def build(out, dll, candidate, pin, dotnet, profile):
    src = out / profile / "src"
    app = out / profile / "app"
    lib = src / "lib"
    lib.mkdir(parents=True)
    session = candidate / (profile + "-Starfall")
    presentation = candidate / "presentation" / session.name
    info = json.loads((session / "session.json").read_bytes())
    session_pin = json.loads(session.with_suffix(".json").read_bytes())["pin"]
    library_pin = json.loads(presentation.with_suffix(".json").read_bytes())["librariesPin"]
    checked = json.loads(execute(out, profile + "-check", dotnet, sys.executable, "-I", "-B", "-S", "-X", "utf8",
                                 candidate / "RuntimeSDK/runtime.py", "--runtime-pin", pin, "check",
                                 "--session", session, "--pin", session_pin,
                                 "--libraries", presentation, "--libraries-pin", library_pin))
    require(checked["profile"] == profile and info["namespace"] == "starfall", "wrong client")
    for name in ("Nova.Language.dll", "Nova.Scene.dll", "Nova.Assets.dll", "Game.Types.dll"):
        shutil.copyfile(session / "client" / name, lib / name)
        require(digest(lib / name) == info["files"]["client"][name], "wrong client file")
    shutil.copyfile(presentation / "Nova.Effects.dll", lib / "Nova.Effects.dll")
    require(digest(lib / "Nova.Effects.dll") == checked["files"]["Nova.Effects.dll"], "wrong effects")
    shutil.copytree(ROOT / "games/Starfall/Scripts", src / "Scripts")
    shutil.copytree(ROOT / "games/Starfall/Application/Badge", src / "Badge")
    for path in (ROOT / "hosts/windows/application/Entry.cs", HERE / "BadgeCheck.csproj", HERE / "TestBadge.cs"):
        shutil.copyfile(path, src / path.name)
    inputs = files(src)
    execute(out, profile + "-build", dotnet, dotnet, "build", src / "BadgeCheck.csproj", "-c", "Release",
            "--output", app, "--configfile", out / "NuGet.Config", "-m:1", "--disable-build-servers",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false",
            "-p:Profile=" + profile)
    shutil.copyfile(dll, app / "NovaEffects.dll")
    return app, inputs


def main():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "native", "out", "candidate"):
        p.add_argument("--" + key, required=True, type=lambda path: Path(path).resolve())
    p.add_argument("--runtime-pin", required=True)
    args = p.parse_args()
    out, dotnet = args.out, args.dotnet
    require(not out.exists() and not any(out.is_relative_to(x) for x in (ROOT, args.candidate, dotnet.parent)),
            "expected fresh external output")
    out.mkdir(parents=True)
    write(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
    require(execute(out, "version", dotnet, dotnet, "--version") == TARGET_SDK, "wrong dotnet")
    execute(out, "verify", dotnet, sys.executable, "-I", "-B", "-S", "-X", "utf8",
            ROOT / "sdk/packaging/runtime/install.py", "--verify", args.candidate / "RuntimeSDK",
            "--pin", args.runtime_pin)
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    results = {}
    comparison = None
    for profile in ("preview", "pack"):
        app, inputs = build(out, args.native, args.candidate, args.runtime_pin, dotnet, profile)
        cases = out / profile / "cases"
        result = json.loads(execute(out, profile + "-run", dotnet, dotnet, app / "BadgeCheck.dll", cases))
        frames = json.loads((cases / "frames.json").read_bytes())
        evidence = [{k: row[k] for k in ("seq", "input", "ms", "x", "y", "shown", "gems", "won", "stars", "rows")}
                    for row in frames]
        if comparison is not None:
            require(evidence == comparison, "profile rows differ")
        comparison = evidence
        results[profile] = dict(**result, inputs=inputs, app=files(app), outputs=files(cases),
                                recovery=exercise(out, profile, dotnet))
    report = out / "summary.json"
    write(report, dict(ok=True, cpuOnly=True, runtime=args.runtime_pin, profiles=results))
    print(json.dumps(dict(ok=True, pin=digest(report), checks=sum(x["checks"] for x in results.values()),
                          frames=len(comparison) * 2)))


if __name__ == "__main__":
    main()
