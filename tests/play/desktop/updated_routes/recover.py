"""Drive both original recovery cases with a pinned local delivery inventory."""
import argparse
import os
from pathlib import Path
import json
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from run import DESKTOP, ROOT, GAMES, invoke, digest, pinned, release, require, separate, validate


def recovery_args(game, config, matrix, fault):
    row = matrix[game]["preview"]
    same = fault[game]
    require(row["app"] == same["app"] and row["aManifestPin"] == same["aManifestPin"]
            and row["manifestPin"] != same["manifestPin"], "mixed recovery kit")
    require(digest(Path(same["candidate"]) / "manifest.json") == same["manifestPin"], "wrong C")
    other = matrix["Starfall" if game == "Starport" else "Starport"]["preview"]
    return ["--app", row["app"], "--candidate", row["candidate"], "--candidate-c", same["candidate"],
            "--dotnet", config["dotnet"], "--issuer", config["issuer"], "--trust", config["trust"],
            "--sdk-pin", config["sdkPin"], "--a-pin", row["aManifestPin"], "--b-pin", row["manifestPin"],
            "--c-pin", same["manifestPin"], "--other-candidate", other["candidate"], "--other-pin", other["manifestPin"]]


def check_previous(prev, game, matrix, fault):
    entry = matrix[game]["preview"]
    other = matrix["Starfall" if game == "Starport" else "Starport"]["preview"]
    pins = dict(A=entry["aManifestPin"], B=entry["manifestPin"],
                C=fault[game]["manifestPin"], X=other["manifestPin"])
    require(prev["input"]["preflight"] is False and prev["game"] == game.lower()
            and prev["input"]["pins"] == pins, "wrong prior trial")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("prepare", "live", "unclaimed", "repair"))
    parser.add_argument("game", choices=GAMES.values())
    parser.add_argument("--public", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exclusive-desktop", action="store_true")
    for key in ("recovery", "unclaimed", "candidate-d"):
        parser.add_argument("--" + key, type=Path)
        parser.add_argument("--" + key + "-pin")
    args = parser.parse_args()
    require(args.exclusive_desktop == (args.action != "prepare"), "only live operations need the desktop")
    require(args.action != "unclaimed" or args.game == "Starfall", "only Starfall has a badge account")
    fix = args.action == "repair"
    for name, used in (("recovery", fix or args.action == "unclaimed"),
                       ("unclaimed", fix and args.game == "Starfall"), ("candidate_d", fix)):
        require(bool(getattr(args, name)) == bool(getattr(args, name + "_pin")) == used,
                f"wrong arguments for {name}")
    out = args.out.resolve()
    require(not out.exists() and not out.is_relative_to(ROOT), "choose a fresh external output")
    cfg, receipt, matrix = release(args.public, args.pin)
    data = pinned(args.public.with_name("recovery.json"), cfg["recoveryPin"])
    separate(out, matrix, args.recovery, args.unclaimed, args.candidate_d,
             *(Path(row["candidate"]) for row in data.values()))
    client = validate(cfg, receipt, matrix, args.game, "preview")
    os.environ["NOVA_CAPTURE_FLOATING"] = "1"
    if args.action in ("prepare", "live"):
        command = recovery_args(args.game, cfg, matrix, data)
        if args.action == "prepare":
            command.append("--preflight")
        script = DESKTOP / "recovery/run.py"
    else:
        prev = pinned(args.recovery / "report.json", args.recovery_pin)
        check_previous(prev, args.game, matrix, data)
        command = ["--app", client.app, "--dotnet", client.dotnet, "--issuer", client.issuer,
                   "--recovery", args.recovery, "--recovery-pin", args.recovery_pin]
        script = DESKTOP / "repaired/unclaimed.py"
        if fix:
            script = DESKTOP / "repaired/run.py"
            command.extend(["--candidate-d", args.candidate_d, "--d-pin", args.candidate_d_pin])
            if args.unclaimed:
                command.extend(["--unclaimed", args.unclaimed, "--unclaimed-pin", args.unclaimed_pin])
    result = invoke(script, [*command, "--out", out])
    pin = result["pin"]
    print("capture", pin, file=sys.stderr, flush=True)
    require(digest(out / "report.json") == pin, "different capture")
    recovered = invoke(script, ["--out", out, "--verify", pin])
    require(recovered == result and digest(out / "report.json") == pin, "replay mismatch")
    client.check()
    print(json.dumps(dict(publicPin=args.pin, game=args.game, action=args.action, result=result)))


if __name__ == "__main__":
    main()
