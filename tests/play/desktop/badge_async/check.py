"""Exercise Starfall with real disk writes blocked by test-only latches."""
import argparse
from base64 import b64decode
import json
import os
from pathlib import Path
import re
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FLOW = ROOT / "tests/play/flow/badge"
GAME = ROOT / "games/Starfall"
sys.path.insert(0, str(FLOW))
try:
    from replay import KINDS, encode, snapshot
    from run import TARGET_SDK, digest, execute, files, require, write
finally:
    del sys.path[0]


def instrument(source):
    for marker, before, after in (
        ("stream.Flush(flushToDisk: true);", 'TestAsync.Observe("flush"); ', ' TestAsync.Observe("flushed");'),
        ("File.Move(temp, target, overwrite: true);", "", " TestAsync.Moved(temp, target);"),
        ("EnsureCreated();", 'TestAsync.Observe(gems.HasValue ? "claim" : "read"); ', ""),
    ):
        require(source.count(marker) == 1, "review badge test positions")
        source = source.replace(marker, before + marker + after)
    return source


def ticket(request, gems, minimum):
    require(re.fullmatch("[0-9a-f]{32}", request), "invalid request")
    return dict(requestId=request, won=True, crystals=gems, minimum=minimum,
                state="claimed" if gems >= minimum else "rejected")


def verify_book(save, gems, minimum):
    records = snapshot(save)
    requests = json.loads(records["ledger"])["data"]["requests"]
    require(len({r["requestId"] for r in requests}) == len(gems), "duplicate or missing request")
    expected = [ticket(r["requestId"], n, minimum) for r, n in zip(requests, gems, strict=True)]
    last = expected[-1]
    book = dict(balance=int(last["state"] == "claimed"), requests=expected)
    require(records == {k: encode(k, book if k == "ledger" else last) for k in KINDS},
            "inconsistent settlement")
    return last


def verify_prepared(root, result, minimum):
    rows = result["prepared"]
    require([r["name"] for r in rows] == ["ready-6", "ready-7", "ready-8", "corrupt"]
            and not list(root.rglob("*.tmp")), "missing cases or unfinished work")
    for row in rows:
        name = row["name"]
        gems = 8 if name == "corrupt" else int(name[-1])
        require(row["gems"] == gems and row["accepted"] is (gems >= minimum)
                and row["newFlushes"] == (5 if name == "corrupt" else 0)
                and row["holdMs"] == (800 if name == "ready-8" else 0)
                and row["preparationMs"] >= row["holdMs"] and row["elapsedMs"] <= 750,
                "incorrect result or deadline")
        last = verify_book(root / name, [gems], minimum)
        images = {key: b64decode(value, validate=True) for key, value in row["images"].items()}
        request, = {json.loads(raw)["data"]["requestId"] for key, raw in images.items()
                    if key.startswith("client/credential.json.")}
        final = ticket(request, gems, minimum)
        pending = dict(final, state="pending")
        expected = [encode("credential", pending), encode("ledger", dict(balance=0, requests=[pending])),
                    encode("ledger", dict(balance=int(gems >= minimum), requests=[final])),
                    encode("progress", final), encode("credential", final)]
        for key, raw in images.items():
            kind = json.loads(raw)["kind"]
            require(re.fullmatch(re.escape(KINDS[kind]) + r"\.[a-f0-9]{32}\.tmp", key),
                    "unexpected private name")
        require(sorted(images.values()) == sorted(expected), "wrong candidate bytes")
        if name != "corrupt":
            require(last == final and [images[key] for key in row["sources"]] == expected,
                    "did not publish original candidate")
        else:
            require(set(images).isdisjoint(row["sources"]), "damaged input reused")
    for name in ("external", "changed", "click", "close"):
        verify_book(root / name, [8], minimum)
    empty = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")
    initial = {kind: encode(kind, dict(balance=0, requests=[]) if kind == "ledger" else empty) for kind in KINDS}
    for name in ("exit", "cancel", "reset"):
        require(snapshot(root / name) == initial, "unexpected publication after " + name)
    if minimum == 8:
        verify_book(root / "retry", [6, 8], minimum)


