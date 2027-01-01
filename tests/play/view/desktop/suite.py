"""Record the S3 cases sequentially, or verify sealed results without touching the desktop."""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path, PureWindowsPath
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build import ROOT, VIEW, digest, inventory, require, save
from capture import disjoint, pinned
from proof_args import Pin

sys.path.insert(0, str(VIEW / "reports"))
from show import CASES, SIZES, check_pixels, check_step, json_file, source_details, viewer

COLD = ("cold-Starport-preview", "cold-Starport-pack")
SCENARIOS = dict(source="Select", flight="Flight", port="Port", plume="Port", order="Port",
                 cold="Port", text="Text", list="List")
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")


def record(args):
    """Refuse an incompatible toolchain before opening a single window."""
    disjoint(ROOT, args.build, args.matrix, args.agent.parent, args.out, args.work)
    require(not args.work.exists() and not args.out.exists(), "use new work and capture directories")
    build = pinned(args.build / "build.json", args.build_pin)
    sdk = args.matrix / "RuntimeSDK"
    kit = pinned(sdk / "runtime-sdk.json", build["runtimePin"])
    agent = pinned(args.agent.parent / "agent-sdk.json", args.agent_pin)
    require(digest(sdk / "Authoring/authoring.json") == agent["authoringPin"] == kit["installPin"],
            "issue the Agent CLI for this Authoring installation")
    require(args.agent.name == "nova_agent.py" and agent["files"][args.agent.name] == digest(args.agent),
            "agent launcher mismatch")
    check_deployment(args.build, build)
    subprocess.run([*PYTHON, args.agent, "--install-pin", args.agent_pin, "doctor"], check=True, timeout=60)
    for name in (*CASES, *COLD):
        case, game, profile = name.split("-")
        command = [*PYTHON, HERE / "accept.py", "--passive", "--case", case, "--game", game,
                   "--profile", profile, "--matrix", args.matrix, "--dotnet", args.dotnet,
                   "--build", args.build, "--build-pin", args.build_pin, "--out", args.out / name,
                   "--work", args.work / name, "--agent", args.agent, "--agent-pin", args.agent_pin]
        subprocess.run(command, check=True)


def pointer(frame, held, start):
    point = frame["mouse"]
    if not point:
        require(not frame["edges"] and frame["clientMouse"] is None, "unattributed input")
        return held
    edge, = frame["edges"]
    direction, x, y = point
    kind, cx, cy = frame["clientMouse"]
    require(direction == kind == ("up" if held else "down") and
            0 <= cx < start["width"] and 0 <= cy < start["height"] and
            x == cx * start["divisor"] + start["phaseX"] and y == cy * start["divisor"] + start["phaseY"],
            "unexpected pointer sequence or projection")
    require(edge["kind"] == (3 if held else 2) and edge["code"] == 1 and edge["hasPosition"]
            and not edge["injected"] and (edge["x"], edge["y"]) == (x, y), "edge mismatch")
    return not held


def check_deployment(root, build):
    """The build manifest alone cannot substitute for either game or its installed art."""
    for game, model in build["games"].items():
        require(model["art"] and inventory(root / game / "art") == model["art"], "missing or changed art " + game)
        for key, job in model["jobs"].items():
            require(job["files"] and inventory(root / game / key) == job["files"],
                    "missing or changed program " + game + "/" + key)


def check_options(folder, book, obs, model, job):
    cfg, _ = json_file(folder / "input.json", book["files"][folder.name + "/input.json"])
    start = obs["start"]
    require(all(cfg[k] == value for k, value in model["config"].items()) and
            cfg["artPin"] == model["art"]["delivery.json"] and cfg["title"] == obs["title"] and
            [cfg["width"], cfg["height"]] == obs["canvas"] and
            all(cfg[k] == start[k] for k in ("passive", "divisor", "phaseX", "phaseY")) and
            cfg["separate"] == (book["case"] in ("port", "cold")) and
            start["scaled"] == (cfg["divisor"] > 1) and
            start["separate"] == (cfg["separate"] or start["scaled"]), "inconsistent window options")
    pack = book["profile"] == "pack"
    require(cfg["buildId"] == (job["files"]["Game.Factory.dll"] if pack else None) and
            (viewer.DIGEST.fullmatch(cfg["contentPin"] or "") if pack else cfg["contentPin"] is None),
            "different client profile")
    # The originals may have moved. Check the recorded relationships without opening paths from a log.
    art, types, target, out = (PureWindowsPath(cfg[k]) for k in ("art", "types", "directory", "out"))
    require(art.parts[-2:] == (book["game"], "art") and
            types == art.parent / book["profile"] / obs["case"] / "types.json" and
            target.name == ("delivery" if pack else "project") and
            out.parts[-2:] == ("-".join(book[k] for k in ("case", "game", "profile")), folder.name),
            "different recorded target")


