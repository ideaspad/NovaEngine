"""PLCASE-03 / PLFIRST. Capture a pinned Windows player for independent frames.py review.

Run from this tree or copy play.py and tests/library/platform/windows/evidence.py together.
Capture also uses desktop.py and an exclusive, visible desktop. Offline --recheck uses
frames.py for the independent input order. Neither mode reads game sources or the SDK.
"""

import argparse
from collections import Counter
import ctypes
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import platform
import re
import stat
import sys
from time import perf_counter_ns, sleep

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
if not (HERE / "evidence.py").is_file() and HERE.parts[-3:] == ("tests", "play", "acceptance"):
    sys.path.append(str(HERE.parents[1] / "library/platform/windows"))
from evidence import check_modules, digest, load, num, one, parse, require, select, unpack


SIZES = {"Starfall": (960, 540), "Starport": (432, 720)}
FIRST_SIZES = {"Starfall": (640, 360), "Starport": (432, 720)}
TRIAL = "Features/TrialChange.cs"
MS = 1_000_000


def launch_timing(rows):
    """Observe the host frame that consumed LAUNCH up, not the title or the down frame."""
    receipts = select(rows, "RECEIPT", serial=2)
    if not receipts:
        return None
    receipt = one(rows, "RECEIPT", serial=2)
    require(receipt["result"] == "game" and one(rows, "INPUT", serial=2)["action"] == "uncapture",
            "missing launch release")
    frame = num(receipt, "frame")
    if not select(rows, "PRESENT", frame=frame):
        return None
    present = one(rows, "PRESENT", frame=frame)
    tick = num(present, "doneNs") - num(present, "nowNs")
    require(tick >= 0, "reversed launch clock")
    # The transition discards its own delta. The next update can consume at most
    # 150 ms of this tick. Only compensate the known excess, never the time
    # spent polling or sending clicks. Actual step acceptance uses WIN_SAMPLE.
    return dict(frame=frame, tickNs=tick, offsetNs=max(0, tick - 150 * MS))


def wait_for_launch(path):
    # WIN_PRESENT is flushed during play. The complete WIN_SAMPLE series is
    # available only at shutdown, when check_log independently checks every lane.
    deadline = perf_counter_ns() + 2_000 * MS
    rows = []
    with path.open("rb") as log:
        while perf_counter_ns() < deadline:
            offset = log.tell()
            line = log.readline()
            if not line.endswith(b"\n"):
                log.seek(offset)
                sleep(.002)
                continue
            if line.startswith(b"WIN_"):
                rows.append(parse(line.decode("utf-8")))
                if rows[-1]["_tag"] == "PRESENT":
                    timing = launch_timing(rows)
                    if timing is not None:
                        return timing
    raise TimeoutError("no displayed LAUNCH release within two seconds")


def regular(path, directory):
    info = path.lstat()
    require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (stat.S_ISDIR if directory else stat.S_ISREG)(info.st_mode),
            f"expected unlinked {'directory' if directory else 'file'} {path}")


