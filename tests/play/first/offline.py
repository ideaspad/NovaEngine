"""PLFIRST-03. Check two exported Windows players without access to a build tree.

For a detached run take first/offline.py and acceptance/{play,desktop,evidence}.py.
The shared evidence.py comes from tests/library/platform/windows/. Supply both
receipt pins from the independent build log. --play opens real windows serially.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


ACCEPTANCE = Path(__file__).resolve().parents[1] / "acceptance"
sys.path.insert(0, str(ACCEPTANCE))
from play import TRIAL, regular, verify_package
from evidence import check_modules, digest, load, require, unique, unpack


GAMES = ("Starfall", "Starport")


def _directory(path: Path):
    path = Path(os.path.abspath(path))
    for part in (*reversed(path.parents), path):
        if os.path.lexists(part):
            regular(part, True)
    return path


def _shipping(app: Path, receipt: dict):
    files, runtime = receipt["files"], receipt["runtime"]
    version = runtime["version"]
    fxr = f"dotnet/host/fxr/{version}/hostfxr.dll"
    shared = f"dotnet/shared/Microsoft.NETCore.App/{version}"
    tools = receipt["inputs"]["tools"]
    require(fxr == runtime["hostfxr"] and files[fxr] == tools["hostfxr"]
            and version == tools["runtime"], "mismatched local runtime")
    config = load(app / "Game.runtimeconfig.json")["runtimeOptions"]
    require(config["rollForward"] == "Disable"
            and config["framework"] == {"name": "Microsoft.NETCore.App", "version": version}
            and config["configProperties"]["System.Reflection.Metadata.MetadataUpdater.IsSupported"] is False,
            "expected pinned CoreCLR with hot reload disabled")
    deps = load(app / shared / "Microsoft.NETCore.App.deps.json")
    group = deps["targets"][".NETCoreApp,Version=v10.0/win-x64"][f"Microsoft.NETCore.App.Runtime.win-x64/{version}"]
    # Only the managed and native libraries in the deployed .NET dependency
    # manifest belong here. Shipping deliberately omits the desktop diagnostics.
    excluded = ("mscord", "clretwrc", "clrgcexp", "microsoft.diasymreader.native",
                "msquic.", "system.io.compression.native.")
    approved = {name for name in group["runtime"].keys() | group["native"].keys()
                if re.fullmatch(r"[\w.+-]+\.dll", name) and not name.lower().startswith(excluded)}
    required = {"coreclr.dll", "clrjit.dll", "hostpolicy.dll", "System.Private.CoreLib.dll"}
    require(required <= approved, "missing required runtime dependency")
    fixed = {"NovaGame.exe", "Game.dll", "Game.deps.json", "Game.runtimeconfig.json", fxr,
             "dotnet/LICENSE.txt", "dotnet/ThirdPartyNotices.txt"}
    metadata = {".version", "Microsoft.NETCore.App.deps.json", "Microsoft.NETCore.App.runtimeconfig.json"}
    fixed.update(f"{shared}/{name}" for name in approved | metadata)
    installed = {rel for rel in files if not rel.startswith(("p/", "q/"))}
    require(installed == fixed, f"missing or unexpected shipping files: {sorted(installed ^ fixed)[:3]}")


def inspect(game: str, package: Path, pin: str, variant: str | None):
    require({p.name for p in package.iterdir()} == {"receipt.json", "app", "licenses"},
            f"expected exported player at {package}")
    regular(package / "receipt.json", False)
    require(digest(package / "receipt.json") == pin, "receipt pin")
    receipt = load(package / "receipt.json")
    inputs, files = receipt["inputs"], receipt["files"]
    variant = variant or ("changed" if TRIAL in inputs["project"] else "original")
    result = verify_package(package, pin, game, variant)
    require(result["profile"] == "shipping"
            and all(re.fullmatch("[0-9a-f]{64}", inputs[k]) for k in ("kit", "sdkSha256")),
            "expected a Windows shipping build with SDK and kit pins")
    _shipping(package / "app", receipt)
    # Both notices are outside the app receipt. Record them separately as in nova.py export.
    notices = {"licenses/" + name: value for name, value in result["licenses"].items()}
    result.update(game=game, variant=variant, licenses=notices,
                  runtimeFiles={k: v for k, v in files.items() if k.startswith("dotnet/")})
    return result


def _check_pair(a: dict, b: dict):
    for key in ("kit", "sdkSha256", "languageBuild", "runtime", "runtimeFiles", "licenses", "variant"):
        require(a[key] == b[key], f"mixed player builds: {key}")
    for key in ("receipt", "hostBuild", "contentBuild", "gameDll", "exe"):
        require(a[key] != b[key], f"reused player identity: {key}")
    require(not set(a["revisions"]).intersection(b["revisions"]), "shared content revision")


def _exercise(game: str, source: Path, other: Path, run: Path, identity: dict, peer: dict, log: list):
    """Mutate only a new copy. A failed assertion leaves its exact input for review."""
    copy = run / "故障 副本"
    shutil.copytree(source, copy, copy_function=shutil.copyfile)
    pin = identity["receipt"]

    def reject(case, name, expected, test_pin=pin):
        path = copy / name
        record = dict(case=case, file=name, pin=test_pin, expected=expected,
                      sha256=digest(path) if path.is_file() else None)
        log.append(record)
        try:
            unpack(copy, test_pin)
        except ValueError as error:
            record["reason"] = str(error)
            require(str(error) == expected, f"{case} unexpected rejection: {error}")
            return
        raise ValueError(f"{case} accepted")

    shutil.copyfile(other / "receipt.json", copy / "receipt.json")
    reject("swappedReceipt", "receipt.json", "receipt pin")
    reject("foreignPinAndReceipt", "receipt.json", "deployed files", peer["receipt"])
    shutil.copyfile(source / "receipt.json", copy / "receipt.json")
    (copy / "app/Game.dll").unlink()
    reject("missingGame", "app/Game.dll", "deployed files")
    shutil.copyfile(source / "app/Game.dll", copy / "app/Game.dll")
    with (copy / "app/p/startup.pack").open("r+b") as stream:
        byte = stream.read(1)[0]
        stream.seek(0)
        stream.write(bytes([byte ^ 1]))
    reject("badContent", "app/p/startup.pack", "deployed files")
    shutil.copyfile(source / "app/p/startup.pack", copy / "app/p/startup.pack")
    shutil.copyfile(other / "app/q/startup.pack", copy / "app/q/startup.pack")
    reject("foreignTheme", "app/q/startup.pack", "deployed files")
    shutil.copyfile(source / "app/q/startup.pack", copy / "app/q/startup.pack")
    (copy / "app/Game.pdb").write_bytes(b"unexpected")
    reject("debugSymbols", "app/Game.pdb", "deployed files")
    (copy / "app/Game.pdb").unlink()
    require(inspect(game, source, pin, identity["variant"]) == identity, "original player changed")
    recovered = run / "恢复 玩家包"
    copy.rename(recovered)
    require(inspect(game, recovered, pin, identity["variant"]) == identity, "recovery mismatch")
    return recovered


def _environment(run: Path):
    windows = Path(os.environ["SystemRoot"])
    # Without ProgramData the NVIDIA driver can create its umdlogs directory
    # beside NovaGame.exe. Keep the exported player under the same exact checks.
    temp, home, data = run / "temp", run / "home", run / "ProgramData"
    for directory in (temp, home / "Roaming", home / "Local", run / "cwd", data):
        directory.mkdir(parents=True)
    return dict(SystemRoot=str(windows), WINDIR=str(windows), SystemDrive=windows.drive, ProgramData=str(data),
                PATH=os.pathsep.join((str(windows / "System32"), str(windows))),
                TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), USERPROFILE=str(home),
                APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"),
                DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_CLI_TELEMETRY_OPTOUT="1")


def _check_play(package: Path, report: Path, expected: dict, system_path: str):
    regular(report, False)
    record = load(report)
    require(record["ok"] is True and record["postVerified"] is True
            and Path(record["package"]) == package and record["identity"]["receipt"] == expected["pin"]
            and all(record[k] == value for k, value in expected.items()), "wrong play record")
    require(record["pid"] > 0 and record["query"] == record["queryAgain"] == [0, 0, 0, 0],
            "development control or invalid process")
    app = package / "app"
    receipt = load(package / "receipt.json")
    modules = record["modules"]
    check_modules(app, "managed", modules, runtime=receipt["runtime"])
    require(not ({"mscordaccore.dll", "mscordbi.dll", "nethost.dll"} & modules.keys()),
            "unexpected debugging or runtime resolver module")
    local = {}
    for name in receipt["files"]:
        key = Path(name).name.lower()
        if key in modules:
            require(Path(modules[key]) == app / name, f"external module {key}")
            local[key] = modules[key]
    require(record["frames"] and record["inputs"], "missing frame or input evidence")
    for name, frame in record["frames"].items():
        file = frame["file"]
        require(Path(file).name == file == name + ".ppm", "unexpected frame path")
        regular(report.parent / file, False)
        require(digest(report.parent / file) == frame["sha256"], f"frame digest for {name}")
    for key, filename in (("stdout", "stdout.log"), ("stderr", "stderr.log"), ("trace", "trace.json")):
        path = report.parent / filename
        regular(path, False)
        require(digest(path) == record["host"][key], f"host log digest for {filename}")
    trace = load(report.parent / "trace.json")
    cwd = str(report.parent / "cwd")
    require(trace["childEnv"] == dict(PATH=system_path, TEMP=cwd, TMP=cwd, DOTNET_MULTILEVEL_LOOKUP="0"),
            "unexpected player environment")
    return dict(report=str(report), sha256=digest(report), pid=record["pid"],
                modules=local, childEnv=trace["childEnv"], inputs=len(record["inputs"]), frames=len(record["frames"]),
                query=record["query"], queryAgain=record["queryAgain"], returncode=record["returncode"])


def _play(package: Path, run: Path, identity: dict, quick: bool, log: dict):
    driver = ACCEPTANCE / "play.py"
    regular(driver, False)
    env = _environment(run)
    out = run / "play"
    expected = dict(game=identity["game"], pin=identity["receipt"], variant=identity["variant"],
                    profile="shipping", quick=quick, returncode=0)
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(driver),
               "--game", expected["game"], "--package", str(package), "--pin", expected["pin"],
               "--out", str(out), "--variant", expected["variant"]]
    if quick:
        command.append("--quick")
    log.update(argv=command, cwd=str(run / "cwd"), env=env)
    result = subprocess.run(command, env=env, cwd=run / "cwd", stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=240)
    (run / "play.stdout").write_bytes(result.stdout)
    (run / "play.stderr").write_bytes(result.stderr)
    log["driverExit"] = result.returncode
    reply = json.loads(result.stdout, object_pairs_hook=unique)
    require(result.returncode == 0 and reply["ok"] is True and reply["stage"] == "play",
            f"play failed: {reply.get('error')}")
    report = out / "play.json"
    require(Path(reply["result"]["report"]) == report
            and all(reply["result"][k] == v for k, v in expected.items()), "unexpected play result")
    log.update(_check_play(package, report, expected, env["PATH"]))
    require(inspect(expected["game"], package, expected["pin"], expected["variant"]) == identity,
            "player changed during run")


def run(args, sources: dict, out: Path, log: dict):
    variant = args.variant or ("changed" if args.play else None)
    identities = {}
    for game, path in sources.items():
        pin = getattr(args, game.lower() + "_pin")
        item = log["games"][game] = dict(package=str(path), pin=pin)
        identities[game] = inspect(game, path, pin, variant)
        item["identity"] = {k: v for k, v in identities[game].items() if k != "runtimeFiles"}
    _check_pair(*identities.values())
    log["pairVerified"] = True
    for game, source in sources.items():
        other = next(k for k in sources if k != game)
        item = log["games"][game]
        folder = out / game
        folder.mkdir()
        recovered = _exercise(game, source, sources[other], folder, identities[game], identities[other],
                              item.setdefault("rejections", []))
        item.update(originalVerified=True, recovered=str(recovered))
        if args.play:
            _play(recovered, folder, identities[game], args.quick, item.setdefault("play", {}))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for game in GAMES:
        parser.add_argument("--" + game.lower(), type=Path, required=True)
        parser.add_argument("--" + game.lower() + "-pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--play", action="store_true", help="open real Windows games in sequence")
    parser.add_argument("--quick", action="store_true", help="use the shorter input route with --play")
    parser.add_argument("--variant", choices=["original", "changed"], help="default for --play is changed")
    args = parser.parse_args(argv)
    log = dict(ok=False, games={}, playRequested=args.play, quick=args.quick,
               scope="same-machine", networkDisconnectionVerified=False, independentMachineVerified=False)
    reply = dict(ok=False, stage="offline")
    report = None
    try:
        out = _directory(args.out)
        sources = {game: _directory(getattr(args, game.lower())) for game in GAMES}
        for game, path in sources.items():
            require(not out.is_relative_to(path) and not path.is_relative_to(out), f"output overlaps {game}")
        require(len(set(sources.values())) == 2, "expected two separate packages")
        require(not args.quick or args.play, "--quick requires --play")
        if ACCEPTANCE.parts[-3:] == ("tests", "play", "acceptance") and (ACCEPTANCE.parents[2] / "AGENTS.md").is_file():
            require(not out.is_relative_to(ACCEPTANCE.parents[2]), "output inside checkout")
        out.mkdir(parents=True)
        report = out / "offline.json"
        run(args, sources, out, log)
        log["ok"] = True
        reply.update(ok=True, result=dict(report=str(report), played=args.play, quick=args.quick))
    except (OSError, ValueError, KeyError, IndexError, AttributeError, TypeError, RecursionError,
            subprocess.SubprocessError) as error:
        log["error"] = reply["error"] = dict(code="offline_check_failed", reason=str(error))
        if report:
            reply["report"] = str(report)
    if report:
        try:
            with report.open("x", encoding="utf-8") as stream:
                json.dump(log, stream, ensure_ascii=False, indent=2)
                stream.write("\n")
        except OSError as error:
            reply = dict(ok=False, stage="offline", error=dict(code="offline_report_failed", reason=str(error)))
    print(json.dumps(reply))
    return 0 if reply["ok"] else 2


if __name__ == "__main__":
    sys.exit(main())
