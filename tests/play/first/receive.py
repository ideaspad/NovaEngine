"""Repeat the Windows recipient's workflow for one project without importing engine sources.

Supply the original and edited projects from the SDK README, or make the latter
with trial.py before detaching. Only --debugger opens real game windows. Capture
and score gameplay separately with acceptance/play.py and acceptance/frames.py.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
from hashlib import file_digest
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
from time import perf_counter_ns


FEATURE = "Scripts/Features/TrialChange.cs"
CALLERS = {"starfall": ("Scripts/Hud.cs", 36), "starport": ("Scripts/Game.cs", 46)}
LANGUAGE = ("Game", "UI", "Vfx", "Spatial", "Language", "Language.g")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(file):
    with file.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def snapshot(directory):
    files = {}
    todo = [directory]
    while todo:
        for path in todo.pop().iterdir():
            info = path.lstat()
            require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                    f"Linked input {path}")
            if stat.S_ISDIR(info.st_mode):
                todo.append(path)
            else:
                require(stat.S_ISREG(info.st_mode), f"Expected regular file {path}")
                files[path.relative_to(directory).as_posix()] = digest(path)
    return files


def check_edit(original, changed, game):
    source, line = CALLERS[game]
    require(changed.keys() - original.keys() == {FEATURE} and original.keys() <= changed.keys(),
            f"Expected exactly one additional file {FEATURE}")
    require({p for p in original if original[p] != changed[p]} == {source}, f"Expected only {source} to change")
    return source, line


def check_ide(info, ide, items, root, sdk):
    require(all(ide[k] == v for k, v in info.items()), "IDE and CLI discover different project inputs")
    language = sdk / "kit/sdk/language/share/NovaLanguage"
    require(Path(items["Properties"]["NovaLanguageDir"]) == Path(ide["languageDir"]) == language,
            "IDE uses another language installation")
    expected = {root / path for path in info["sources"]} | {language / f"Nova.{name}.cs" for name in LANGUAGE}
    actual = [Path(item["FullPath"]) for item in items["Items"]["Compile"]]
    require(set(actual) == expected and len(actual) == len(expected), f"MSBuild inputs differ: {expected ^ set(actual)}")


def check_stop(result, build, project, source, line):
    package = Path(build["package"])
    point = result["stackTrace"][0]
    staged = package / "src/project" / source.removeprefix("Scripts/")
    require(result["reason"] == "breakpoint" and result["breakpoint"]["verified"] is True
            and result["source"] == source and result["line"] == point["line"] == line
            and Path(point["source"]["path"]) == staged and point["moduleId"] == result["module"]["id"]
            and result["module"]["name"] == "Game.dll", "Stopped outside the expected project or source line")
    require(result["receipt"] == build["receipt"] and result["buildId"] == build["buildId"]
            and result["sourceSha256"] == digest(project / source) == digest(staged)
            and result["assemblySha256"] == digest(package / "app/Game.dll")
            and result["symbolsSha256"] == digest(package / "app/Game.pdb"), "Debug inputs changed")
    require(result["continued"] and result["presented"] > 0 and result["exitCode"] == 0
            and result["shutdown"] == "WM_CLOSE", "Application did not display and close normally")


class Run:
    def __init__(self, args):
        self.args = args
        self.out = args.out
        self.cli = [sys.executable, "-I", "-B", "-S", "-X", "utf8", args.sdk / "nova.py"]
        self.start = perf_counter_ns()
        self.log = dict(started=datetime.now(timezone.utc).isoformat(), ok=False, sdk=str(args.sdk),
                        installPin=args.sdk_pin, debugger=bool(args.debugger), steps=[], packages={})

    def execute(self, name, argv, expected=0):
        command = list(map(str, argv))
        step = dict(name=name, command=command)
        self.log["steps"].append(step)
        start = perf_counter_ns()
        run = subprocess.run(command, cwd=self.out, capture_output=True, stdin=subprocess.DEVNULL,
                             env=dict(os.environ, DOTNET_NOLOGO="1"), timeout=900)
        step.update(exitCode=run.returncode, elapsedMs=(perf_counter_ns() - start) // 1000000)
        path = self.out / (name + ".json")
        path.write_bytes(run.stdout)
        (self.out / (name + ".stderr")).write_bytes(run.stderr)
        step["sha256"] = digest(path)
        require(run.returncode == expected, f"{name} expected {expected}, got {run.returncode}. See {path}")
        return json.loads(run.stdout)

    def sdk(self, name, command, *argv, failure=False):
        reply = self.execute(name, [*self.cli, command, *argv], expected=2 if failure else 0)
        require(reply["stage"] == command and reply["ok"] is not failure, f"Invalid CLI result {name}")
        return reply["error"] if failure else reply["result"]

    def build(self, label, root, *, shipping=False, failure=False):
        profile = "shipping" if shipping else "development"
        out = self.out / label
        result = self.sdk(label, "build", "--project", root, "--dotnet", self.args.dotnet, "--jobs", self.args.jobs,
                          "--profile", profile, "--out", out, failure=failure)
        if failure:
            for file in ("build.json", "package/receipt.json", "package/app"):
                require(not (out / file).exists(), f"Failed build left a publication: {out / file}")
            return result
        path, pin = Path(result["package"]), result["receipt"]
        require(result["installPin"] == self.args.sdk_pin and result["namespace"] == self.log["game"]
                and result["profile"] == profile and digest(path / "receipt.json") == pin, "Wrong build receipt")
        checked = self.sdk("verify-" + label, "verify", "--package", path, "--pin", pin)
        require(checked["layout"] == "build" and checked["namespace"] == result["namespace"]
                and checked["buildId"] == result["buildId"], f"Wrong project in {label}")
        self.log["packages"][label] = result
        return result

    def develop(self, label, root, source, line):
        tools = ["--debugger", self.args.debugger] if self.args.debugger else []
        info = self.sdk("inspect-" + label, "inspect", "--project", root)
        require(info["namespace"] == self.log["game"] and source in info["sources"], "Missing breakpoint source")
        ide = self.sdk("workspace-" + label, "workspace", "--project", root, "--dotnet", self.args.dotnet,
                       "--out", self.out / ("ide-" + label), *tools)
        items = self.execute("items-" + label, [self.args.dotnet, "msbuild", ide["csproj"], "-nologo",
                                                "-getItem:Compile", "-getProperty:NovaLanguageDir"])
        check_ide(info, ide, items, root, self.args.sdk)
        result = self.build(label, root)
        require(result["sources"] == info["sources"], "Project sources changed while building")
        if self.args.debugger:
            stop = self.sdk("debug-" + label, "debug", "--project", root, "--package", result["package"],
                            "--pin", result["receipt"], "--breakpoint", f"{source}:{line}", *tools,
                            "--out", self.out / ("session-" + label))
            check_stop(stop, result, root, source, line)
        return result

    def perform(self):
        args = self.args
        sdk = self.sdk("start", "doctor", "--pin", args.sdk_pin)
        original, changed = snapshot(args.project), snapshot(args.trial)
        info = self.sdk("project", "inspect", "--project", args.project)
        game = self.log["game"] = info["namespace"]
        require(game in CALLERS, "Expected Starfall or Starport")
        caller, line = check_edit(original, changed, game)
        base, edit = self.out / "原作", self.out / "试改"
        for source, copy, inputs in ((args.project, base, original), (args.trial, edit, changed)):
            shutil.copytree(source, copy)
            require(snapshot(copy) == inputs, f"Could not copy {source}")
        first = self.develop("original", base, "Scripts/Game.cs", 13)
        trial = self.develop("changed", edit, FEATURE, 10)
        require(trial["buildId"] != first["buildId"], "Business change missing from build identity")
        # Only the new private copy is modified. Keep the call site in place.
        held = (edit / FEATURE).rename(self.out / "TrialChange.held")
        try:
            error = self.build("missing", edit, failure=True)
            require("CS0103" in error["reason"] and f"{caller}({line}," in error["reason"],
                    f"Wrong missing-script diagnostic: {error}")
        finally:
            held.rename(edit / FEATURE)
        require(snapshot(edit) == changed, "Failed to restore trial inputs")
        recovered = self.develop("restored", edit, FEATURE, 10)
        require(recovered["buildId"] == trial["buildId"], "Recovered business inputs differ")
        release = self.build("shipping", edit, shipping=True)
        target = self.out / "player"
        exported = self.sdk("export", "export", "--package", release["package"], "--pin", release["receipt"],
                            "--out", target)
        verified = self.sdk("player", "verify", "--package", target, "--pin", release["receipt"])
        require(exported == verified and verified["namespace"] == game
                and verified["layout"] == "player", "Exported player and verification differ")
        self.log["packages"]["player"] = verified
        self.sdk("original-intact", "verify", "--package", first["package"], "--pin", first["receipt"])
        for directory, expected in ((args.project, original), (args.trial, changed), (base, original), (edit, changed)):
            require(snapshot(directory) == expected, f"Project changed: {directory}")
        require(self.sdk("finish", "doctor", "--pin", args.sdk_pin) == sdk, "SDK installation changed")
        self.log["ok"] = True

    def run(self):
        try:
            self.perform()
        except Exception as exc:
            self.log["error"] = str(exc)
            raise
        finally:
            self.log["elapsedMs"] = (perf_counter_ns() - self.start) // 1000000
            with (self.out / "run.json").open("x", encoding="utf-8") as out:
                json.dump(self.log, out, indent=2, ensure_ascii=False)


def validate(args):
    for key in ("sdk", "project", "trial", "dotnet", "debugger"):
        path = getattr(args, key)
        if path is not None:
            setattr(args, key, path.resolve(strict=True))
    require(digest(args.sdk / "sdk.json") == args.sdk_pin, "Incorrect SDK release pin")
    require((args.sdk / "nova.py").is_file(), "Missing SDK entry point")
    out = args.out.resolve()
    require(not os.path.lexists(args.out), f"Use a new directory: {out}")
    locations = (args.project, args.trial, args.sdk, out)
    for index, a in enumerate(locations):
        for b in locations[:index]:
            require(not a.is_relative_to(b) and not b.is_relative_to(a), f"Overlapping paths: {a}, {b}")
    for parent in out.parents:
        for marker in ("nova.project.json", "kit.json", "sdk.json", "receipt.json", ".git"):
            require(not (parent / marker).exists(), f"Use a separate output directory outside {parent}")
    args.out = out


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("sdk", "project", "trial", "out", "dotnet"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--sdk-pin", required=True, help="trusted SHA-256 of the installation sdk.json")
    parser.add_argument("--jobs", type=int, choices=range(1, 17), default=2)
    parser.add_argument("--debugger", type=Path, help="run three real breakpoint sessions through netcoredbg")
    args = parser.parse_args()
    try:
        validate(args)
        args.out.mkdir(parents=True)
        Run(args).run()
    except (OSError, ValueError, TypeError, KeyError, IndexError, subprocess.SubprocessError) as exc:
        print(json.dumps(dict(ok=False, error=str(exc), out=str(args.out))))
        return 2
    print(json.dumps(dict(ok=True, report=str(args.out / "run.json"), debugger=bool(args.debugger))))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
