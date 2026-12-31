"""RFBASE-02. Run against an installed RFBASE-01 Windows SDK.

python -B tests/refactor/baseline/oracle.py --sdk <run>/windows/sdk --sdk-pin <sdk.json SHA256>
    --dotnet <.NET 10 dotnet.exe> --out <fresh external folder>

Replay the saved CPU observations with --verify-only <folder>. No native
window, physical pointer, GPU or real reward service is involved.
"""
import argparse
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import sys
import time
import traceback

from run import ROOT, command, digest, save

HERE = Path(__file__).resolve().parent
FIXTURES = HERE.parent / "fixtures"
TRUTH = {
    "circuit.json": "d0e0687f8b96963db90d8965b5ad12f3ebcdfa92df5cc6b659f1e6f63147667c",
    "circuit-b.json": "9aefe640bdbdf2e4dcf3f20e94cc63694766498e35e8f94a5f03c860c0fd34b4",
    "rewards.json": "a18e0962cc29e1ed01ea703cb70ebd2fd7b5f8dfde6b10d046728fefb3f4ce39",
}


class Mismatch(ValueError):
    pass


def same(actual, expected, where):
    # JSON booleans must not silently compare equal to integer counters.
    if json.dumps(actual, sort_keys=True, allow_nan=False) != json.dumps(expected, sort_keys=True, allow_nan=False):
        raise Mismatch(f"{where}: expected {expected!r}, got {actual!r}")


def load(path):
    def unique(pairs):
        obj = dict(pairs)
        if len(pairs) != len(obj):
            raise Mismatch(f"Duplicate key in {path}")
        return obj
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def truth():
    for name, pin in TRUTH.items():
        same(digest(FIXTURES / name), pin, name)
    a, b, rewards = [load(FIXTURES / name) for name in TRUTH]
    same(a["keyPairs"], b["keyPairs"], "different inputs")
    return {"A": a, "B": b}, rewards


def actions(a, rewards):
    # Only the stimuli cross the recorder boundary.
    return dict(keyPairs=a["keyPairs"], tap=rewards["tap"], elapsedMs=rewards["elapsedMs"],
                cases=[{k: row[k] for k in ("id", "enabled", "receipt")} for row in rewards["cases"]])


def check_board(frames, variant, together):
    keys = variant["keyPairs"]
    plan = [([], variant["initial"])]
    if not together:
        plan.append((keys[:1], variant["afterUndo"]))
    plan += [(keys[:2] if together else keys[1:2], variant["afterSecondPress"]),
             (keys[2:], variant["afterUndo"])]
    same(len(frames), len(plan), "unexpected update count")
    for index, (frame, (inputs, target)) in enumerate(zip(frames, plan, strict=True), 1):
        where = f"update {index}"
        same(frame["frame"], index, where)
        same(frame["actions"], inputs, where)
        if type(frame["sprites"]) is not int or not 0 < frame["sprites"] <= 128:
            raise Mismatch("invalid sprite count")
        state = frame["state"]
        same(state["level"], variant["level"], where)
        same(state["socket"], variant["initial"]["socket"], where)
        for field in ("player", "box", "steps", "matched"):
            same(state[field], target[field], f"{where} {field}")
        same(state["won"], target["won"], f"{where} won")


