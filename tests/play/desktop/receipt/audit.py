"""Read-only B02 replay. Never execute a command or path taken from evidence."""
from datetime import datetime
from io import BytesIO
import json
import math
import ntpath
from pathlib import Path, PureWindowsPath
import sys
from uuid import UUID
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from receipt import GAMES, PIN, PLAY, TOOLS, Release, digest, inventory, parse, read, require


def timestamp(value):
    result = datetime.fromisoformat(value)
    require(result.tzinfo is not None, "missing time zone")
    return result


def cli_location(cwd, workspace, game):
    # The pilot logged absolute paths. The portable recorder logs only siblings.
    # Never resolve those paths on the reviewing machine.
    here = ntpath.normcase(ntpath.normpath(cwd))
    actual = ntpath.normcase(ntpath.normpath(ntpath.join(here, workspace)))
    expected = ntpath.normcase(ntpath.normpath(ntpath.join(here, "..", game + "-01")))
    require(PureWindowsPath(here).name == TOOLS.lower() and actual == expected,
            "wrong CLI workspace")
    return here, actual


def check_times(trace, previous):
    for row in trace:
        if row["action"] == "capture":
            clock = row.get("stamp")
            require(type(clock) is int, "invalid frame clock")
        elif row["action"] in ("down", "up"):
            seconds = row.get("clock")
            require(type(seconds) in (int, float) and math.isfinite(seconds), "invalid input clock")
            clock = round(seconds * 1_000_000_000)
        else:
            continue
        require(clock > previous, "capture and input out of order")
        previous = clock
    return previous


def route(game, phase):
    if game == "Starfall":
        events = ["start", (480, 490), "flight"]
        if phase == 1:
            events += [(336 if side == "L" else 624, 446) for side in "LRLRLRRL"]
            events += ["won", (757, 366), "denied"]
        return events
    right = (810, 1530)
    events = ["start", right, "air", right, "landed", right, "again"]
    return events + ([(270, 1530), "switched", right, "released"] if phase else [])


def actions(folder, trace, game, phase):
    scale = trace[1]["scale"]
    canvas = (960, 540) if game == "Starfall" else (1080, 1800)
    require(type(scale) is int and (scale == 1 if game == "Starfall" else 1 <= scale <= 4)
            and tuple(i * scale for i in trace[1]["size"]) == canvas, "unexpected client dimensions")
    require([x["action"] for x in trace[:3]] == ["bound", "ready", "capture"]
            and [x["action"] for x in trace[-2:]] == ["stored", "closed"], "incomplete session")
    events = iter(trace[2:-2])
    frames, taps = {}, []
    for item in route(game, phase):
        if isinstance(item, str):
            frame = next(events)
            name = item + ".ppm"
            require(frame["action"] == "capture" and frame["file"] == name
                    and frame["pin"] == digest((folder / name).read_bytes()), "wrong capture " + name)
            frames[item] = frame["pin"]
            if item == "start" and phase == 0:
                require(next(events)["action"] == "receive B" and next(events)["action"] == "staged",
                        "stage only after first frame")
        else:
            pair = [next(events), next(events)]
            for row, expected in zip(pair, ("down", "up")):
                require(row["action"] == expected and row["logical"] == list(item)
                        and row["location"] == [round(i / scale) for i in item], "wrong player input")
            require(pair[0]["clock"] < pair[1]["clock"] and (not taps or taps[-1] < pair[0]["clock"]),
                    "invalid click order")
            taps.append(pair[1]["clock"])
    require(next(events, None) is None, "unexpected player action")
    if game == "Starfall" and phase == 1:
        require(all(abs(t - taps[0] - 3 * i) < .8 for i, t in enumerate(taps[1:9]))
                and taps[-1] - taps[0] >= 25, "wrong flight timing")
    return frames, len(taps), scale


