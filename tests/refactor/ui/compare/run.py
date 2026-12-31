"""RFUI-03. Build, check and rehearse by default. A formal run reuses a pinned rehearsal."""
import argparse
from datetime import datetime, timezone
import importlib.util
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
spec = importlib.util.spec_from_file_location("layout_acceptance", HERE.parent / "run.py")
ui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ui)
digest, require, write, read, execute = ui.digest, ui.require, ui.write, ui.read, ui.execute
SIDES = ("legacy", "candidate")
ORDER = ("p1-legacy", "p1-candidate", "p2-candidate", "p2-legacy",
         "p3-legacy", "p3-candidate", "steady-legacy", "steady-candidate")


def environment():
    return dict(host=platform.node(), system=platform.platform(), machine=platform.machine(),
                cpu=platform.processor(), cores=os.cpu_count(), python=sys.version)


def inputs():
    files = [HERE / name for name in (
        "build.py", "run.py", "CMakeLists.txt", "compare.hpp", "driver.cpp", "candidate.cpp",
        "legacy.cpp", "interaction.cpp", "interaction.py", "oracle.py", "report.py")]
    files.extend([HERE.parent / "run.py", ui.SCANNER])
    return {path.relative_to(ROOT).as_posix(): digest(path) for path in files}


def check_files(folder, files):
    for name, pin in files.items():
        path = (folder / name).resolve(strict=True)
        require(path.is_relative_to(folder) and digest(path) == pin, f"input changed: {path}")


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}

def inspect_build(path):
    build = read(path / "build.json")
    require(build["task"] == "RFUI-03-BUILD" and build["configuration"] == "Windows x64 Release",
            "wrong comparison build")
    require(inventory(path / "bin") == build["exe"], "installed files changed")
    check_files(ROOT, build["inputs"])
    for side in SIDES:
        name = f"ui_{side}.exe"
        require(build["exe"][name] == build[side]["sha256"] and
                build["size"][side] == (path / "bin" / name).stat().st_size, "binary mismatch")
    return build


def run_exe(out, exe, file, pin, *args, timeout=60):
    require(digest(exe) == pin, f"binary changed: {exe}")
    argv = [str(exe), *args]
    start = datetime.now(timezone.utc).isoformat()
    print(start, file.name, flush=True)
    log = out / (file.stem + ".stderr")
    with file.open("xb") as stdout, log.open("xb") as stderr:
        stamp = time.monotonic_ns()
        try:
            code = subprocess.run(argv, cwd=out, stdout=stdout, stderr=stderr, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
        elapsed = time.monotonic_ns() - stamp
    record = dict(argv=argv, exe=pin, start=start, elapsedNs=elapsed, exit=code,
                  file=file.relative_to(out).as_posix(), sha256=digest(file), stderr=digest(log))
    with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps(record) + "\n")
    require(code == 0 and not log.stat().st_size and digest(exe) == pin,
            f"execution failed or executable drift, see {file} and {log}")

def rehearse(out, vs_root, rml_root):
    stl = read(execute(out, "stl", ui.SCANNER, "--root", ROOT, "--target", "tests/refactor/ui/compare",
                       "--target", "engine/ui/library", "--json"))
    require(stl["ok"] and stl["target_counts"]["tests/refactor/ui/compare"] == 5, "incomplete STL audit")
    path = out / "build"
    execute(out, "compile", HERE / "build.py", "--out", path, "--vs-root", vs_root, "--rml-root", rml_root)
    build = inspect_build(path)
    raw = {}
    exes = {}
    for side in SIDES:
        raw[side] = out / f"{side}.jsonl"
        exes[side] = path / "bin" / f"ui_{side}.exe"
        run_exe(out, exes[side], raw[side], build[side]["sha256"])
    execute(out, "verify", HERE / "oracle.py", "--legacy", raw["legacy"], "--candidate", raw["candidate"],
            "--out", out / "verify")
    execute(out, "interaction", HERE / "interaction.py", "--legacy", exes["legacy"], "--candidate",
            exes["candidate"], "--out", out / "interaction")
    return build


def correctness(folder, build):
    checks = read(folder / "verify/summary.json")
    inputs = read(folder / "interaction/summary.json")
    require(checks["passed"] and inputs["passed"] and checks["backends"]["candidate"]["semanticPass"],
            "correctness failed")
    for side in SIDES:
        data = checks["backends"][side]
        require(data["records"] == 68 and data["sha256"] == digest(folder / f"{side}.jsonl"),
                f"missing or changed {side} replay")
        require(inputs[side]["exe"] == build[side]["sha256"] and
                inputs[side]["stdout"] == digest(folder / f"interaction/{side}.log"),
                f"missing or changed {side} interaction")
    return dict(semanticPass=checks["semanticPass"] and inputs["semanticPass"],
                firstDifference=checks["firstDifference"], interactionDifference=inputs["firstDifference"],
                cpu=digest(folder / "verify/summary.json"), windows=digest(folder / "interaction/summary.json"))


