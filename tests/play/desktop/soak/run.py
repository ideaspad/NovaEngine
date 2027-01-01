"""Measure one zero-argument Windows session or replay the original observations."""
import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path, PureWindowsPath
from runpy import run_path
import sys
from time import monotonic

DESKTOP = Path(__file__).resolve().parents[1]
for name in ("display_timing", "output_timing", "runtime_counters", "soak_resources", "../flow/player"):
    sys.path.insert(0, str(DESKTOP / name))

import collect
import display_timing
import output_timing
import resources
from player_window import Window, PreviewWindow, desktop

boot = run_path(str(DESKTOP / "boot_times/run.py"))
release, update = boot["release"], boot["update"]
require, pin, read, save = boot["require"], boot["digest"], boot["read"], boot["save"]
pinned = release["pinned"]
ROUTES = release["ROUTES"]
SCHEMA = "nova.play.desktop.soak.v1"
WINDOWS = {"smoke": (0, 15), "budget": (30, 120), "soak": (0, 1800)}


def workload(route):
    return run_path(str(DESKTOP / ("soak_" + route.split("_")[0]) / "workload.py"))


def visible_proof(build, build_pin, pixels, pixels_pin):
    """Never let the recording choose paths to external files."""
    supplied = [build is not None, bool(build_pin), pixels is not None, bool(pixels_pin)]
    if not any(supplied):
        return None
    require(all(supplied), "provide a build and pixel recording with both independent pins")
    return dict(build=build.resolve(strict=True), pin=build_pin, out=pixels.resolve(strict=True),
                pixels_pin=pixels_pin)


def check_proof(plan, visible, entry):
    expected = plan.get("visible")
    if visible is None:
        require(expected is None, "missing original screen evidence")
        return
    require(plan["route"] in ("port_pack", "port_play") and plan["kind"] == "release"
            and entry["package"]["profile"] == ROUTES[plan["route"]][1]
            and expected == dict(buildPin=visible["pin"], pixelsPin=visible["pixels_pin"])
            and visible["pin"] == entry["build"]["pin"], "wrong visible player or screen evidence")


def check_visible_business(counters, inputs, version):
    active, module, manifest = update.expected(inputs, version)
    require(counters["visible"]["business"] ==
            dict(version=active, modulePin=module, manifestPin=manifest), "unrelated display business")


def check_plan(plan):
    name, profile = ROUTES[plan["route"]]
    require(plan["schema"] == SCHEMA and plan["version"] in ("A", "B")
            and plan["window"] in WINDOWS and plan["oracle"] == boot["course"].PINS, "unknown plan")
    inputs = plan["inputs"]
    update.verify_inputs(inputs)
    require((name.lower(), profile) == (inputs["application"], inputs["profile"]), "wrong application")
    require(type(plan["output"]) is bool and (not plan["output"] or name == "Starport"),
            "wrong output observer")
    require(plan["kind"] == "release" or (plan["kind"] == "diagnostic" and profile == "pack"
            and plan["window"] != "soak"), "invalid diagnostic workload")
    return name, profile


def prepare(args, out, visible):
    name, profile = ROUTES[args.route]
    public = args.public.resolve(strict=True)
    cfg, receipt, matrix = release["release"](public, args.pin)
    release["separate"](out, matrix, public.parent, args.probe, args.oracle)
    if visible is not None:
        release["separate"](out, matrix, visible["build"], visible["out"])
    original = release["validate"](cfg, receipt, matrix, name, profile)
    client = original
    kind = "release"
    copies = {"public.json": public, "matrix.json": public.with_name("matrix.json"),
              "receipt.json": Path(cfg["receipt"])}
    if args.probe:
        require(profile == "pack" and args.window != "soak", "probe supports short pack trials only")
        kind = "diagnostic"
        probe = args.probe.resolve(strict=True)
        copies["diagnostic.json"] = probe / "diagnostic.json"
        meta = pinned(copies["diagnostic.json"], args.probe_pin)
        issuer = probe / "work/compiled/issuer/Nova.Issuer.dll"
        require(pin(issuer) == meta["issuer"], "wrong diagnostic issuer")
        client = update.Live(probe / "app", probe / "candidate", cfg["dotnet"], issuer, meta["trust"], cfg["sdkPin"])
        require(client.inputs == meta["inputs"], "wrong diagnostic input")
    plan = dict(schema=SCHEMA, route=args.route, version=args.version, window=args.window, kind=kind,
                publicPin=args.pin, probePin=args.probe_pin, app=str(client.app), inputs=client.inputs,
                original=original.inputs, oracle=boot["course"].PINS, output=args.output)
    if visible is not None:
        plan["visible"] = dict(buildPin=visible["pin"], pixelsPin=visible["pixels_pin"])
    check_plan(plan)
    copies.update({"manifest.json": client.app / "business/manifest.json",
                   "application.json": client.app / "application.json"})
    out.mkdir(parents=True)
    for dest, source in copies.items():
        (out / dest).write_bytes(source.read_bytes())
    save(out / "plan.json", plan)
    _, canvas = identity(out, plan, visible)
    return cfg, client, plan, canvas