def visuals(game, folder, phase, frames, scale, result):
    if game == "Starfall":
        sys.path.insert(0, str(PLAY / "desktop/fall_pack"))
        from battle import accounts, denied_state, pixels

        def picture(name):
            return pixels.Frame(folder, dict(file=name + ".ppm", sha256=frames[name]), (960, 540))

        result[f"hangar{phase}"] = pixels.hangar(picture("start"))
        picture("flight").check("pause", (876, 19, 928, 71), (169, 255, 242), 290, 350)
        result[f"flight{phase}"] = True
        if phase == 1:
            result["won"] = pixels.result(picture("won"), True, 6)
            result["before"] = pixels.badge_state(picture("won"))
            result["after"] = denied_state(picture("denied"))
            require((result["before"], result["after"]) == ("CLAIM", "DENIED"), "expected visible refusal")
            ledger = (folder / "ledger.json").read_bytes()
            request, = parse(ledger)["data"]["requests"]
            expected = accounts.ticket(request["requestId"], 6, 8)
            require(ledger == accounts.expected("ledger", [expected]), "incorrect ledger or checksum")
    else:
        sys.path.insert(0, str(PLAY / "desktop/port_pack"))
        import flights
        view = flights.View(1080, 1800, scale)
        for name, pin in frames.items():
            raw = (folder / (name + ".ppm")).read_bytes()
            require(digest(raw) == pin, "image changed during review")
            lang = "zh" if name in ("switched", "released") else "en"
            flying = name in ("air", "released") or (not phase and name == "again")
            status = view.inspect(raw, lang, flying, "air" if flying else "ground")
            status["switch"] = flights.switch_prompt(view, view.rgb(raw), lang, bool(phase and name == "again"))
            result[f"{phase}-{name}"] = status


def selection(raw, phase, manifest, prior):
    state = parse(raw)
    require(isinstance(state, dict) and type(state.get("Generation")) is int, "invalid generation")
    slot = state.get("Current" if phase else "Ready")
    require(isinstance(slot, dict) and set(slot) == {"Id", "Manifest"} and isinstance(slot["Id"], str)
            and slot["Manifest"] == manifest and UUID(slot["Id"]).int and (prior is None or prior == slot),
            "wrong selected B")
    require(state == dict(Generation=3 if phase else 1, Current=slot if phase else None, Previous=None,
                          Ready=None if phase else slot, Attempt=None, Quarantined=[]), "bad selection state")
    return slot


