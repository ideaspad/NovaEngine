"""Compare the same public developer request on signed pack and preview installations."""
import argparse
import base64
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import subprocess
import sys
from time import perf_counter_ns
from zipfile import ZipFile

FLOW = Path(__file__).resolve().parents[2] / "flow"
sys.path[:0] = [str(FLOW / sub) for sub in ("driver", "player", "player_fall", "player_port")]
import update
import verify_player
import player_window
import pixels
import visual

GAMES = {"Starfall": ((960, 540), (480, 490), .26), "Starport": ((1080, 1800), (810, 1530), .84)}
COMMAND = b'{"op":"step","number":1,"elapsed":0,"sample":true}\nstop\n'
PROFILES = ("pack", "preview")
DENIED = {"ok": False, "stage": "arguments", "reason": "invalid_arguments", "type": "ArgumentException"}
SCHEMA = "nova.play.desktop.control.v1"


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def parse(raw):
    def unique(pairs):
        result = dict(pairs)
        require(len(result) == len(pairs), "duplicate JSON field")
        return result
    return json.loads(raw, object_pairs_hook=unique)


def load(file):
    return parse(file.read_bytes())


def pin(file):
    return sha256(file.read_bytes()).hexdigest()


def save(file, obj):
    with file.open("x", encoding="utf-8") as stream:
        json.dump(obj, stream, indent=2, allow_nan=False)
    return pin(file)


def inventory(root):
    return {p.relative_to(root).as_posix(): pin(p) if p.is_file() else None
            for p in sorted(root.rglob("*"))}


def validate_issued(item, signed, seal):
    require(item["receiptPin"] == seal and item["version"] == "B"
            and item["project"] == signed["application"] and item["profile"] == signed["profile"]
            and item["sdkPin"] == signed["sdkPin"] and item["baselinePin"] == signed["baselinePin"]
            and item["trustPin"] == signed["trustPin"] and item["hostPin"] == signed["hostPin"]
            and item["originalModulePin"] == signed["A"]["modulePin"]
            and item["originalManifestPin"] == signed["A"]["manifestPin"]
            and item["candidate"] == {name: signed["B"][key] for key, name in update.FILES.items()},
            "different signed update")


def prepare(args, root):
    require(pin(args.receipt) == args.receipt_pin, "wrong seal")
    receipt = load(args.receipt)
    game = args.game
    apps = {}
    for profile in PROFILES:
        package, = [r["package"] for r in receipt["entries"]
                    if r["package"]["name"] == game and r["package"]["profile"] == profile]
        archive = args.archives / f"{game}-{profile}-win-x64.zip"
        require(archive.name == package["archive"]["file"] and pin(archive) == package["archive"]["pin"],
                "different original zip")
        with ZipFile(archive) as z:
            require(len(z.namelist()) == len(set(z.namelist())) and
                    all(name.startswith(game + "/") and ".." not in name.split("/")
                        and "\\" not in name and ":" not in name for name in z.namelist()), "bad archive paths")
            z.extractall(root / "apps" / profile)
        app = root / "apps" / profile / game
        release = args.issued / f"{game}-{profile}"
        require(pin(release / "update.json") == getattr(args, profile + "_pin"), "wrong update receipt")
        trust = load(app / "business/manifest.json")["baseline"]["trust"]
        require(sha256(base64.b64decode(trust, validate=True)).hexdigest() == receipt["trustPin"],
                "different signer")
        live = update.Live(app, release / "candidate", args.dotnet, args.issuer, trust, receipt["sdkPin"])
        validate_issued(load(release / "update.json"), live.inputs, args.receipt_pin)
        require(live.inputs["A"]["manifestPin"] == package["manifestPin"]
                and live.inputs["hostPin"] == package["hostPin"] and live.inputs["exePin"] == package["executablePin"]
                and live.inputs["profile"] == profile and live.inputs["application"] == game.lower(),
                "different application")
        apps[profile] = live
    return apps


def options(game, output):
    width, height = GAMES[game][0]
    return dict(out=str(output), width=width, height=height, passive=True,
                divisor=1 if game == "Starfall" else 5, control=True)