def identity(out, plan, visible=None):
    name, profile = check_plan(plan)
    cfg = pinned(out / "public.json", plan["publicPin"])
    receipt = pinned(out / "receipt.json", cfg["receiptPin"])
    matrix = pinned(out / "matrix.json", cfg["matrixPin"])
    row = matrix[name][profile]
    entry, = [e for e in receipt["entries"]
              if (e["package"]["name"], e["package"]["profile"]) == (name, profile)]
    check_proof(plan, visible, entry)
    ref = entry["package"]
    original, inputs = plan["original"], plan["inputs"]
    update.verify_inputs(original)
    require(cfg["sealUtc"] == receipt["sealedUtc"]
            and (original["application"], original["profile"]) == (name.lower(), profile)
            and all(original[k] == cfg[k] == receipt[k] for k in ("trustPin", "sdkPin"))
            and all(original[k] == ref[k] for k in ("baselinePin", "hostPin", "sdkPin"))
            and original["exePin"] == ref["executablePin"]
            and all(original["A"][k] == ref[k] for k in ("version", *update.FILES))
            and original["A"]["manifestPin"] == row["aManifestPin"]
            and original["B"]["manifestPin"] == row["manifestPin"], "different sealed inputs")
    if plan["kind"] == "diagnostic":
        meta = pinned(out / "diagnostic.json", plan["probePin"])
        require(meta["schema"] == "nova.frameprobe.build.v1" and inputs == meta["inputs"]
                and meta["original"] == entry["build"]["pin"]
                and inputs["sdkPin"] == original["sdkPin"] and inputs["hostPin"] != original["hostPin"]
                and inputs["trustPin"] != original["trustPin"], "wrong probe or SDK")
    else:
        require(inputs == original and plan["app"] == row["app"] and plan["probePin"] is None,
                "different release")
    manifest = pinned(out / "manifest.json", inputs["A"]["manifestPin"])
    files = manifest["baseline"]["files"]
    config = pinned(out / "application.json", files["application.json"])
    require(config["project"] == name.lower() and config["profile"] == profile, "wrong game config")
    return files, (config["width"], config["height"])


def finish_observer(observer):
    """Run after the player exits, preserving an earlier workload failure."""
    def finish(_kind, error, _traceback):
        try:
            observer.finish()
        except Exception as problem:
            if error is None:
                raise
            error.add_note(f"{type(observer).__name__}.finish: {type(problem).__name__}: {problem}")

    return finish


def record(args, out, visible):
    require(not out.exists() and not out.is_relative_to(update.ROOT), "fresh external output required")
    cfg, client, plan, canvas = prepare(args, out, visible)
    _, profile = ROUTES[plan["route"]]
    os.environ.update(NOVA_CAPTURE_FLOATING="1", NOVA_TEST_PLAYER_FOCUS="restore")
    player_type = Window if profile == "pack" else PreviewWindow
    player = player_type(client.app, out / "play", canvas, local=out / "local",
                         expected_business=update.expected(client.inputs, plan["version"]))
    if plan["version"] == "B":
        player.save_root.mkdir(parents=True)
        update.publish(client.inputs, player.save_root, out, client)
        update.snapshot(client.inputs, player.save_root, out, "before", client)
    drive = workload(plan["route"])["drive"]
    warmup, duration = WINDOWS[args.window]
    require(not desktop._Desktop().find(None, None, "Nova.Application.Surface", None),
            "another player window is open")
    player.trace["surfaceClearAt"] = monotonic()
    # Stop sampling before WM_CLOSE. Reap ETW and read the capture after
    # the player exits, even when workload or validation errors propagate.
    with ExitStack() as finish:
        with player, ExitStack() as sample:
            display = display_timing.DisplayTiming(player, out / "display", args.presentmon,
                                                   profile=profile, visible=visible)
            finish.push(finish_observer(display))
            sample.callback(display.stop_sampling)
            if plan["output"]:
                output = output_timing.OutputTiming(player, out / "output", profile=profile)
                finish.push(finish_observer(output))
                sample.callback(output.stop_sampling)
            session = sample.enter_context(resources.monitor(player._child, player.exe, out / "resources"))
            sample.enter_context(collect.attach(player.pid, player.exe, out / "runtime",
                                                dotnet=cfg["dotnet"], tool=args.reader))
            start = monotonic()
            drive(player, start + warmup + duration, args.oracle)
            end = monotonic()
        resources.after_exit(player._child, out / "resources", session["pin"])
    if plan["version"] == "B":
        update.snapshot(client.inputs, player.save_root, out, "after", client)
    client.check()
    save(out / "interval.json", dict(start=start, end=end))


def coverage(trace, interval, window, activity):
    warmup, seconds = WINDOWS[window]
    start, end = interval["start"], interval["end"]
    steps = trace["steps"]
    require(steps and trace["ready"] <= start <= steps[0]["start"] < steps[-1]["time"]
            <= end <= trace["closeTime"] and steps[-1]["time"] >= start + warmup + seconds,
            "incomplete measurement window")
    require(activity["cycles"] > 0 and activity["restores"] > 0 and activity["taps"] > 0
            and activity["captures"] > 0 and len(activity["pauses"]) == activity["restores"],
            "required gameplay or restore missing")
    return dict(start=start, warmup=warmup, duration=seconds, end=end)