REPLY_KEYS = frozenset("ok number elapsed sample op value reject clock edges held receipt lastTicket "
                       "clientUpdated view confirmation filename sha256 rows".split())
BOOT_KEYS = frozenset("ok hwnd pid width height logicalWidth logicalHeight divisor "
                      "phaseX phaseY scaled passive separate".split())


def check_transcript(lines, obs):
    frames, start = obs["frames"], obs["start"]
    require(len(lines) == len(frames) + 2, "wrong reply count")
    boot = json.loads(lines[0], object_pairs_hook=viewer.distinct)
    close = json.loads(lines[-1], object_pairs_hook=viewer.distinct)
    require(boot == {key: start[key] for key in BOOT_KEYS} and start["hwnd"] > 0 and start["pid"] > 0,
            "different process or viewport")
    require(close == {"ok": True, "closed": True}, "missing clean shutdown")
    for frame, raw in zip(frames, lines[1:-1], strict=True):
        reply = json.loads(raw, object_pairs_hook=viewer.distinct)
        require(reply == {key: frame[key] for key in REPLY_KEYS}, "different reply at step " + str(frame["number"]))


def check_cold(result, frames):
    require(result == dict(frames=8, failed=[2, 3, 4], first=5, launch=8) and len(frames) == 8,
            "incomplete cold start")
    require([f["name"] for f in frames] == ["shell", "first-reject", "first-failed", "second-failed",
            "first-layout", "old-release", "launch-down", "launch"] and
            [f["confirmation"]["presentedVersion"] for f in frames] == [0, 0, 0, 0, 4, 5, 6, 7] and
            [f["view"]["clicked"] for f in frames[1:]] == [0] * 6 + [2] and
            [f["view"]["launched"] for f in frames[1:]] == [False] * 6 + [True] and
            frames[1]["reject"] and frames[2]["op"] == frames[3]["op"] == "withhold" and
            frames[3]["sha256"] == frames[4]["sha256"] and frames[3]["screen"] != frames[4]["screen"] and
            frames[-1]["view"]["height"] > 0, "wrong first layout or stale input")


def check_case(folder, book, obs, job):
    case, start, frames, result = book["case"], obs["start"], obs["frames"], book["result"]
    by_name = {f["name"]: f for f in frames}
    require(frames and len(by_name) == len(frames), "empty recording or duplicate step")
    if folder.name != "client":
        rows = {(row["w"], row["h"]): row for row in result}
        require(len(result) == len(rows) and rows.keys() == set(SIZES) and
                folder.name == "x".join(map(str, obs["canvas"])), "wrong viewport group")
        result = rows[tuple(obs["canvas"])]
        require(start["divisor"] == result["divisor"] and
                [start["phaseX"], start["phaseY"]] == result["phase"], "wrong projection")
    else:
        expected = [960, 540] if case == "text" or book["game"] == "Starfall" else [432, 720]
        require(obs["canvas"] == expected and start["divisor"] == 1, "wrong client dimensions")
    if case == "source":
        require(len(frames) == 9 and [f["name"] for f in frames if f["sample"]] == ["initial", "edited", "undone"]
                and [item["runtimeId"] for item in result["captures"]] == [start["pid"]] * 3 and
                result["sessionPin"] == book["sessionPin"] and result["game"] == book["game"],
                "incomplete source run")
        for frame in frames[2::3]:
            observation = frame["confirmation"]["observation"]
            require(observation["runtimeId"] == start["pid"] and
                    observation["host"] == dict(assembly="Play.dll", kind="managed", presentation="device",
                                                sha256=job["files"]["Play.dll"]),
                    "wrong preview host")
            source_details(folder.parent, book, result, frame)
        return
    if case == "cold":
        check_cold(result, frames)
        return
    require(result["pid"] == start["pid"] and result["frames"] == len(frames), "unrelated or truncated window")
    terminal = {"flight": "launch-again", "order": "custom-overlap-reset", "port": "custom-reset",
                "plume": "fall-4", "text": "confirm", "list": "click-4095"}
    require(frames[-1]["name"] == terminal[case], "unfinished case")
    if case == "flight":
        require(by_name["win-2500"]["view"]["gems"] == result["won"] == 8 and
                by_name["loss-1100"]["view"]["ticks"] == result["lostAt"] == 1100 and
                by_name["return"]["view"]["instance"] == result["last"] and
                frames[-1]["view"]["ticks"] == 0 and frames[-1]["view"]["screen"] == "Playing",
                "wrong flight result")


