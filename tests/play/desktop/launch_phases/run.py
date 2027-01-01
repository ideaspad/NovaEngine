"""One diagnostic pack A or first B launch. Replay never launches a game or compiler."""
import argparse
import json
import os
from pathlib import Path, PureWindowsPath
from runpy import run_path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from phases import analyze, require

BOOT = run_path(str(HERE.parent / "boot_times/run.py"))
import route

read, save, digest, inventory = (BOOT[key] for key in ("read", "save", "digest", "inventory"))
update = BOOT["update"]
SCHEMA = "nova.starfall.launch-phases.run.v1"


def pinned(path, pin):
    require(digest(path) == pin, "changed file " + str(path))
    return read(path)


def check_probe(probe, pin):
    meta = pinned(probe / "diagnostic.json", pin)
    inputs = meta["inputs"]
    update.verify_inputs(inputs)
    require(meta["schema"] == "nova.starfall.launch-phases.build.v1" and meta["diagnosticOnly"] is True
            and inputs["profile"] == "pack" and inputs["application"] == "starfall"
            and all(meta["before"][v] != meta["after"][v] for v in ("A", "B")), "not a Starfall launch probe")
    for path in (HERE / "build.py", HERE / "LaunchClock.cs", HERE.parent / "performance/summarize.py"):
        require(digest(path) == meta["tools"][path.name], "different diagnostic sources")
    route.prepare("Starfall", (960, 540))
    return meta


def course(window):
    # Preserve the original response limit and entry deadline. On a missed deadline only,
    # collect a bounded tail without sending another gesture. A later image cannot pass.
    try:
        return None, route.drive(window, "Starfall", False)
    except ValueError as error:
        reason = str(error)
        if reason.startswith("no visible response after 20 samples:"):
            failure = "no-response"
        elif reason.startswith("missed entry by "):
            failure = "late-entry"
        else:
            raise
    replay = isinstance(window, route.Playback)
    for index in range(10):
        if not replay:
            window.wait(.2)
        window.read(f"tail-{index:02}")
    require(not replay or window.index == len(window.steps), "extra tail action")
    return failure, None


def capture(args, meta):
    out, probe, version = args.out, args.probe, args.version
    dotnet = args.dotnet.resolve(strict=True)
    require(not out.exists() and not any(out.is_relative_to(base)
            for base in (update.ROOT, probe, dotnet.parent)), "fresh separate directory required")
    inputs = meta["inputs"]
    issuer = probe / "work/compiled/issuer/Nova.Issuer.dll"
    require(digest(issuer) == meta["issuer"], "different diagnostic issuer")
    client = update.Live(probe / "app", probe / "candidate", dotnet, issuer, meta["trust"], inputs["sdkPin"])
    require(client.inputs == inputs, "different diagnostic installation")
    os.environ.update(NOVA_CAPTURE_FLOATING="1", NOVA_TEST_PLAYER_FOCUS="restore")
    out.mkdir(parents=True)
    (out / "manifest.json").write_bytes((client.app / "business/manifest.json").read_bytes())
    window = BOOT["Pack"](client.app, out / "play", (960, 540), local=out / "local",
                          expected_business=update.expected(inputs, version))
    if version == "B":
        window.save_root.mkdir(parents=True)
        update.publish(inputs, window.save_root, out, client)
        update.snapshot(inputs, window.save_root, out, "before", client)
    with window:
        failure, _ = course(window)
    if version == "B":
        update.snapshot(inputs, window.save_root, out, "after", client)
    client.check()
    return failure


def review(args, meta, version):
    folder = args.out / "play"
    trace = read(folder / "capture.json")
    inputs = meta["inputs"]
    health = update.health(inputs, folder, version, first=True)
    if version == "B":
        ready = update.publish(inputs, None, args.out)
        before = update.snapshot(inputs, None, args.out, "before")
        after = update.snapshot(inputs, None, args.out, "after")
        require(before["generation"] == 1 and ready["endNs"] < trace["start"] * 10**9, "expected first B")
        update.verify_chain(inputs, ready, before, after, first=True)
    else:
        require(version == "A" and not (args.out / "stage.json").exists(), "not a fresh A")
    base = pinned(args.out / "manifest.json", inputs["A"]["manifestPin"])["baseline"]
    require(trace["canvas"] == [960, 540] and trace["captureStorage"] == "after-close"
            and trace["argv"] == [str(PureWindowsPath(trace["app"]) / "Starfall.exe")]
            and trace["exePin"] == inputs["exePin"] and trace["modulePin"] == inputs["A"]["modulePin"]
            and trace["manifestPin"] == inputs["A"]["manifestPin"], "wrong executable or canvas")
    BOOT["profile_check"](folder, trace, health, base["files"], update.expected(inputs, version))
    failure, seen = course(route.Playback(folder, trace))
    match = None
    reset = route.prepare("Starfall", (960, 540))[1]["retry"]
    samples = []
    for step in trace["steps"]:
        if not step["name"].startswith(("response-", "tail-")):
            continue
        image = route.pixels.Frame(folder, step, tuple(trace["size"]))
        try:
            route.pixels.flight(image, .12, reset, reset["x"])
        except ValueError as exc:
            error = str(exc)
        else:
            error = None
            match = match or step["name"]
        samples.append(dict(name=step["name"], time=step["time"], sha256=step["sha256"], error=error))
    require(failure or match == seen["response"]["name"], "different first visible sample")
    clock = read(folder / "tmp/launch-clock.json")
    meter = read(folder / "tmp/frame-meter.json")
    detail = analyze(clock, meter, trace, match)
    drivers = {p.name: digest(p) for p in (HERE / "run.py", HERE / "phases.py", HERE.parent / "boot_times/route.py")}
    return dict(schema=SCHEMA, diagnosticOnly=True, ok=failure is None, failure=failure, version=version,
                probePin=args.probe_pin, oracle=route.course.PINS, drivers=drivers, health=health, samples=samples,
                course=seen, detail=detail, files=inventory(args.out))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    for key in ("probe", "out", "dotnet"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=key != "dotnet")
    parser.add_argument("--probe-pin", required=True)
    parser.add_argument("--report-pin")
    parser.add_argument("--version", choices=("A", "B"), required=True)
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    live = args.mode == "live"
    require(live == args.exclusive_desktop == bool(args.dotnet) and live != bool(args.report_pin),
            "live requires --exclusive-desktop and --dotnet, replay requires --report-pin")
    probe = check_probe(args.probe, args.probe_pin)
    path = args.out / "report.json"
    if live:
        failure = capture(args, probe)
        report = review(args, probe, args.version)
        require(report["failure"] == failure, "recorded route disagrees with replay")
        save(path, report)
        args.report_pin = digest(path)
    expected = pinned(path, args.report_pin)
    if not live:
        report = review(args, probe, args.version)
    require(json.loads(json.dumps(report, allow_nan=False)) == expected, "changed flight evidence")
    detail = report["detail"]
    print(json.dumps(dict(ok=report["ok"], version=args.version, failure=report["failure"],
                          reportPin=args.report_pin, frame=detail["frame"]["index"],
                          spansNs=detail["frame"]["spansNs"], timelineNs=detail["timelineNs"],
                          visible=detail["visible"])))
    return 0 if report["ok"] else 2


if __name__ == "__main__":
    sys.exit(main())