def evaluate(out, oracle, visible=None):
    plan = read(out / "plan.json")
    files, canvas = identity(out, plan, visible)
    game, profile = ROUTES[plan["route"]]
    inputs, version = plan["inputs"], plan["version"]
    play, data = out / "play", out / "resources"
    if version == "B":
        ready = update.publish(inputs, None, out)
        before, after = (update.snapshot(inputs, None, out, key) for key in ("before", "after"))
        require(before["generation"] == 1, "expected staged B")
        update.verify_chain(inputs, ready, before, after, first=True)
    else:
        require(not (out / "stage.json").exists(), "unexpected A staging")
    health = update.health(inputs, play, version)
    trace = read(play / "capture.json")
    require(trace["ok"] is True and trace["health"] == health and trace["profile"] == profile
            and tuple(trace["canvas"]) == canvas and trace["app"] == plan["app"]
            and trace["argv"] == [str(PureWindowsPath(plan["app"]) / (game + ".exe"))]
            and trace["exePin"] == inputs["exePin"] and trace["modulePin"] == inputs["A"]["modulePin"]
            and trace["manifestPin"] == inputs["A"]["manifestPin"], "wrong recording")
    boot["profile_check"](play, trace, health, files, update.expected(inputs, version))
    verify = workload(plan["route"])["verify"]
    activity = verify(play, trace, oracle, profile=profile) if game == "Starport" else verify(play, trace, oracle)
    period = coverage(trace, read(out / "interval.json"), plan["window"], activity)
    require((out / "output").is_dir() == plan["output"], "unexpected output observer")
    analyzer = run_path(str(DESKTOP / "soak_metrics/budget.py"))["analyze"]
    counters = analyzer(out, period["start"], period["warmup"], period["duration"], activity["foreground"],
                        visible=visible)
    if visible is not None:
        check_visible_business(counters, inputs, version)
    result = resources.verify_exit(data, pin(data / "report.json"), pin(data / "exit.json"))
    require(result["exitCode"] == trace["exitCode"] == 0 and result["pid"] == health["pid"], "unclean exit")
    frame = play / "tmp/frame-meter.json"
    require(frame.is_file() == (plan["kind"] == "diagnostic"), "wrong frame meter")
    detail = None
    if frame.is_file():
        summarize = run_path(str(DESKTOP / "performance/summarize.py"))["evaluate_detailed"]
        detail = summarize(read(frame), trace, warmup=period["warmup"], duration=period["duration"],
                           origin=period["start"])
    return dict(plan=plan, health=health, period=period, workload=activity, processExit=result,
                performance=counters, detailed=detail)


def replay(out, expected_pin, oracle, visible=None):
    stored = pinned(out / "report.json", expected_pin)
    require(boot["inventory"](out) == stored["inventory"], "changed evidence")
    rebuilt = evaluate(out, oracle, visible)
    require(json.loads(json.dumps(rebuilt, allow_nan=False)) == stored["result"], "different replay")
    return stored["result"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="action", required=True)
    live = sub.add_parser("live", allow_abbrev=False)
    check = sub.add_parser("replay", allow_abbrev=False)
    for cmd in (live, check):
        cmd.add_argument("--pin", required=True)
        cmd.add_argument("--out", type=Path, required=True)
        cmd.add_argument("--oracle", type=Path, required=True)
        cmd.add_argument("--visible-build", type=Path)
        cmd.add_argument("--build-pin")
        cmd.add_argument("--pixels", type=Path)
        cmd.add_argument("--pixels-pin")
    for name in ("public", "presentmon", "reader"):
        live.add_argument("--" + name, type=Path, required=True)
    live.add_argument("--route", choices=ROUTES, required=True)
    live.add_argument("--version", choices=("A", "B"), required=True)
    live.add_argument("--window", choices=WINDOWS, required=True)
    live.add_argument("--probe", type=Path)
    live.add_argument("--probe-pin")
    live.add_argument("--output", action="store_true", help="add Starport output metadata")
    live.add_argument("--exclusive-desktop", action="store_true", required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    visible = visible_proof(args.visible_build, args.build_pin, args.pixels, args.pixels_pin)
    if args.action == "live":
        require(bool(args.probe) == bool(args.probe_pin), "probe path and pin must be supplied together")
        record(args, out, visible)
        value = evaluate(out, args.oracle, visible)
        save(out / "report.json", dict(result=value, inventory=boot["inventory"](out)))
        expected = pin(out / "report.json")
    else:
        expected = args.pin
    result = replay(out, expected, args.oracle, visible)
    print(json.dumps(dict(verified=True, pin=expected, route=result["plan"]["route"],
                          kind=result["plan"]["kind"], version=result["plan"]["version"],
                          period=result["period"], cycles=result["workload"]["cycles"],
                          restores=result["workload"]["restores"])))


if __name__ == "__main__":
    main()
