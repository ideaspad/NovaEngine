"""Verify the production Starfall module on a CPU host. All writable state lives in a fresh output."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starfall"
ENV = ROOT / "tests/play/types/consumer/probe.py"
ORACLE = HERE.parent / "oracle/freeze.py"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_bytes())


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def snapshot():
    source = [ENV, ORACLE, Path(__file__), HERE / "CpuHost.csproj", *HERE.glob("*.cs"),
              GAME / "Application/Business.csproj", ROOT / "hosts/windows/application/Entry.cs"]
    for folder in ("Scripts", "Application/Badge", "Application/Game"):
        source.extend((GAME / folder).rglob("*.cs"))
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in sorted(source)}


def profile(args, kind, plans):
    session = getattr(args, kind)
    info = read(session / "session.json")
    require(info["namespace"] == "starfall" and info["profile"] == kind, "wrong project or profile")
    work = args.out / kind
    work.mkdir()
    app = work / "app"
    env = runpy.run_path(str(ENV))["_environment"](args.dotnet, work)
    client = session / "client"
    libraries = args.presentation / (kind + "-Starfall")
    spec = read(libraries / "presentation.json")
    pins = {k: v for k, v in info["files"]["client"].items() if k.endswith(".dll")}
    require(spec["namespace"] == "starfall" and spec["profile"] == kind and
            spec["digest"] == info["digest"] and spec["assetsPin"] == pins["Nova.Assets.dll"] and
            spec["scenePin"] == pins["Nova.Scene.dll"], "mismatched presentation SDK")
    pins.update(spec["files"])
    require(digest(args.effects) == args.effects_pin, "unexpected effects implementation")
    pins["NovaEffects.dll"] = args.effects_pin

    def command(name, *tail):
        cmd = [str(args.dotnet), *map(str, tail)]
        save(work / (name + ".json"), cmd)
        with (work / (name + ".log")).open("xb") as log:
            result = subprocess.run(cmd, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=1200)
        require(result.returncode == 0, f"See {work / (name + '.log')}")

    (work / "offline").mkdir()
    for key, project in (("probe", HERE / "CpuHost.csproj"), ("game", GAME / "Application/Business.csproj")):
        command(key, "build", project, "--disable-build-servers", "-c", "Release", "-m:1", "--artifacts-path",
                work / key, "--source", work / "offline", "--output", app, "-p:UseSharedCompilation=false",
                "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                "-p:ImportDirectoryPackagesProps=false", "-p:DebugSymbols=false", "-p:DebugType=none",
                f"-p:TypeBin={client}", f"-p:Presentation={libraries}", f"-p:Profile={kind}", f"-p:HostBin={app}")
    shutil.copyfile(args.effects, app / "NovaEffects.dll")
    for name, pin in pins.items():
        require(digest(app / name) == pin, "mixed library " + name)
    content = "project" if kind == "preview" else "delivery"
    target = shutil.copytree(session / content, work / content)
    save(work / "start.json", dict(content=str(target), contentPin=info.get("contentRevision"),
                                   buildId=info.get("buildId"), saveRoot=str(work / "saves")))
    save(work / "routes.json", plans)
    command("execute", app / "Nova.Desktop.dll")
    checks = read(work / "checks.json")
    counts = [sum(bool(test(row)) for row in checks["cases"][:-1])
              for test in (lambda r: r["won"], lambda r: r["tick"] == 2500 and not r["won"],
                           lambda r: r["tick"] < 2500)]
    require(counts == [37, 56, 163] and len(checks["cases"]) == 257 and
            checks["cases"][-1]["route"] == "midpoint", "unexpected route distribution")
    save(work / "libraries.json", pins)
    return dict(session=digest(session / "session.json"), module=digest(app / "Game.Business.dll"),
                checks=digest(work / "checks.json"), counts=counts, actions=digest(work / "routes.json"),
                cases=len(checks["cases"]), frames=sum(case["frames"] for case in checks["cases"]),
                peak=max(case["peak"] for case in checks["cases"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "preview", "pack", "presentation", "effects", "out"):
        parser.add_argument("--" + key, type=lambda path: Path(path).resolve(), required=True)
    parser.add_argument("--effects-pin", required=True)
    args = parser.parse_args()
    require(all(not args.out.is_relative_to(path) for path in
                (ROOT, args.preview, args.pack, args.dotnet.parent, args.presentation, args.effects.parent)),
            "use fresh external output")
    args.out.mkdir(parents=True)
    sources = snapshot()
    save(args.out / "inputs.json", dict(sources=sources, argv=sys.orig_argv))
    oracle = runpy.run_path(str(ORACLE))["table"]("starfall")
    plans = [oracle["plan"](route, pause=True) for route in (*oracle["routes"](), "midpoint")]
    runs = {kind: profile(args, kind, plans) for kind in ("preview", "pack")}
    require(runs["preview"]["checks"] == runs["pack"]["checks"], "command digest or result mismatch")
    require(snapshot() == sources, "source changed during check")
    result = dict(ok=True, mode="CPU", window=False, inputs=digest(args.out / "inputs.json"), runs=runs)
    save(args.out / "result.json", result)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