def check_scripts(project, game, variant, startup_pin):
    scripts = {"Game.cs", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"}
    scripts.update({"Flight.cs", "Hud.cs", "Simulation.cs", "Game.Landscape.cs"}
                   if game == "Starfall" else {"Game.Portrait.cs"})
    if variant == "changed":
        scripts.add(TRIAL)
    if startup_pin is not None:
        require(game == "Starfall" and re.fullmatch("[0-9a-f]{64}", startup_pin)
                and project.get("FlightStartup.cs") == startup_pin, "wrong FlightStartup.cs pin")
        scripts.add("FlightStartup.cs")
    require({k for k in project if k.endswith(".cs")} == scripts, f"wrong game or variant for {game} {variant}")


def verify_package(package, pin, game, variant, *, startup_pin=None):
    """Also check the supplied root, inputs and two themes, independently of the launch cwd."""
    regular(package, True)
    entries = {file.name for file in package.iterdir()}
    base = {"app", "receipt.json"}
    require(entries in (base, base | {"licenses"}, base | {"src", "tool-check", "work"}),
            f"unexpected package layout {sorted(entries)}")
    for name in entries:
        regular(package / name, name != "receipt.json")
    licenses = {}
    if "licenses" in entries:
        notices = package / "licenses"
        require({p.name for p in notices.iterdir()} == {"THIRD_PARTY_NOTICES.md", "LICENSE-Godot.txt"},
                "unexpected license layout")
        for path in notices.iterdir():
            regular(path, False)
            require(path.stat().st_size, f"empty notice {path.name}")
            licenses[path.name] = digest(path)

    identity = unpack(package, pin)
    app = package / "app"
    receipt = load(package / "receipt.json")
    inputs = receipt["inputs"]
    dev = identity["profile"] == "development"
    raw = json.dumps(inputs, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()
    require(receipt["schema"] == "nova.platform.app.v1" and identity["mode"] == "managed"
            and hashlib.sha256(raw).hexdigest() == identity["hostBuild"]
            and inputs["abi"] == (1 if dev else 3)
            and all(inputs[key] == receipt[key] for key in ("target", "language", "profile", "languageBuildId")),
            "managed Windows build identity")
    files = receipt["files"]
    symbols = {name for name in files if name.lower().endswith(".pdb")}
    if dev:
        require(symbols == {"Game.pdb"} and inputs.get("debugSymbols") == "portable",
                "missing development symbols")
    else:
        require(not symbols and "debugSymbols" not in inputs, "unexpected shipping symbols")
    folders = {p.as_posix() for name in files for p in Path(name).parents if p != Path(".")}
    require({p.relative_to(app).as_posix() for p in app.rglob("*") if p.is_dir()} == folders,
            "unexpected empty application directory")
    project = inputs["project"]
    require(project == {k.removeprefix("project/"): v for k, v in inputs["sources"].items()
                        if k.startswith("project/")}, "project snapshot mismatch")
    check_scripts(project, game, variant, startup_pin)
    require(set(receipt["content"]) == {"p", "q"}, "two deployed themes required")
    for theme in ("p", "q"):
        assets = load(app / theme / "catalog.json")["assets"]
        require(len(assets) == 17 and all(item["key"].startswith(game.lower() + ":")
                                          for item in assets.values()), f"wrong {game} theme {theme}")
    image = (app / "NovaGame.exe").read_bytes()
    ids = [identity["hostBuild"], identity["languageBuild"], *(v["delivery"] for v in receipt["content"].values())]
    require(all(value.encode("ascii") in image for value in ids)
            and all(bytes.fromhex(files[name]) in image
                    for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json")),
            "host does not bind this game and its content")
    return dict(identity, kit=inputs["kit"], sdkSha256=inputs["sdkSha256"], project=project, licenses=licenses,
                gameDll=files["Game.dll"], content=receipt["content"])


class Session:
    def __init__(self, window, report):
        self.window = window
        self.report = report

    def now(self):
        return perf_counter_ns() - self.report["originNs"]

    def wait(self, start, milliseconds):
        remaining = start + milliseconds * MS - self.now()
        if remaining > 0:
            sleep(remaining * 1e-9)

    def click(self, name, x, y):
        item = dict(name=name, x=x, y=y, atNs=self.now())
        self.report["inputs"].append(item)
        self.window.click(x, y)
        item["endNs"] = self.now()
        return item["endNs"]

    def capture(self, name, expected):
        at = self.now()
        path = self.window.capture(name)
        self.report["frames"][name] = dict(file=path.name, atNs=at, endNs=self.now(),
                                           sha256=digest(path), expected=expected)

    def query_again(self):
        query = self.window.query(self.report["profile"])
        self.report["queryAgain"] = query
        if self.report["profile"] == "development":
            require(query[1] > self.report["query"][1], "development present count did not advance")

    def starfall(self):
        # Absolute deadlines avoid accumulating screen-copy and input latency across waves.
        self.capture("title", "LAUNCH and " + ("mint" if self.report["variant"] == "original" else "coral"))
        start = self.click("launch", 480, 366)
        timing = wait_for_launch(self.window.work / "stdout.log")
        self.report["launchTiming"] = timing
        start += timing["offsetNs"]
        for wave, lane in enumerate("LRLRLRLR"):
            offset = wave * 3000
            self.wait(start, offset + 150)
            self.click(f"lane{wave + 1}", 336 if lane == "L" else 624, 446)
            self.wait(start, offset + (500 if wave else 1000))
            name = ("left", "right")[wave] if wave < 2 else f"wave{wave + 1}"
            self.capture(name, f"lane {lane}, {wave} crystals, three lives and shield")
            if wave == 1:
                self.wait(start, 3800)
                paused = self.click("pause", 902, 45)
                self.wait(paused, 200)
                self.capture("paused", "gold pause panel, one crystal")
                self.wait(paused, 800)
                self.capture("frozen", "unchanged paused image")
                self.query_again()
                self.wait(paused, 1000)
                resumed = self.click("resume", 480, 366)
                start += resumed - paused
                self.wait(resumed, 300)
                self.capture("resumed", "right lane and one crystal, game in progress")
                if self.report["quick"]:
                    return
        self.wait(start, 24000)
        self.capture("collected", "six sockets, two bonus stars, three lives and shield")
        self.wait(start, 26000)
        self.capture("won", "victory, six sockets, two bonus stars and PLAY AGAIN")
        replay = self.click("replay", 480, 366)
        self.wait(replay, 500)
        self.capture("replay", "left lane, zero crystals, three lives and shield")

    def starport(self):
        lift = "20%" if self.report["variant"] == "original" else "18%"
        self.capture("ground_en", "English ground, LAUNCH")
        self.wait(self.click("chinese", 108, 612), 300)
        self.capture("ground_zh", "星港, EN, 升空, on ground")
        self.wait(self.click("launch", 324, 612), 800)
        self.capture("air_zh", f"星港, EN, 降落, {lift} lift and exhaust")
        self.wait(self.click("english", 108, 612), 300)
        self.capture("air_en", f"English LAND, {lift} lift and exhaust")
        self.query_again()
        land = self.click("land", 324, 612)
        self.wait(land, 100)
        self.capture("descending", "LAUNCH while still descending")
        self.wait(land, 800)
        self.capture("landed", "LAUNCH on ground, residual particles gone")
        self.wait(self.click("relaunch", 324, 612), 800)
        self.capture("relaunch", f"English LAND again, {lift} lift and exhaust")


def battle_steps(samples, clicks):
    """Infer completed 10 ms steps at input from WIN_SAMPLE, without reading or changing game state."""
    # Lane selection consumes down. Screen changes consume up and discard that frame's delta.
    actions = {}
    for click in clicks:
        edge = "capture" if click["name"].startswith("lane") else "uncapture"
        frame = click[edge]["frame"]
        require(frame not in actions, "two commands in a single battle frame")
        actions[frame] = click
    elapsed, running = 0.0, False
    for row in samples:
        click = actions.pop(num(row, "frame"), None)
        if click is not None:
            step = min(2500, int((elapsed + 1e-6) * 100))
            click["inferredStepBeforeInput"] = step
            name = click["name"]
            if name.startswith("lane"):
                wave = int(name[4:]) - 1
                require(wave * 300 <= step <= wave * 300 + 180, f"late or early {name} at step {step}")
            else:
                if name == "replay":
                    require(step == 2500, f"replay before settlement at step {step}")
                running = name != "pause"
                if name in ("launch", "replay"):
                    elapsed = 0.0
                continue
        if running:
            elapsed += ctypes.c_float(min(.15, num(row, "elapsedNs") * 1e-9)).value
    require(not actions, "unknown input frame in battle timeline")


def check_trace(out, report):
    """Use the exact readback and message delivery instants in the same clock as the request times."""
    trace = load(out / "trace.json")
    require(trace["pid"] == report["pid"] and trace["returncode"] == report["returncode"]
            and trace["size"] == list(report["size"])
            and trace["stdout.log"] == digest(out / "stdout.log")
            and trace["stderr.log"] == digest(out / "stderr.log"), "wrong process or changed logs")
    for action, items in (("capture", report["frames"].values()), ("click", report["inputs"])):
        steps = [s for s in trace["steps"] if s["action"] == action]
        for item, step in zip(items, steps, strict=True):
            if action == "capture":
                require(item["file"] == step["file"] and item["sha256"] == step["sha256"],
                        f"wrong desktop capture {item['file']}")
                fields = ("observedNs",)
            else:
                require((item["x"], item["y"]) == (step["x"], step["y"]), f"wrong click {item['name']}")
                fields = ("downNs", "upNs")
            for key in fields:
                stamp = step[key] - report["originNs"]
                require(item["atNs"] <= stamp <= item["endNs"], f"invalid {action} timing")
                if report["ok"]:
                    require(item[key] == stamp, f"changed {action} time {key}")
                else:
                    item[key] = stamp
    return trace


def check_log(out, report, *, legacy_first_size=None):
    """Tie every actual press and release to a host receipt and its displayed frame."""
    identity = report["identity"]
    rows = [parse(line) for line in (out / "stdout.log").read_text(encoding="utf-8").splitlines()
            if line.startswith("WIN_")]
    start, stop = one(rows, "START"), one(rows, "STOP")
    gpu = num(start, "vendor"), num(start, "device")
    require(all(gpu) and gpu != (0x1414, 0x8c), "missing hardware D3D12 adapter")
    require(start["mode"] == "managed" and start["backend"] == "d3d12"
            and num(start, "pid") == report["pid"] and start["profile"] == report["profile"]
            and start["build"] == identity["hostBuild"] and start["languageBuild"] == identity["languageBuild"]
            and num(start, "abi") == (1 if report["profile"] == "development" else 3), "wrong running build")
    require(start["vm"] == stop["vm"] == stop["ok"] == stop["closed"] == stop["released"] == "1"
            and stop["sourceReferences"] == stop["dropped"] == "0" and not select(rows, "UNAVAILABLE"),
            "interrupted presentation or incomplete shutdown")
    samples, presents = select(rows, "SAMPLE"), select(rows, "PRESENT")
    require(len(samples) == num(stop, "samples") == num(stop, "frames") > 0, "missing frame timing")
    size = tuple(report["size"])
    require(size == SIZES[report["game"]] and all(type(n) is int for n in size), "wrong client dimensions")
    require(presents and num(presents[0], "present") == 1, "missing first presentation")
    first = [num(presents[0], key) for key in ("width", "height")]
    replay = report["ok"] is True
    if not replay:
        report["host"] = dict(firstPresentedSize=first)
    require(all(presents[0][k] == samples[0][k] for k in ("frame", "present", "width", "height")),
            "first presentation differs from first timing sample")
    recorded = load(out / "trace.json").get("firstPresentedSize")
    require(recorded is None or recorded == first, "first presentation differs from desktop trace")
    old = replay and recorded is None and "firstPresentedSize" not in report["host"]
    expected = FIRST_SIZES[report["game"]]
    if legacy_first_size is not None:
        require(old and report["profile"] == "development" and report["game"] == "Starport"
                and legacy_first_size == (640, 360), "legacy size is for old Starport development logs only")
        expected = legacy_first_size
    require(tuple(first) == expected, f"first WIN_PRESENT {first}, expected {list(expected)}")
    inputs, receipts = select(rows, "INPUT"), select(rows, "RECEIPT")
    # Reconstruct rather than overwrite the saved receipts and inferred battle steps.
    clicks = [dict(c) for c in report["inputs"]] if replay else report["inputs"]
    require(len(clicks) * 2 == len(inputs) == len(receipts) == num(stop, "inputs") == num(stop, "receipts"),
            "missing or extra player inputs")
    for row in receipts + presents:
        require(all(row[k] == start[k] for k in ("id", "runtimeGeneration")), "cross-instance response")
    for row in presents:
        require(row["build"] == identity["contentBuild"] and row["version"] == "0"
                and row["revision"] == identity["revisions"][0] and num(row, "records") > 0,
                f"unexpected content at presentation {row['present']}")
    consumed = Counter()
    for i, (event, receipt) in enumerate(zip(inputs, receipts)):
        click = clicks[i // 2]
        action = ("capture", "uncapture")[i % 2]
        require(num(event, "serial") == num(receipt, "serial") == i + 1 and receipt["result"] == "game"
                and event["status"] == "0" and event["action"] == action
                and (num(event, "x"), num(event, "y")) == (click["x"], click["y"])
                and (num(event, "width"), num(event, "height")) == size,
                f"unexpected input {i + 1} for {click['name']}")
        present = one(presents, "PRESENT", frame=receipt["frame"])
        require((num(present, "width"), num(present, "height")) == size, "wrong displayed viewport")
        consumed[receipt["frame"]] += 1
        click[action] = dict(serial=i + 1, hostNs=num(event, "ns"), frame=num(receipt, "frame"),
                             present=num(present, "present"), doneNs=num(present, "doneNs"))
    require(all(num(p, "edges") == consumed[p["frame"]] for p in presents), "unmatched displayed input")
    if report["game"] == "Starfall":
        battle_steps(samples, clicks)
        if "launchTiming" in report:
            timing = launch_timing(rows)
            require(timing is not None and report["launchTiming"] == timing, "changed launch timing")
    host = dict(gpuVendor=gpu[0], gpuDevice=gpu[1], samples=len(samples), edges=len(inputs),
                theme="p", stdout=digest(out / "stdout.log"), stderr=digest(out / "stderr.log"),
                trace=digest(out / "trace.json"))
    if replay:
        require(clicks == report["inputs"], "saved input receipts or battle steps changed")
        require(report["host"] == (host if old else dict(host, firstPresentedSize=first)),
                "saved host identity or log digest changed")
    else:
        report["host"].update(host)
    return dict(host, firstPresentedSize=first)


def recheck(path, legacy_first_size=None):
    """Read original evidence only. Do not open the player, contact the SDK or rewrite the report."""
    from frames import timeline

    target = path / "play.json" if path.is_dir() else path
    require(target.name == "play.json", "expected play.json or its directory")
    out = target.parent
    report = load(target)
    require(report["ok"] is True and report["postVerified"] is True and report["returncode"] == 0,
            "unsuccessful capture")
    require(report["identity"]["receipt"] == report["pin"]
            and report["identity"]["profile"] == report["profile"], "wrong receipt or profile")
    trace = check_trace(out, report)
    names = timeline(report, trace)
    for name in names:
        require(digest(out / (name + ".ppm")) == report["frames"][name]["sha256"], f"changed frame {name}")
    host = check_log(out, report, legacy_first_size=legacy_first_size)
    return dict(report=str(target.resolve()), playSha256=digest(target), game=report["game"],
                profile=report["profile"], pin=report["pin"], inputs=len(report["inputs"]),
                frames=len(names), host=host, legacyFirstSize=legacy_first_size)


def run(package, out, report):
    from desktop import Window

    identity = report["identity"]
    app = package.resolve() / "app"
    window = Window(app, out, report["size"])
    try:
        with window:
            report.update(pid=window.pid, hwnd=window.hwnd)
            report["query"] = window.query(report["profile"])
            session = Session(window, report)
            if report["game"] == "Starfall":
                session.starfall()
            else:
                session.starport()
            modules = report["modules"] = window.modules()
            check_modules(app, "managed", modules, runtime=identity["runtime"])
            framework = app / "dotnet/shared/Microsoft.NETCore.App" / identity["runtime"]["version"]
            for name in ("game.dll", "clrjit.dll"):
                if name in modules:
                    folder = app if name == "game.dll" else framework
                    require(Path(modules[name]) == folder / name, f"external module {name}")
    finally:
        report["returncode"] = window.returncode
    require(window.returncode == 0, "unclean player shutdown")
    check_trace(out, report)
    check_log(out, report)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--recheck", type=Path, help="offline replay of the input logs in a run directory or play.json")
    parser.add_argument("--legacy-first-size", choices=("640x360",), help="old Starport development replay only")
    parser.add_argument("--game", choices=SIZES)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--pin", help="independently retained SHA-256 of receipt.json")
    parser.add_argument("--startup-pin", help="Starfall only: independent SHA-256 of the new FlightStartup.cs")
    parser.add_argument("--out", type=Path, help="new external capture directory")
    parser.add_argument("--variant", choices=("original", "changed"))
    parser.add_argument("--quick", action="store_true", help="stop Starfall after pause and resume")
    args = parser.parse_args()
    capture = (args.game, args.package, args.pin, args.out, args.variant)
    if args.recheck is not None:
        if any(v is not None for v in capture) or args.quick or args.startup_pin is not None:
            parser.error("--recheck cannot be combined with capture arguments")
        try:
            result = recheck(args.recheck, (640, 360) if args.legacy_first_size else None)
        except (ImportError, KeyError, OSError, TypeError, ValueError) as exc:
            print(json.dumps(dict(ok=False, stage="recheck", error=dict(code="evidence", reason=str(exc)))))
            return 2
        print(json.dumps(dict(ok=True, stage="recheck", result=result)))
        return 0
    if args.legacy_first_size or not all(capture):
        parser.error("capture requires --game --package --pin --out --variant and disallows --legacy-first-size")
    report = dict(ok=False, game=args.game, variant=args.variant, quick=args.quick, pin=args.pin,
                  size=SIZES[args.game], originNs=perf_counter_ns(), clock="perf_counter_ns",
                  utc=datetime.now(timezone.utc).isoformat(), system=platform.platform(), python=platform.python_version(),
                  inputs=[], frames={}, postVerified=False)
    target = None
    stage = "output"
    try:
        out = args.out.resolve()
        package = args.package.absolute()
        require(not out.is_relative_to(package.resolve()), "output inside package")
        if HERE.parts[-3:] == ("tests", "play", "acceptance") and (HERE.parents[2] / "AGENTS.md").exists():
            require(not out.is_relative_to(HERE.parents[2]), "output inside checkout")
        out.mkdir(parents=True)
        target = out / "play.json"
        stage = "package"
        report["package"] = str(package)
        identity = report["identity"] = verify_package(package, args.pin, args.game, args.variant,
                                                       startup_pin=args.startup_pin)
        report["profile"] = identity["profile"]
        stage = "session"
        try:
            run(package, out, report)
        finally:
            # Preserve the original failure if both playback and the post-check failed.
            try:
                report["postVerified"] = verify_package(package, args.pin, args.game, args.variant,
                                                        startup_pin=args.startup_pin) == identity
            except Exception as exc:
                report["postError"] = str(exc)
        stage = "postcheck"
        require(report["postVerified"], report.get("postError", "package changed during capture"))
        report["ok"] = True
    except Exception as exc:
        report["error"] = dict(code=stage, reason=str(exc) or type(exc).__name__)
    report["durationNs"] = perf_counter_ns() - report["originNs"]
    if target is not None:
        try:
            with target.open("x", encoding="utf-8") as stream:
                json.dump(report, stream, ensure_ascii=False, indent=2)
                stream.write("\n")
        except OSError as exc:
            report.update(ok=False, error=dict(code="output", reason=str(exc)))
    if not report["ok"]:
        print(json.dumps(dict(ok=False, stage="play", error=report["error"])))
        return 2
    result = {key: report[key] for key in ("game", "variant", "quick", "profile", "pin", "returncode")}
    print(json.dumps(dict(ok=True, stage="play", result=dict(result, report=str(target)))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
