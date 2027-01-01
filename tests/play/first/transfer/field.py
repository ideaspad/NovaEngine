"""Pack and replay the two frozen PLFIRST-03 artifacts. Never launch a player."""
import argparse
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path, PureWindowsPath
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import BadZipFile, ZipFile, ZipInfo


HERE = Path(__file__).resolve().parent
PLAYERS = "Nova-Offline-S1"
REFERENCE = "Nova-S1-Reference"
ARCHIVES = {
    PLAYERS: "1ff78ee9c209c85b748d6bf87135bd5bf706b8511e7c0e366bb95f25f29bfbec",
    REFERENCE: "ebf0e5b336f1e7c628c5b4c18e36d24e3a45eb92ff9deecae3519f312204541c",
}
RECEIPTS = {
    "Starfall": "79b653e845d3a360ae6390d025852a971d5e57e138671dcf7e887973fcc224af",
    "Starport": "ab60d0fa0730474c84671187a1ad3fbab6488ef4a90f3cc63447174f4c4f09f9",
}
FAULTS = ("swappedReceipt", "foreignPinAndReceipt", "missingGame",
          "badContent", "foreignTheme", "debugSymbols")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def unique(items):
    data = dict(items)
    require(len(items) == len(data), "duplicate JSON key")
    return data


def checked(path, pin):
    data = path.read_bytes()
    require(sha256(data).hexdigest() == pin, f"SHA-256 mismatch for {path.name}")
    return data


def output(path):
    require(not path.is_symlink() and not path.exists(), "select an unused output")
    path = path.resolve()
    for folder in path.parents:
        require(not any((folder / name).exists() for name in (".git", "receipt.json", "nova.project.json")),
                "output inside a checkout, game or player")
    return path


def pack(delivery, out):
    # Never glob the delivery directory. It also holds the SDK and project sources.
    inputs = {name + ".zip": checked((delivery if name == PLAYERS else delivery / "original")
                                     / (name + ".zip"), pin)
              for name, pin in ARCHIVES.items()}
    for name in ("field.py", "README.md"):
        inputs[name] = (HERE / name).read_bytes().replace(b"\r\n", b"\n")
    with ZipFile(out, "x") as kit:
        for name, data in inputs.items():
            info = ZipInfo("PLFIRST-03/" + name, (2027, 1, 1, 0, 0, 0))
            info.create_system, info.external_attr = 0, 0x20
            kit.writestr(info, data)
    return dict(archive=str(out), sha256=sha256(out.read_bytes()).hexdigest())


def extract(root):
    for name, pin in ARCHIVES.items():
        # Hash the bytes actually used, before extracting or executing any verifier.
        with ZipFile(BytesIO(checked(HERE / (name + ".zip"), pin))) as archive:
            archive.extractall(root)


def check(tool, *args):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", tool, *args]
    run = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True)
    require(run.returncode == 0, (run.stdout + run.stderr).decode("utf-8", "replace")[-800:])
    if tool.name == "verify.py":
        return
    result = json.loads(run.stdout, object_pairs_hook=unique)
    require(result["ok"] is True, f"{tool.name} refused")
    return result["result"]


def originals(out):
    # Use the pinned package's own file-only checks and fault generator. Never
    # execute the scripts, packages or command lines returned by the operator.
    files = out / "files"
    check(out / PLAYERS / "verify.py", "--out", files)
    log = json.loads((files / "offline.json").read_bytes(), object_pairs_hook=unique)
    require(log["ok"] is True and log["pairVerified"] is True and log["playRequested"] is False,
            "expected two verified original packages")
    return log["games"]


def prepare(out):
    out.mkdir()
    extract(out)
    tools = out / PLAYERS / "acceptance"
    for game in RECEIPTS:
        base = out / REFERENCE / game
        check(tools / "play.py", "--recheck", base)
        check(tools / "frames.py", "--run", base)
    originals(out)
    return dict(referenceInputsAndFrames=True, files=str(out / "files" / "offline.json"),
                playRequested=False)


def validate_run(log):
    require(log["ok"] is True and log["playRequested"] is True and log["quick"] is False
            and log["pairVerified"] is True and set(log["games"]) == set(RECEIPTS),
            "expected complete two-player capture, not a file check or a short route")
    require(log["networkDisconnectionVerified"] is False and log["independentMachineVerified"] is False,
            "keep physical verification separate")
    for game, pin in RECEIPTS.items():
        record = log["games"][game]
        require(record["pin"] == record["identity"]["receipt"] == pin and record["identity"]["game"] == game
                and record["originalVerified"] is True and record["identity"]["variant"] == "changed",
                f"{game} player identity")
        faults = record["rejections"]
        require(tuple(item["case"] for item in faults) == FAULTS
                and all(item["reason"] == item["expected"] ==
                        ("receipt pin" if index == 0 else "deployed files")
                        for index, item in enumerate(faults)), f"{game} rejection records")


