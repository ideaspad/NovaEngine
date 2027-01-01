"""PLTRACE-03. Record the installed desktop A or recheck a pinned run without starting either game."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import proofs
from recordings import ORACLE_PIN, ROOT, ROUTE, document, inventory, need, oracle, pin, record
from traces import Agent, YES, NO, UNKNOWN


def read_capture(root, name, discovered, card, divisor):
    work = root / name
    log = json.loads((work / "capture.json").read_bytes())
    need(log["closed"] and log["returncode"] == 0 and log["exit"]["frames"] == len(log["frames"]),
         f"Incomplete {name} recording")
    frames = proofs.check_session(log, discovered, card, divisor)
    info = dict(session=log["start"]["session"], pid=log["pid"], frames=len(frames),
                commandCount=log["frames"][-1]["latestSeq"], queries=len(log["queries"]),
                clientSamples=sum(bool(f.get("file")) for f in frames.values()))
    return work, log, frames, info


def check_badge(source, agent, discovered, refs):
    plan = refs["starfall"]["plans"][ROUTE]
    work, log, frames, info = read_capture(source, "badge", discovered, (plan["width"], plan["height"]), 1)
    facts = proofs.credit(work, log, frames, plan)
    agent.badge(log, frames, facts, work / "entries")
    return dict(badge=dict(info, route=ROUTE, ledger=facts))


def check_port(source, agent, discovered, refs):
    cards = refs["starport"]["reference"]["cards"]
    work, log, frames, port = read_capture(source, "port", discovered, cards[0]["viewport"], 2)
    path = proofs.journey(work, frames, cards[0])
    port["trajectoryPin"] = document(agent.out / "trajectory.json", path)
    agent.route(log, frames, port["trajectoryPin"])

    work, log, frames, limits = read_capture(source, "limits", discovered, cards[-1]["viewport"], 1)
    path = proofs.rejection(work, frames, cards[-1])
    for name, zh in (("wrap-32", True), ("fresh", False)):
        path.append(proofs.flight(work, frames[name], cards[-1], 12, zh, True, divisor=1))
    limits["witnessPin"] = document(agent.out / "limits.json", path)
    agent.limits(log, frames, limits["witnessPin"])

    _, log, frames, readonly = read_capture(source, "readonly", discovered, cards[-1]["viewport"], 1)
    agent.readonly(log, frames)
    return dict(port=port, limits=limits, readonly=readonly)


def options():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--case", choices=("fall", "port", "all"), default="all")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", type=lambda p: Path(p).resolve(), help="Read-only replay of a completed report")
    mode.add_argument("--recheck", type=lambda p: Path(p).resolve(), help="Check a closed recording without a report")
    parser.add_argument("--recordings", type=lambda p: Path(p).resolve(),
                        help="Original recordings/ directory when --verify uses a report written by --recheck")
    for key in ("starfall", "starport", "oracle", "agent", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=key in {"out", "oracle", "agent"})
    for key in ("install-pin", "fall-manifest-pin", "port-manifest-pin", "pin"):
        parser.add_argument("--" + key, required=key == "install-pin")
    args = parser.parse_args()
    if bool(args.verify or args.recheck) != bool(args.pin):
        parser.error("Supply --pin with --verify (report.json SHA-256) or --recheck (recorded.json SHA-256)")
    if args.recordings and not args.verify:
        parser.error("--recordings applies to --verify only")
    return args


def validate(args):
    inputs = {}
    if args.case in ("fall", "all"):
        inputs["Starfall"] = (args.starfall, args.fall_manifest_pin)
    if args.case in ("port", "all"):
        inputs["Starport"] = (args.starport, args.port_manifest_pin)
    roots = [args.agent, ROOT]
    if args.verify or args.recheck:
        roots.append(args.verify or args.recheck)
    if args.recordings:
        roots.append(args.recordings)
    for game, (app, manifest) in inputs.items():
        need(app and manifest and app.is_dir(), f"Expected {game} preview and independent manifest pin")
        need(pin((app / "business/manifest.json").read_bytes()) == manifest, f"Wrong {game} manifest")
        need(not any(app.is_relative_to(root) or root.is_relative_to(app) for root in roots),
             "Use distinct installed directories")
        roots.append(app)
    need(not args.out.exists() and not any(args.out.is_relative_to(root) for root in roots),
         "Use a fresh external output")
    return inputs


def check_outputs(root, report):
    for name, query in report["queries"].items():
        need(name and name == Path(name).name and name != ".." and ":" not in name, "Invalid query directory")
        for key in ("capture", "request", "response"):
            path = root / name / (key + ".json")
            need(pin(path.read_bytes()) == query[key + "Pin"], f"Changed query evidence {name}/{key}")
    if "port" in report["sessions"]:
        for name, file, key in (("port", "trajectory.json", "trajectoryPin"), ("limits", "limits.json", "witnessPin")):
            need(pin((root / file).read_bytes()) == report["sessions"][name][key], f"Changed witness {file}")


def execute(args):
    inputs = validate(args)
    refs = oracle(args.oracle)
    previous = None
    prior = args.verify or args.recheck
    source = args.recordings or (prior or args.out) / "recordings"
    if prior:
        raw = (prior / ("report.json" if args.verify else "recorded.json")).read_bytes()
        need(pin(raw) == args.pin, "Wrong run digest")
        expected = json.loads(raw)
        if args.verify:
            previous = expected
            need(previous["ok"] and previous["case"] == args.case, "Wrong report or case")
            check_outputs(args.verify, previous)
            expected = previous["recordings"]
        need(expected and expected == inventory(source), "Raw evidence changed")
    # Check the agent and both manifests before starting a game. Never regenerate
    # evidence or an approval in response to a missing/expired observation.
    args.out.mkdir(parents=True)
    before = {k: inventory(v[0]) for k, v in inputs.items()}
    agent = Agent(args.agent, args.install_pin, args.out)
    discoveries = {k: agent.discover(k, *v) for k, v in inputs.items()}
    need(len({d["sdkId"] for d in discoveries.values()}) == 1, "Applications use different SDKs")
    sdk_id = next(iter(discoveries.values()))["sdkId"]
    if not prior:
        for game, (app, _) in inputs.items():
            record(app, source, discoveries[game], refs, game)
    sessions = {}
    original = inventory(source)
    document(args.out / "recorded.json", original)
    for game in inputs:
        info = agent.discover(game, *inputs[game], suffix="-recheck")
        need(info == discoveries[game], "Project or installation changed during recording")
        check = check_badge if game == "Starfall" else check_port
        sessions.update(check(source, agent, info, refs))
    need(len({v["session"] for v in sessions.values()}) == len(sessions), "Reused runtime")
    need(original == inventory(source), "Query mutated the original evidence")
    need(before == {k: inventory(v[0]) for k, v in inputs.items()}, "Query mutated an installation")
    counts = {k: sum(r["status"] == k for r in agent.reports.values()) for k in (YES, NO, UNKNOWN)}
    report = dict(schema="nova.play.trace-a.v1", ok=True, case=args.case, sdkId=sdk_id, reference=ORACLE_PIN,
                  installPin=args.install_pin, manifests={k: v[1] for k, v in inputs.items()},
                  sessions=sessions, queries=agent.reports, results=counts, recordings=original)
    if previous:
        need(previous == report, "Offline result differs from original recording")
    check_outputs(args.out, report)
    digest = document(args.out / "report.json", report)
    return dict(ok=True, mode="offline" if prior else "capture", results=counts,
                sessions=len(sessions), pin=digest)


if __name__ == "__main__":
    print(json.dumps(execute(options()), sort_keys=True))
