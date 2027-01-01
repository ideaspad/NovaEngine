"""Recompile the exact A business inputs against a verified export. Never sign, run or replace them."""
from __future__ import annotations

import argparse
from hashlib import file_digest
import json
from pathlib import Path
import subprocess
import sys


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def verify(args):
    build, sdk, source = args.build, args.sdk, args.project
    require(digest(sdk / "application-sdk.json") == args.sdk_pin, "different SDK")
    manifest = json.loads((sdk / "application-sdk.json").read_bytes())
    require(digest(sdk / "build/application.py") == manifest["files"]["build/application.py"], "wrong builder")

    def check():
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", sdk / "build/application.py",
               "--sdk-pin", args.sdk_pin, "--check", build, "--pin", args.pin]
        return json.loads(subprocess.check_output(cmd, cwd=sdk, timeout=120))

    original = check()
    sys.path[:0] = [str(sdk / name) for name in ("build", "source", "NovaSDK/tools/cli/install",
                    "RuntimeSDK/Authoring/ProjectSDK/tools/binding_generator")]
    import application as tool
    import build_game
    from project_source import inspect_project

    report = tool.read(build / "build.json", args.pin)
    source_info = inspect_project(source)
    require(source_info["pin"] == report["sourceRevision"] and source_info["files"] == report["inputs"]
            and source_info["sources"] == report["sources"], "different project inputs")
    out = tool.fresh(build_game, args.out, build, source, Path(__file__).resolve().parents[4], args.dotnet.parent)
    app = build / "app"
    props = ["-p:TypeBin=" + str(app), "-p:Presentation=" + str(app), "-p:HostBin=" + str(app),
             "-p:NovaProject=" + report["project"], "-p:NovaHostPin=" + report["hostPin"]]
    records = []
    for trial in ("missing-symbol", "restored"):
        work = out / trial
        game = work / "game"
        tool.stage_project(source, game, source_info, inspect_project)
        added = game / "Scripts/Features/隔离编译验证.cs"
        if trial == "missing-symbol":
            added.parent.mkdir(parents=True, exist_ok=True)
            with added.open("x", encoding="utf-8") as file:
                file.write("internal static class AssemblySentinel { public static long Value => MissingVariable; }")
        info = inspect_project(game)
        compiler = tool.Compiler(work, args.dotnet)
        try:
            target = compiler.compile("module", game / "Application/Business.csproj", *props,
                                      profile=report["profile"], expected=info["sources"])
        except ValueError as error:
            if trial != "missing-symbol" or "CS0103" not in str(error) or added.name not in str(error):
                raise
            require(not (work / "compiled/module/Game.Business.dll").exists(), "unexpected module after failure")
            records.append(dict(trial=trial, sourceRevision=info["pin"], code="CS0103"))
        else:
            require(trial == "restored", "broken script compiled")
            pin = digest(target / "Game.Business.dll")
            require(pin == report["modulePin"], "recompiled assembly differs")
            records.append(dict(trial=trial, sourceRevision=info["pin"], modulePin=pin))
    require(check() == original and inspect_project(source) == source_info, "original changed during test")
    evidence = out / "report.json"
    tool.save(evidence, dict(buildPin=args.pin, sdkPin=args.sdk_pin, profile=report["profile"],
                             project=report["project"], records=records))
    return dict(ok=True, cases=len(records), pin=digest(evidence))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for argument in ("sdk", "build", "project", "dotnet", "out"):
        parser.add_argument("--" + argument, required=True, type=lambda s: Path(s).resolve())
    for argument in ("sdk-pin", "pin"):
        parser.add_argument("--" + argument, required=True)
    print(json.dumps(verify(parser.parse_args())))
