"""PLROUND-03. Measure one sealed desktop application, or replay without starting it."""
import argparse
from datetime import datetime
from hashlib import file_digest
import json
from math import ceil
import os
from pathlib import Path, PureWindowsPath
from runpy import run_path
import sys
from time import monotonic

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from route import Playback, course, drive, prepare, require
from player_window import Window, PreviewWindow, probe, desktop
import verify_player

release = run_path(str(HERE.parent / "updated_routes/run.py"))
update = release["update"]
metrics = run_path(str(HERE.parent / "metrics/measure.py"))
ROUTES = release["ROUTES"]
SCHEMA = "nova.play.desktop.boot.v1"


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def read(path):
    return update._parse(path.read_bytes())


def save(path, value):
    with path.open("x", encoding="utf8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=False, allow_nan=False, indent=2)
        stream.write("\n")


def inventory(folder):
    result = {}
    for path in sorted(folder.rglob("*")):
        require(path.resolve(strict=True) == path, "redirected file")
        if path.is_file() and path != folder / "report.json":
            result[path.relative_to(folder).as_posix()] = digest(path)
    return result


def check_inputs(out, report):
    inputs = report["inputs"]
    update.verify_inputs(inputs)
    cfg = release["pinned"](out / "public.json", report["publicPin"])
    receipt = release["pinned"](out / "receipt.json", cfg["receiptPin"])
    matrix = release["pinned"](out / "matrix.json", cfg["matrixPin"])
    game, profile = ROUTES[report["route"]]
    row = matrix[game][profile]
    ref, = [e["package"] for e in receipt["entries"]
            if (e["package"]["name"], e["package"]["profile"]) == (game, profile)]
    require(report["schema"] == SCHEMA and report["runs"] in (1, 20)
            and report["version"] in ("A", "B") and report["oracle"] == course.PINS
            and inputs["application"] == game.lower() and inputs["profile"] == profile
            and row["app"] == report["app"] and cfg["sealUtc"] == receipt["sealedUtc"]
            and all(cfg[k] == inputs[k] == receipt[k] for k in ("trustPin", "sdkPin"))
            and all(inputs[k] == ref[k] for k in ("baselinePin", "hostPin", "sdkPin"))
            and inputs["exePin"] == ref["executablePin"]
            and all(inputs["A"][k] == ref[k] for k in ("version", *update.FILES))
            and inputs["A"]["manifestPin"] == row["aManifestPin"]
            and inputs["B"]["manifestPin"] == row["manifestPin"], "different sealed application")
    base = release["pinned"](out / "manifest.json", inputs["A"]["manifestPin"])["baseline"]
    config = release["pinned"](out / "application.json", base["files"]["application.json"])
    require(config["project"] == game.lower() and config["profile"] == profile, "different application profile")
    prepare(game, (config["width"], config["height"]))
    return base["files"]


class Timed:
    def __enter__(self):
        require(not desktop._Desktop().find(None, None, "Nova.Application.Surface", None),
                "another Nova application surface is still open")
        self.trace["surfaceClearAt"] = monotonic()
        return super().__enter__()

    def _activate(self, previous, deadline, *, startup=False):
        require(startup, "unexpected focus change")
        self.trace["windowAt"] = monotonic()
        return super()._activate(previous, deadline, startup=True)


class Pack(Timed, Window):
    pass


class Preview(Timed, PreviewWindow):
    pass


def capture(folder, report, client, confirmation):
    game, profile = ROUTES[report["route"]]
    inputs, version = report["inputs"], report["version"]
    canvas = read(client.app / "application.json")
    window = (Pack if profile == "pack" else Preview)(
        client.app, folder, (canvas["width"], canvas["height"]), local=folder.parent / "local",
        expected_business=update.expected(inputs, version))
    state = folder.with_name(folder.name + "-selection")
    if version == "B":
        state.mkdir()
        before = update.snapshot(inputs, window.save_root, state, "before", client)
        require(before["generation"] == (1 if confirmation else 3), "unconfirmed start")
    meter = None
    try:
        with window:
            meter = metrics["Counters"](window.pid, window.exe,
                                        datetime.fromisoformat(window.trace["health"]["startUtc"]))
            drive(window, game, confirmation)
            last = meter.snapshot()
        save(folder / "counters.json",
             dict(game=game, pid=window.pid, phase=folder.name, health=window.trace["healthPin"],
                  ready=meter.start, beforeClose=last, terminated=meter.after_exit()))
    finally:
        if meter:
            meter.close()
    if version == "B":
        update.snapshot(inputs, window.save_root, state, "after", client)


def profile_check(folder, trace, health, files, expected):
    profile = health["profile"]
    if profile == "pack":
        verify_player.verify(folder, expected_business=expected)
    else:
        require(trace["schema"] == PreviewWindow._schema and profile == "preview"
                and trace["healthFile"] == "health.json" and trace["healthPin"] == digest(folder / "health.json")
                and trace["closeRequested"] is True and trace["exitCode"] == 0 and trace["hwnd"] > 0
                and not {"error", "closeError", "forcedStop"}.intersection(trace), "unfinished preview")
        for name in ("stdout.log", "stderr.log"):
            verify_player._file(folder, name, trace[name])
        require((folder / "stderr.log").stat().st_size == 0, "preview stderr")
        verify_player._steps(trace, folder)
    exe = PureWindowsPath(trace["argv"][0])
    env = trace["childEnv"]
    local = PureWindowsPath(trace["local"])
    require(trace["ok"] is True and 0 < trace["surfaceClearAt"] <= trace["start"]
            and trace["profile"] == profile and trace["health"] == health
            and trace["pid"] == health["pid"] and len(trace["observations"]) == 2
            and exe.is_absolute() and local.is_absolute() and not local.is_relative_to(exe.parent)
            and env["LOCALAPPDATA"] == trace["local"] and env["DOTNET_MULTILEVEL_LOOKUP"] == "0"
            and PureWindowsPath(trace["saveRoot"]) == local / "Nova" / health["application"] / profile
            and not PureWindowsPath(trace["cwd"]).is_relative_to(exe.parent)
            and datetime.fromisoformat(trace["startedUtc"]) <= datetime.fromisoformat(health["startUtc"])
            <= datetime.fromisoformat(health["confirmUtc"]) <= datetime.fromisoformat(trace["endedUtc"]),
            "unexpected launch")
    previous = trace["ready"]
    for row in trace["observations"]:
        loaded = {k: PureWindowsPath(v) for k, v in row["modules"].items()}
        pins = {k: files[path.relative_to(exe.parent).as_posix()]
                for k, path in loaded.items() if path.is_relative_to(exe.parent)}
        require(row["profile"] == profile and row["pid"] == trace["pid"]
                and previous <= row["start"] <= row["time"] <= trace["closeTime"] <= trace["end"]
                and row["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0)
                and all(path.is_absolute() and k == path.name.lower() and ".." not in path.parts
                        for k, path in loaded.items()) and loaded[exe.name.lower()] == exe
                and {"d3d12.dll", "dxgi.dll"} <= loaded.keys() - pins.keys()
                and "novasurface.dll" in pins and "clr.dll" not in loaded
                and ("novadirectpreview.dll" in loaded) == (profile == "preview")
                and all(loaded[k].is_relative_to(exe.parent / "runtime") for k in probe._CLR)
                and pins == row["modulePins"], "unexpected modules or endpoints")
        previous = row["time"]


def timings(trace, result):
    idle, = trace["idle"]
    start, window = trace["start"], trace["windowAt"]
    foreground, focus = idle["foregroundAt"], idle["focusedAt"]
    first, steps = result["first"], trace["steps"]
    require(0 <= start <= window <= foreground <= focus <= trace["ready"] <= steps[0]["time"] <= first
            and idle["remainingMs"] == max(0, idle["timeoutMs"] - idle["idleMs"]), "invalid startup interval")
    values = dict(window=window-start, foregroundWait=foreground-window, focusWait=focus-foreground,
                  ready=trace["ready"]-start, firstObserved=steps[0]["time"]-start,
                  firstCorrect=first-start, captureOverhead=steps[0]["time"]-trace["ready"])
    if "feedback" in result:
        down = next(row for row in steps if row["op"] == "down")
        up = next(row for row in steps if row["op"] == "up")
        end = result["feedback"]
        require(first <= down["start"] <= up["time"] <= end, "feedback outside input")
        values.update(toInput=down["start"]-start, inputToFeedback=end-down["start"],
                      releaseToFeedback=end-up["time"], coldStart=end-start)
    return {key + "Ms": round(value * 1000, 3) for key, value in values.items()}


def review(folder, report, files, ready):
    confirmation = folder.name == "confirm"
    game, profile = ROUTES[report["route"]]
    inputs, version = report["inputs"], report["version"]
    if version == "B":
        state = folder.with_name(folder.name + "-selection")
        before, after = (update.snapshot(inputs, None, state, label) for label in ("before", "after"))
        require(before["generation"] == (1 if confirmation else 3), "wrong selection before launch")
        update.verify_chain(inputs, ready, before, after, first=confirmation)
    health = update.health(inputs, folder, version, first=confirmation)
    trace = read(folder / "capture.json")
    config = read(folder.parent / "application.json")
    require(trace["canvas"] == [config["width"], config["height"]]
            and trace["argv"] == [str(PureWindowsPath(report["app"]) / (game + ".exe"))]
            and trace["app"] == report["app"] and trace["exePin"] == inputs["exePin"]
            and trace["modulePin"] == inputs["A"]["modulePin"]
            and trace["manifestPin"] == inputs["A"]["manifestPin"], "different executable or canvas")
    profile_check(folder, trace, health, files, update.expected(inputs, version))
    seen = drive(Playback(folder, trace), game, confirmation)
    counters = metrics["summarize"](read(folder / "counters.json"), game,
                                    dict(phase=folder.name, pid=trace["pid"], health=trace["healthPin"],
                                         version=version), health)
    timing = timings(trace, seen)
    health_delay = datetime.fromisoformat(health["confirmUtc"]) - datetime.fromisoformat(health["startUtc"])
    timing["processToHealthUtcMs"] = round(health_delay.total_seconds() * 1000, 3)
    return dict(pid=health["pid"], birth=health["startUtc"], capturePin=digest(folder / "capture.json"),
                local=trace["local"], start=trace["start"], end=trace["end"], visible=seen,
                timing=timing, counters=counters)


def summary(rows, count):
    require(0 < len(rows) <= count and len({r["birth"] for r in rows}) == len(rows)
            and len({r["local"] for r in rows}) == 1
            and all(a["end"] < b["start"] for a, b in zip(rows, rows[1:])), "overlap or mixed account")
    values = [dict(row["timing"], **{k: row["counters"][k]
                   for k in ("peakWorkingSetBytes", "peakCommitBytes")}) for row in rows]
    result = {}
    for key in values[0]:
        ordered = sorted(row[key] for row in values)
        result[key] = dict(min=ordered[0], max=ordered[-1], mean=round(sum(ordered)/len(rows), 3),
                           **{f"p{p}": ordered[ceil(len(rows)*p/100)-1] for p in (50, 95, 99)})
    return dict(requested=count, observed=len(rows), complete=len(rows) == count == 20,
                slowest=1+max(range(len(rows)), key=lambda i: values[i]["coldStartMs"]), metrics=result)


def record(args):
    out = args.out.resolve()
    require(not out.exists() and not out.is_relative_to(update.ROOT), "fresh external directory required")
    public = args.public.resolve(strict=True)
    cfg, receipt, matrix = release["release"](public, args.pin)
    release["separate"](out, matrix, public.parent)
    game, profile = ROUTES[args.route]
    client = release["validate"](cfg, receipt, matrix, game, profile)
    out.mkdir(parents=True)
    report = dict(schema=SCHEMA, ok=False, route=args.route, version=args.version, runs=args.runs,
                  app=str(client.app), inputs=client.inputs, publicPin=args.pin, oracle=course.PINS,
                  cache="new process; OS caches uncontrolled", rows=[])
    phase = "prepare"
    try:
        for dest, src in (("public.json", public), ("receipt.json", Path(cfg["receipt"])),
                          ("matrix.json", public.with_name("matrix.json")),
                          ("application.json", client.app / "application.json"),
                          ("manifest.json", client.app / "business/manifest.json")):
            (out / dest).write_bytes(src.read_bytes())
        files = check_inputs(out, report)
        os.environ.update(NOVA_CAPTURE_FLOATING="1", NOVA_TEST_PLAYER_FOCUS="restore")
        ready = None
        if args.version == "B":
            save_root = out / "local/Nova" / game.lower() / profile
            save_root.mkdir(parents=True)
            ready = update.publish(client.inputs, save_root, out, client)
            phase = "confirm"
            capture(out / phase, report, client, True)
            report["confirmation"] = review(out / phase, report, files, ready)
        for i in range(1, args.runs + 1):
            phase = f"{i:02}"
            capture(out / phase, report, client, False)
            row = review(out / phase, report, files, ready)
            report["rows"].append(row)
            print(f"{args.route} {args.version} {phase}/{args.runs} {row['timing']}", file=sys.stderr, flush=True)
        phase = "finish"
        client.check()
        report["summary"] = summary(report["rows"], args.runs)
        report["ok"] = True
    except Exception as exc:
        report["failure"] = dict(phase=phase, error=f"{type(exc).__name__}: {exc}")
    finally:
        report["inventory"] = inventory(out)
        save(out / "report.json", report)
    return report


def replay(out, pin):
    report = release["pinned"](out / "report.json", pin)
    require(report["inventory"] == inventory(out), "changed evidence")
    files = check_inputs(out, report)
    ready = None
    if report["version"] == "B":
        ready = update.publish(report["inputs"], None, out)
        if "confirmation" in report:
            require(report["confirmation"] == review(out / "confirm", report, files, ready),
                    "different confirmation")
        else:
            require(not report["ok"] and not report["rows"], "missing confirmation")
    else:
        require("confirmation" not in report, "unexpected A confirmation")
    rows = [review(out / f"{i+1:02}", report, files, ready) for i in range(len(report["rows"]))]
    require(rows == report["rows"] and len(rows) <= report["runs"], "different samples")
    all_rows = ([report["confirmation"]] if "confirmation" in report else []) + rows
    if all_rows:
        require(len({row["local"] for row in all_rows}) == 1 and
                all(a["end"] < b["start"] for a, b in zip(all_rows, all_rows[1:])), "different local or overlap")
    if report["ok"] is True:
        require(len(rows) == report["runs"] and report["summary"] == summary(rows, report["runs"])
                and "failure" not in report, "incorrect result")
    else:
        require(report["ok"] is False and report["failure"]["error"], "missing failure record")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    actions = parser.add_subparsers(dest="action", required=True)
    live = actions.add_parser("live", allow_abbrev=False)
    check = actions.add_parser("replay", allow_abbrev=False)
    for cmd in (live, check):
        cmd.add_argument("--pin", required=True)
        cmd.add_argument("--out", type=Path, required=True)
    live.add_argument("--public", type=Path, required=True)
    live.add_argument("--route", choices=ROUTES, required=True)
    live.add_argument("--version", choices=("A", "B"), required=True)
    live.add_argument("--runs", type=int, choices=(1, 20), required=True)
    live.add_argument("--exclusive-desktop", action="store_true", required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    report = record(args) if args.action == "live" else replay(out, args.pin)
    print(json.dumps(dict(ok=report["ok"], route=report["route"], version=report["version"],
                          pin=digest(out / "report.json"), summary=report.get("summary"),
                          failure=report.get("failure")), ensure_ascii=False))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
