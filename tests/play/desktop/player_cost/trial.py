"""Starfall on a rebuilt test installation. This path cannot attest a sealed release."""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run
from run import require


def trial(args):
    live = args.mode == "live"
    require(live == args.exclusive_desktop and live != bool(args.report_pin), "wrong mode")
    config = run.routes.pinned(args.config, args.pin)
    out = args.out.resolve()
    require(not out.is_relative_to(run.routes.ROOT)
            and not any(out.is_relative_to(Path(config[key]).resolve()) for key in ("app", "candidate")),
            "separate output required")
    suite = run.load("battle_trial", run.DESKTOP / "fall_pack/run.py")
    suite.CASES = tuple(c for c in suite.CASES if c.name == args.case)
    require(len(suite.CASES) == 1, "missing trial")
    cards = suite.battle.load_cards(args.oracle)
    path = out / "trial.json"

    def build(driver):
        evidence = suite.exercise(out, inputs, cards, driver)
        return dict(schema="nova.starfall.rebuilt.v1", configPin=args.pin, case=args.case,
                    inputs=inputs, evidence=evidence)

    if live:
        session = suite.update.Live(**config)
        inputs = session.inputs
        out.mkdir()
        evidence = build(session)
        session.check()
        run.save(path, evidence)
        args.report_pin = run.pin(path)
    recorded = run.routes.pinned(path, args.report_pin)
    inputs = recorded["inputs"]
    require(recorded == build(None), "different replay")
    result = recorded["evidence"]["cases"][args.case]
    print(json.dumps(dict(verified=True, case=args.case, pin=args.report_pin,
                          outcome=result["outcome"], frames=result["frames"])))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    parser.add_argument("case", choices=("a7", "a8", "b7", "b8"))
    parser.add_argument("--exclusive-desktop", action="store_true")
    parser.add_argument("--pin", required=True)
    parser.add_argument("--report-pin")
    for arg in ("config", "out", "oracle"):
        parser.add_argument("--" + arg, type=Path, required=True)
    trial(parser.parse_args())
