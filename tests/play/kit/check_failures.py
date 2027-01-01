"""PLKIT-02. Exercise the installed Windows CLI from a clean directory, without launching a game."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


class Checks:
    def __init__(self, work, sdk):
        self.work = work
        self.sdk = shutil.copytree(sdk, work / "安装 副本")
        self.cases = work / "cases.jsonl"

    def run(self, case, stage, *args, error=None, reason="", env=None):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(self.sdk / "nova.py"),
                   stage, *map(str, args)]
        proc = subprocess.run(command, cwd=self.work, stdin=subprocess.DEVNULL, capture_output=True,
                              encoding="utf-8", timeout=90, env=env)
        with self.cases.open("a", encoding="utf-8") as log:
            log.write(json.dumps(dict(case=case, command=command, exit=proc.returncode,
                                      stdout=proc.stdout, stderr=proc.stderr), ensure_ascii=False) + "\n")
        reply = json.loads(proc.stdout)
        failure = f"{case}: exit {proc.returncode}, expected {error or 'success'}, got {reply}"
        require(proc.returncode == (2 if error else 0) and reply["ok"] is (error is None), failure)
        if error:
            detail = reply["error"]
            expected_stage = "arguments" if error == "invalid_arguments" else stage
            require("result" not in reply and reply["stage"] == expected_stage and detail["code"] == error
                    and detail["reason"] and reason in detail["reason"], failure)
        else:
            require(reply["stage"] == stage and "error" not in reply, failure)
            return reply["result"]

    def inputs(self, args):
        first = shutil.copytree(args.first, self.work / "工程 A")
        second = shutil.copytree(args.second, self.work / "工程 B")
        names = [json.loads((path / "nova.project.json").read_bytes())["namespace"] for path in (first, second)]
        require(set(names) == {"starfall", "starport"}, "Expected one Starfall and one Starport project")
        pin = sha256((self.sdk / "sdk.json").read_bytes()).hexdigest()
        installation = self.run("baseline", "doctor", "--pin", pin)
        require(installation["installPin"] == pin, installation)
        self.run("wrong-install-pin", "doctor", "--pin", installation["kitPin"], error="invalid_installation")
        self.run("two-projects", "inspect", "--project", first, "--project", second, error="invalid_arguments")

        build = ("build", "--project", first, "--profile", "development", "--dotnet", args.dotnet, "--out")
        occupied = self.work / "occupied"
        occupied.mkdir()
        marker = occupied / "previous"
        marker.write_bytes(b"keep")
        self.run("existing-output", *build, occupied, error="output_exists")
        require(list(occupied.iterdir()) == [marker] and marker.read_bytes() == b"keep", occupied)
        for label, root in (("project", first), ("other-project", second), ("sdk", self.sdk)):
            target = root / "output"
            self.run(label + "-output", *build, target, error="output_overlap")
            require(not target.exists(), target)

        manifest = first / "nova.project.json"
        original = manifest.read_bytes()
        data = json.loads(original)
        other = json.loads((second / "nova.project.json").read_bytes())["application"]["project"]
        data["application"]["project"] = f"../{second.name}/{other}"
        manifest.write_text(json.dumps(data), encoding="utf-8")
        self.run("out-of-root", "inspect", "--project", first, error="inspect_failed", reason="application.project")
        manifest.write_bytes(original)

        language = self.sdk / "kit/sdk/language/share/NovaLanguage"
        component = language / "Nova.Game.cs"
        held = component.rename(self.work / component.name)
        self.run("missing-component", "inspect", "--project", second,
                 error="invalid_installation", reason=component.name)
        held.rename(component)
        version = language / "manifest.json"
        original = version.read_bytes()
        build_id = installation["languageBuildId"].encode()
        require(build_id in original and build_id != b"0" * 64, "expected a matching language build")
        version.write_bytes(original.replace(build_id, b"0" * 64, 1))
        target = self.work / "wrong-version"
        self.run("wrong-language", *build, target, error="invalid_installation", reason=version.name)
        require(not target.exists(), target)
        version.write_bytes(original)
        self.run("restored-sdk", "doctor", "--pin", pin)
        for project, namespace in zip((first, second), names):
            result = self.run("restored-" + namespace, "inspect", "--project", project)
            require(result["namespace"] == namespace, result)

    def packages(self, args):
        dev = ("--package", args.dev, "--pin", args.pin)
        result = self.run("development", "verify", *dev)
        require(result["profile"] == "development" and result["receipt"] == args.pin, result)
        self.run("wrong-receipt", "verify", "--package", args.dev, "--pin", args.ship_pin or "0" * 64,
                 error="invalid_package")
        player = self.work / "player"
        self.run("export-development", "export", *dev, "--out", player, error="export_failed", reason="shipping")
        require(not player.exists(), player)

        copy = self.work / "package"
        for folder in ("app", "src"):
            shutil.copytree(args.dev / folder, copy / folder)
        verify = ("verify", "--package", copy, "--pin", args.pin)
        self.run("missing-receipt", *verify, error="invalid_package", reason="receipt.json")
        shutil.copyfile(args.dev / "receipt.json", copy / "receipt.json")
        dll = copy / "app/Game.dll"
        held = dll.rename(self.work / dll.name)
        self.run("missing-module", *verify, error="invalid_package", reason=dll.name)
        held.rename(dll)
        entry_copy = copy / "src/project/Game.cs"
        shutil.copyfile(args.second / "Scripts/Game.cs", entry_copy)
        self.run("mixed-project-source", *verify, error="invalid_package", reason="Game.cs")
        shutil.copyfile(args.dev / "src/project/Game.cs", entry_copy)
        if args.ship:
            ship = ("--package", args.ship, "--pin", args.ship_pin)
            result = self.run("shipping", "verify", *ship)
            require(result["profile"] == "shipping" and result["receipt"] == args.ship_pin, result)
            receipt = json.loads((args.ship / "receipt.json").read_bytes())
            entry = sha256((args.second / "Scripts/Game.cs").read_bytes()).hexdigest()
            require(receipt["inputs"]["project"]["Game.cs"] == entry, "--ship must come from --second")
            resource = "app/p/startup.pack"
            foreign = args.ship / resource
            require(foreign.read_bytes() != (copy / resource).read_bytes(), "expected different game packs")
            shutil.copyfile(foreign, copy / resource)
            self.run("mixed-resources", *verify, error="invalid_package", reason="startup.pack")
            shutil.copyfile(args.dev / resource, copy / resource)
            self.run("retry-export", "export", *ship, "--out", player)
            exported = ("verify", "--package", player, "--pin", args.ship_pin)
            info = self.run("verify-player", *exported)
            require(info["layout"] == "player" and info["namespace"] == result["namespace"], info)
            (player / "licenses").rename(player / "src")
            self.run("false-build-folder", *exported, error="invalid_package", reason="project")
            (player / "src").rename(player / "licenses")
            self.run("restored-player", *exported)
        self.run("restored-package", *verify)

        self.debug_probe(args, dev)
        self.run("original-intact", "verify", *dev)

    def debug_probe(self, args, dev):
        # Check the renamed .NET 10 muxer exits before giving it to the CLI.
        # The probe can record startup but cannot service a DAP launch request.
        probe = self.work / "netcoredbg.exe"
        shutil.copyfile(args.dotnet, probe)
        trace = self.work / "probe.log"
        env = dict(os.environ, DOTNET_HOST_TRACE="1", DOTNET_HOST_TRACEFILE=str(trace))
        check = subprocess.run([probe, "--interpreter=vscode"], stdin=subprocess.DEVNULL,
                               capture_output=True, timeout=5, env=env)
        require(check.returncode and b"cannot execute dotnet when renamed" in trace.read_bytes(), check)
        trace.rename(self.work / "probe-check.log")
        debug = ("debug", "--breakpoint", "Scripts/Game.cs:13", "--debugger", probe, "--project")
        self.run("wrong-project", *debug, args.second, *dev, error="project_mismatch", env=env)
        if args.ship:
            self.run("wrong-profile", *debug, args.second, "--package", args.ship, "--pin", args.ship_pin,
                     error="project_mismatch", reason="development", env=env)
        require(not trace.exists(), "debugger started with a mismatched project or profile")
        self.run("probe-control", *debug, args.first, *dev, error="debug_failed", env=env)
        require(probe.name.encode() in trace.read_bytes(), "positive control did not start the probe")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "first", "second", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--dev", type=Path, help="development package built from --first")
    parser.add_argument("--pin", help="trusted development receipt SHA-256")
    parser.add_argument("--ship", type=Path, help="shipping package built from --second")
    parser.add_argument("--ship-pin", help="trusted shipping receipt SHA-256")
    args = parser.parse_args()
    if bool(args.dev) != bool(args.pin) or bool(args.ship) != bool(args.ship_pin) or (args.ship and not args.dev):
        parser.error("use --dev and --pin together, optionally adding --ship and --ship-pin")
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.resolve(strict=name != "out"))
    if args.dotnet.name.casefold() != "dotnet.exe" or not args.dotnet.is_file():
        parser.error("--dotnet must name the .NET 10 SDK's dotnet.exe")
    for root in (args.sdk, args.first, args.second, args.dotnet.parent, args.dev, args.ship, Path(__file__).parents[3]):
        if root and args.out.is_relative_to(root):
            parser.error(f"--out must be outside {root}")
    args.out.mkdir(parents=True)
    checks = Checks(args.out, args.sdk)
    checks.inputs(args)
    if args.dev:
        checks.packages(args)
    print(json.dumps(dict(ok=True, cases=str(checks.cases), development=bool(args.dev), shipping=bool(args.ship))))


if __name__ == "__main__":
    main()