def check_cards(cards, rewards):
    same(sorted(cards), sorted(item["id"] for item in rewards["cases"]), "reward cases")
    for case in rewards["cases"]:
        key = case["id"]
        evidence = cards[key]
        same(evidence["receipt"], case["receipt"], f"{key} receipt")
        want = case["expect"]
        tapped = next(row["expect"] for row in rewards["cases"]
                      if row["id"] == ("pending" if case["enabled"] else "disabled"))
        for phase in ("tapped", "received", "duplicate", "secondView", "expired"):
            expected = tapped if phase == "tapped" else want
            if phase == "expired":
                expected = dict(want, stars=0)
            record = evidence[phase]
            same(record["state"], expected, f"{key}.{phase} business result")
            words = record["commands"]
            stars = expected["stars"]
            same(words[:3], [0x4e470002, 0, 2 + stars], f"{key}.{phase} command header")
            same(len(words), 3 + (2 + stars) * 10, f"{key}.{phase} command count")
            same(words[10::10], [16, 17, *range(100, 100 + stars)], f"{key}.{phase} tags")
            same(words[11::10], [5, 5] + [14] * stars, f"{key}.{phase} textures")
        for phase in ("duplicate", "secondView"):
            same(evidence[phase], evidence["received"], f"{key} replay caused a side effect")
    # A snapshot after all stars expire cannot distinguish the two outcomes.
    for phase in ("tapped", "expired"):
        same(cards["denied"][phase]["commands"], cards["granted"][phase]["commands"], phase)


def verify(observations, variants, rewards):
    for name, variant in variants.items():
        data = observations[name]
        check_board(data["separate"], variant, False)
        check_board(data["together"], variant, True)
        check_cards(data["cards"], rewards)


def challenge(observations, variants, rewards):
    """A valid result alone cannot prove that the verifier still checks each rule."""
    verify(observations, variants, rewards)
    trials = {
        "lost-win": (["B", "separate", 2, "state", "won"], False),
        "lost-match": (["B", "together", 1, "state", "matched"], 0),
        "late-undo": (["B", "separate", 3, "state", "steps"], 2),
        "false-reward": (["A", "cards", "denied", "expired", "state", "right"], 1),
        "duplicate-reward": (["A", "cards", "granted", "duplicate", "state", "right"], 2),
        "lost-reason": (["A", "cards", "denied", "received", "state", "reason"], None),
    }
    rejected = {}
    for name, (path, replacement) in trials.items():
        mutant = deepcopy(observations)
        target = mutant
        for part in path[:-1]:
            target = target[part]
        target[path[-1]] = replacement
        try:
            verify(mutant, variants, rewards)
        except Mismatch as error:
            rejected[name] = str(error)
        else:
            raise Mismatch("Verifier accepted counterexample " + name)
    return rejected


def replay(out):
    variants, rewards = truth()
    same(load(out / "actions.json"), actions(variants["A"], rewards), "changed actions")
    records = {name: load(out / f"{name}-run.log") for name in variants}
    for name in records:
        same(load(out / f"{name}-reset.log"), records[name], f"{name} process reset")
    return challenge(records, variants, rewards)


def drop_assertion(out):
    """Physically remove the win check from a private copy and rerun the same positive evidence."""
    clone = out / "weakened/tests/refactor/baseline"
    clone.mkdir(parents=True)
    fixtures = clone.parent / "fixtures"
    fixtures.mkdir()
    for name in TRUTH:
        shutil.copyfile(FIXTURES / name, fixtures / name)
    shutil.copyfile(HERE / "run.py", clone / "run.py")
    lines = Path(__file__).read_text("utf-8").splitlines(keepends=True)
    weaker = [line for line in lines if not line.lstrip().startswith('same(state["won"],')]
    same(len(lines) - len(weaker), 1, "deleted assertions")
    checker = clone / "oracle.py"
    checker.write_text("".join(weaker), encoding="utf-8")
    try:
        command(out, "weakened", sys.executable, "-B", "-X", "utf8", checker, "--verify-only", out)
    except RuntimeError:
        if "Verifier accepted counterexample lost-win" in (out / "weakened.err").read_text("utf-8"):
            return
        raise
    raise Mismatch("Missing win assertion was not detected")


