"""Build and run the public PaintFrame checks against one pinned RFFX-03 installation."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "load"))
try:
    from prepare import _environment, digest
finally:
    sys.path.pop(0)

LIBS = ("Game.Types.dll", "Nova.Assets.dll", "Nova.Ui.dll", "Nova.Effects.dll", "Nova.Composition.dll")


def run(prepared: Path, pin: str, dotnet: Path, out: Path):
    prepared, dotnet, out = prepared.resolve(strict=True), dotnet.resolve(strict=True), out.resolve()
    if os.path.lexists(out) or any(out.is_relative_to(root) for root in (HERE.parents[4], prepared, dotnet.parent)):
        raise ValueError("expected a new external output directory")
    manifest = prepared / "prepared.json"
    if digest(manifest) != pin:
        raise ValueError("wrong prepared.json pin")
    info = json.loads(manifest.read_bytes())
    if info["task"] != "RFFX-03" or digest(dotnet) != info["dotnet"]:
        raise ValueError("wrong package or .NET host")
    plain = prepared / "runtime/plain"
    refs, app, tmp = out / "refs", out / "app", out / "tmp"
    libs = {name: info["apps"]["plain"][name] for name in LIBS}
    inputs = {name: digest(HERE / name) for name in ("Program.cs", "Scratch.csproj", "run.py")}

    def check(directory):
        if any(digest(directory / name) != value for name, value in libs.items()):
            raise ValueError("installed assembly mismatch")

    check(plain)
    out.mkdir(parents=True)
    refs.mkdir()
    tmp.mkdir()
    for name in libs:
        shutil.copyfile(plain / name, refs / name)
    for name in ("Program.cs", "Scratch.csproj"):
        shutil.copyfile(HERE / name, out / name)
        if digest(out / name) != inputs[name]:
            raise ValueError("consumer source changed during copy")
    check(refs)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    env = _environment(dotnet, tmp)

    def execute(log, *args):
        result = subprocess.run([str(dotnet), *args], cwd=out, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=120)
        (out / log).write_bytes(result.stdout)
        result.check_returncode()
        return result.stdout.decode("utf-8").strip()

    execute("build.log", "build", "Scratch.csproj", "-c", "Release", "-o", "app", "--disable-build-servers",
            "-m:1", "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", "--configfile", "NuGet.Config")
    check(app)
    result = execute("run.log", "app/Scratch.dll")
    if result != "verified=21 max=16385 rejected=1 nested=1 parallel=2":
        raise ValueError("unexpected result")
    check(app)
    check(plain)
    if digest(manifest) != pin or any(digest(HERE / n) != v for n, v in inputs.items()):
        raise ValueError("inputs changed")
    summary = dict(task="RFFX-02-REUSE-TEST", prepared=pin, dotnet=info["dotnet"], inputs=inputs,
                   libraries=libs, consumer=digest(app / "Scratch.dll"), result=result)
    path = out / "summary.json"
    path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return dict(summary=str(path), pin=digest(path), result=result)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ("prepared", "dotnet", "out"):
        cli.add_argument("--" + name, required=True, type=Path)
    cli.add_argument("--pin", required=True)
    print(json.dumps(run(**vars(cli.parse_args()))))
