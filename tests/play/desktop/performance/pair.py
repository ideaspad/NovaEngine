"""Diagnostic route subsets only, using the same input and visual oracles as the pack suites."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import sys
from hashlib import sha256

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def pin(file):
    return sha256(file.read_bytes()).hexdigest()


def checked(path, expected):
    raw = path.read_bytes()
    if sha256(raw).hexdigest() != expected:
        raise ValueError(f"changed file: {path}")
    return json.loads(raw)


def run(args):
    probe = args.probe.resolve(strict=True)
    meta = checked(probe / "diagnostic.json", args.probe_pin)
    inputs = meta["inputs"]
    fall = inputs["application"] == "starfall"
    if not fall and inputs["application"] != "starport":
        raise ValueError("unexpected project")
    script = HERE.parent / ("fall_pack" if fall else "port_pack") / "run.py"
    spec = importlib.util.spec_from_file_location("pack_pair", script)
    suite = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(suite)
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.is_relative_to(probe):
        raise ValueError("choose an independent output")
    live = args.mode == "live"
    if live != args.exclusive_desktop or live == bool(args.report_pin) or live != bool(args.dotnet):
        raise ValueError("live needs --exclusive-desktop and --dotnet, replay needs --report-pin")
    if live:
        issuer = probe / "work/compiled/issuer/Nova.Issuer.dll"
        if pin(issuer) != meta["issuer"]:
            raise ValueError("issuer mismatch")
        session = suite.update.Live(probe / "app", probe / "candidate", args.dotnet.resolve(strict=True),
                                    issuer, meta["trust"], inputs["sdkPin"])
        if session.inputs != inputs:
            raise ValueError("diagnostic pair mismatch")
        os.environ["NOVA_TEST_PLAYER_FOCUS"] = "restore"
        out.mkdir()
    path = out / "pair.json"
    if fall:
        # Two fresh accounts, same eight-crystal route, no in-process staging.
        suite.CASES = tuple(c for c in suite.CASES if c.name in ("a8", "b8"))
        if len(suite.CASES) != 2:
            raise ValueError("missing paired routes")
        suite.CASES = tuple(sorted(suite.CASES, key=lambda c: c.version))
        courses = suite.battle.load_cards(args.oracle)
        exercise = lambda driver: suite.exercise(out, inputs, courses, driver)
    else:
        # Through the first landing, baseline and cold match. Staged is a transition.
        suite.CASES = ("baseline", "staged", "cold")
        controls = suite.cards(args.oracle)[suite.CANVAS]
        exercise = lambda driver: suite.evaluate(out, inputs, controls, inputs["A"]["manifestPin"],
                                                inputs["trustPin"], driver)
    def diagnostic(driver):
        report = exercise(driver)
        report["task"] = "PLROUND-03 diagnostic subset"
        report["probePin"] = args.probe_pin
        root = out / "captures" if fall else out
        for case, record in report["cases"].items():
            record["meterPin"] = pin(root / case / "tmp/frame-meter.json")
        return report

    if live:
        report = diagnostic(session)
        with path.open("x", encoding="utf8") as f:
            json.dump(report, f, allow_nan=False, indent=2)
        args.report_pin = pin(path)
    expected = checked(path, args.report_pin)
    result = diagnostic(None)
    if json.loads(json.dumps(result, allow_nan=False)) != expected:
        raise ValueError("diagnostic replay mismatch")
    print(json.dumps(dict(ok=True, reportPin=args.report_pin, routes=list(result["cases"]))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    for opt in ("probe", "out", "dotnet", "oracle"):
        parser.add_argument("--" + opt, type=Path, required=opt in ("probe", "out"))
    parser.add_argument("--probe-pin", required=True)
    parser.add_argument("--report-pin")
    parser.add_argument("--exclusive-desktop", action="store_true")
    run(parser.parse_args())
