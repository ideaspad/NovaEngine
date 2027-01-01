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
from receipt import (FOCUS_WAIT, GAMES, HOLD, PIN, PLAY, TOOLS, VICTORY, WAVE, Release,
                     digest, frame_wait, inventory, parse, read, require)

# Match the 5 ms early tolerance of the Starfall player card. Slow machines may
# take longer to present or write frames, so no upper bound on capture latency.
EARLY = .005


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


def window_times(trace, ended, cold=None, *, pilot=False):
    t = [timestamp(e["utc"]) for e in trace]
    require(ended <= t[0] and t == sorted(t), "window outside launch or out of order")
    focus = t[0]
    if cold:
        check, checked = cold
        # The pilot checked the confirmed slot before finding the HWND. The
        # portable recorder first binds the window and then checks the slot.
        first, last = (ended, t[0]) if pilot else (t[0], t[1])
        require(first <= check <= checked <= last, "cold check order")
        focus = max(focus, checked)
    require((t[1] - focus).total_seconds() >= FOCUS_WAIT - EARLY, "window not ready")
    require((t[2] - t[1]).total_seconds() >= frame_wait("start", 0) - EARLY, "early first capture")
    # UTC can be adjusted during the flight. Gesture and frame intervals use
    # only the shared monotonic counter in actions() and check_times().
    return t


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
    hwnd = trace[0].get("hwnd")
    require(type(hwnd) is int and hwnd > 0, "invalid player window")
    scale = trace[1]["scale"]
    canvas = (960, 540) if game == "Starfall" else (1080, 1800)
    require(all(type(trace[1].get(k)) is list and len(trace[1][k]) == 2
                and all(type(i) is int for i in trace[1][k]) for k in ("origin", "size"))
            and type(scale) is int and (scale == 1 if game == "Starfall" else 1 <= scale <= 4)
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
            if item != "start":
                # A late claim cannot legitimize a victory frame sampled before
                # the eight waves and the 25-second flight have finished.
                deadline = taps[0] + VICTORY if item == "won" else taps[-1] + frame_wait(item, phase)
                require(frame["stamp"] / 1e9 >= deadline - EARLY, "early capture " + name)
            if item == "start" and phase == 0:
                require(next(events)["action"] == "receive B" and next(events)["action"] == "staged",
                        "stage only after first frame")
        else:
            pair = [next(events), next(events)]
            for row, expected in zip(pair, ("down", "up")):
                require(row["action"] == expected and row["logical"] == list(item)
                        and row["location"] == [round(i / scale) for i in item], "wrong player input")
                # Surface.Button returns zero for both Windows mouse messages.
                require(type(row.get("reply")) is int and row["reply"] == 0, "unexpected player input reply")
            down, up = (row["clock"] for row in pair)
            require(up - down >= HOLD - EARLY and (not taps or taps[-1] < down), "invalid click interval")
            if game == "Starfall" and 1 <= len(taps) <= 8:
                require(down >= taps[0] + WAVE * (len(taps) - 1) - EARLY, "early lane input")
            taps.append(up)
    require(next(events, None) is None, "unexpected player action")
    if game == "Starfall" and phase == 1:
        require(all(abs(t - taps[0] - WAVE * i) < .8 for i, t in enumerate(taps[1:9]))
                and taps[-1] - taps[0] >= 25, "wrong flight timing")
    return frames, len(taps), scale


def visuals(game, folder, phase, frames, scale, result):
    # Reconstruct the pilot's per-phase annotations from the actual screens
    # and saved ledger. Portable captures omit these redundant annotations.
    if game == "Starfall":
        sys.path.insert(0, str(PLAY / "desktop/fall_pack"))
        from battle import accounts, denied_state, pixels

        def picture(name):
            return pixels.Frame(folder, dict(file=name + ".ppm", sha256=frames[name]), (960, 540))

        result[f"hangar{phase}"] = pixels.hangar(picture("start"))
        flight = picture("flight")
        pixels.flight(flight, frame_wait("flight", phase), dict(lives=3, gems=0, shield=True), 336)
        pause, _ = flight.ink((876, 19, 928, 71), (169, 255, 242))
        result[f"flight{phase}"] = True
        if phase == 1:
            won, denied = picture("won"), picture("denied")
            result["won"] = pixels.result(won, True, 6)
            result["before"] = pixels.badge_state(won)
            result["after"] = denied_state(denied)
            require((result["before"], result["after"]) == ("CLAIM", "DENIED"), "expected visible refusal")
            require(pixels.result(denied, True, 6) == result["won"]
                    and denied.crop(*pixels.BURST) == won.crop(*pixels.BURST), "changed result after refusal")
            ledger = (folder / "ledger.json").read_bytes()
            data = parse(ledger)["data"]
            request, = data["requests"]
            expected = accounts.ticket(request["requestId"], 6, 8)
            require(ledger == accounts.expected("ledger", [expected]), "incorrect ledger or checksum")
            red, _ = denied.ink((652, 330, 862, 402), (255, 152, 171))
            return dict(launch=True, pause=pause, red=red, result=data)
        return dict(launch=True, pause=pause, route="entry only")
    else:
        sys.path.insert(0, str(PLAY / "desktop/port_pack"))
        import flights
        view = flights.View(1080, 1800, scale)
        heights = []
        for name, pin in frames.items():
            raw = (folder / (name + ".ppm")).read_bytes()
            require(digest(raw) == pin, "image changed during review")
            lang = "zh" if name in ("switched", "released") else "en"
            flying = name in ("air", "released") or (not phase and name == "again")
            status = view.inspect(raw, lang, flying, "air" if flying else "ground")
            status["switch"] = flights.switch_prompt(view, view.rgb(raw), lang, bool(phase and name == "again"))
            result[f"{phase}-{name}"] = status
            heights.append(status["centerY"])
        return dict(y=heights)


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


def game_report(report, game, recorder):
    require(report["game"] == game and report["baseline"] == PIN and len(report["steps"]) == 3
            and report["installationUnchanged"] is True and report["withdrawnPriorToFirstColdStart"] is True,
            "missing run report")
    require(report.get("physicalOfflineVerified") is False and report.get("independentMachineVerified") is False,
            "unsupported hardware claim in game report")
    pilot = "action" in report["steps"][0]
    require(all(("action" in row) == pilot for row in report["steps"])
            and recorder in (None, "pilot" if pilot else "portable"), "inconsistent recorder format")
    return pilot


def audit(release, base, game, recorder=None):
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
    pilot = game_report(report, game, recorder)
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
        cold = cli(f"check-cold-{phase}", "check", *manifest, selected="confirmed") if phase else None
        t = window_times(trace, ended, cold, pilot=pilot)
        require(trace[0]["pid"] == trace[-1]["pid"] == pid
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
        observed = visuals(game, run, phase, frames, scale, visual)
        require(not pilot or summary["action"] == observed, "pilot annotation disagrees with player evidence")
        steps.append(dict(**record, inputs=clicks, frames=len(frames)))
    require(len({s["pid"] for s in steps}) == 3 and steps[1]["selection"] == steps[2]["selection"],
            "expected three processes and durable selection")
    return dict(game=game, originalFiles=len(files), steps=steps, visual=visual, rawFiles=inventory(folder))


if __name__ == "__main__":
    release, pins, evidence, title, *mode = sys.argv[1:]
    print(json.dumps(audit(Release(Path(release), Path(pins)), Path(evidence).resolve(strict=True), title, *mode)))
