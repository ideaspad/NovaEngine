"""Play Starfall's result panel on CPU and reconcile A/B with the same local badge book."""
import argparse
import json
import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BADGE = ROOT / "tests/play/flow/badge"
sys.path.insert(0, str(BADGE))
try:
    from run import TARGET_SDK, digest, execute, files, require, write
    from replay import encode, sha, snapshot, stage
finally:
    del sys.path[0]

ROUTES = {5: "LRLRLLRL", 6: "LRLRLRRL", 7: "LRLRLRLL", 8: "LRLRLRLR"}
SCORES = {5: 850, 6: 950, 7: 1050, 8: 1200}
CLAIM, OWNED, DENIED, CHECK = 0xffd16bff, 0x83f7bbff, 0xff98abff, 0xafdaffff
EMPTY = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")
ACCOUNT = "Application/Badge/BadgeAccount.cs"
RULE = ROOT / "games/updates/Starfall/B" / ACCOUNT
FRAMES = ("first", "pressed", "release", "repeatDown", "repeatUp")


def checked_copy(source, target, pin):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    require(digest(target) == pin, f"input changed: {source}")


def build(args, profile, version, base, info, rule_pin):
    name = profile + "-" + version
    src, app = args.out / name / "src", args.out / name / "app"
    for rel in info["sources"]:
        path = Path(rel)
        if path.parent.as_posix() in ("Scripts", "Application/Badge"):
            dest = src / path.parent.name / path.name
            checked_copy(args.source / path, dest, info["inputs"][rel])
            if rel == ACCOUNT and version == "B":
                checked_copy(RULE, dest, rule_pin)
    require(digest(src / "Badge/BadgeAccount.cs") == (info["inputs"][ACCOUNT] if version == "A" else rule_pin),
            "wrong business source")
    for lib in ("Nova.Language", "Nova.Assets", "Nova.Effects", "Nova.Scene", "Game.Types"):
        file = lib + ".dll"
        checked_copy(base / "app" / file, src / "lib" / file, info["files"][file])
    for path in (HERE / "TestRounds.cs", ROOT / "hosts/windows/application/Entry.cs", BADGE / "BadgeCheck.csproj"):
        shutil.copyfile(path, src / path.name)
    inputs = files(src)
    execute(args.out, name, args.dotnet, args.dotnet, "build", src / "BadgeCheck.csproj", "-c", "Release",
            "--output", app, "--configfile", args.out / "NuGet.Config", "-m:1", "--disable-build-servers",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false",
            "-p:Profile=" + profile)
    checked_copy(base / "app/NovaEffects.dll", app / "NovaEffects.dll", info["files"]["NovaEffects.dll"])
    return dict(inputs=inputs, binaries=files(app))


def verify_records(records, tickets, blocked):
    """Check the complete history, not just the final balance."""
    last = tickets[-1] if tickets else EMPTY
    book = dict(balance=int(last["state"] == "claimed"), requests=tickets)
    progress = EMPTY if blocked else last
    credential = dict(last, state="pending") if blocked else last
    require(records == dict(ledger=encode("ledger", book), progress=encode("progress", progress),
                            credential=encode("credential", credential)), "unexpected badge records")


def check_frame(profile, actual, gems, owned, blocked, ticket, count):
    won = gems >= 6
    require((actual["gems"], actual["won"], actual["lives"]) == (gems, won, min(3, gems - 4)), "flight changed")
    require(actual["score"] == SCORES[gems], "combat score changed")
    before = OWNED if owned else CLAIM if won else 0
    credited = ticket is not None and ticket["state"] == "claimed" and not blocked
    after = CHECK if blocked else OWNED if credited else DENIED if ticket else before
    for frame in FRAMES:
        row = actual[frame]
        settled = frame not in ("first", "pressed")
        require(row["face"] == (after if settled else before), f"wrong badge face at {frame}")
        require(row["stars"] == (12 if credited and settled else 0), f"wrong star count at {frame}")
        if profile == "preview":
            issued = credited and frame == "release"
            state = row["state"]
            require(state["credit"] == issued and state["effect"]["eventId"] == (count if issued else 0),
                    f"unexpected credit event at {frame}")
            expected = None
            if frame == "release" and ticket and not blocked:
                expected = dict(target="badge", action="claim", accepted=credited, reason=ticket["state"],
                                request=ticket["requestId"], measure="balance", before=0,
                                after=int(credited), feedback=credited)
            require(row["decision"] == expected, f"incorrect decision at {frame}")


