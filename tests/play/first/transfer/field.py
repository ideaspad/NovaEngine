"""Pack and replay the two frozen PLFIRST-03 artifacts. Never launch a player."""
import argparse
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path, PureWindowsPath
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


def extract(root, tools_only=False):
    for name, pin in ARCHIVES.items():
        # Hash the bytes actually used, before extracting or executing any verifier.
        with ZipFile(BytesIO(checked(HERE / (name + ".zip"), pin))) as archive:
            for entry in archive.namelist():
                if tools_only and name == PLAYERS and not entry.startswith(PLAYERS + "/acceptance/"):
                    continue
                archive.extract(entry, root)


def check(tool, *args):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", tool, *args]
    run = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True)
    require(run.returncode == 0, (run.stdout + run.stderr).decode("utf-8", "replace")[-800:])
    if tool.name == "verify.py":
        return
    result = json.loads(run.stdout, object_pairs_hook=unique)
    require(result["ok"] is True, f"{tool.name} refused")
    return result["result"]


def prepare(out):
    out.mkdir()
    extract(out)
    tools = out / PLAYERS / "acceptance"
    for game in RECEIPTS:
        base = out / REFERENCE / game
        check(tools / "play.py", "--recheck", base)
        check(tools / "frames.py", "--run", base)
    check(out / PLAYERS / "verify.py", "--out", out / "files")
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


def replay(root, run, game, record):
    tools = root / PLAYERS / "acceptance"
    folder = run / game / "play"
    saved = record["play"]
    report = json.loads(checked(folder / "play.json", saved["sha256"]), object_pairs_hook=unique)
    package = PureWindowsPath(record["recovered"])
    require(report["pid"] == saved["pid"] and saved["driverExit"] == saved["returncode"] == 0
            and report["package"] == record["recovered"] and report["quick"] is False
            and report["game"] == game and report["variant"] == "changed"
            and report["profile"] == "shipping" and report["pin"] == RECEIPTS[game],
            f"{game} expected a recovered shipping run")
    require(report["query"] == report["queryAgain"] == saved["query"] == saved["queryAgain"] == [0]*4,
            f"{game} development control")
    trace = json.loads((folder / "trace.json").read_bytes(), object_pairs_hook=unique)
    require(PureWindowsPath(trace["exe"]) == package / "app" / "NovaGame.exe"
            and trace["pid"] == saved["pid"] and trace["childEnv"] == saved["childEnv"],
            f"{game} launch context")
    for name in ("exe", "contentBuild", "gameDll", "sdkSha256", "hostBuild", "kit", "runtime"):
        require(record["identity"][name] == report["identity"][name], f"{game} wrong {name}")
    inputs = check(tools / "play.py", "--recheck", folder)
    pixels = check(tools / "frames.py", "--run", folder, "--reference", root / REFERENCE / game)
    require(inputs["playSha256"] == pixels["playSha256"] == saved["sha256"]
            and inputs["inputs"] == saved["inputs"] and inputs["frames"] == saved["frames"],
            f"{game} inconsistent capture")
    capture = next(step for step in trace["steps"] if step["action"] == "capture")
    require(trace["launchNs"] <= trace["firstPresentObservedNs"] <= capture["observedNs"],
            f"{game} first frame timing")
    return dict(receipt=report["pin"], playSha256=saved["sha256"], inputs=inputs["inputs"],
                frames=inputs["frames"], host=inputs["host"], comparison=pixels["comparison"],
                launchNs=trace["launchNs"], firstPresentObservedNs=trace["firstPresentObservedNs"],
                firstCaptureObservedNs=capture["observedNs"])


def review(run, pin):
    log = json.loads(checked(run / "offline.json", pin), object_pairs_hook=unique)
    validate_run(log)
    with TemporaryDirectory() as temp:
        root = Path(temp)
        extract(root, tools_only=True)
        games = {game: replay(root, run, game, record) for game, record in log["games"].items()}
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
