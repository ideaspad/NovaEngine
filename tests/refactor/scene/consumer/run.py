"""RFSDK-03. Replay one installed Direct host with three separately compiled C# clients."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

if __package__:
    from . import build, host, pixels
else:
    import build
    import host
    import pixels


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SCENE = ROOT / "sdk/scene"
APP = ("Game.cs", "Actors.cs", "Entry.cs", "Managed.csproj")
PACKAGE = ("Nova.Scene.cs", "Nova.Transform.cs", "Nova.Scene.props")
MODES = ("batch", "components", "mixed")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*")) if p.is_file()}


def write(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        print(json.dumps(data, sort_keys=True, indent=2), file=stream)


def inputs():
    files = [HERE / f for f in (*APP, "run.py", "build.py", "host.py", "pixels.py")]
    files += [SCENE / f for f in (*PACKAGE, "install.py")]
    files.append(ROOT / "tests/refactor/native/compare/metrics.py")
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def prepare(work, args):
    pins = inputs()
    run, native = host.prepare(work, args.vs_root, args.dxc)
    app = work / "consumer"
    app.mkdir()
    for name in APP:
        shutil.copyfile(HERE / name, app / name)
    prefix = work / "scene"
    run("scene-install", sys.executable, "-B", SCENE / "install.py", "--prefix", prefix)
    moved = work / "moved scene"
    prefix.rename(moved)
    scene = moved / "share/NovaScene"
    require(inventory(scene) == {f: pins[f"sdk/scene/{f}"] for f in PACKAGE}, "changed scene SDK")
    games = build.build(run, app, scene)
    require(set(games) == set(MODES), "missing consumer")
    runtime = json.loads((work / "runtime.json").read_bytes())
    for mode, (fxr, config, dll) in games.items():
        directory = work / "variants-bin" / mode
        require(Path(fxr) == Path(runtime["hostfxr"]) and Path(config) == directory / "Managed.runtimeconfig.json"
                and Path(dll) == directory / "Managed.dll", f"{mode}: unexpected managed output")
    manifest = {"test": "TEST-011-06", "step": "RFSDK-03", "executed": False, "native": native,
                "inputs": pins, "managed": digest(work / "variants-build.json"),
                "variants": inventory(work / "variants-bin"), "commands": digest(work / "commands.jsonl"),
                "logs": inventory(work / "logs")}
    verify(work, manifest)
    write(work / "build.json", manifest)
    return digest(work / "build.json")


def verify(work, manifest):
    host.verify(work, manifest["native"])
    require(inputs() == manifest["inputs"], "consumer inputs changed")
    for name in APP:
        require(digest(work / "consumer" / name) == digest(HERE / name), f"staged {name} differs")
    scene = work / "moved scene/share/NovaScene"
    require(inventory(scene) == {f: digest(SCENE / f) for f in PACKAGE}, "installed scene files changed")
    require(digest(work / "variants-build.json") == manifest["managed"] and
            inventory(work / "variants-bin") == manifest["variants"], "managed binaries changed")
    require(digest(work / "commands.jsonl") == manifest["commands"] and
            inventory(work / "logs") == manifest["logs"], "build record changed")
    return json.loads((work / "runtime.json").read_bytes())


def exercise(work, expected):
    frozen = work / "build.json"
    require(digest(frozen) == expected, "different build manifest")
    report = json.loads(frozen.read_bytes())
    runtime = verify(work, report)
    pins = report["native"]["pins"]
    run = work / "replay"
    run.mkdir()
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "SYSTEMDRIVE")}
    env.update(TEMP=str(work / "temp"), TMP=str(work / "temp"), USERPROFILE=str(work / "temp"),
               PATH=str(Path(env["SYSTEMROOT"]) / "System32"), DOTNET_ROOT=str(Path(runtime["dotnet"]).parent))
    logs, receipts = {}, {}
    for count, order in ((3, MODES), (128, reversed(MODES))):
        for mode in order:
            name = f"{mode}-{count}"
            exe = work / "direct/compare.exe"
            app = work / "variants-bin" / mode
            require(digest(exe) == report["native"]["direct"]["binary"], f"{name}: Direct host changed")
            image = name + ".rgba"
            require(not (work / image).exists(), f"stale image {image}")
            args = [str(exe), "direct", str(count), pins["compatibility"], pins["delivery"], image,
                    runtime["hostfxr"], str(app / "Managed.runtimeconfig.json"), str(app / "Managed.dll")]
            with (run / (name + ".log")).open("xb") as stream:
                result = subprocess.run(args, cwd=work, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                        timeout=120, check=False)
            write(run / (name + ".json"), {"argv": args, "cwd": str(work), "exit": result.returncode})
            require(not result.returncode, f"{name} failed, see {run / (name + '.log')}")
            output = (run / (name + ".log")).read_text(encoding="utf-8")
            lines = [line for line in output.splitlines() if line.startswith("consumer ")]
            components = {"batch": 0, "components": count, "mixed": 1}[mode]
            require(lines == [f"consumer mode={mode} count={count} components={components} frames=140"],
                    f"{name}: missing managed stop or wrong submission mode")
            logs[name], receipts[name] = output, lines[0]
            print(lines[0], flush=True)

    comparison = pixels.check(work, logs)
    verify(work, report)
    require(digest(frozen) == expected, "build manifest changed during playback")
    report.update(executed=True, build=expected, consumers=receipts, comparison=comparison, replay=inventory(run))
    write(work / "summary.json", report)
    print("RFSDK-03 verified", digest(work / "summary.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    phases = parser.add_mutually_exclusive_group()
    phases.add_argument("--build-only", action="store_true")
    phases.add_argument("--replay", metavar="BUILD_SHA256", help="use an unplayed --build-only output")
    args = parser.parse_args()
    work = args.out.resolve()
    if work.is_relative_to(ROOT):
        parser.error("use an output directory outside the checkout")
    if args.replay:
        if args.vs_root or args.dxc:
            parser.error("replay uses the frozen build, omit --vs-root and --dxc")
        exercise(work, args.replay.lower())
    else:
        if work.exists():
            parser.error("use a new output directory")
        work.mkdir(parents=True)
        frozen = prepare(work, args)
        print("RFSDK-03 build", frozen, flush=True)
        if not args.build_only:
            exercise(work, frozen)


if __name__ == "__main__":
    main()