def run(args, out, report):
    variants, rewards = truth()
    save(out / "actions.json", actions(variants["A"], rewards))
    report["truth"] = TRUTH
    report["commit"] = command(out, "head", "git", "rev-parse", "HEAD", cwd=ROOT).decode().strip()
    command(out, "status", "git", "status", "--short", "--untracked-files=all", "--", ".", cwd=ROOT)
    sdk = args.sdk.resolve(strict=True)
    manifest = sdk.parent / "sdk.json"
    same(digest(manifest), args.sdk_pin, "installed SDK")
    report["sdk"] = args.sdk_pin
    files = load(manifest)
    dotnet = args.dotnet.resolve(strict=True)
    tmp = out / "temp"
    tmp.mkdir()
    os.environ.update(TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp), DOTNET_ROOT=str(dotnet.parent),
                      DOTNET_CLI_HOME=str(tmp), DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                      DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                      DOTNET_NOLOGO="1", NUGET_PACKAGES=str(tmp / "packages"))
    command(out, "dotnet", dotnet, "--info")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    projects = report["projects"] = {}
    for name, variant in variants.items():
        folder = out / name
        folder.mkdir()
        for path in (HERE / "Oracle.csproj", HERE / "Oracle.cs", FIXTURES / "RewardCards.cs"):
            shutil.copyfile(path, folder / path.name)
        for stem in ("Game", "Language", "Language.g", "Spatial", "UI", "Vfx"):
            relative = f"language/share/NovaLanguage/Nova.{stem}.cs"
            dest = folder / Path(relative).name
            shutil.copyfile(sdk / relative, dest)
            same(digest(dest), files[relative], relative)
        for source in ("Game.cs", "Puzzle.cs", "Controls.cs"):
            dest = folder / source
            shutil.copyfile(ROOT / "samples/library/Circuit" / source, dest)
            same(digest(dest), variants["A"]["sourceSha256"][source], source)
        if name == "B":
            patch = variant["patch"]
            level = folder / "Puzzle.cs"
            raw = level.read_bytes()
            before = patch["before"].encode("ascii")
            same(raw.count(before), 1, "socket replacement sites")
            level.write_bytes(raw.replace(before, patch["after"].encode("ascii")))
            same(digest(level), patch["sha256"], "candidate puzzle")
        sources = {p.name: digest(p) for p in folder.iterdir()}
        app = folder / "bin"
        command(out, f"{name}-build", dotnet, "build", folder / "Oracle.csproj",
                "--disable-build-servers", "--configuration", "Release", "--output", app,
                f"-p:RestoreConfigFile={config}", "-p:UseSharedCompilation=false",
                "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
        projects[name] = dict(sources=sources, assembly=digest(app / "Oracle.dll"))
        for phase in ("run", "reset"):
            command(out, f"{name}-{phase}", dotnet, app / "Oracle.dll", out / "actions.json", cwd=app)
    same([k for k, pin in projects["A"]["sources"].items() if projects["B"]["sources"][k] != pin],
         ["Puzzle.cs"], "changed project inputs")
    report["counterexamples"] = replay(out)
    drop_assertion(out)
    report["weakenedRejected"] = True
    report["logs"] = {p.name: digest(p) for p in out.iterdir() if p.is_file()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify-only", type=Path)
    mode.add_argument("--out", type=Path)
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--sdk-pin")
    parser.add_argument("--dotnet", type=Path)
    args = parser.parse_args()
    if args.verify_only:
        print(json.dumps(replay(args.verify_only), sort_keys=True))
        return
    out = args.out.resolve()
    if out.exists() or out.is_relative_to(ROOT) or not all((args.sdk, args.sdk_pin, args.dotnet)):
        parser.error("Provide --sdk --sdk-pin --dotnet and a fresh external --out")
    out.mkdir(parents=True)
    report = dict(task="RFBASE-02", scope="CPU only", status="failed", python=sys.version, argv=sys.orig_argv)
    start = time.perf_counter_ns()
    try:
        run(args, out, report)
        report["status"] = "passed"
    except Exception:
        report["failure"] = traceback.format_exc()
        raise
    finally:
        report["wallNs"] = time.perf_counter_ns() - start
        save(out / "report.json", report)
        print(out / "report.json", report["status"])


if __name__ == "__main__":
    main()