def session(app, work, game, profile):
    folder = work / profile
    local = folder / "local"
    for name in ("tmp", "cwd", "roaming", "user"):
        (folder / name).mkdir()
    local.mkdir(exist_ok=True)
    config = work / "session.json"
    before = inventory(local)
    require(not any((work / "frames").iterdir()), "expected an empty session folder")
    start = perf_counter_ns()
    with subprocess.Popen([app / (game + ".exe"), "--session", config], cwd=folder / "cwd",
                          env=player_window._environment(folder, local), stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          creationflags=subprocess.CREATE_NO_WINDOW) as p:
        try:
            stdout, stderr = p.communicate(COMMAND, timeout=30)
        except subprocess.TimeoutExpired:
            p.kill()
            p.communicate()
            raise
    ended = perf_counter_ns()
    (folder / "stdout").write_bytes(stdout)
    (folder / "stderr").write_bytes(stderr)
    save(folder / "process.json", dict(pid=p.pid, exit=p.returncode, argv=[str(x) for x in p.args],
         stdin=COMMAND.decode(), startNs=start, endNs=ended, sessionPin=pin(config),
         local=str(local), before=before, after=inventory(local), output=inventory(work / "frames")))


def check_refusal(proc, messages):
    require(proc["exit"] == 2 and len(messages) == 1 and messages[0] == DENIED
            and messages[0]["ok"] is False, "no exact refusal")
    require(proc["before"] == proc["after"] and proc["output"] == {}, "refusal had side effects")


def check_control(proc, messages, expected, inputs, game, frames):
    require(proc["exit"] == 0 and len(messages) == 3, "no successful session")
    start, step, end = messages
    host = start["host"]
    image = frames / "00001.rgba"
    width, height = GAMES[game][0]
    require(start["ok"] is True and start["pid"] == proc["pid"] and start["profile"] == "preview"
            and start["application"] == game.lower() and start["hwnd"] > 0 and start["passive"] is True
            and PureWindowsPath(start["saveRoot"]) == PureWindowsPath(proc["local"]) / "Nova" / game / "preview"
            and (start["logicalWidth"], start["logicalHeight"]) == GAMES[game][0]
            and start["identity"]["runtimeId"] == proc["pid"] and start["session"] == step["session"]
            and host["sha256"] == inputs["hostPin"] and host["baselineSha256"] == inputs["baselinePin"]
            and (start["version"], host["moduleSha256"], host["manifestSha256"]) == expected, "wrong preview")
    require(step["ok"] is True and step["supportsCapture"] is True and step["number"] == step["frame"] == 1
            and step["sample"] is True and image.stat().st_size == width * height * 4
            and step["receipt"]["presented"] == step["receipt"]["readback"] == 1
            and step["filename"] == image.name and pin(image) == step["sha256"]
            and proc["output"] == inventory(frames) and end == dict(ok=True, closed=True, frames=1),
            "no controlled frame")


def verify_session(work, game, inputs, version):
    config = work / "session.json"
    rows = {}
    for profile in PROFILES:
        folder = work / profile
        proc = load(folder / "process.json")
        exe, flag, path = proc["argv"]
        anchor = PureWindowsPath(path).parent
        require(anchor.is_absolute() and anchor.name == version and PureWindowsPath(path).name == config.name
                and PureWindowsPath(exe) == anchor.parent / "apps" / profile / game / (game + ".exe")
                and PureWindowsPath(proc["local"]) == anchor / profile / "local"
                and load(config) == options(game, anchor / "frames") and flag == "--session"
                and proc["stdin"] == COMMAND.decode() and proc["sessionPin"] == pin(config)
                and 0 < proc["startNs"] < proc["endNs"] and proc["pid"] > 0
                and (folder / "stderr").read_bytes() == b"", "different session inputs")
        messages = [parse(line) for line in (folder / "stdout").read_bytes().splitlines()]
        if profile == "pack":
            check_refusal(proc, messages)
        else:
            check_control(proc, messages, update.expected(inputs[profile], version),
                          inputs[profile], game, work / "frames")
            require(rows["pack"]["config"] == path and rows["pack"]["endNs"] < proc["startNs"],
                    "different input or overlapping runs")
        rows[profile] = dict(pid=proc["pid"], exit=proc["exit"], config=path, endNs=proc["endNs"],
                             processPin=pin(folder / "process.json"), responsePin=pin(folder / "stdout"))
    return rows