def audit(release, base, game):
    require(game in GAMES, "unknown game")
    folder, = (p for p in base.iterdir() if p.is_dir() and (p.name == game or p.name.endswith(" " + game)))
    require(folder.resolve(strict=True) == folder and all(p.resolve(strict=True) == p for p in folder.rglob("*")),
            "redirected evidence")
    pins = release.pins
    name = game + "-pack-win-x64.zip"
    update = game + "-B.zip"
    b_pin = pins["manifestPins"][game]
    tools, contents = release.tools()
    package, files, a = release.original(game)
    contents.update({TOOLS + ".zip": digest(tools), name: digest(package)})
    require(read(folder / "before-install.json") == contents, "must receive only A and tools first")
    initial = read(folder / "initial.json")
    require(initial["game"] == game and initial["originalFiles"] == files
            and sorted(initial["initial"]) == sorted([TOOLS, TOOLS + ".zip", name, game + "-01"]), "A changed")
    b = release.archive("B/" + update)
    require((folder / update).read_bytes() == b, "withdrawn B missing or changed")
    with ZipFile(BytesIO(b)) as archive:
        raw = archive.read("manifest.json")
        module = digest(archive.read("Game.Business.dll"))
        require(digest(raw) == b_pin and parse(raw) == dict(a, version="B", moduleSha256=module), "B mismatch")
    report = read(folder / "report.json")
    require(report["game"] == game and report["baseline"] == PIN and len(report["steps"]) == 3
            and report["installationUnchanged"] is True and report["withdrawnPriorToFirstColdStart"] is True,
            "missing run report")
    location = None

    def cli(label, action, *args, error=None, **details):
        nonlocal location
        log = read(folder / (label + ".json"))
        cmd = log["argv"]
        expected = 2 if error else 0
        current = cli_location(log["cwd"], cmd[9], game)
        require(location is None or current == location, "changed CLI workspace")
        location = current
        require(cmd[1:9] == ["-I", "-B", "-S", "-X", "utf8", r".\receive.py", action, "--workspace"]
                and cmd[10:15] == ["--game", game, "--receipt-pin", pins["receiptPin"], "--dotnet"]
                and cmd[16:] == list(args) and log["exit"] == log["expectedExit"] == expected
                and not log["stderr"], "unexpected CLI " + label)
        start, end = timestamp(log["start"]), timestamp(log["end"])
        require(start <= end, "invalid CLI time")
        reply = parse(log["stdout"])
        if error:
            require(reply["ok"] is False and error in reply["error"], "missing rejection " + label)
        else:
            require(reply == dict(ok=True, game=game, installed="A", **details), "wrong reply " + label)
        return start, end

    archive = ("--archive", "..\\" + name)
    manifest = ("--manifest-pin", b_pin)
    candidate = (*manifest, "--candidate", "..\\" + update)
    _, installed = cli("install", "install", *archive)
    duplicate, rejected = cli("repeat-install", "install", *archive, error="workspace already exists")
    early, refused = cli("check-before-stage", "check", *manifest, error="B has not been staged")
    recovered, previous = cli("original-recovery", "check")
    require(installed <= timestamp(initial["utc"]) <= duplicate <= rejected <= early <= refused <= recovered,
            "bad installation order")
    steps, visual, slot = [], {}, None
    previous_clock = 0
    for phase, (version, generation) in enumerate((("A", 0), ("B", 2), ("B", 3))):
        run = folder / f"phase{phase}"
        health = (run / "health.json").read_bytes()
        h = parse(health)
        pid = h["pid"]
        options = dict(selected="confirmed") if phase else {}
        started, ended = cli(f"run-{phase}", "play", *(manifest if phase else ()), **options,
                             running=version, pid=pid, generation=generation, healthPin=digest(health))
        require(previous <= started <= timestamp(h["startUtc"]) <= timestamp(h["confirmUtc"]) <= ended,
                "health outside launch")
        require(h["schema"] == "nova.business.health.v1" and h["version"] == version and h["profile"] == "pack"
                and h["entry"] == "Project.Game" and h["application"] == game.lower()
                and type(pid) is int and pid > 0 and h["generation"] == generation and h["recovery"] is None
                and (UUID(h["attempt"]).int if generation == 2 else h["attempt"] is None)
                and h["baselineSha256"] == a["baselineSha256"] and type(h["submission"]) is int and h["submission"] > 0
                and h["moduleSha256"] == (module if phase else a["moduleSha256"])
                and h["manifestSha256"] == (b_pin if phase else files["business/manifest.json"]), "wrong health")
        raw = (run / "selection.json").read_bytes()
        slot = selection(raw, phase, b_pin, slot)
        summary = read(run / "result.json")
        record = dict(phase=phase, version=version, pid=pid, generation=generation,
                      health=digest(health), selection=digest(raw))
        require(summary == report["steps"][phase] and all(summary[k] == v for k, v in record.items()), "phase mismatch")
        trace = [parse(line) for line in (run / "steps.jsonl").read_bytes().splitlines()]
        previous_clock = check_times(trace, previous_clock)
        frames, clicks, scale = actions(run, trace, game, phase)
        t = [timestamp(e["utc"]) for e in trace]
        require(ended <= t[0] and t == sorted(t) and trace[0]["pid"] == trace[-1]["pid"] == pid
                and trace[0]["health"] == digest(health) and trace[-2]["pin"] == digest(raw), "unbound trace")
        previous = t[-1]
        if not phase:
            incoming, staged = trace[3:5]
            check, checked = cli("check-B", "check", *candidate, verifiedCandidate=b_pin)
            stage, ready = cli("stage-B", "stage", *candidate, verifiedCandidate=b_pin, selected="ready")
            withdrawn = read(folder / "withdrawn.json")
            previous = timestamp(withdrawn["utc"])
            # On Windows adjacent writes can share a clock tick. The ordered trace also
            # places receipt strictly after the capture and before the check/stage pair.
            require(incoming["pin"] == withdrawn["pin"] == digest(b) and staged["pid"] == pid
                    and staged["ready"] == b_pin and t[2] <= t[3] <= check <= checked <= stage <= ready <= t[4]
                    and t[4] <= t[5] < t[-1] <= previous, "wrong A to B handoff order")
        else:
            check, checked = cli(f"check-cold-{phase}", "check", *manifest, selected="confirmed")
            require(ended <= check <= checked <= t[2], "cold check order")
        visuals(game, run, phase, frames, scale, visual)
        steps.append(dict(**record, inputs=clicks, frames=len(frames)))
    require(len({s["pid"] for s in steps}) == 3 and steps[1]["selection"] == steps[2]["selection"],
            "expected three processes and durable selection")
    return dict(game=game, originalFiles=len(files), steps=steps, visual=visual, rawFiles=inventory(folder))


if __name__ == "__main__":
    release, pins, evidence, title = sys.argv[1:]
    print(json.dumps(audit(Release(Path(release), Path(pins)), Path(evidence).resolve(strict=True), title)))
