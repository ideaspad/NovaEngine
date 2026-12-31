"""RFSCENE-01. Run a precompiled external game against checked Scene and Prefab projects."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess

if __package__:
    from . import build, fixture
else:
    import build
    import fixture


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
FILES = ("Rooms.dll", "Rooms.runtimeconfig.json", "Rooms.deps.json", "Game.Types.dll",
         "Nova.Language.dll", "Nova.Scene.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll")


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*")) if p.is_file()}


def inputs():
    files = [HERE / name for name in ("run.py", "build.py", "fixture.py", "Rooms.csproj",
                                      "Program.cs", "Devices.cs", "Bindings.cs", "Failures.cs")]
    scene = ROOT / "sdk/scene"
    files.extend(scene / name for name in ("Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs", "install.py",
                                           "assets/Nova.SceneAssets.cs", "assets/Nova.Preview.cs", "assets/Nova.SceneAssets.props",
                                           "assets/install.py"))
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def write(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        print(json.dumps(data, sort_keys=True, indent=2), file=stream)


def exercise(out, dotnet, assembly, types):
    game, temp = out / "game", out / "temp"
    game.mkdir()
    temp.mkdir()
    for name in FILES:
        shutil.copyfile(assembly.with_name(name), game / name)
    runtime = inventory(game)
    require(runtime == {name: digest(assembly.with_name(name)) for name in FILES}, "deployment changed")
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "SYSTEMDRIVE")}
    env.update(TEMP=str(temp), TMP=str(temp), USERPROFILE=str(temp), DOTNET_CLI_HOME=str(temp),
               PATH=str(Path(env["SYSTEMROOT"]) / "System32"), DOTNET_ROOT=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    projects, runs = out / "projects", {}

    def play(label, source, error=None):
        pins = inventory(source)
        command = [str(dotnet), str(game / "Rooms.dll"), str(source)]
        result = subprocess.run(command, cwd=game, env=env, capture_output=True, timeout=90, check=False)
        (out / (label + ".stdout")).write_bytes(result.stdout)
        (out / (label + ".stderr")).write_bytes(result.stderr)
        output = result.stdout.decode("utf-8").splitlines()
        detail = result.stderr.decode("utf-8", errors="replace")
        runs[label] = {"command": command, "exit": result.returncode, "project": pins, "output": output,
                       "diagnostic": detail}
        write(out / (label + ".json"), runs[label])
        require(inventory(source) == pins and inventory(game) == runtime, f"{label}: modified inputs")
        if error:
            require(result.returncode == 1 and error in detail and not output,
                    f"{label}: expected {error} before publication, got {output} {detail}")
        else:
            require(result.returncode == 0 and not detail and len(output) == 2, f"{label}: {output} {detail}")
            match = re.fullmatch(r"Rooms main=(\d+) additive=(\d+) replacement=(\d+) preview=(\d+)", output[0])
            require(match and len(set(match.groups()[:3])) == 3 and "0" not in match.groups()
                    and output[1] == "Failures routes=3 rejected=12 recovered=3 publishedErrors=4",
                    f"{label}: unexpected observations {output}")
        print(label, error or output, flush=True)

    for label, error in (("normal", None), ("reordered", None), ("missing_target", "missing_door"),
                         ("unknown_node", "missing_node")):
        source = projects / label
        fixture.make_project(source, types, variant=label)
        play(label, source, error)
        if error:
            # Repair just the faulty asset in the same project, keeping the failed bytes as evidence.
            normal = projects / "normal"
            changed = [p for p, sha in inventory(source).items() if digest(normal / p) != sha]
            require(len(changed) == 1, f"{label} must change a single asset")
            target = source / changed[0]
            shutil.copyfile(target, out / (label + ".rejected.json"))
            shutil.copyfile(normal / changed[0], target)
            require(inventory(source) == inventory(normal), "source repair incomplete")
            play(label + "-repaired", source)
    return runtime, runs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True, help=".NET 10 SDK host")
    parser.add_argument("--exporter-dotnet", type=Path, default=shutil.which("dotnet"), help=".NET 11 SDK host")
    args = parser.parse_args()
    if not args.exporter_dotnet:
        parser.error("provide the .NET 11 SDK executable with --exporter-dotnet")
    out = args.out.resolve()
    dotnet, exporter = args.dotnet.resolve(strict=True), args.exporter_dotnet.resolve(strict=True)
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, dotnet.parent, exporter.parent)):
        parser.error("use a fresh directory outside the checkout and both SDKs")
    pins = inputs()
    out.mkdir(parents=True)
    write(out / "inputs.json", pins)
    package = out / "package"
    assembly, types = build.build(package, dotnet, exporter)
    record, catalog = digest(package / "build.json"), digest(types)
    files, runs = exercise(out, dotnet, assembly, types)
    current = inputs()
    changed = [p for p, sha in pins.items() if current[p] != sha]
    require(not changed, f"inputs changed during integration: {changed}")
    require(record == digest(package / "build.json") and catalog == digest(types), "changed build or catalog")
    report = {"step": "RFSCENE-01", "test": "TEST-011-07", "platform": platform.platform(),
              "python": platform.python_version(), "inputs": pins, "build": record, "types": catalog,
              "game": files, "runs": runs}
    write(out / "summary.json", report)
    print("RFSCENE-01", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
