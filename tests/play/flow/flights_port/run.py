"""PLRACE-03. Drive installed Starport A by Windows messages, or recheck a pinned capture offline."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from itinerary import ACTIONS, CASES, HERE, MS100, ORACLE, ROOT, SIZES, group, load, require
from review import pin, review


def installation(app):
    manifest = json.loads((app / "business/manifest.json").read_bytes())
    config = json.loads((app / "application.json").read_bytes())
    baseline = manifest["baseline"]
    require(config["profile"] == baseline["profile"] == "preview" and
            config["project"] == baseline["application"] == "starport" and
            config["sdkId"] == baseline["sdk"] and baseline["target"] == "win-x64" and
            baseline["backend"] == "CoreCLR" and manifest["entry"] == "Project.Game" and
            manifest["version"] == "A", "expected an installed Starport preview A")
    paths = dict(exe="Starport.exe", desktop="Nova.Desktop.dll", business="business/Game.Business.dll",
                 manifest="business/manifest.json", configuration="application.json",
                 surface="NovaSurface.dll", preview="NovaDirectPreview.dll")
    stamps = {key: pin(app / file) for key, file in paths.items()}
    require(stamps["business"] == manifest["moduleSha256"] and
            all(stamps[key] == baseline["files"][file] for key, file in paths.items()
                if not file.startswith("business/")), "installed A bytes changed")
    return dict(stamps, sdkId=config["sdkId"], sourceRevision=config["sourceRevision"],
                baseline=manifest["baselineSha256"])


def _capture(app, out, route, guest=None):
    sys.path.insert(0, str(HERE.parent / "driver"))
    try:
        from window import Window
    finally:
        sys.path.pop(0)
    local = out / "users" / ("pilot" if route.key == "restart" else route.key)
    with Window(app, out / route.key, route.canvas, SIZES[route.size], local=local) as client:
        for step in route.steps:
            if step.name == "after-second":
                _capture(app, out, guest)
            if step.focus:
                client.cancel("focus")
            client.frame(step.name, MS100 if step.focus else step.ns, mouse=step.mouse, sample=step.sample)


def _isolation(results):
    a, b, restart = (results[key] for key in ("pilot", "guest", "restart"))
    timeline = a["milestones"]
    require(a["pid"] != b["pid"] and
            timeline["before-second"]["observed"] < b["firstObserved"] < b["lastObserved"] <
            timeline["after-second"]["observed"] < a["lastObserved"] < restart["firstObserved"],
            "missing concurrent guest or fresh restart")
    require(len({timeline[name]["screen"] for name in
                 ("before-second", "after-second", "restore", "old-release")}) == 1,
            "second instance or stale release affected original flight")
    require(timeline["new-land"]["p"] < 1 and a["landingFrame"] and not b["decisions"] and
            len(restart["decisions"]) == 1, "unexpected guest, restart, or resumed flight")
    require(a["local"] == restart["local"] != b["local"], "restart or guest data mixed")


def audit(out, cases, inputs, stamps):
    results = {}
    for case in cases:
        for route in group(case, inputs):
            results[route.key] = review(out / route.key, route, stamps)
    if "isolation" in cases:
        _isolation(results)
    require(len({r["session"] for r in results.values()}) == len(results), "session reused")
    requests = [request for r in results.values() for request in r["decisions"]]
    require(len(set(requests)) == len(requests), "reused action ID across instances")
    return dict(ok=True, schema="nova.play.starport.preview.v1", task="PLRACE-03", game="Starport",
                profile="preview", business="A", oracle={"expected.json": ORACLE, "actions.json": ACTIONS},
                application=stamps, cases=cases, complete=tuple(cases) == CASES, windows=len(results),
                frames=sum(r["frames"] for r in results.values()), actions=len(requests),
                samples=sum(r["sampleCount"] for r in results.values()), runs=results)


def _save(path, item):
    with path.open("x", encoding="utf-8", newline="\n") as file:
        json.dump(item, file, indent=2, ensure_ascii=False, allow_nan=False, sort_keys=True)
        file.write("\n")


def verify(folder, expected, inputs):
    path = folder / "report.json"
    require(pin(path) == expected, "wrong Starport capture pin")
    previous = json.loads(path.read_bytes())
    cases = previous["cases"]
    require(tuple(cases) == CASES or (len(cases) == 1 and cases[0] in CASES), "wrong scope")
    fresh = audit(folder, cases, inputs, previous["application"])
    require(json.loads(json.dumps(fresh, allow_nan=False)) == previous, "independent replay differs")
    return fresh


def collect(app, out, cases, inputs):
    require(not out.exists() and not out.is_relative_to(ROOT) and not out.is_relative_to(app),
            "use a new external output, outside the game installation")
    before = installation(app)
    out.mkdir(parents=True)
    phase = "launch"
    try:
        for case in cases:
            phase = case
            paths = group(case, inputs)
            if case == "isolation":
                pilot, guest, restart = paths
                _capture(app, out, pilot, guest)
                _capture(app, out, restart)
            else:
                for route in paths:
                    _capture(app, out, route)
        phase = "review"
        require(installation(app) == before, "application changed during capture")
        result = audit(out, cases, inputs, before)
        _save(out / "report.json", result)
        return result
    except Exception as error:
        _save(out / "failure.json", dict(ok=False, phase=phase, reason=str(error), application=before))
        raise


def main():
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    source = cli.add_mutually_exclusive_group(required=True)
    source.add_argument("--app", type=Path, help="installed Starport A preview directory")
    source.add_argument("--verify", type=Path, help="capture directory, no window or game required")
    cli.add_argument("--out", type=Path, help="new external capture directory")
    cli.add_argument("--oracle", type=Path, help="optional sealed expected.json and actions.json directory")
    cli.add_argument("--case", choices=CASES, help="run one group, default all")
    cli.add_argument("--pin", help="SHA-256 of the report for --verify")
    args = cli.parse_args()
    inputs = load(args.oracle)
    if args.app:
        if not args.out or args.pin:
            cli.error("--app requires --out and does not accept --pin")
        folder = args.out.resolve()
        result = collect(args.app.resolve(strict=True), folder, (args.case,) if args.case else CASES, inputs)
    else:
        if not args.pin or args.out or args.case:
            cli.error("--verify requires --pin and accepts neither --case nor --out")
        folder = args.verify.resolve(strict=True)
        result = verify(folder, args.pin, inputs)
    print(json.dumps(dict(ok=True, complete=result["complete"], windows=result["windows"],
                          frames=result["frames"], samples=result["samples"], actions=result["actions"],
                          pin=pin(folder / "report.json"))))


if __name__ == "__main__":
    main()
