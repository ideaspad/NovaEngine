"""Starfall PLRACE-01/02 installed-A preview. Device use requires a Windows-GPU reservation."""
from __future__ import annotations

import argparse
from contextlib import nullcontext
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
from flight_proof import CARDS, PINS, digest, oracle, require
from recording import Session, save
from play import run_flight

EXTRAS = {"recovery": "death", "midpoint": "midpoint", "locked": "six", "revisit": "eight"}
CASES = (*CARDS, *EXTRAS)


def encode(value):
    return (json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2) + "\n").encode()


def installed(app):
    model = json.loads((app / "application.json").read_bytes())
    require(model["profile"] == "preview" and model["project"] == "starfall"
            and (model["width"], model["height"]) == (960, 540), "expected a Starfall A development installation")
    return {p: digest((app / p).read_bytes()) for p in
            ("application.json", "Starfall.exe", "Nova.Desktop.dll", "business/Game.Business.dll",
             "business/manifest.json", "NovaSurface.dll", "NovaDirectPreview.dll")}


def execute(app, out, cases, cards, pins, api=None):
    results = {}
    for case in cases:
        target = app
        if case == "recovery":
            target = out / "recovery-copy"
            if api:
                shutil.copytree(app, target)
        plan = EXTRAS.get(case, case)
        user = out / "local" / case
        require(not api or not user.exists(), "not an empty local account")
        prior = None
        # The revisit case has its own, otherwise unused account. It runs two
        # independent cold starts with two different real wins.
        sessions = [("revisit-first", "six"), (case, plan)] if case == "revisit" else [(case, plan)]
        for name, route in sessions:
            folder = out / name
            try:
                with (api(target, folder, local=user) if api else nullcontext()) as driver:
                    audit = Session(folder, user, driver)
                    host = audit.start["host"]
                    require(host["sha256"] == pins["Nova.Desktop.dll"] and
                            host["moduleSha256"] == pins["business/Game.Business.dll"] and
                            host["manifestSha256"] == pins["business/manifest.json"],
                            "window is from another installed host or module")
                    report = run_flight(audit, name, cards[route], target, prior)
                report.update(audit.summary())
                if prior:
                    require(report["session"] != results["revisit-first"]["session"] and
                            report["ledgers"]["opening"] == results["revisit-first"]["ledgers"]["after-retry"],
                            "the prior account was not preserved across cold start")
                prior = report["ticket"]
                results[name] = report
                if api:
                    save(folder / "proof.json", encode(report))
            except Exception as exc:
                raise ValueError(f"{name}: {exc}") from exc
    return results


def record(app, out, cases, cards):
    app = app.resolve(strict=True)
    out = out.resolve()
    require(not out.is_relative_to(ROOT) and not app.is_relative_to(ROOT) and
            not out.is_relative_to(app) and not app.is_relative_to(out) and not out.exists(),
            "use a separate installed copy and a new external output")
    pins = installed(app)
    sys.path.insert(0, str(HERE.parent / "driver"))
    from window import Window
    out.mkdir(parents=True)
    info = dict(schema="nova.starfall.preview.v1", ok=False, game="Starfall", profile="preview",
                started=datetime.now(timezone.utc).isoformat(), selected=list(cases), oracle=PINS, inputs=pins)
    try:
        results = execute(app, out, cases, cards, pins, Window)
        require(installed(app) == pins, "installation changed during capture")
        info.update(cases=results, ok=True, frames=sum(r["frames"] for r in results.values()),
                    samples=sum(r["samples"] for r in results.values()))
    except Exception as exc:
        info["failure"] = str(exc)
        raise
    finally:
        info["ended"] = datetime.now(timezone.utc).isoformat()
        save(out / "report.json", encode(info))
    return info


def verify(out, pin, cards):
    raw = (out / "report.json").read_bytes()
    require(digest(raw) == pin, "wrong report digest")
    info = json.loads(raw)
    cases = info["selected"]
    require(info["schema"] == "nova.starfall.preview.v1" and info["ok"] is True and
            info["game"] == "Starfall" and info["profile"] == "preview" and info["oracle"] == PINS and
            cases and len(set(cases)) == len(cases) and set(cases) <= set(CASES), "invalid report")
    results = execute(None, out, cases, cards, info["inputs"])
    require(json.loads(encode(results)) == info["cases"] and
            sum(r["frames"] for r in results.values()) == info["frames"] and
            sum(r["samples"] for r in results.values()) == info["samples"], "replay disagrees with original")
    return info


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path, help="freshly installed preview directory, contains Starfall.exe")
    mode.add_argument("--verify", metavar="SHA256", help="CPU-only replay, use the original report digest")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--case", action="append", choices=CASES)
    parser.add_argument("--oracle", type=Path, help="directory containing expected.json and actions.json")
    args = parser.parse_args()
    if args.case and (args.verify or len(set(args.case)) != len(args.case)):
        parser.error("--case cannot be duplicated or used with --verify")
    cards = oracle(args.oracle)
    if args.app:
        report = record(args.app, args.out, args.case or CASES, cards)
    else:
        report = verify(args.out, args.verify, cards)
    print(json.dumps(dict(ok=True, cases=list(report["cases"]), frames=report["frames"],
                          samples=report["samples"], pin=digest((args.out / "report.json").read_bytes()))))


if __name__ == "__main__":
    main()
