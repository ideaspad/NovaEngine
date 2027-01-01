"""First matching button and response while this fresh account's health slot cannot be written."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
from runpy import run_path

HERE = Path(__file__).resolve().parent
record = run_path(str(HERE / "record.py"))
boot, frame, update = record["boot"], record["frame"], record["update"]
require, checked, pin = frame["require"], frame["checked"], frame["pin"]


def inputs_for(src, probe_pin):
    meta = checked(src / "diagnostic.json", probe_pin)
    inputs = meta["inputs"]
    update.verify_inputs(inputs)
    raw = (frame["PERF"] / "FrameMeter.cs").read_bytes().replace(b"\r\n", b"\n")
    detailed = raw.split(b"\n", 1)[1].split(b"#else\n", 1)[0]
    require(meta["schema"] == "nova.frameprobe.build.v1" and inputs["profile"] == "pack"
            and inputs["application"] in ("starfall", "starport")
            and meta["host"]["FrameMeter.cs"] == sha256(detailed).hexdigest(), "ordinary v2 player required")
    manifest = checked(src / "app/business/manifest.json", inputs["A"]["manifestPin"])
    files = manifest["baseline"]["files"]
    cfg = checked(src / "app/application.json", files["application.json"])
    require(cfg["project"] == inputs["application"] and cfg["profile"] == "pack"
            and manifest["baselineSha256"] == inputs["baselinePin"]
            and files["Nova.Desktop.dll"] == inputs["hostPin"], "different application")
    return meta, files, (cfg["width"], cfg["height"])


def review(out, src, inputs, files, canvas, version, phase):
    folder = out / phase
    initial = phase == "confirm"
    game = inputs["application"].capitalize()
    cp, mp = pin(folder / "capture.json"), pin(folder / "tmp/frame-meter.json")
    continuity = frame["review"](folder, cp, mp, inputs, version)
    trace = checked(folder / "capture.json", cp)
    meter = checked(folder / "tmp/frame-meter.json", mp)
    health = update.health(inputs, folder, version, first=initial)
    require(tuple(trace["canvas"]) == canvas and trace["argv"] == [str(src / "app" / (game + ".exe"))]
            and PureWindowsPath(trace["local"]) == out / "local" and PureWindowsPath(trace["cwd"]) == folder / "cwd",
            "unrelated installation or account")
    boot["profile_check"](folder, trace, health, files, update.expected(inputs, version))
    seen = boot["drive"](boot["Playback"](folder, trace), game, initial)
    report = dict(continuity=continuity, healthPin=trace["healthPin"], timing=boot["timings"](trace, seen),
                  visible=seen, start=trace["start"], end=trace["end"], pid=trace["pid"], hwnd=trace["hwnd"])
    if not initial:
        lp = pin(out / "lock.json")
        state = checked(out / "lock.json", lp)
        report.update(lockPin=lp, held=record["timing"]["assess"](trace, meter, state, seen))
    return report


def replay(out, src, probe_pin, version):
    meta, files, canvas = inputs_for(src, probe_pin)
    inputs = meta["inputs"]
    business = out / "local/Nova" / inputs["application"] / "pack/business"
    selection = business / inputs["baselinePin"] / "selection.json"
    result = dict(schema="nova.diagnostic.first-input.v1", probePin=probe_pin, game=inputs["application"],
                  version=version, oracle=boot["course"].PINS, inputs=inputs)
    slots = []
    if version == "B":
        ready = update.publish(inputs, None, out / "stage")
        before, confirmed = [update.snapshot(inputs, None, out / "confirm-state", s) for s in ("before", "after")]
        left, right = [update.snapshot(inputs, None, out / "record-state", s) for s in ("before", "after")]
        update.verify_chain(inputs, ready, before, confirmed, first=True)
        update.verify_chain(inputs, ready, left, right, first=False)
        require(before["generation"] == 1 and left == right == confirmed and pin(selection) == right["pin"],
                "selection changed during cold launch")
        result["confirm"] = review(out, src, inputs, files, canvas, version, "confirm")
        result["selection"] = dict(ready=ready, confirmed=confirmed)
        slots.append(result["confirm"]["healthPin"])
    else:
        require(not selection.exists(), "unexpected A selection")
    trial = review(out, src, inputs, files, canvas, version, "record")
    if version == "B":
        require(ready["endNs"] / 1e9 < result["confirm"]["start"] < result["confirm"]["end"] < trial["start"],
                "overlapping confirmation or staging")
    slots.append(trial["healthPin"])
    require((business / "health.lock").read_bytes() == bytes([len(slots) - 1])
            and not list(business.glob("health-*.next"))
            and {p.name: pin(p) for p in business.glob("health-*.json")} ==
            {f"health-{i:02}.json": value for i, value in enumerate(slots)}, "wrong health slot or rollover")
    result["record"] = trial
    return result


def main():
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--probe-pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--version", choices=("A", "B"), required=True)
    parser.add_argument("--dotnet", type=Path)
    parser.add_argument("--exclusive-desktop", action="store_true")
    parser.add_argument("--report-pin")
    args = parser.parse_args()
    live = args.mode == "live"
    require(live == args.exclusive_desktop and live == bool(args.dotnet) and live != bool(args.report_pin),
            "live requires --dotnet and --exclusive-desktop, replay requires --report-pin")
    src, out = args.probe.resolve(strict=True), args.out.resolve()
    require(not out.is_relative_to(src) and not out.is_relative_to(frame["ROOT"]), "separate external output required")
    path = out / "report.json"
    if live:
        meta, files, canvas = inputs_for(src, args.probe_pin)
        issuer = src / "work/compiled/issuer/Nova.Issuer.dll"
        require(pin(issuer) == meta["issuer"], "different issuer")
        session = update.Live(src / "app", src / "candidate", args.dotnet.resolve(strict=True), issuer,
                              meta["trust"], meta["inputs"]["sdkPin"])
        require(session.inputs == meta["inputs"], "wrong v2 pair")
        record["capture"](out, session, canvas, args.version)
        boot["save"](path, replay(out, src, args.probe_pin, args.version))
        args.report_pin = pin(path)
    saved = checked(path, args.report_pin)
    result = replay(out, src, args.probe_pin, args.version)
    require(saved == json.loads(json.dumps(result, allow_nan=False)), "first input replay changed")
    print(json.dumps(dict(ok=True, reportPin=args.report_pin, game=result["game"], version=args.version,
                          **result["record"]["held"])))


if __name__ == "__main__":
    main()
