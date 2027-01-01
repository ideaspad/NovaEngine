"""PLROUND-02 preview. Play Starfall A, stage a signed B, and verify its first and later launches."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
from badge_flight import encoded, proof, require
from rounds import execute
from recording import save
from update import Live, verify_inputs


SCHEMA = "nova.starfall.transition.v1"


def summary(cases):
    return dict(windows=len(cases), frames=sum(x["frames"] for x in cases.values()),
                samples=sum(x["samples"] for x in cases.values()),
                staged=sum("ready" in x["transition"] for x in cases.values()),
                outcomes={key: row["outcome"] for key, row in cases.items()})


def record(out, args, cards):
    require(not out.exists() and not out.is_relative_to(ROOT)
            and not out.is_relative_to(args.app.resolve()) and not out.is_relative_to(args.candidate.resolve()),
            "use a new external output separate from the installation and candidate")
    out.mkdir(parents=True)
    report = dict(schema=SCHEMA, started=datetime.now(timezone.utc).isoformat(),
                  oracle=proof.PINS, physicalOfflineTest=False, ok=False)
    try:
        live = Live(args.app, args.candidate, args.dotnet, args.issuer, args.trust, args.sdk_pin)
        require(live.inputs["application"] == "starfall" and live.inputs["profile"] == "preview",
                "expected Starfall preview")
        report["inputs"] = live.inputs
        cases = execute(out, cards, live.inputs, live, live.app)
        live.check()
        report.update(ok=True, cases=cases, summary=summary(cases))
    except Exception as error:
        report["failure"] = str(error)
        raise
    finally:
        report["ended"] = datetime.now(timezone.utc).isoformat()
        save(out / "report.json", encoded(report))
    return report


def replay(out, pin, cards):
    raw = (out / "report.json").read_bytes()
    require(proof.digest(raw) == pin, "changed report")
    report = json.loads(raw)
    require(report["schema"] == SCHEMA and report["ok"] is True and report["oracle"] == proof.PINS
            and report["physicalOfflineTest"] is False, "unaccepted capture")
    verify_inputs(report["inputs"])
    cases = execute(out, cards, report["inputs"])
    require(encoded(cases) == encoded(report["cases"]) and summary(cases) == report["summary"],
            "replay does not agree with the original evidence")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--oracle", type=Path)
    parser.add_argument("--verify", metavar="SHA256")
    for name in ("app", "candidate", "issuer", "dotnet"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--trust", help="trusted public SPKI in base64")
    parser.add_argument("--sdk-pin")
    args = parser.parse_args()
    options = args.app, args.candidate, args.issuer, args.dotnet, args.trust, args.sdk_pin
    if (args.verify and any(options)) or (not args.verify and not all(options)):
        parser.error("pass --verify alone or provide app, candidate, issuer, dotnet, trust and sdk-pin")
    out = args.out.resolve()
    cards = proof.oracle(args.oracle)
    result = replay(out, args.verify, cards) if args.verify else record(out, args, cards)
    print(json.dumps(dict(ok=True, pin=proof.digest((out / "report.json").read_bytes()), **result["summary"])))


if __name__ == "__main__":
    main()