# Required witnesses are independent of the run's self-reported frame count.
# Additional samples are allowed, but cannot take the place of a missing one.
BASE_SAMPLES = {
    "source": "initial edited undone",
    "flight": ("hangar half-second missing verify deferred cancel late-completion activation recover "
               "launch loading complete loss-20 loss-200 loss-320 loss-500 loss-800 loss-1100 retry "
               "win-20 win-200 win-250 pause pause-redraw resume win-320 win-500 win-1100 win-1700 "
               "win-2300 win-2500 badge-redraw badge-125 badge-250 badge-375 badge-500 return stale launch-again"),
    "cold": "shell first-reject first-failed second-failed first-layout old-release launch",
    "plume": ("ground chinese launch flight-1 flight-30 flight-60 flight-121 flight-160 flight-200 "
              "flight-240 english land fall-1 fall-2 fall-3 fall-4"),
    "text": ("two-lines two-top two-bottom narrow-refused old-down old-up three-lines three-1 three-2 three-3 "
             "clipped outside last-visible unclip restored confirm"),
    "list": ("first load-image press duplicate-key release old-press jump stale-release failed-scroll "
             "focus-4094 focus-4095 enter click-4094 click-4095"),
}
SKIN_SAMPLES = ("start language miss refused old-edge withheld withheld-miss held wider old-up outside "
                "english chinese launch air-language climb-2 land descent-language fall-2 restored restored-miss")
ORDER_SAMPLES = "original alternate again wrong wrong-alt recovered launch language land"


def required_samples(case, canvas):
    if case == "order":
        return {f"{skin}-{mode}-{key}" for skin in ("default", "custom") for mode in ("normal", "overlap")
                for key in ORDER_SAMPLES.split()}
    if case == "port":
        skin_points = {f"{skin}-{key}" for skin in ("default", "custom") for key in SKIN_SAMPLES.split()}
        return skin_points | ({"split"} if tuple(canvas) == SIZES[0] else set())
    return set(BASE_SAMPLES[case].split())


def check_samples(case, canvas, frames):
    sampled = {frame["name"] for frame in frames if frame["sample"]}
    missing = required_samples(case, canvas) - sampled
    require(not missing, f"{case} missing required samples {sorted(missing)}")


