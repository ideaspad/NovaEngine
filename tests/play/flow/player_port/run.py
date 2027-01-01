"""PLRACE-03 / PLROUND-01. External Starport player operation and offline replay."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from review import digest, review
from scenarios import CASES, PINS, cards, plan
from visual import ROOT, require


def perform(window, app, out, canvas, controls, case, *, local=None):
    with window(app, out / case, canvas, local=local) as w:
        times = {}
        for event in plan(case, controls):
            if event.after:
                w.until(times[event.after] + event.delay)
            elif event.delay:
                w.wait(event.delay)
            name = event.name
            if event.op == "capture":
                w.read(name)
            elif event.op == "down":
                times[name] = w.down(name, event.value)
            elif event.op == "up":
                times[name] = w.up(name, event.value)
            elif event.op == "cancel":
                w.cancel(name)
            elif event.op == "minimize":
                w.minimize()
            elif event.op == "background":
                with w.background():
                    perform(window, app, out, canvas, controls, "second")
            else:
                raise ValueError(event.op)
    if case == "instances":
        perform(window, app, out, canvas, controls, "restart", local=w.local)


def selected(case):
    require(case in ("all", *CASES), "unknown case")
    return CASES if case == "all" else (case,)


def installation(app, available):
    config = json.loads((app / "application.json").read_bytes())
    canvas = config["width"], config["height"]
    require(config["profile"] == "pack" and config["project"] == "starport" and canvas in available,
            "expected installed Starport player at one of the five PLCASE sizes")
    return canvas, dict(exePin=digest(app / "Starport.exe"),
                        manifestPin=digest(app / "business/manifest.json"),
                        modulePin=digest(app / "business/Game.Business.dll"))


def write(out, report):
    with (out / "report.json").open("x", encoding="utf-8", newline="\n") as handle:
        json.dump(report, handle, ensure_ascii=False, allow_nan=False, indent=2)
        handle.write("\n")


def drive(app, out, case, available):
    sys.path.insert(0, str(HERE.parent / "player"))
    from player_window import Window

    app, out = app.resolve(strict=True), out.resolve()
    require(app.is_dir() and not out.exists() and not out.is_relative_to(ROOT)
            and not app.is_relative_to(ROOT) and not out.is_relative_to(app),
            "expected an installed directory and fresh external output")
    canvas, pins = installation(app, available)
    out.mkdir(parents=True)
    report = dict(ok=False, schema="nova.starport.player.v1", game="Starport", profile="pack", version="A",
                  case=case, pins=pins, oracle=PINS, canvas=list(canvas), cases={})
    try:
        for key in selected(case):
            print(f"{key}: {canvas[0]}x{canvas[1]}", flush=True, file=sys.stderr)
            perform(Window, app, out, canvas, available[canvas], key)
            report["cases"][key] = review(out / key, key, canvas, available[canvas], pins)
            require((canvas, pins) == installation(app, available), "installed package changed")
        report["ok"] = True
    except Exception as error:
        report.update(firstFailure=key, reason=str(error))
        raise
    finally:
        write(out, report)
    return out, report


def verify(out, pin, available):
    source = out / "report.json"
    require(digest(source) == pin, "report hash mismatch")
    report = json.loads(source.read_bytes())
    canvas = tuple(report["canvas"])
    require(report["schema"] == "nova.starport.player.v1" and report["ok"] is True and report["oracle"] == PINS
            and report["game"] == "Starport" and report["profile"] == "pack" and report["version"] == "A"
            and canvas in available and set(report["pins"]) == {"exePin", "manifestPin", "modulePin"},
            "invalid starting receipt")
    rows = {key: review(out / key, key, canvas, available[canvas], report["pins"]) for key in selected(report["case"])}
    require(rows == report["cases"], "offline result differs")
    return out, report


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path)
    mode.add_argument("--verify", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--pin")
    parser.add_argument("--oracle", type=Path)
    parser.add_argument("--case", choices=("all", *CASES))
    args = parser.parse_args()
    options = cards(args.oracle)
    if args.app:
        if not args.out or args.pin:
            parser.error("--app requires --out and no --pin")
        out, report = drive(args.app, args.out, args.case or "all", options)
    else:
        if not args.pin or args.out or args.case:
            parser.error("--verify requires --pin and no --out or --case")
        out, report = verify(args.verify, args.pin, options)
    print(json.dumps(dict(ok=True, pin=digest(out / "report.json"), cases=list(report["cases"]),
                          canvas=report["canvas"])))


if __name__ == "__main__":
    main()
