"""Exercise source refresh and failure isolation against the installed .NET 10 reader."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
REF = ROOT / "tests/refactor"
sys.path[:0] = [str(REF / "data"), str(REF / "load")]
try:
    import card_fixture
    import prepare
finally:
    del sys.path[:2]


def run(dotnet: Path, types: Path, out: Path) -> None:
    dotnet, types, out = dotnet.resolve(strict=True), types.resolve(strict=True), out.resolve()
    if out.exists() or any(out.is_relative_to(base) for base in (ROOT, dotnet.parent, types.parent)):
        raise ValueError("use a new external output directory")
    bindings = types.with_name("Nova.Types.g.cs")
    if prepare.digest(bindings) != prepare.BINDINGS:
        raise ValueError("expected RFTYPE-03 full declarations")
    tmp, src, project = (out / name for name in ("tmp", "src", "project"))
    tmp.mkdir(parents=True)
    src.mkdir()
    card_fixture.make_project(project, types)
    env = prepare._environment(dotnet, tmp)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    commands = []

    def invoke(name, *args):
        argv = list(map(str, args))
        commands.append(argv)
        result = subprocess.run(argv, cwd=src, env=env, timeout=100, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        if result.returncode:
            raise RuntimeError(f"{name} failed, see {out / (name + '.log')}")
        return result.stdout.decode("utf-8-sig").strip()

    version = invoke("version", dotnet, "--version")
    if not version.startswith("10."):
        raise ValueError("expected .NET 10 SDK")
    prefix = out / "reader"
    invoke("install", sys.executable, "-B", ROOT / "engine/asset/preview/install.py", "--prefix", prefix)
    package = prefix / "share/NovaAssets"
    for path in (bindings, HERE / "Probe.csproj", HERE / "Program.cs",
                 REF / "types/Health.cs", REF / "types/Sprite.cs"):
        shutil.copyfile(path, src / path.name)
    inputs = {path.relative_to(out).as_posix(): prepare.digest(path)
              for base in (src, package, project) for path in base.rglob("*") if path.is_file()}
    invoke("build", dotnet, "build", "Probe.csproj", "-c", "Release", "--disable-build-servers",
           "-m:1", "-p:UseSharedCompilation=false", f"-p:NovaAssetsDir={package.as_posix()}",
           f"-p:RestoreConfigFile={out / 'NuGet.Config'}")
    app = src / "bin/Release/net10.0/Probe.dll"
    rows = json.loads(invoke("probe", dotnet, app, project))
    result = dict(sdk=version, commands=commands, inputs=inputs, probe=prepare.digest(app), cases=rows)
    raw = json.dumps(result, indent=2, sort_keys=True, ensure_ascii=False).encode()
    (out / "summary.json").write_bytes(raw)
    print("PLEDIT-03 incremental C#", len(rows), sha256(raw).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types"):
        parser.add_argument("--" + name, type=Path, required=True)
    run(**vars(parser.parse_args()))
