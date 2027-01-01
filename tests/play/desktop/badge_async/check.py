"""Exercise Starfall with real disk writes blocked by test-only latches."""
import argparse
import json
import os
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FLOW = ROOT / "tests/play/flow/badge"
GAME = ROOT / "games/Starfall"
sys.path.insert(0, str(FLOW))
try:
    from run import TARGET_SDK, digest, execute, files, require, write
finally:
    del sys.path[0]


def instrument(source):
    for marker, before, after in (
        ("stream.Flush(flushToDisk: true);", 'TestAsync.Observe("flush"); ', ' TestAsync.Observe("flushed");'),
        ("File.Move(temp, target, overwrite: true);", "", ' TestAsync.Observe("moved");'),
        ("EnsureCreated();", 'TestAsync.Observe(gems.HasValue ? "claim" : "read"); ', ""),
    ):
        require(source.count(marker) == 1, "review badge test positions")
        source = source.replace(marker, before + marker + after)
    return source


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
    for path in (ROOT / "hosts/windows/application/Entry.cs", FLOW / "BadgeCheck.csproj", HERE / "TestAsync.cs"):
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
    run = json.loads(execute(out, name + "-run", net, net, app / "BadgeCheck.dll", cases,
                             6 if version == "A" else 8))
    require(run["claims"] == 10 and [r["within750"] for r in run["samples"]] == [True] * 4 + [False],
            "wrong number of claims or timing controls")
    return dict(**run, account=digest(account), inputs=inputs, binaries=files(app), saves=files(cases))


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
    rows = {profile + "-" + version: exercise(args, cached["profiles"][profile], profile, version)
            for profile in ("preview", "pack") for version in ("A", "B")}
    write(out / "summary.json", dict(cpuOnly=True, libraries=args.pin, runner=digest(Path(__file__)), cases=rows))
    print(json.dumps(dict(pin=digest(out / "summary.json"), checks=sum(r["checks"] for r in rows.values()),
                          frames=sum(r["frames"] for r in rows.values()))))


if __name__ == "__main__":
    main()