def exercise(args, profile):
    history = {}
    observations = []
    for label, version, gems, hold in (
            ("lost-a", "A", 5, False), ("lost-b", "B", 5, False),
            ("prior", "A", 6, False), ("prior", "B", 6, False),
            ("prior", "B", 8, False), ("prior", "A", 8, False),
            ("seven", "A", 7, False), ("eight", "A", 8, False),
            ("eight-b", "B", 8, False), ("retry", "B", 6, False),
            ("retry", "B", 8, False), ("retry", "A", 6, False),
            ("rollback", "B", 7, False), ("rollback", "A", 6, False),
            ("rollback", "B", 8, False), ("interrupted", "B", 8, True),
            ("interrupted", "A", None, False), ("interrupted", "A", 6, False),
            ("interrupted", "B", 8, False), ("unrecorded-denial", "B", 6, True),
            ("unrecorded-denial", "A", None, False), ("unrecorded-denial", "B", 8, False)):
        tickets = history.setdefault(label, [])
        owned = bool(tickets and tickets[-1]["state"] == "claimed")
        save = args.out / profile / label
        check = args.out / (profile + "-" + version) / "app/BadgeCheck.dll"
        log = f"{profile}-{len(observations):02d}-{label}-{version}"
        result = json.loads(execute(args.out, log, args.dotnet, args.dotnet, check, save,
                                    ROUTES[gems] if gems else "read", "hold" if hold else "normal"))
        records = snapshot(save)
        if gems is None:
            last = tickets[-1]
            require(result == [dict(status=last["state"], requestId=last["requestId"], balance=int(owned),
                                    requests=len(tickets), credited=False)] * 2, "changed on read")
        else:
            ticket = None
            if gems >= 6 and not owned:
                request = json.loads(records["ledger"])["data"]["requests"][-1]["requestId"]
                require(re.fullmatch("[0-9a-f]{32}", request) and all(t["requestId"] != request for t in tickets),
                        "expected a new request")
                minimum = 6 if version == "A" else 8
                ticket = dict(requestId=request, won=True, crystals=gems, minimum=minimum,
                              state="claimed" if gems >= minimum else "rejected")
                tickets.append(ticket)
            check_frame(profile, result, gems, owned, hold, ticket, len(tickets))
        verify_records(records, tickets, hold)
        observations.append(dict(case=label, version=version, gems=gems, hold=hold,
                                 draws=[result[key]["draws"] for key in FRAMES] if gems else [],
                                 records={kind: json.loads(data) for kind, data in records.items()}))
    # Reconstruct a received-but-not-settled request from real six-crystal
    # actions. The next version must apply the minimum in the original ticket.
    for case, version in (("prior", "B"), ("retry", "A")):
        first = history[case][0]
        pending = dict(first, state="pending")
        save = args.out / profile / ("pending-" + case)
        stage(save, dict(ledger=encode("ledger", dict(balance=0, requests=[pending])),
                         credential=encode("credential", pending), progress=encode("progress", EMPTY)))
        check = args.out / (profile + "-" + version) / "app/BadgeCheck.dll"
        result = json.loads(execute(args.out, f"{profile}-pending-{case}", args.dotnet, args.dotnet, check, save, "read"))
        require(result == [dict(status=first["state"], requestId=first["requestId"],
                                balance=int(first["state"] == "claimed"), requests=1, credited=False)] * 2,
                "version switch changed a pending ticket")
        verify_records(snapshot(save), [first], False)
        observations.append(dict(case="pending-" + case, version=version, reconstructed=True, draws=[], result=result))
    return observations


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False, description=__doc__)
    for name in ("builds", "dotnet", "out"):
        parser.add_argument("--" + name, required=True, type=lambda s: Path(s).resolve())
    parser.add_argument("--source", type=lambda s: Path(s).resolve(), default=ROOT / "games/Starfall")
    for key in ("preview-pin", "pack-pin"):
        parser.add_argument("--" + key, required=True)
    args = parser.parse_args()
    out = args.out
    require(not out.exists() and not any(out.is_relative_to(p) for p in
            (ROOT, args.source, args.builds, args.dotnet.parent)), "use a fresh external directory")
    out.mkdir(parents=True)
    write(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
    require(execute(out, "version", args.dotnet, args.dotnet, "--version") == TARGET_SDK, "wrong .NET SDK")
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    rule_pin = digest(RULE)
    profiles = {}
    for profile, pin in (("preview", args.preview_pin), ("pack", args.pack_pin)):
        base = args.builds / ("Starfall-" + profile)
        raw = (base / "build.json").read_bytes()
        require(sha(raw) == pin, "unexpected build receipt")
        info = json.loads(raw)
        require((info["project"], info["profile"], info["business"]) == ("starfall", profile, "A"),
                "expected original Starfall A profile")
        require(info["inputs"][ACCOUNT] != rule_pin, "unchanged account source")
        checks = {v: build(args, profile, v, base, info, rule_pin) for v in ("A", "B")}
        observations = exercise(args, profile)
        profiles[profile] = dict(receipt=pin, sdk=info["sdkPin"], checks=checks, observations=observations)
    require(profiles["preview"]["sdk"] == profiles["pack"]["sdk"], "mixed SDKs")
    require([x["draws"] for x in profiles["preview"]["observations"]] ==
            [x["draws"] for x in profiles["pack"]["observations"]], "profiles drew different frames")
    report = out / "summary.json"
    write(report, dict(cpuOnly=True, rulePin=rule_pin, profiles=profiles))
    print(json.dumps(dict(ok=True, pin=digest(report), processes=sum(len(v["observations"]) for v in profiles.values()),
                          frames=sum(len(x["draws"]) for v in profiles.values() for x in v["observations"]))))


if __name__ == "__main__":
    main()
