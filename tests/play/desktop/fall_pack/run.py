"""PLROUND-02 real Starfall pack routes, live staging, cold launch and offline replay."""
from __future__ import annotations

import argparse
from collections import namedtuple
from contextlib import nullcontext
import json
from pathlib import Path, PureWindowsPath
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
import accounts
import battle
import rollback
from accounts import require
from battle import pin, read
sys.path.insert(0, str(battle.FLOW / "driver"))
try:
    import update
finally:
    sys.path.pop(0)


SCHEMA = "nova.play.round.starfall.pack.v1"
Case = namedtuple("Case", "name version gems account")
CASES = (
    Case("a6", "A", 6, "legacy"),
    Case("b8-from-a6", "B", 8, "legacy"),
    Case("b6", "B", 6, "retry"),
    Case("b8-from-b6", "B", 8, "retry"),
    Case("b8-reopen", "B", 8, "retry"),
    Case("a6-rollback", "A", 6, "retry"),
    Case("b7", "B", 7, "seven"),
    Case("b5", "B", 5, "five"),
    Case("b8", "B", 8, "eight"),
    Case("a5", "A", 5, "old-five"),
    Case("a7", "A", 7, "old-seven"),
    Case("a8", "A", 8, "old-eight"),
)


def write(path, data):
    with path.open("x", encoding="utf8", newline="\n") as stream:
        json.dump(data, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write("\n")


def check_stage(case, ready, proof):
    start, stop = ready["beginNs"] / 1e9, ready["endNs"] / 1e9
    if case.version == "A":
        require(proof["hangarTime"] <= start < stop <= proof["suspendTime"]
                < proof["restoreTime"] <= proof["launchTime"],
                "B was not staged in A before suspension and launch")
    else:
        require(start < stop < proof["start"], "B was not staged before cold launch")


def check_transition(case, proof, prior):
    """Cross-check account history against a rule derived from the version, not the button."""
    require(proof["before"] == prior and proof["version"] == case.version, "wrong opening history")
    before = bool(prior) and prior[-1]["state"] == "claimed"
    minimum = 6 if case.version == "A" else 8
    won = case.gems >= 6
    new = won and not before
    after = proof["after"]
    require(len(after) == len(prior) + int(new) and after[:len(prior)] == prior, "grant history changed")
    if new:
        require(after[-1] == accounts.ticket(after[-1]["requestId"], case.gems, minimum)
                and not any(row["requestId"] == after[-1]["requestId"] for row in prior),
                "wrong claim conditions or reused request")
    outcome = proof["outcome"]
    final = ("OWNED" if before or case.gems >= minimum else "DENIED") if won else None
    require(outcome["gems"] == case.gems and outcome["won"] is won
            and outcome["before"] == battle.opening(case.gems, prior)
            and outcome["after"] == final, "visual result and account history disagree")


def exercise(out, inputs, courses, live=None):
    """Read the same evidence with or without the live recorder. Historical paths are never opened."""
    update.verify_inputs(inputs)
    require(inputs["application"] == "starfall" and inputs["profile"] == "pack", "wrong project or profile")
    result = dict(schema=SCHEMA, task="PLROUND-02", inputs=inputs, oracle=battle.PINS, cases={}, stages={})
    accounts_seen, confirmed, launches = {}, {}, set()
    previous_end = 0.
    machine_root = installation = None
    for case in CASES:
        name, version, gems, account = case
        card, plan = courses[str(gems)]
        local = out / "locals" / account
        save = local / "Nova/starfall/pack"
        work = out / "captures" / name
        stage_dir = out / "updates" / account
        journal = out / "journal" / name
        prior = accounts_seen.get(account, [])
        first = account not in confirmed
        recovering = name == "a6-rollback"
        business = update.expected(inputs, version)
        stages = result["stages"]
        if live:
            print(f"{name}: {version}, {gems} crystals, {account}", flush=True)
            live.check()
            if account not in accounts_seen:
                require(not local.exists(), "expected a fresh isolated save")

        def stage(root):
            require(account not in stages, "repeated staging")
            stages[account] = update.publish(inputs, root, stage_dir, live)
            require(previous_end < stages[account]["beginNs"] / 1e9, "out-of-order staging")

        if version == "B" or recovering:
            if account not in stages:
                stage(save if live else None)
            before = update.snapshot(inputs, save if live else None, journal, "before", live)
            require(before["generation"] == (1 if first else 3), "wrong journal before launch")
            if not first:
                require(before == confirmed[account], "confirmed candidate changed across restart")
        if live:
            with rollback.fault(save, journal, inputs, before) if recovering else nullcontext():
                reads = battle.collect(live.app, work, local, card, gems, prior, business,
                                       stage=stage if name == "a6" else None)
            write(work / "reads.json", reads)
            live.check()
        elif name == "a6":
            stage(None)

        if version == "B":
            after = update.snapshot(inputs, save if live else None, journal, "after", live)
            update.verify_chain(inputs, stages[account], before, after, first=first)
            confirmed[account] = after

        proof = battle.replay(work, card, plan, inputs, business, prior, live.app if live else None,
                              staged=name == "a6")
        if recovering:
            health = rollback.verify(read, journal, work, inputs, before, proof)
        else:
            health = update.health(inputs, work, version, first=first)
        launch = (proof["pid"], health["startUtc"])
        require(launch not in launches and previous_end < proof["start"], "reused or overlapping process")
        launches.add(launch)
        previous_end = proof["end"]
        path = PureWindowsPath(proof["local"])
        if machine_root is None:
            machine_root, installation = path.parent.parent, proof["app"]
        require(path == machine_root / "locals" / account and ".." not in path.parts,
                "unrelated save directory")
        require(proof["app"] == installation
                and PureWindowsPath(proof["cwd"]) == machine_root / "captures" / name / "cwd",
                "different installation or reused working directory")
        if live:
            require(Path(path) == local, "unexpected account root")
        if account in stages and not recovering:
            check_stage(case, stages[account], proof)
        if version == "B":
            proof["journal"] = {"before": before, "after": after}
        check_transition(case, proof, prior)
        accounts_seen[account] = proof["after"]
        result["cases"][name] = proof
        if live:
            write(work / "review.json", proof)
        else:
            require(proof == read(work / "review.json"), f"changed review {name}")
    slots = {row["journal"]["Ready"]["Id"] for row in result["stages"].values()}
    require(len(slots) == len(result["stages"]), "staged slot shared between accounts")
    result.update(ok=True, launches=len(launches), accounts=len(accounts_seen),
                  frames=sum(case["frames"] for case in result["cases"].values()),
                  edges=sum(case["edges"] for case in result["cases"].values()))
    return result


def verify(out, report_pin, courses):
    report = out / "report.json"
    require(pin(report) == report_pin, "unexpected report digest")
    original = read(report)
    require(original["schema"] == SCHEMA and original["ok"] is True, "incomplete report")
    result = exercise(out, original["inputs"], courses)
    require(accounts.compact(result) == accounts.compact(original), "replay differs from original")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path, help="installed folder containing Starfall.exe")
    mode.add_argument("--verify", type=Path, help="evidence directory only, no player or tools")
    for name in ("issuer", "dotnet", "candidate", "out", "oracle"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--trust", help="independently supplied public SPKI in Base64")
    parser.add_argument("--sdk-pin")
    parser.add_argument("--pin", help="independently recorded digest of report.json")
    args = parser.parse_args()
    settings = (args.candidate, args.dotnet, args.issuer, args.trust, args.sdk_pin)
    courses = battle.load_cards(args.oracle)
    if args.app:
        if not all(settings) or not args.out or args.pin:
            parser.error("--app needs --issuer --dotnet --candidate --trust --sdk-pin --out")
        out = args.out.resolve()
        require(not out.exists() and not out.is_relative_to(ROOT)
                and not any(out.is_relative_to(p.resolve()) for p in (args.app, args.candidate)),
                "use a fresh external output")
        live = update.Live(args.app, *settings)
        out.mkdir(parents=True)
        try:
            result = exercise(out, live.inputs, courses, live)
            write(out / "report.json", result)
        except BaseException as error:
            write(out / "failure.json", dict(inputs=live.inputs, reason=f"{type(error).__name__}: {error}"))
            raise
    else:
        if any(settings) or args.out or not args.pin:
            parser.error("--verify requires --pin and permits only optional --oracle")
        out = args.verify.resolve(strict=True)
        result = verify(out, args.pin, courses)
    print(json.dumps(dict(ok=True, report=str(out / "report.json"), sha256=pin(out / "report.json"),
                          launches=result["launches"], frames=result["frames"], edges=result["edges"])))


if __name__ == "__main__":
    main()
