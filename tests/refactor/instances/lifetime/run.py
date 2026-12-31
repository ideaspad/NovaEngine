"""RFSCENE-02. Check ownership, asynchronous publication and shared revision lifetimes."""

import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess

if __package__:
    from . import build, resources
else:
    import build
    import resources


HERE = Path(__file__).resolve().parent
ROOMS = HERE.parent
ROOT = ROOMS.parents[2]
digest, inventory = build.rooms.digest, build.rooms.inventory


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def inputs():
    files = [HERE / name for name in (*build.SOURCES, "build.py", "resources.py", "run.py")]
    files.extend(ROOMS / name for name in ("build.py", "fixture.py", "Rooms.csproj", "Program.cs",
                                           "Devices.cs", "Bindings.cs", "Failures.cs"))
    files.extend(ROOT / "sdk/scene" / name for name in ("Nova.Scene.cs", "Nova.Transform.cs",
                                                         "assets/Nova.SceneAssets.cs", "assets/Nova.Preview.cs"))
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def write(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        print(json.dumps(data, sort_keys=True, indent=2), file=stream)


def play(out, dotnet, game, projects, label):
    temp = out / label
    temp.mkdir()
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "SYSTEMDRIVE")}
    env.update(TEMP=str(temp), TMP=str(temp), USERPROFILE=str(temp), DOTNET_CLI_HOME=str(temp),
               PATH=str(Path(env["SYSTEMROOT"]) / "System32"), DOTNET_ROOT=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    command = [str(dotnet), str(game), str(projects)]
    with (temp / "stdout.log").open("xb") as stdout, (temp / "stderr.log").open("xb") as stderr:
        result = subprocess.run(command, cwd=game.parent, env=env, stdout=stdout, stderr=stderr,
                                timeout=60, check=False)
    output = (temp / "stdout.log").read_text("utf-8").splitlines()
    error = (temp / "stderr.log").read_text("utf-8", errors="replace")
    record = {"command": command, "exit": result.returncode, "output": output, "error": error}
    write(temp / "run.json", record)
    if label == "same-image":
        require(result.returncode == 1 and "Expected two source revisions" in error and len(output) == 2,
                f"expected rejection of duplicated image data, see {temp}")
    else:
        require(not result.returncode and not error and output == [
            "Ownership destroy=1 unload=1 inputs=2",
            "AsyncFaults orders=3 cancellation=verified cleanup=drained",
            "Readers revisions=2 mounts=3 shared=3 cancelled=3 late=3 reentrant=2 returned=10"],
            f"unexpected lifetime result, see {temp}")
    print(label, result.returncode, *output, sep="\n")
    return record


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
    game, types = build.build(package, dotnet, exporter)
    receipt = digest(package / "build.json")
    files = inventory(game.parent)
    projects = out / "projects"
    for variant in ("red", "blue"):
        resources.make_project(projects / variant, types, variant)
    red, blue = (inventory(projects / name) for name in ("red", "blue"))
    image = "assets/lamp.png"
    require(red.keys() == blue.keys() and [p for p in red if red[p] != blue[p]] == [image],
            "the lamp texture must be the only difference")

    # A separate, deliberately incorrect input prevents a stale red read from
    # satisfying both revisions. Keep it next to the original two projects.
    same = out / "same"
    shutil.copytree(projects, same)
    shutil.copyfile(same / "red" / image, same / "blue" / image)
    sources = inventory(projects)
    control = inventory(same)
    runs = {}
    for label, directory in (("first", projects), ("same-image", same), ("retry", projects)):
        runs[label] = play(out, dotnet, game, directory, label)
        require(inventory(projects) == sources and inventory(same) == control and inventory(game.parent) == files,
                f"{label} changed inputs or deployment")
    require(inputs() == pins and receipt == digest(package / "build.json"), "inputs changed during run")
    write(out / "summary.json", dict(test="TEST-011-07", step="RFSCENE-02", host=platform.platform(),
                                      python=platform.python_version(), inputs=pins, build=receipt, files=files,
                                      projects=sources, control=control, runs=runs))
    print("RFSCENE-02", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