def collect(out, binaries, build, trial):
    cpu = out / "cpu"
    cpu.mkdir()
    for name in ORDER:
        group, side = name.split("-")
        steady = group == "steady"
        if trial:
            mode = "--trial-steady" if steady else "--trial"
        else:
            mode = "--steady" if steady else "--sample"
        run_exe(out, binaries / f"ui_{side}.exe", cpu / f"{name}.jsonl", build[side]["sha256"], mode,
                timeout=60 if trial else 1950 if steady else 210)
    execute(out, "report", HERE / "report.py", "--root", cpu, "--out", out / "report")
    report = read(out / "report/summary.json")
    require(report["passed"] and report["trial"] is trial and report["order"] == list(ORDER),
            "incorrect duration, process order or profile")
    for name in ORDER:
        sample = report["runs"][name]
        require(sample["sample"]["missing"] == 0 and sample["sha256"] == digest(cpu / f"{name}.jsonl"),
                f"changed or incomplete run {name}")


def previous(folder, pin, source):
    receipt = folder / "summary.json"
    require(digest(receipt) == pin, "wrong rehearsal pin")
    rehearsal = read(receipt)
    require(rehearsal["task"] == "RFUI-03" and rehearsal["trial"] and rehearsal["passed"] and
            rehearsal["environment"] == environment() and rehearsal["inputs"] == digest(source),
            "expected a successful rehearsal on this host and source tree")
    check_files(folder, rehearsal["artifacts"])
    build = inspect_build(folder / "build")
    require(rehearsal["correctness"] == correctness(folder, build), "rehearsal evidence changed")
    return build

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--rml-root", type=Path)
    parser.add_argument("--measure-from", type=Path, help="prepared rehearsal root; runs for at least 75 minutes")
    parser.add_argument("--pin", help="rehearsal summary.json SHA-256")
    args = parser.parse_args()
    require(os.name == "nt" and sys.version_info >= (3, 11), "requires Windows and Python 3.11+")
    out = args.out.resolve()
    trial = args.measure_from is None
    if trial:
        if not args.vs_root or not args.rml_root or args.pin:
            parser.error("supply --vs-root and --rml-root for a rehearsal")
        prepared = out
        protected = [args.vs_root.resolve(strict=True), args.rml_root.resolve(strict=True)]
    else:
        if args.vs_root or args.rml_root or not args.pin:
            parser.error("measurement requires --measure-from and --pin only, plus --out")
        prepared = args.measure_from.resolve(strict=True)
        protected = [prepared]
    require(args.out.is_absolute() and not os.path.lexists(args.out) and
            not any(out.is_relative_to(p) for p in (ROOT, *protected)), "use a new absolute external output folder")
    pins = inputs()
    out.mkdir(parents=True)
    source = out / "inputs.json"
    write(source, pins)
    build = rehearse(out, *protected) if trial else previous(prepared, args.pin, source)
    manifest = prepared / "build/build.json"
    build_pin = digest(manifest)
    compared = correctness(prepared, build)
    collect(out, prepared / "build/bin", build, trial)
    require(build == inspect_build(prepared / "build") and build_pin == digest(manifest) and pins == inputs() and
            compared == correctness(prepared, build), "inputs changed during collection")
    artifacts = ["inputs.json", "commands.jsonl", "report/summary.json", *(f"cpu/{n}.jsonl" for n in ORDER)]
    if trial:
        artifacts.extend(["build/build.json", "verify/summary.json", "interaction/summary.json",
                          "legacy.jsonl", "candidate.jsonl", "stl.log"])
    else:
        require(previous(prepared, args.pin, source) == build, "rehearsal changed")
    result = dict(task="RFUI-03", trial=trial, passed=True, environment=environment(), inputs=digest(source),
                  prepared=str(prepared), rehearsalPin=args.pin, build=build_pin, binaries=build["exe"],
                  exeBytes=build["size"], correctness=compared, report=digest(out / "report/summary.json"),
                  artifacts={f: digest(out / f) for f in artifacts}, defaultChanged=False, budget=None,
                  workloadComparable=False, limits=[
                      "CPU wall time with no display. No device, delivery, GPU or physical keyboard measurement.",
                      "Legacy withholds a failed update. Candidate rejects its prepared layout by receipt.",
                      "Legacy DOM id and event queue differ from candidate placement chain and immediate dispatch."])
    write(out / "summary.json", result)
    print("RFUI-03", "rehearsal" if trial else "measurement", out, digest(out / "summary.json"))


if __name__ == "__main__":
    main()