def regular(path, directory=False):
    info = path.lstat()
    require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (stat.S_ISDIR if directory else stat.S_ISREG)(info.st_mode), f"redirected or missing {path}")


def recovered(original, returned):
    """Compare the entire relocated recovery with the independently pinned player."""
    regular(returned, True)
    require({p.name for p in original.iterdir()} == {p.name for p in returned.iterdir()},
            f"recovered package inventory at {returned}")
    for source in original.iterdir():
        target = returned / source.name
        if source.is_dir():
            recovered(source, target)
        else:
            regular(target)
            require(target.stat().st_size == source.stat().st_size, f"recovered file size at {target}")
            checked(target, sha256(source.read_bytes()).hexdigest())


def same(left, right):
    # JSON numbers, booleans and null are distinct evidence values.
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def context(game, record):
    """The recorded Windows paths are evidence only. Do not resolve them on the reviewer."""
    package = PureWindowsPath(record["package"])
    restored = PureWindowsPath(record["recovered"])
    work = restored.parent
    saved = record["play"]
    args = saved["argv"]
    python = PureWindowsPath(args[0])
    windows = PureWindowsPath(saved["env"]["SystemRoot"])
    require(all(p.is_absolute() and ".." not in p.parts for p in (package, restored, python, windows))
            and package.name == game + "-Player" and restored.name == "恢复 玩家包" and work.name == game,
            f"{game} wrong player or recovery path")
    require(args[1:] == ["-I", "-B", "-S", "-X", "utf8", str(package.parent / "acceptance/play.py"),
                        "--game", game, "--package", str(restored), "--pin", RECEIPTS[game],
                        "--out", str(work / "play"), "--variant", "changed"]
            and saved["cwd"] == str(work / "cwd") and saved["report"] == str(work / "play/play.json"),
            f"{game} wrong capture command or run")
    path = f"{windows / 'System32'};{windows}"
    temp, home, cwd = str(work / "temp"), work / "home", str(work / "play/cwd")
    expected = dict(SystemRoot=str(windows), WINDIR=str(windows), SystemDrive=windows.drive,
                    ProgramData=str(work / "ProgramData"), PATH=path, TEMP=temp, TMP=temp, TMPDIR=temp,
                    USERPROFILE=str(home), APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"),
                    DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_CLI_TELEMETRY_OPTOUT="1")
    require(saved["env"] == expected and saved["childEnv"] == dict(
            PATH=path, TEMP=cwd, TMP=cwd, DOTNET_MULTILEVEL_LOOKUP="0"), f"{game} wrong run environment")
    return package.parent, work.parent, python, windows


def verify_pair(log, verified):
    require(log["scope"] == "same-machine", "unexpected scope")
    sessions = []
    for game in RECEIPTS:
        record = log["games"][game]
        for key in ("identity", "rejections"):
            require(same(record[key], verified[game][key]), f"{game} unexpected {key}")
        sessions.append(context(game, record))
    require(sessions[0] == sessions[1], "different recorded runs or installations")


def sidecar(folder, file, stage, expected):
    path = folder / file
    regular(path)
    require(same(json.loads(path.read_bytes(), object_pairs_hook=unique),
                 dict(ok=True, stage=stage, result=expected)), f"{folder.name} inconsistent {file}")