def exercise(args, cached, profile, version):
    out, net = args.out, args.dotnet
    name = profile + "-" + version
    src = out / name / "source"
    app = out / name / "app"
    (src / "lib").mkdir(parents=True)
    libs = args.libraries / profile
    for dll in ("Nova.Language", "Nova.Assets", "Nova.Effects", "Nova.Scene", "Game.Types"):
        rel = "lib/" + dll + ".dll"
        shutil.copyfile(libs / "src" / rel, src / rel)
        require(digest(src / rel) == cached["inputs"][rel], "wrong managed library")
    shutil.copytree(GAME / "Scripts", src / "Scripts")
    shutil.copytree(GAME / "Application/Badge", src / "Badge")
    for path in (ROOT / "hosts/windows/application/Entry.cs", FLOW / "BadgeCheck.csproj",
                 HERE / "TestAsync.cs", HERE / "TestPrime.cs"):
        shutil.copyfile(path, src / path.name)
    base = GAME if version == "A" else ROOT / "games/updates/Starfall/B"
    account = base / "Application/Badge/BadgeAccount.cs"
    (src / "Badge/BadgeAccount.cs").write_bytes(instrument(account.read_bytes().decode()).encode())
    inputs = files(src)
    execute(out, name + "-build", net, net, "build", src / "BadgeCheck.csproj", "-c", "Release",
            "--output", app, "--configfile", out / "NuGet.Config", "-m:1", "--disable-build-servers",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false", "-p:Profile=" + profile)
    shutil.copyfile(libs / "app/NovaEffects.dll", app / "NovaEffects.dll")
    require(digest(app / "NovaEffects.dll") == cached["app"]["NovaEffects.dll"], "wrong native effects")
    cases = out / name / "cases"
    minimum = 6 if version == "A" else 8
    prime = json.loads(execute(out, name + "-prime", net, net, app / "BadgeCheck.dll", cases / "prime",
                               minimum, "prime"))
    verify_prepared(cases / "prime", prime, minimum)
    run = json.loads(execute(out, name + "-run", net, net, app / "BadgeCheck.dll", cases,
                             minimum))
    require(run["claims"] == 10 and [r["within750"] for r in run["samples"]] == [True] * 4 + [False],
            "wrong number of claims or timing controls")
    return dict(**run, prime=prime, account=digest(account), inputs=inputs, binaries=files(app), saves=files(cases))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("out", "dotnet", "libraries"):
        parser.add_argument("--" + name, required=True, type=lambda p: Path(p).resolve())
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    out, net = args.out, args.dotnet
    require(os.name == "nt" and not out.exists() and not any(out.is_relative_to(p)
            for p in (ROOT, args.libraries, net.parent)), "choose a fresh external directory on Windows")
    summary = args.libraries / "summary.json"
    require(digest(summary) == args.pin, "wrong reference libraries")
    cached = json.loads(summary.read_bytes())
    require(cached["ok"] and cached["cpuOnly"], "expected completed CPU badge suite")
    out.mkdir(parents=True)
    write(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    require(execute(out, "version", net, net, "--version") == TARGET_SDK, "wrong SDK")
    rows, failures = {}, {}
    for profile in ("preview", "pack"):
        for version in ("A", "B"):
            name = profile + "-" + version
            try:
                rows[name] = exercise(args, cached["profiles"][profile], profile, version)
            except ValueError as error:
                # One slow disk case must not hide the other independent builds.
                failures[name] = str(error)
    if failures:
        write(out / "failed.json", dict(cpuOnly=True, failures=failures, cases=rows))
        raise ValueError(f"failed profiles {failures}")
    write(out / "summary.json", dict(cpuOnly=True, libraries=args.pin, runner=digest(Path(__file__)), cases=rows))
    groups = [g for row in rows.values() for g in (row, row["prime"])]
    print(json.dumps(dict(pin=digest(out / "summary.json"), checks=sum(r["checks"] for r in groups),
                          frames=sum(r["frames"] for r in groups))))


if __name__ == "__main__":
    main()
