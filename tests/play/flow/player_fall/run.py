"""Play installed Starfall A through its normal foreground HWND, or audit saved evidence offline."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from time import monotonic


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
from course import CASES, PINS, SIZE, itinerary, load_cards, require
import pixels
from review import pin, read, replay


FILES = ("Starfall.exe", "application.json", "Nova.Desktop.dll", "NovaSurface.dll",
         "business/manifest.json", "business/Game.Business.dll")


def write(path, value):
    with path.open("x", encoding="utf8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=False, allow_nan=False, indent=2)
        stream.write("\n")


def installation(app):
    cfg = read(app / "application.json")
    require(cfg["project"] == "starfall" and cfg["profile"] == "pack"
            and (cfg["width"], cfg["height"]) == SIZE and cfg["content"] == "delivery",
            "requires an installed Starfall player")
    return {name: pin(app / name) for name in FILES}


def collect(app, folder, card, plan, *, local=None):
    # No test command line and no input through stdin. The desktop owner handles
    # foreground changes and cancellation. Never write into the save directory.
    sys.path.insert(0, str(HERE.parent / "player"))
    from player_window import Window

    stamps, reads = {}, {}
    with Window(app, folder, SIZE, local=local) as player:
        require(player.divisor == 1 and player.size == SIZE, "requires an unscaled 960x540 client")

        def snapshot(key):
            src = player.save_root / "badge/ledger/ledger.json"
            require(0 < src.stat().st_size <= 1 << 20 and src.resolve(strict=True) == src, "missing local ledger")
            dest = folder / f"ledger-{key}.json"
            with dest.open("xb") as stream:
                stream.write(src.read_bytes())
            reads[key] = dict(time=monotonic(), sha256=pin(dest))

        # Let the three independently loaded motors reach the end of their preview.
        player.wait(.65)
        for event in itinerary(card, reopened=local is not None):
            name = event.name
            if event.after:
                player.until(event.deadline(stamps))
                # The game clock keeps advancing during a stalled capture. Never
                # send a sequence of overdue lane inputs to catch up with it.
                event.check_time(stamps, monotonic())
            if event.interrupt:
                player.down(name + "-down", event.point)
                player.wait(.12)
                player.minimize(.5)
                stamps[name] = player.up(name + "-up", event.point)
                continue
            if event.point is not None:
                stamps[name] = player.tap(name, event.point)
                event.check_time(stamps, stamps[name])
                continue
            image = player.read(name)
            event.check_time(stamps, image.time)
            stamps[name] = image.time
            if name in ("hangar", "returned", "late-release"):
                pixels.hangar(image)
                if name == "hangar":
                    snapshot("initial")
            if name in ("won", "lost"):
                snapshot("before")
                # Both a loss and an unfinished flight lack the claim button.
                # Require the result screen before pressing PLAY AGAIN.
                pixels.result(image, name == "won", plan["result"]["gems"])
                pixels.badge(image, ("OWNED" if local else "CLAIM") if name == "won" else None)
            if name in ("lost", "owned"):
                snapshot("after")
            if name in ("retry", "fresh"):
                snapshot("restored")
        write(folder / "ledger-reads.json", reads)


def attempts(cases):
    for key in cases:
        yield key, key
        if key == "6":
            yield key, "6-again"


def check_pair(primary, second):
    require(primary["healthStart"] != second["healthStart"] and primary["local"] == second["local"],
            "cold launch on the same isolated account was not proved")
    require(primary["ledger"]["after"] == second["ledger"]["initial"],
            "cold start did not recover the original grant")


def run(args, courses):
    app, out = args.app.resolve(strict=True), args.out.resolve()
    require(out != Path(out.anchor) and not out.exists() and not out.is_relative_to(ROOT)
            and not out.is_relative_to(app), "use a fresh external output")
    require(not app.is_relative_to(ROOT), "use an external installation")
    report = dict(schema="nova.play.player.starfall.v1", ok=False, game="Starfall", profile="pack",
                  business="A", oracle=PINS, clock="monotonic seconds, visible track estimates",
                  selection=args.case or list(CASES), installation=installation(app), cases={})
    out.mkdir(parents=True)
    try:
        for key, name in attempts(report["selection"]):
            print(f"Starfall {name}", flush=True)
            folder = out / name
            card, plan = courses[key]
            repeated = name != key
            collect(app, folder, card, plan, local=out / key / "local" if repeated else None)
            evidence = replay(folder, card, plan, report["installation"], repeated, app)
            report["cases"][name] = evidence
            if repeated:
                check_pair(report["cases"][key], evidence)
            write(folder / "review.json", evidence)
            require(installation(app) == report["installation"], "player files changed")
        report["ok"] = True
    except BaseException as error:
        report["failure"] = dict(attempt=name, reason=f"{type(error).__name__}: {error}")
        raise
    finally:
        write(out / "report.json", report)
    return out / "report.json"


def verify(root, expected_pin, courses):
    file = root / "report.json"
    require(pin(file) == expected_pin, "unexpected report")
    report = read(file)
    require(report["schema"] == "nova.play.player.starfall.v1" and report["ok"] is True
            and report["game"] == "Starfall" and report["profile"] == "pack"
            and report["business"] == "A" and report["oracle"] == PINS, "unexpected run")
    selected = report["selection"]
    require(selected and set(selected) <= set(CASES) and len(selected) == len(set(selected))
            and list(report["cases"]) == [name for _, name in attempts(selected)], "incomplete run")
    for key, name in attempts(selected):
        evidence = replay(root / name, *courses[key], report["installation"], name != key)
        require(evidence == report["cases"][name] == read(root / name / "review.json"), f"changed run {name}")
        if key != name:
            check_pair(report["cases"][key], evidence)
    return file


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path, help="folder containing the installed Starfall.exe")
    mode.add_argument("--verify", type=Path, help="existing report directory, does not start a process")
    parser.add_argument("--pin", help="independently recorded SHA-256 of report.json")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--case", choices=CASES, action="append", help="limit to one or more named routes")
    parser.add_argument("--oracle", type=Path, help="original expected.json and actions.json folder")
    args = parser.parse_args()
    courses = load_cards(args.oracle)
    if args.app:
        if not args.out or args.pin or (args.case and len(set(args.case)) != len(args.case)):
            parser.error("--app requires --out and unique --case values")
        result = run(args, courses)
    else:
        if not args.pin or args.out or args.case:
            parser.error("--verify requires --pin without --case or --out")
        result = verify(args.verify, args.pin, courses)
    print(json.dumps(dict(ok=True, report=str(result), sha256=pin(result),
                          cases=list(read(result)["cases"])), ensure_ascii=False))


if __name__ == "__main__":
    main()
