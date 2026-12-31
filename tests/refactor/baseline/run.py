"""RFBASE-01. From the repository root, with .NET 10 x64 and VS Build Tools installed:

python -B tests/refactor/baseline/run.py --dotnet <dotnet.exe> --out <fresh-outside-repo>

Reserve Windows GPU and CoreCLR before running. Default checks suspended
startup and the deployed model. --dedicated-desktop posts WM_ACTIVATE to the
off-screen window and can take foreground focus. Use only on an idle test
station. --replay <run> --pin <report SHA-256> performs no launch or build.
"""
import argparse
from hashlib import file_digest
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

ROOT = Path(__file__).resolve().parents[3]
FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/circuit.json"
TARGET = "windows"
PROFILE = "development"


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def save(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def snapshot(out, fixture):
    """Copy production inputs and the SDK producer. No repository paths are renamed."""
    src = out / "src"
    paths = ["cmake", "engine", "sdk/csharp", "tools", "templates/library", "shells/windows_dx12/library",
             "samples/library/Circuit", "samples/library/CircuitArt", "samples/library/cook_game.py",
             "tests/library/platform/build_desktop_sdk.py", "tests/library/platform/windows_sdk.cmake",
             "tests/library/circuit", "tests/library/platform/windows"]
    names = subprocess.check_output(["git", "ls-files", "--cached", "--others", "--exclude-standard",
                                     "-z", "--", *paths], cwd=ROOT).decode().split("\0")
    files = {}
    for name in sorted(filter(None, names)):
        origin = ROOT / name
        if not origin.resolve(strict=True).is_relative_to(ROOT) or origin.is_symlink():
            raise ValueError(f"Unexpected source link {name}")
        dest = src / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(origin, dest)
        files[name] = digest(dest)
    if any(digest(ROOT / name) != pin for name, pin in files.items()):
        raise ValueError("Source changed during snapshot")
    save(out / "source.json", files)
    for name, pin in fixture["sourceSha256"].items():
        folder = "CircuitArt" if name == "textures.json" else "Circuit"
        if files[f"samples/library/{folder}/{name}"] != pin:
            raise ValueError(f"Changed Circuit input: {name}")
    return src


def setup(out, dotnet):
    """Use the installed x64 tools, keeping writable state local to this run."""
    temp = out / "tmp"
    temp.mkdir()
    os.environ.update(TEMP=str(temp), TMP=str(temp), PYTHONDONTWRITEBYTECODE="1",
                      DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(temp),
                      DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                      DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", VSLANG="1033")
    if not shutil.which("cl.exe"):
        finder = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        vs = subprocess.check_output([finder, "-latest", "-products", "*", "-requires",
                                      "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property",
                                      "installationPath", "-utf8"]).decode("utf-8-sig").strip()
        batch = (Path(vs) / "VC/Auxiliary/Build/vcvars64.bat").resolve(strict=True)
        # cmd.exe discards an inherited PATH above its 8191-character limit.
        system = Path(os.environ["SystemRoot"])
        search = [system / "System32", system, system / "System32/Wbem", system / "System32/WindowsPowerShell/v1.0",
                  Path(sys.executable).parent, dotnet.parent]
        search += [Path(tool).parent for name in ("git", "cmake", "ninja")
                   if (tool := shutil.which(name + ".exe"))]
        os.environ["PATH"] = os.pathsep.join(dict.fromkeys(map(str, search)))
        # Import the child shell's environment in memory only. Never log a full environment.
        # Keep vcvars' own FOR/F commands in their native encoding.
        env = subprocess.check_output([os.environ["COMSPEC"], "/d", "/c", "call", str(batch), ">nul",
                                       "&&", os.environ["COMSPEC"], "/d", "/u", "/c", "set"]).decode("utf-16-le")
        for line in env.splitlines():
            name, sep, value = line.partition("=")
            if sep and value and name.upper() in {
                "PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSINSTALLDIR", "VCINSTALLDIR",
                "WINDOWSSDKDIR", "WINDOWSSDKVERSION", "UNIVERSALCRTSDKDIR", "UCRTVERSION",
                "VSINSTALLDIR", "VSCMD_ARG_TGT_ARCH", "VSCMD_ARG_HOST_ARCH", "VISUALSTUDIOVERSION"
            }:
                os.environ[name] = value
    packs = dotnet.parent / "packs/Microsoft.NETCore.App.Host.win-x64"
    versions = [p.name for p in packs.glob("10.0.*") if p.name[5:].isdigit()]
    if not versions:
        raise ValueError("Supply --dotnet from a .NET 10 x64 SDK with hostfxr headers")
    version = max(versions, key=lambda v: int(v.split(".")[-1]))
    return (packs / version / "runtimes/win-x64/native").resolve(strict=True)


def command(out, label, *args, cwd=None):
    argv = list(map(str, args))
    print(label, flush=True)
    started = time.perf_counter_ns()
    log = out / f"{label}.log"
    error = out / f"{label}.err"
    with log.open("xb") as stdout, error.open("xb") as stderr:
        result = subprocess.run(argv, cwd=cwd or out, stdout=stdout, stderr=stderr, timeout=1800)
    entry = dict(argv=argv, cwd=str(cwd or out), exit=result.returncode, label=label,
                 wallNs=time.perf_counter_ns() - started, stdout=log.name, stderr=error.name)
    with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
        print(json.dumps(entry), file=stream)
    if result.returncode:
        raise RuntimeError(f"{label} returned {result.returncode}. See {error} and {log}")
    return log.read_bytes()


def build(out, fixture, dotnet, jobs, report):
    hostfxr = setup(out, dotnet)
    tools = {name: shutil.which(name + ".exe") for name in ("cmake", "ninja", "cl", "link", "dumpbin", "dxc")}
    report.update(python=sys.version, system=platform.platform(), processor=platform.processor(),
                  dotnet=str(dotnet), hostfxr=str(hostfxr), tools=tools)
    command(out, "dotnet", dotnet, "--info")
    command(out, "cmake", "cmake", "--version")
    command(out, "ninja", "ninja", "--version")
    report["commit"] = command(out, "head", "git", "rev-parse", "HEAD", cwd=ROOT).decode().strip()
    command(out, "status", "git", "status", "--short", "--untracked-files=all", "--", ".", cwd=ROOT)
    src = snapshot(out, fixture)
    report["sourceManifest"] = digest(out / "source.json")
    # nova_platform.py imports the nova_builder package beside the driver.
    py = (sys.executable, "-E", "-s", "-B", "-X", "utf8")
    sdk = out / "windows/sdk"
    producer = src / "tests/library/platform/build_desktop_sdk.py"
    info = json.loads(command(out, "sdk", *py, producer, "--target", TARGET, "--no-halo",
                              "--hostfxr", hostfxr, "--out", sdk.parent, "--jobs", jobs))
    samples = src / "samples/library"
    content = out / "content"
    command(out, "cook", *py, samples / "cook_game.py", "--target", TARGET, "--profile", PROFILE,
            "--manifest", samples / "CircuitArt/textures.json", "--out", content)
    pair = content / TARGET / PROFILE
    pin = json.loads((pair / "pins.json").read_bytes())["p"]
    kit = out / "kit"
    export = json.loads(command(out, "export", *py, src / "tools/project_builder/nova_platform.py",
                               "export", "--target", TARGET, "--sdk", sdk, "--sdk-pin", info["sdk"], "--out", kit))
    # Assemble only ordinary project files and installed public SDK sources.
    game = out / "game"
    game.mkdir()
    for name in ("Game.cs", "Controls.cs", "Puzzle.cs"):
        shutil.copyfile(samples / "Circuit" / name, game / name)
    language = kit / "sdk/language/share/NovaLanguage"
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Spatial.cs", "Nova.Vfx.cs"):
        shutil.copyfile(language / name, game / name)
    shutil.copyfile(language / "Nova.Game.cpp", game / "project.cpp")
    shutil.copyfile(content / "project.h", game / "project.h")
    package = out / "package"
    driver = kit / "nova_platform.py"
    result = json.loads(command(out, "build", *py, driver, "build", "--kit-pin", export["kit"],
                                "--language", "managed", "--profile", PROFILE, "--project", game,
                                "--base", pair / "p", "--base-pin", pin, "--dotnet", dotnet,
                                "--out", package, "--jobs", jobs))
    command(out, "verify", *py, driver, "verify", "--package", package, "--pin", result["receipt"])
    receipt = json.loads((package / "receipt.json").read_bytes())
    app = package / "app"
    report.update(sdk=info, kit=export, build=result, content=receipt["content"], runtime=receipt["runtime"],
                  hostSha256=digest(app / "NovaGame.exe"), gameSha256=digest(app / "Game.dll"),
                  appBytes=sum((app / name).stat().st_size for name in receipt["files"]))
    return receipt


def check_deployment(app, receipt, missing_game=False):
    expected = dict(receipt["files"])
    if missing_game:
        del expected["Game.dll"]
    files = {p.relative_to(app).as_posix(): digest(p) for p in app.rglob("*") if p.is_file()}
    if files != expected:
        raise ValueError(f"Unexpected deployment files in {app}")


def model(out, dotnet, assembly, pin):
    folder = out / "model"
    folder.mkdir()
    for name in ("Model.csproj", "Model.cs"):
        shutil.copyfile(Path(__file__).with_name(name), folder / name)
    config = folder / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    command(out, "model-build", dotnet, "build", folder / "Model.csproj", "--disable-build-servers",
            "--configuration", "Release", "--output", folder / "bin", "-p:UseSharedCompilation=false",
            "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
            f"-p:RestoreConfigFile={config}", f"-p:RestorePackagesPath={folder / 'packages'}")
    data = command(out, "model-run", dotnet, folder / "bin/Model.dll", assembly, pin)
    rows = [json.loads(line) for line in data.splitlines()]
    if [x["phase"] for x in rows] != ["start", "rejected-diagonal", "right", "reset"] or any(
            x["sha256"] != pin for x in rows):
        raise ValueError("Incomplete model check")
    return rows


def exercise(out, receipt, keys, report):
    from windows import launch
    app = out / "package/app"
    check_deployment(app, receipt)
    runs = report["runs"] = {}
    runs["control"] = launch(app, out, "control", receipt, keys)
    tests = out / "src/tests"
    detached = out / "detached-tests"
    if not (tests / "library/circuit").is_dir() or tests.resolve() != tests:
        raise ValueError("Missing or redirected test tree")
    tests.rename(detached)
    if tests.exists() or not (detached / "library/platform/build_desktop_sdk.py").is_file():
        raise ValueError("Failed to detach producer and dedicated tests")
    report["detached"] = str(detached)
    bad = shutil.copytree(app, out / "missing", ignore=shutil.ignore_patterns("Game.dll"))
    check_deployment(bad, receipt, missing_game=True)
    runs["missing"] = launch(bad, out, "missing", receipt, keys, missing_game=True)
    good = shutil.copytree(app, out / "standalone")
    check_deployment(good, receipt)
    runs["standalone"] = launch(good, out, "standalone", receipt, keys)
    check_deployment(good, receipt)
    if tests.exists():
        raise ValueError("The test directory reappeared")


def replay(out, pin):
    """Read only the pinned files, without running code in a supplied package."""
    from windows import require, validate
    require(digest(out / "report.json") == pin, "Wrong report")
    report = json.loads((out / "report.json").read_bytes())
    require(report["task"] == "RFBASE-01" and report["status"] in ("passed", "startup-only"), "Failed run")
    for name, expected in (("inputs.json", report["fixtureSha256"]), ("source.json", report["sourceManifest"]),
                           ("windows/sdk.json", report["sdk"]["sdk"]), ("kit/kit.json", report["kit"]["kit"]),
                           ("package/receipt.json", report["build"]["receipt"])):
        require(digest(out / name) == expected, f"Changed {name}")
    require(digest(FIXTURE) == report["fixtureSha256"], "Changed fixture")
    require(not (out / "src/tests").exists() and (out / "detached-tests/library/circuit").is_dir(),
            "Tests not detached")
    receipt = json.loads((out / "package/receipt.json").read_bytes())
    require(receipt["files"]["Game.dll"] == report["gameSha256"] and
            receipt["files"]["NovaGame.exe"] == report["hostSha256"], "Wrong deployment")
    keys = json.loads(FIXTURE.read_bytes())["keyPairs"] if report["status"] == "passed" else []
    for label, folder in (("control", "package/app"), ("missing", "missing"), ("standalone", "standalone")):
        check_deployment(out / folder, receipt, label == "missing")
        run = report["runs"][label]
        log = out / (label + ".log")
        observed = validate(log.read_text("utf-8"), run["exit"], run["pid"], receipt, keys, label == "missing")
        require(all(run[k] == v for k, v in observed.items()), f"Changed {label} evidence")
    for name, expected in report.get("logs", {}).items():
        require(Path(name).name == name and digest(out / name) == expected, f"Changed log {name}")
    print("Offline replay", report["run"], report["status"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--out", type=Path)
    group.add_argument("--replay", type=Path)
    parser.add_argument("--pin", help="Independent SHA-256 of report.json, required for replay")
    parser.add_argument("--dotnet", type=Path)
    parser.add_argument("--dedicated-desktop", action="store_true",
                        help="Use only on a dedicated machine. Off-screen game can take foreground focus.")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.replay:
        if not args.pin or args.dedicated_desktop or args.dotnet:
            parser.error("Use --replay with --pin only")
        return replay(args.replay.resolve(strict=True), args.pin)
    if args.pin or not args.dotnet:
        parser.error("Use --out with --dotnet")
    out = args.out.resolve()
    if sys.platform != "win32" or sys.maxsize < 2**32 or sys.version_info < (3, 11):
        parser.error("Windows x64 and Python 3.11+ required")
    if out.exists() or out.is_relative_to(ROOT) or args.jobs < 1:
        parser.error("Use a fresh external folder and a positive job count")
    out.mkdir(parents=True)
    start = time.perf_counter_ns()
    report = dict(task="RFBASE-01", run=str(uuid.uuid4()), status="failed",
                  argv=sys.orig_argv, cwd=str(Path.cwd()), profile=PROFILE,
                  missingEvidence=["in-window business state and win condition", "UI hit and physical input",
                                   "unobscured desktop pixels", "GPU timing", "managed allocations",
                                   "per-call bridge counters", "blind task cost"])
    try:
        shutil.copyfile(FIXTURE, out / "inputs.json")
        report["fixtureSha256"] = digest(out / "inputs.json")
        fixture = json.loads((out / "inputs.json").read_bytes())
        dotnet = args.dotnet.resolve(strict=True)
        receipt = build(out, fixture, dotnet, args.jobs, report)
        if not args.dedicated_desktop:
            report["missingEvidence"] += ["frame presentation", "in-window input"]
        exercise(out, receipt, fixture["keyPairs"] if args.dedicated_desktop else [], report)
        report["model"] = model(out, dotnet, out / "standalone/Game.dll", report["gameSha256"])
        report["logs"] = {p.name: digest(p) for p in out.iterdir() if p.suffix in (".log", ".jsonl", ".err")}
        report["status"] = "passed" if args.dedicated_desktop else "startup-only"
    except Exception:
        report["failure"] = traceback.format_exc()
        raise
    finally:
        report["wallNs"] = time.perf_counter_ns() - start
        save(out / "report.json", report)
        print(out / "report.json", report["status"], flush=True)


if __name__ == "__main__":
    main()