def recovery(work, game, inputs, version, app):
    folder = work / "player"
    expected = update.expected(inputs, version)
    canvas, point, delay = GAMES[game]
    if app:
        with player_window.Window(app, folder, canvas, local=work / "pack/local",
                                  expected_business=expected) as win:
            win.wait(.8)
            win.read("initial")
            win.tap("launch", point)
            win.wait(delay)
            win.read("playing")
    result = verify_player.verify(folder, app, expected_business=expected)
    result.pop("compared")
    health = update.health(inputs, folder, version)
    data = load(folder / "capture.json")
    denied = load(work / "pack/process.json")
    require(result["process"] == health["pid"] and data["argv"] == denied["argv"][:1]
            and data["local"] == denied["local"] and data["start"] > denied["endNs"] / 1e9
            and data["exePin"] == inputs["exePin"], "recovery not on tested player")
    first, down, up, last = data["steps"]
    require([s["op"] for s in data["steps"]] == ["capture", "down", "up", "capture"]
            and down["point"] == up["point"] == list(point)
            and first["name"] == "initial" and last["name"] == "playing", "wrong recovery input")
    if game == "Starfall":
        pixels.hangar(pixels.Frame(folder, first, canvas))
        pixels.flight(pixels.Frame(folder, last, canvas), delay, dict(lives=3, gems=0, shield=True), 336)
    else:
        view = visual.View(*canvas, data["divisor"])
        view.inspect((folder / "initial.ppm").read_bytes(), "en", False, "ground")
        view.inspect((folder / "playing.ppm").read_bytes(), "en", True, "air")
    return dict(result, version=health["version"], generation=health["generation"],
                hostSamples=len(data["observations"]))


def exercise(root, inputs, apps=None):
    game = inputs["game"]
    evidence = {}
    for profile in PROFILES:
        update.verify_inputs(inputs[profile])
        require(inputs[profile]["profile"] == profile and inputs[profile]["application"] == game.lower(),
                "mixed project or profile")
    for version in ("A", "B"):
        work = root / version
        if apps:
            (work / "frames").mkdir(parents=True)
            save(work / "session.json", options(game, work / "frames"))
        stages = {}
        for profile in PROFILES:
            item = inputs[profile]
            live = apps[profile] if apps else None
            folder = work / profile
            save_root = folder / "local/Nova" / game.lower() / profile
            if live:
                folder.mkdir()
                live.check()
            if version == "B":
                stage = folder / "stage"
                ready = update.publish(item, save_root, stage, live)
                before = update.snapshot(item, save_root, stage, "before", live)
                stages[profile] = dict(ready=ready, before=before)
            if live:
                session(live.app, work, game, profile)
        sessions = verify_session(work, game, inputs, version)
        player = recovery(work, game, inputs["pack"], version, apps["pack"].app if apps else None)
        for profile in PROFILES:
            item = inputs[profile]
            folder = work / profile
            live = apps[profile] if apps else None
            if version == "B":
                save_root = folder / "local/Nova" / game.lower() / profile
                after = update.snapshot(item, save_root, folder / "stage", "after", live)
                stages[profile]["after"] = after
                update.verify_chain(item, **stages[profile])
            if live:
                live.check()
        evidence[version] = dict(sessions=sessions, player=player, stages=stages)
    return dict(schema=SCHEMA, inputs=inputs, cases=evidence, physicalOffline=False,
                independentHardware=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("prepare", "live", "verify"))
    parser.add_argument("--game", choices=GAMES)
    for name in ("out", "issued", "dotnet", "issuer", "receipt", "archives"):
        parser.add_argument("--" + name, type=Path, required=name == "out")
    for name in ("receipt-pin", "pack-pin", "preview-pin", "pin"):
        parser.add_argument("--" + name)
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    require(args.exclusive_desktop == (args.action == "live"), "live requires --exclusive-desktop")
    root = args.out.resolve()
    report = root / "report.json"
    if args.action == "verify":
        require(args.pin and pin(report) == args.pin, "wrong evidence pin")
        recorded = load(report)
        require(exercise(root, recorded["inputs"]) == recorded, "replay mismatch")
    else:
        require(args.game and args.dotnet and args.issuer and args.issued and args.archives
                and args.receipt and args.pack_pin and args.preview_pin and args.receipt_pin and not args.pin,
                "need both issued receipts, sealed A, tools and independent pins")
        require(not root.exists() and root.parent.is_dir() and all(not (p / ".git").exists() for p in root.parents)
                and all(not root.is_relative_to(p.resolve()) for p in (args.issued, args.archives, args.receipt.parent)),
                "choose a new separate external output")
        root.mkdir()
        apps = prepare(args, root)
        if args.action == "prepare":
            print(json.dumps(dict(game=args.game, verified=True, windows=0)))
            return
        inputs = dict(game=args.game, seal=args.receipt_pin, packPin=args.pack_pin, previewPin=args.preview_pin,
                      **{profile: apps[profile].inputs for profile in PROFILES})
        recorded = exercise(root, inputs, apps)
        require(exercise(root, inputs) == recorded, "fresh replay mismatch")
        save(report, recorded)
    print(json.dumps(dict(ok=True, action=args.action, game=recorded["inputs"]["game"], pin=pin(report),
                          previewFrames=2, refused=2, playable=2)))


if __name__ == "__main__":
    main()
