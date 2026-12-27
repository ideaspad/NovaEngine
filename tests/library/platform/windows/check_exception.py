"""Exercise a failure inside a managed frame, using two independently built Windows packages."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

from evidence import digest, load, num, parse, require, unique, unpack


def modified(game):
    marker = b"            uint* input = stackalloc uint[InputWords];"
    require(game.count(marker) == 1, "expected exactly one frame input site")
    eol = b"\r\n" if b"\r\n" in game else b"\n"
    return game.replace(marker, b"            if (scope->frameId == 2) throw new InvalidOperationException();" +
                        eol + marker)


def prepare(project, out):
    project = project.resolve(strict=True)
    require(not out.resolve().is_relative_to(project), "output must be outside the game")
    names = {"Game.cs", "project.cpp", "native.cpp", "project.h"}
    require({p.name for p in project.iterdir()} == names, "unexpected project inputs")
    out.mkdir(parents=True)
    for name in names - {"Game.cs"}:
        shutil.copyfile(project / name, out / name)
    (out / "Game.cs").write_bytes(modified((project / "Game.cs").read_bytes()))
    return {name: digest(out / name) for name in sorted(names)}


def compare(good, good_pin, bad, bad_pin):
    records = []
    for path, pin in ((good, good_pin), (bad, bad_pin)):
        unpack(path, pin)
        record = load(path / "receipt.json")
        require(record["language"] == "managed", "expected a managed application")
        require(digest(path / "src/project/Game.cs") == record["inputs"]["project"]["Game.cs"],
                "game source does not match the build")
        records.append(record)
    normal, fault = records
    require((bad / "src/project/Game.cs").read_bytes() == modified((good / "src/project/Game.cs").read_bytes()),
            "diagnostic is not the single expected edit")
    left, right = normal["inputs"], fault["inputs"]
    for key in ("project", "sources"):
        name = "Game.cs" if key == "project" else "project/Game.cs"
        require(left[key].pop(name) != right[key].pop(name), "game input unchanged")
    require(left == right and normal["archives"] == fault["archives"], "unrelated input changes")
    require(normal["buildId"] != fault["buildId"], "unchanged application identity")
    for name in ("NovaGame.exe", "Game.dll"):
        require(normal["files"].pop(name) != fault["files"].pop(name), f"expected a rebuilt {name}")
    require(normal["files"] == fault["files"], "runtime, dependencies or content changed")
    return fault["buildId"]


def check(stdout, stderr, exit_code, build):
    require(exit_code == 5, f"unexpected process exit {exit_code}")
    lines = [parse(line) for line in stdout.splitlines()]
    errors = stderr.splitlines()
    require(len(errors) == 1 and errors[0].startswith("WIN_ERROR stage=tick "), "unexpected failure")
    error = unique(pair.split("=", 1) for pair in errors[0].split()[1:])
    require(num(error, "status") == 9 and num(error, "frame") == 2 and error["entered"] == "1"
            and error["closed"] == "1" and error["frameSubmitted"] == "0"
            and num(error, "submitted") == num(error, "presented") == 1,
            "the faulting frame must close without submission")
    rows = {}
    for row in lines:
        rows.setdefault(row["_tag"], []).append(row)
    start, = rows["START"]
    stop, = rows["STOP"]
    require(start["build"] == build and start["mode"] == "managed" and num(start, "vm") == 1,
            "incorrect running application")
    for event in ("PRESENT", "SAMPLE"):
        sample, = rows[event]
        require(num(sample, "frame") == 1 and num(sample, "present") == 1, "unexpected presented frame")
    require(num(stop, "ok") == 0 and num(stop, "run") == num(error, "status") and num(stop, "stop") == 0 and
            num(stop, "released") == 1 and num(stop, "closed") == 1 and num(stop, "sourceReferences") == 0 and
            num(stop, "samples") == 1 and num(stop, "dropped") == 0, "incomplete cleanup")
    require([num(stop, key) for key in ("frames", "callbacks", "settled", "cancelled", "sdkCalls")] ==
            [1, 1, 1, 0, 8], "unexpected callback settlement or additional game work")
    return {"buildId": build, "status": error["status"], "presented": 1, "released": True}


def run(package, pin, fault, fault_pin, out):
    package = package.resolve(strict=True)
    fault = fault.resolve(strict=True)
    require(not any(out.resolve().is_relative_to(path) for path in (package, fault)), "unsafe evidence location")
    build = compare(package, pin, fault, fault_pin)
    out.mkdir(parents=True)
    log, err = out / "stdout.log", out / "stderr.log"
    with log.open("xb") as stdout, err.open("xb") as stderr:
        code = subprocess.run([str(fault / "app/NovaGame.exe")], stdin=subprocess.DEVNULL, stdout=stdout,
                              stderr=stderr, cwd=out, creationflags=subprocess.CREATE_NO_WINDOW, timeout=60).returncode
    result = check(log.read_text("ascii"), err.read_text("ascii"), code, build)
    require(compare(package, pin, fault, fault_pin) == build, "application changed")
    result.update(normal=pin, fault=fault_pin, exitCode=code, stdout=digest(log), stderr=digest(err))
    (out / "report.json").write_text(json.dumps(result, indent=2) + "\n", "utf-8")
    return result


def replay(package, pin, fault, fault_pin, out, report_pin):
    report = out / "report.json"
    require(digest(report) == report_pin, "changed diagnostic report")
    build = compare(package, pin, fault, fault_pin)
    log, err = out / "stdout.log", out / "stderr.log"
    recorded = load(report)
    result = check(log.read_text("ascii"), err.read_text("ascii"), recorded["exitCode"], build)
    result.update(normal=pin, fault=fault_pin, exitCode=5, stdout=digest(log), stderr=digest(err))
    require(result == recorded, "changed inputs, trace or outcome")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    source = commands.add_parser("prepare")
    source.add_argument("--project", type=Path, required=True)
    source.add_argument("--out", type=Path, required=True)
    source.set_defaults(action=prepare)
    for operation in (run, replay):
        test = commands.add_parser(operation.__name__)
        for name in ("package", "fault", "out"):
            test.add_argument("--" + name, type=Path, required=True)
        for name in ("pin", "fault-pin"):
            test.add_argument("--" + name, required=True)
        if operation is replay:
            test.add_argument("--report-pin", required=True)
        test.set_defaults(action=operation)
    args = vars(parser.parse_args())
    print(json.dumps(args.pop("action")(**args), sort_keys=True))