def replay(root, run, game, record):
    tools = root / PLAYERS / "acceptance"
    folder = run / game / "play"
    saved = record["play"]
    regular(folder, True)
    regular(folder / "play.json")
    report = json.loads(checked(folder / "play.json", saved["sha256"]), object_pairs_hook=unique)
    for name in ("trace.json", "stdout.log", "stderr.log"):
        regular(folder / name)
    package = PureWindowsPath(record["recovered"])
    require(report["pid"] == saved["pid"] and same(
            [saved["driverExit"], saved["returncode"], report["returncode"]], [0, 0, 0])
            and report["package"] == record["recovered"] and report["quick"] is False
            and report["game"] == game and report["variant"] == "changed"
            and report["profile"] == "shipping" and report["pin"] == RECEIPTS[game],
            f"{game} expected a recovered shipping run")
    require(all(same(obj[key], [0]*4) for obj in (report, saved) for key in ("query", "queryAgain")),
            f"{game} development control")
    for name, item in report["frames"].items():
        require(name.isascii() and name.replace("_", "").isalnum() and item["file"] == name + ".ppm",
                f"{game} invalid frame path")
        regular(folder / item["file"])
    trace = json.loads((folder / "trace.json").read_bytes(), object_pairs_hook=unique)
    require(PureWindowsPath(trace["exe"]) == package / "app" / "NovaGame.exe"
            and trace["pid"] == saved["pid"] and trace["childEnv"] == saved["childEnv"]
            and trace["hwnd"] == report["hwnd"] and type(saved["pid"]) is int and saved["pid"] > 0,
            f"{game} launch context")
    identity = {k: v for k, v in record["identity"].items() if k not in ("game", "variant")}
    identity["licenses"] = {k.removeprefix("licenses/"): v for k, v in identity["licenses"].items()}
    require(same(report["identity"], identity), f"{game} wrong captured identity")
    original = root / PLAYERS / (game + "-Player")
    recovered(original, folder.parent / "恢复 玩家包")
    files = json.loads(checked(original / "receipt.json", RECEIPTS[game]), object_pairs_hook=unique)["files"]
    modules = report["modules"]
    local = {key: str(package / "app" / name) for name in files
             if (key := PureWindowsPath(name).name.lower()) in modules}
    require({"novagame.exe", "coreclr.dll"} <= local.keys() and {"dxgi.dll", "d3d12.dll"} <= modules.keys()
            and modules.keys() - local.keys() <= {"d3d12.dll", "d3d12core.dll", "dxgi.dll"}
            and saved["modules"] == local and all(modules[k] == v for k, v in local.items()),
            f"{game} wrong application modules")
    regular(folder.parent / "play.stderr")
    require(not (folder.parent / "play.stderr").stat().st_size, f"{game} driver error output")
    sidecar(folder.parent, "play.stdout", "play", dict(game=game, variant="changed", quick=False,
            profile="shipping", pin=RECEIPTS[game], returncode=0, report=saved["report"]))
    inputs = check(tools / "play.py", "--recheck", folder)
    pixels = check(tools / "frames.py", "--run", folder, "--reference", root / REFERENCE / game)
    require(inputs["playSha256"] == pixels["playSha256"] == saved["sha256"]
            and inputs["inputs"] == saved["inputs"] and inputs["frames"] == saved["frames"],
            f"{game} inconsistent capture")
    sidecar(folder.parent, "input-review.json", "recheck", dict(inputs, report=saved["report"]))
    sidecar(folder.parent, "frames.json", "frames", {k: v for k, v in pixels.items() if k != "comparison"})
    if (folder.parent / "comparison.json").exists():
        sidecar(folder.parent, "comparison.json", "frames", pixels)
    capture = next(step for step in trace["steps"] if step["action"] == "capture")
    times = (report["originNs"], trace["launchNs"], trace["firstPresentObservedNs"], trace["readyNs"],
             capture["observedNs"], trace["closeNs"], trace["endNs"], report["originNs"] + report["durationNs"])
    require(all(type(t) is int and t > 0 for t in times) and list(times) == sorted(times),
            f"{game} player timing")
    return dict(receipt=report["pin"], playSha256=saved["sha256"], inputs=inputs["inputs"],
                frames=inputs["frames"], host=inputs["host"], comparison=pixels["comparison"],
                launchNs=trace["launchNs"], firstPresentObservedNs=trace["firstPresentObservedNs"],
                firstCaptureObservedNs=capture["observedNs"], endNs=trace["endNs"])


def review(run, pin):
    regular(run / "offline.json")
    log = json.loads(checked(run / "offline.json", pin), object_pairs_hook=unique)
    validate_run(log)
    with TemporaryDirectory() as temp:
        root = Path(temp)
        extract(root)
        verify_pair(log, originals(root))
        games = {}
        for game in RECEIPTS:
            regular(run / game, True)
            games[game] = replay(root, run, game, log["games"][game])
        require(games["Starfall"]["endNs"] < games["Starport"]["launchNs"], "wrong session order")
    return dict(offlineSha256=pin, games=games, independentMachineVerified=False,
                networkDisconnectionVerified=False, physicalReview="pending")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    package = commands.add_parser("pack")
    package.add_argument("--delivery", type=Path, required=True)
    package.add_argument("--out", type=Path, required=True)
    commands.add_parser("prepare").add_argument("--out", type=Path, required=True)
    audit = commands.add_parser("review")
    audit.add_argument("--run", type=Path, required=True)
    audit.add_argument("--pin", required=True)
    args = parser.parse_args()
    try:
        if args.command == "pack":
            result = pack(args.delivery, output(args.out))
        elif args.command == "prepare":
            result = prepare(output(args.out))
        else:
            result = review(args.run.resolve(), args.pin)
    except (OSError, ValueError, KeyError, IndexError, TypeError, StopIteration, RecursionError,
            AttributeError, BadZipFile, subprocess.SubprocessError) as exc:
        print(json.dumps(dict(ok=False, stage=args.command, error=str(exc))))
        return 2
    print(json.dumps(dict(ok=True, stage=args.command, result=result), indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
