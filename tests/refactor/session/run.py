"""Build ordinary Circuit development copies and exercise the managed CPU session."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import time
import traceback
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BRIDGE = ROOT / "engine/bridges/dev_session"
GAME = ROOT / "samples/library/Circuit"
FIXTURES = HERE.parent / "fixtures"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def command(out, label, *args, cwd=None):
    argv = list(map(str, args))
    start = time.perf_counter_ns()
    print(label, flush=True)
    with (out / f"{label}.log").open("xb") as stdout, (out / f"{label}.err").open("xb") as stderr:
        result = subprocess.run(argv, cwd=cwd or out, stdout=stdout, stderr=stderr, timeout=240)
    with (out / "commands.jsonl").open("a", encoding="utf-8") as log:
        print(json.dumps(dict(argv=argv, cwd=str(cwd or out), label=label, exit=result.returncode,
                              wallNs=time.perf_counter_ns() - start)), file=log)
    if result.returncode:
        raise RuntimeError(f"See {out / label}.log and {label}.err")
    return (out / f"{label}.log").read_bytes()


def replace_once(path, before, after):
    raw = path.read_bytes()
    if raw.count(before) != 1:
        raise ValueError(f"Expected one opt-in point in {path}")
    path.write_bytes(raw.replace(before, after))


def assemble(folder, sources, candidate):
    folder.mkdir(parents=True)
    for path, expected in sources.items():
        target = folder / path.name
        shutil.copyfile(path, target)
        if digest(target) != expected:
            raise ValueError(f"Input changed: {path}")
    # The sole edit to Board enables compile-time project access, without reflection.
    replace_once(folder / "Game.cs", b"internal sealed class Board : Game2D",
                 b"internal sealed partial class Board : Game2D")
    if candidate is not None:
        path = folder / "Puzzle.cs"
        if candidate["path"] != path.name:
            raise ValueError("Unexpected candidate path")
        replace_once(path, candidate["before"].encode("ascii"), candidate["after"].encode("ascii"))
        if digest(path) != candidate["sha256"]:
            raise ValueError("Different candidate puzzle")
    return {p.name: digest(p) for p in sorted(folder.iterdir())}


def build(args, out, report):
    sdk = args.sdk.resolve(strict=True)
    raw = (sdk.parent / "sdk.json").read_bytes()
    if hashlib.sha256(raw).hexdigest() != args.sdk_pin:
        raise ValueError("Wrong installed SDK manifest")
    manifest = json.loads(raw)
    dotnet = args.dotnet.resolve(strict=True)
    tmp = out / "temp"
    tmp.mkdir()
    os.environ.update(TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp), DOTNET_ROOT=str(dotnet.parent),
                      DOTNET_CLI_HOME=str(tmp), DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                      DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                      DOTNET_NOLOGO="1", NUGET_PACKAGES=str(tmp / "packages"))
    command(out, "dotnet", dotnet, "--info")
    report["commit"] = command(out, "head", "git", "rev-parse", "HEAD", cwd=ROOT).decode().strip()
    command(out, "status", "git", "status", "--short", "--untracked-files=all", "--", ".", cwd=ROOT)
    report["sdk"] = args.sdk_pin
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    # Only source hashes and the single edit enter the build. No expected state is deployed.
    main = json.loads((FIXTURES / "circuit.json").read_bytes())
    patch = json.loads((FIXTURES / "circuit-b.json").read_bytes())["patch"]
    host_files = (BRIDGE / "ManagedFrame.cs", BRIDGE / "ManagedSession.cs",
                  HERE / "CircuitSession.cs", HERE / "SessionGame.csproj")
    sources = {path: digest(path) for path in host_files}
    for name in ("Game.cs", "Puzzle.cs", "Controls.cs"):
        sources[GAME / name] = main["sourceSha256"][name]
    verification = (HERE / "run.py", HERE / "test_session.py", FIXTURES / "circuit.json", FIXTURES / "circuit-b.json")
    pins = {**sources, **{p: digest(p) for p in verification}}
    report["inputs"] = {p.relative_to(ROOT).as_posix(): pin for p, pin in pins.items()}
    for stem in ("Game", "Language", "Language.g", "Spatial", "UI", "Vfx"):
        relative = f"language/share/NovaLanguage/Nova.{stem}.cs"
        sources[sdk / relative] = manifest[relative]
    options = ["--configuration", "Release", "--disable-build-servers", f"-p:RestoreConfigFile={config}",
               "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
               "-p:ImportDirectoryBuildTargets=false"]
    # Check only the adapter's compile guard. Final shipping packages have separate gates.
    mixed = out / "mixed"
    assemble(mixed / "src", sources, None)
    try:
        command(out, "mixed", dotnet, "build", mixed / "src/SessionGame.csproj", *options,
                "--output", mixed / "app", "-p:DefineConstants=NOVA_DEV_SESSION%3BNOVA_SHIPPING")
    except RuntimeError:
        errors = (out / "mixed.log").read_bytes()
        if not all(any(name in line and b"CS1029" in line for line in errors.splitlines())
                   for name in (b"ManagedSession.cs", b"ManagedFrame.cs")):
            raise
    else:
        raise ValueError("The development adapter accepted a shipping build")
    report["mixedProfileRejected"] = True
    projects = report["projects"] = {}
    for name in ("original", "moved", "missing", "observation"):
        folder = out / name / "src"
        files = assemble(folder, sources, patch if name == "moved" else None)
        if projects:
            changed = [key for key in files if projects["original"]["sources"][key] != files[key]]
            if changed != (["Puzzle.cs"] if name == "moved" else []):
                raise ValueError(f"Unexpected source changes in {name}: {changed}")
        app = folder.parent / "app"
        command(out, name, dotnet, "build", folder / "SessionGame.csproj", *options,
                "--output", app, f"-p:WithoutBusiness={str(name == 'missing').lower()}",
                f"-p:FailOnce={str(name == 'observation').lower()}")
        projects[name] = dict(sources=files, assembly=digest(app / "SessionGame.dll"),
                              files={p.name: digest(p) for p in app.iterdir() if p.is_file()})
    command(out, "exercise", sys.executable, "-B", "-X", "utf8", HERE / "test_session.py",
            "--dotnet", dotnet, "--runs", out, "--out", out / "receipts")
    report["exercise"] = json.loads((out / "receipts/summary.json").read_bytes())
    if any(digest(p) != pin for p, pin in pins.items()):
        raise ValueError("Source changed during run")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    if out.exists() or out.is_relative_to(ROOT):
        parser.error("Use a new output directory outside the repository")
    out.mkdir(parents=True)
    report = dict(task="RFOBS-01", scope="managed CPU", run=str(uuid.uuid4()), status="failed",
                  environment=platform.platform(), python=sys.version, argv=sys.orig_argv,
                  unverified=["physical input", "device hit", "native callbacks", "pixels", "presentation"])
    started = time.perf_counter_ns()
    try:
        build(args, out, report)
        report["status"] = "passed"
    except Exception:
        report["failure"] = traceback.format_exc()
        raise
    finally:
        report["wallNs"] = time.perf_counter_ns() - started
        (out / "report.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", "utf-8")
        print(out / "report.json", report["status"])


if __name__ == "__main__":
    main()