def inspect_window(folder, book, counts, model, job):
    obs, _ = json_file(folder / "observed.json", book["files"][folder.name + "/observed.json"])
    require(obs["closed"] is True and obs["exit"] == 0 and obs["case"] == SCENARIOS[book["case"]] and
            all(obs[k] == book[k] for k in ("game", "profile", "buildPin", "sessionPin")), "unrelated window")
    start = obs["start"]
    require(start["ok"] and start["passive"] and not start["foregroundSeen"] and not start["activations"],
            "expected passive window")
    require(obs["size"] == [start["width"], start["height"]] and
            obs["canvas"] == [start["logicalWidth"], start["logicalHeight"]] ==
            [x * start["divisor"] for x in obs["size"]], "wrong canvas")
    check_case(folder, book, obs, job)
    check_samples(book["case"], obs["canvas"], obs["frames"])
    check_options(folder, book, obs, model, job)
    require(not (folder / "window.log").stat().st_size, "host stderr")
    check_transcript((folder / "replies.jsonl").read_bytes().splitlines(), obs)
    end_ns = 0
    for step in obs["steps"]:
        require(end_ns <= step["beginNs"] <= step["endNs"] and "error" not in step, "invalid timed input")
        end_ns = step["endNs"]
    ticket = clock = gpu = 0
    held = False
    previous = device = None
    steps = iter(obs["steps"])
    for i, frame in enumerate(obs["frames"], 1):
        ticket = check_step(frame, i, ticket)
        clock += frame["elapsed"]
        held = pointer(frame, held, start)
        require(held == frame["held"] and frame["clock"] == clock and frame["elapsed"] >= 0, "clock or capture")
        if frame["mouse"]:
            step = next(steps)
            require(frame["mouse"] == [step["action"], step["x"], step["y"]] and
                    frame["clientMouse"] == [step["action"], step["clientX"], step["clientY"]], "input trace")
            counts["edges"] += 1
        counts["frames"] += 1
        receipt = frame["receipt"]
        if not frame["reject"]:
            identity = tuple(receipt[key] for key in ("device", "epoch", "vendor", "adapter"))
            device = device or identity
            gpu += 1
            require(device == identity and gpu == receipt["frame"] and receipt["drawCalls"] > 0, "GPU discontinuity")
        counts["updated"] += int(frame["clientUpdated"])
        counts["withheld"] += int(frame["op"] == "withhold")
        counts["rejected"] += int(frame["reject"])
        if frame["sample"]:
            step = next(steps)
            require(step["action"] == "capture" and step["file"] == frame["file"] and
                    step["sha256"] == frame["screen"], "capture trace")
            check_pixels(folder, book, frame, start, previous)
            counts["samples"] += 1
            counts["rgba"] += int(not frame["reject"])
        else:
            require(not any(frame.get(k) for k in ("file", "filename", "screen", "sha256")), "unexpected sample")
        if frame["clientUpdated"]:
            previous = frame if frame["sample"] else None
    require(next(steps, None) is None and not held and gpu > 0, "unfinished recording")
    counts["windows"] += 1
    counts["gpu"] += gpu


def review(args):
    build = pinned(args.build / "build.json", args.build_pin)
    check_deployment(args.build, build)
    pins, totals = {}, Counter()
    for name in (*CASES, *COLD):
        root = (args.cold if name in COLD else args.runs) / name
        book, pin = json_file(root / "result.json")
        case, game, profile = name.split("-")
        job = build["games"][game]["jobs"][profile + "/" + SCENARIOS[case]]
        require(book["ok"] is True and book["buildPin"] == args.build_pin and
                (case, game, profile) == (book["case"], book["game"], book["profile"]) and
                book["runtimePin"] == build["runtimePin"] and book["sessionPin"] == job["sessionPin"],
                "different installation " + name)
        require(inventory(root) == {**book["files"], "result.json": pin}, "changed recording " + name)
        dirs = [f"{w}x{h}" for w, h in SIZES] if case in ("port", "order", "plume") else ["client"]
        counts = Counter()
        for directory in dirs:
            inspect_window(root / directory, book, counts, build["games"][game], job)
        pins[name] = dict(pin=pin, counts=counts)
        totals.update(counts)
    report = dict(buildPin=args.build_pin, runtimePin=build["runtimePin"], records=pins, totals=totals)
    if args.pin is not None:
        require(pinned(args.review, args.pin) == report, "different run or summary")
    else:
        require(not args.review.is_relative_to(ROOT) and not args.review.exists(), "use a new external file")
        save(args.review, report)
    print(json.dumps(dict(ok=True, cases=len(pins), totals=totals, pin=digest(args.review))))


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    add = parser.add_subparsers(dest="action", required=True)
    for action, paths in (("record", ("matrix", "agent", "dotnet", "work", "out")),
                          ("review", ("runs", "cold", "review"))):
        cli = add.add_parser(action, allow_abbrev=False)
        for key in ("build", *paths):
            cli.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
        cli.add_argument("--build-pin", required=True, action=Pin)
        if action == "record":
            cli.add_argument("--agent-pin", required=True, action=Pin)
        else:
            cli.add_argument("--pin", action=Pin, help="Verify an existing summary instead of writing one.")
    return parser.parse_args(argv)


if __name__ == "__main__":
    args = arguments()
    (record if args.action == "record" else review)(args)
