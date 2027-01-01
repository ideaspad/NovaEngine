"""Record isolated Win32 / D3D12 runs using independent project installations."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build import PLAY, ROOT, digest, inventory, require, save
from window import Window

sys.path.insert(0, str(PLAY / "session/preview"))
import drive


def source_preview(args):
    game = args.game
    size = (960, 540) if game == "Starfall" else (432, 720)
    auth = dict(agent=args.agent, agent_pin=args.agent_pin)
    project = drive.prepare(game, args.source, args.work, args.out / "agent", **auth)
    screens = []
    with Window(args, args.out / "client", args.work, "Select", game + " / Source", size) as win:
        def render(discovery, copies, label):
            first = win.frame(label + "-load", 500_000_000, discovery=discovery, value=copies, sample=False)
            pt = drive.pick_point(game, label, *size)
            down, up = win.tap(label, pt)
            require(first["rows"] == down["rows"] == up["rows"], f"unstable pick in {label}")
            screens.append(up["screen"])
            confirmation = up["confirmation"]
            pick = confirmation["selection"]
            require(pick["frame"] == up["receipt"]["frame"], "different frame")
            return dict(view=up["view"], observation=confirmation["observation"], selection=pick)
        report = drive.exercise(game, project, args.out / "agent", render, **auth)
    require(screens[0] == screens[2] != screens[1], "undo did not restore displayed pixels")
    return dict(report, screens=screens)


def main(args):
    require(args.out != args.work and not args.out.exists() and not args.work.exists(), "supply fresh folders")
    for path in (args.out, args.work):
        for original in (args.matrix, args.build, ROOT):
            require(not path.is_relative_to(original), "outputs must be separate")
    require(digest(args.build / "build.json") == args.build_pin, "unexpected build")
    metadata = json.loads((args.build / "build.json").read_bytes())
    args.model = metadata["games"][args.game]
    args.source = args.matrix / f"{args.profile}-{args.game}"
    args.kit = args.matrix / "RuntimeSDK/Authoring"
    args.kit_pin = digest(args.kit / "authoring.json")
    require(digest(args.kit.parent / "runtime-sdk.json") == metadata["runtimePin"] and
            args.kit_pin == json.loads((args.source / "session.json").read_bytes())["installPin"], "matrix mismatch")
    before = inventory(args.source)
    args.out.mkdir(parents=True)
    if args.case == "source":
        require(args.profile == "preview" and args.agent and args.agent_pin, "use installed preview + Agent SDK")
        result = source_preview(args)
    elif args.case == "flight":
        require(args.game == "Starfall", "select Starfall")
        from flight_case import flight
        result = flight(args)
    else:
        require(args.game == "Starport", "select Starport")
        from port_cases import run
        result = run(args)
    require(before == inventory(args.source), "modified original session")
    results = dict(ok=True, game=args.game, profile=args.profile, case=args.case, buildPin=args.build_pin,
                   sessionPin=before["session.json"], runtimePin=metadata["runtimePin"], result=result,
                   files=inventory(args.out))
    save(args.out / "result.json", results)
    return dict(ok=True, game=args.game, profile=args.profile, case=args.case, pin=digest(args.out / "result.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "matrix", "build", "out", "work", "agent"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=key != "agent")
    parser.add_argument("--passive", action="store_true", help="Visible without keyboard focus. Directed messages only.")
    parser.add_argument("--agent-pin")
    parser.add_argument("--build-pin", required=True)
    parser.add_argument("--profile", choices=("preview", "pack"), required=True)
    parser.add_argument("--game", choices=("Starfall", "Starport"), required=True)
    parser.add_argument("--case", choices=("source", "flight", "port", "order", "plume", "text", "list", "cold"), required=True)
    parser.add_argument("--size", type=int, choices=range(5))
    print(json.dumps(main(parser.parse_args())))
