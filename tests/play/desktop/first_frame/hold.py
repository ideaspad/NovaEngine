"""Hold only this fresh A account's health.lock while the first frame returns."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path, PureWindowsPath
from runpy import run_path
import sys
from threading import Event
from time import monotonic, sleep

HERE = Path(__file__).resolve().parent
frame = run_path(str(HERE / "run.py"))
require, checked, pin = frame["require"], frame["checked"], frame["pin"]
sys.path.insert(0, str(HERE.parent / "boot_times"))
from route import Playback, drive, prepare
from player_window import Window, desktop
sys.path.insert(0, str(HERE.parent / "fall_pack"))
from rollback import hold
update = run_path(str(HERE.parents[1] / "flow/driver/update.py"))


def save(path, data):
    with path.open("x", encoding="utf8") as stream:
        json.dump(data, stream, allow_nan=False, indent=2)


def assess(meter, trace, lock, expected):
    """Test actual overlap. Missing the target interval is inconclusive and cannot pass."""
    first, second = meter["rows"][:2]
    hz = meter["frequency"]
    start, end = lock["releaseBegin"], lock["releaseEnd"]
    require(lock["error"] == 32 and lock["acquired"] <= trace["start"] < lock["windowAt"]
            and lock["windowAt"] <= start <= end <= trace["ready"]
            and .8 <= start-lock["windowAt"] <= 1 and first["Surface"]/hz <= first["Presented"]/hz < start,
            "lock did not cover startup")
    overlap = start-first["Presented"]/hz
    require(.25 <= overlap <= .9, "insufficient or excessive overlap")
    extra = sum(r["Surface"]/hz < start for r in meter["rows"][1:])
    if expected == "blocked":
        require(first["End"]/hz >= end and not extra, "synchronous wait not observed")
    else:
        require(expected == "progress" and second["Surface"]/hz < start and extra > 0,
                "no further Surface before release")
    return dict(expected=expected, overlapNs=round(overlap*1e9), subsequentReturnsBeforeRelease=extra)


def hold_until(path, acquired, visible, state):
    with hold(path) as error:
        state.update(error=error, acquired=monotonic())
        acquired.set()
        require(visible.wait(22), "no player window")
        if "windowAt" in state:
            sleep(max(0, state["windowAt"]+.8-monotonic()))
        state["releaseBegin"] = monotonic()
    state["releaseEnd"] = monotonic()


def capture(out, live, game):
    state, acquired, visible = {}, Event(), Event()

    class Timed(Window):
        def _activate(self, previous, deadline, *, startup=False):
            require(startup and "windowAt" not in state, "unexpected reactivation")
            state["windowAt"] = monotonic()
            visible.set()
            return super()._activate(previous, deadline, startup=startup)

    cfg = json.loads((live.app / "application.json").read_bytes())
    canvas = (cfg["width"], cfg["height"])
    prepare(game, canvas)
    require(not desktop._Desktop().find(None, None, "Nova.Application.Surface", None), "busy desktop")
    os.environ["NOVA_TEST_PLAYER_FOCUS"] = "restore"
    out.mkdir()
    window = Timed(live.app, out / "record", canvas, local=out / "local",
                   expected_business=update["expected"](live.inputs, "A"))
    guard = window.save_root / "business/health.lock"
    guard.parent.mkdir(parents=True)
    guard.touch(exist_ok=False)
    try:
        with ThreadPoolExecutor(max_workers=1) as pool:
            pending = pool.submit(hold_until, guard, acquired, visible, state)
            try:
                if not acquired.wait(5):
                    if pending.done():
                        pending.result()
                    raise TimeoutError("lock setup failed")
                with window:
                    pending.result()
                    drive(window, game, False)
                    window.wait(.9)
            finally:
                visible.set()
    finally:
        save(out / "lock.json", state)
    live.check()


def replay(out, inputs, probe_pin, expected):
    folder = out / "record"
    lock = out / "lock.json"
    trace = folder / "capture.json"
    meter = folder / "tmp/frame-meter.json"
    cp, mp, lp = pin(trace), pin(meter), pin(lock)
    result = frame["review"](folder, cp, mp, inputs, "A")
    run = checked(trace, cp)
    local = PureWindowsPath(run["local"])
    require(local.name == "local" and PureWindowsPath(run["cwd"]) == local.parent / "record/cwd"
            and run["health"]["attempt"] is None and run["health"]["generation"] == 0
            and run["health"]["recovery"] is None, "not a fresh A account")
    root = out / "local/Nova" / inputs["application"] / "pack/business"
    require((root / "health.lock").read_bytes() == b"\0" and pin(root / "health-00.json") == run["healthPin"]
            and len(list(root.glob("health-*.json"))) == 1, "missing or reused receipt")
    timing = assess(checked(meter, mp), run, checked(lock, lp), expected)
    visible = drive(Playback(folder, run), inputs["application"].capitalize(), False)
    return dict(schema="nova.diagnostic.health-lock.v1", probePin=probe_pin, lockPin=lp, timing=timing,
                continuity=result, visual=visible)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    parser.add_argument("probe", type=Path)
    parser.add_argument("probe_pin")
    parser.add_argument("out", type=Path)
    parser.add_argument("--expect", required=True, choices=("blocked", "progress"))
    parser.add_argument("--report-pin")
    parser.add_argument("--dotnet", type=Path)
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    live = args.mode == "live"
    require(live == args.exclusive_desktop and live == bool(args.dotnet) and live != bool(args.report_pin),
            "live requires --exclusive-desktop and --dotnet, replay requires --report-pin")
    src, out = args.probe.resolve(strict=True), args.out.resolve()
    require(not out.is_relative_to(src) and not out.is_relative_to(frame["ROOT"]), "external output required")
    meta = checked(src / "diagnostic.json", args.probe_pin)
    inputs = meta["inputs"]
    update["verify_inputs"](inputs)
    require(inputs["application"] in ("starfall", "starport") and inputs["profile"] == "pack"
            and "FrameMeter.cs" in meta["host"], "expected diagnostic pack")
    report = out / "report.json"
    if live:
        issuer = src / "work/compiled/issuer/Nova.Issuer.dll"
        require(pin(issuer) == meta["issuer"], "issuer mismatch")
        session = update["Live"](src / "app", src / "candidate", args.dotnet.resolve(strict=True),
                                 issuer, meta["trust"], inputs["sdkPin"])
        require(inputs == session.inputs, "wrong diagnostic pair")
        capture(out, session, inputs["application"].capitalize())
        save(report, replay(out, inputs, args.probe_pin, args.expect))
        args.report_pin = pin(report)
    expected = checked(report, args.report_pin)
    proof = replay(out, inputs, args.probe_pin, args.expect)
    require(expected == json.loads(json.dumps(proof, allow_nan=False)), "different hold replay")
    print(json.dumps(dict(ok=True, reportPin=args.report_pin, **proof["timing"])))


if __name__ == "__main__":
    main()
