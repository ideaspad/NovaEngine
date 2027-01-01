"""Exercise the Starfall scene loop and compare its CPU submissions with the original game."""

import argparse
from hashlib import sha256
from itertools import zip_longest
import json
from pathlib import Path
import platform
import runpy
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starfall"
ORACLE = ROOT / "tests/play/acceptance/starfall/routes.py"
PROBE = ROOT / "tests/play/types/consumer/probe.py"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def require(value, detail):
    if not value:
        raise ValueError(detail)


def load(path, pin=None):
    if pin is not None:
        require(digest(path) == pin, f"unexpected input: {path}")
    return json.loads(path.read_bytes())


def save(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def inputs():
    files = [Path(__file__), HERE / "cpu/Checks.csproj", ORACLE, PROBE,
             ROOT / "tests/play/edit/desktop/flight/HangarArt.cs", GAME / "nova.project.json"]
    files += sorted(HERE.rglob("*.cs")) + sorted((GAME / "Scripts").glob("*.cs"))
    slots = load(GAME / "nova.project.json")["textures"]["slots"]
    require(slots == "white ship gem rock drone spark sky title start won lost retry pause resume heart paused".split(),
            "Starfall p texture order changed")
    files += [GAME / "Assets/p" / f"{name}.png" for name in slots]
    return {path.relative_to(ROOT).as_posix(): digest(path) for path in files}


def command(args, cwd, env, key):
    args = list(map(str, args))
    save(cwd / f"{key}.json", args)
    done = subprocess.run(args, cwd=cwd, env=env, capture_output=True, timeout=240)
    (cwd / f"{key}.stdout").write_bytes(done.stdout)
    (cwd / f"{key}.stderr").write_bytes(done.stderr)
    require(done.returncode == 0, f"{key} failed ({done.returncode}), see {cwd}")
    return done.stdout.decode("utf-8", errors="replace").strip()


def exercise(options, sdk, profile, helper):
    out = options.out / profile
    out.mkdir()
    env = helper["_environment"](options.dotnet, out)
    version = command([options.dotnet, "--version"], out, env, "version")
    require(version.startswith("10."), "expected .NET SDK 10")
    scene_client = "Authoring/SceneClient/ProjectScene.cs"
    entry = options.candidate / "RuntimeSDK" / scene_client
    require(digest(entry) == sdk["files"][scene_client], "unexpected scene loader")
    client = options.candidate / f"{profile}-Starfall" / "client"
    libraries = {f"{name}.dll": digest(client / f"{name}.dll") for name in helper["LIBRARIES"]}
    for name in ("Nova.Scene.dll", "Nova.Language.dll"):
        require(libraries[name] == sdk["files"][f"Authoring/ProjectSDK/{name}"], f"mismatched {name}")
    (out / "offline").mkdir()
    command([options.dotnet, "build", HERE / "cpu/Checks.csproj", "-c", "Release", "-m:1",
             "--disable-build-servers", "--artifacts-path", out / "build", "--output", out / "app",
             "-p:UseSharedCompilation=false", "-p:NuGetAudit=false", "--source", out / "offline",
             "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
             f"-p:Client={client}", f"-p:SceneClient={entry}", f"-p:Profile={profile}"], out, env, "compile")
    for name, pin in libraries.items():
        require(digest(out / "app" / name) == pin, f"mixed assemblies: {name}")
    command([options.dotnet, out / "app/Checks.dll", options.cases, options.out / "routes.json",
             GAME / "Assets/p/ship.png"], out, env, "execute")
    checks = load(out / "checks.json")
    return {
        "dotnet": version, "libraries": libraries, "checks": digest(out / "checks.json"),
        "commands": digest(out / "commands.jsonl"), "routes": len(checks["routes"]["rows"]),
        "comparedToBoard": checks["routes"]["compared"], "peakSprites": checks["routes"]["peak"]
    }


def compare(out):
    require(load(out / "preview/checks.json")["routes"] == load(out / "pack/checks.json")["routes"],
            "preview and pack disagreed on a route")
    with (out / "preview/commands.jsonl").open(encoding="utf-8") as first, \
         (out / "pack/commands.jsonl").open(encoding="utf-8") as second:
        count = 0
        for count, (left, right) in enumerate(zip_longest(first, second), 1):
            require(left and right, "trace length mismatch")
            a, b = json.loads(left), json.loads(right)
            for row in (a, b):
                # Only these identifiers differ between independent processes and content formats.
                state = row["state"]
                for key in ("thread", "session", "revision"):
                    del state[key]
                if state["request"]:
                    del state["request"]["providerThread"]
                if row["old"]:
                    del row["old"]["session"]
            require(a == b, f"first CPU trace mismatch on line {count}")
        require(count > 0, "missing command trace")
        return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("cases", "candidate", "dotnet", "out"):
        parser.add_argument("--" + name, type=lambda s: Path(s).resolve(), required=True)
    for name in ("cases-pin", "runtime-pin"):
        parser.add_argument("--" + name, required=True)
    opts = parser.parse_args()
    require(not opts.out.is_relative_to(ROOT) and
            all(not opts.out.is_relative_to(src) for src in (opts.cases, opts.candidate, opts.dotnet.parent)),
            "use fresh external output, separate from all inputs")
    cases = load(opts.cases / "result.json", opts.cases_pin)
    require(cases["ok"] and cases["transactions"] == 22, "expected the S2 Hangar round trip")
    sdk = load(opts.candidate / "RuntimeSDK/runtime-sdk.json", opts.runtime_pin)
    opts.out.mkdir(parents=True)
    code = inputs()
    save(opts.out / "inputs.json", dict(argv=sys.orig_argv, python=sys.version, platform=platform.platform(),
                                      code=code, sdk=opts.runtime_pin, cases=opts.cases_pin))
    oracle = runpy.run_path(str(ORACLE))
    save(opts.out / "routes.json", [oracle["plan"](route) for route in [*oracle["routes"](), "midpoint"]])
    helper = runpy.run_path(str(PROBE))
    profiles = {key: exercise(opts, sdk, key, helper) for key in ("preview", "pack")}
    rows = compare(opts.out)
    require(inputs() == code, "an input changed during verification")
    result = dict(ok=True, mode="CPU", presented=False, profiles=profiles, matchedTraceFrames=rows,
                  inputs=digest(opts.out / "inputs.json"), plans=digest(opts.out / "routes.json"))
    save(opts.out / "result.json", result)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
