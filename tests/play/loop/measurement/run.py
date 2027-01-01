"""Reproduce the two PLLOOP-04 CPU workloads or recheck a completed run offline."""
from __future__ import annotations

import argparse
import csv
import ctypes
import datetime
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
from metrics import (Difference, FRAMES, GAMES, HEADER, MODES, WARMUP, digest, load_run,
                     reference, require, route_summary, same)
from evidence import dependencies, inflight, preserve_sources


SCHEMA = "nova.play.loop.measurement.v1"
CLOCK = "CPU, monotonic ns, captured draw preparation and submission only"


def save(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, sort_keys=True, indent=2, allow_nan=False)
        f.write("\n")


def read(path):
    return json.loads(path.read_bytes())


def inventory(root):
    return {path.relative_to(root).as_posix(): digest(path)
            for path in sorted(root.rglob("*")) if path.is_file()}


def capture(folder, game):
    manifest = read(folder / "capture.json")
    path = folder / "input.bin"
    source = reference(path)
    entries = [HEADER.unpack_from(block)[0] for block, _ in source]
    same(0, "game", game, manifest["game"])
    same(0, "inputSha256", manifest["inputSha256"], digest(path))
    same(0, "frames", FRAMES, manifest["frames"])
    same(0, "totalSprites", sum(entries), manifest["totalSprites"])
    same(0, "sprites", entries, manifest["sprites"])
    return manifest, source


def order(rounds):
    # Rotate first position between trials and between games, serially.
    for trial in range(1, rounds + 1):
        for offset, game in enumerate(GAMES):
            first = (trial - 1 + 2 * offset) % len(MODES)
            for mode in MODES[first:] + MODES[:first]:
                yield game, mode, trial


def reserve(out, *inputs):
    path = out.resolve()
    require(not any(path.is_relative_to(p.resolve()) for p in (ROOT, *inputs)),
            "Use a fresh output directory outside the checkout and all inputs")
    path.mkdir(parents=True, exist_ok=False)
    return path


def prepare(batch, dotnet, root, rounds):
    require(os.name == "nt" and ctypes.sizeof(ctypes.c_void_p) == 8,
            "Collect on Windows x64. Offline verification is portable.")
    require(rounds > 0, "Expected at least one full trial per path")
    inputs = root / "inputs"
    for game in GAMES:
        target = inputs / game
        target.mkdir(parents=True)
        for name in ("capture.json", "input.bin"):
            shutil.copyfile(batch / game / name, target / name)
        manifest, _ = capture(target, game)
        scripts = ROOT / "games" / game
        current = {p.relative_to(scripts).as_posix(): digest(p) for p in (scripts / "Scripts").rglob("*.cs")}
        require(manifest["sources"] == current, f"{game} gameplay sources differ from capture")
        require(manifest["driverSha256"] == digest(HERE.parent / "batch/Capture.cs"), "Capture driver drift")
    binaries = inputs / "bin"
    binaries.mkdir()
    for file in sorted((batch / "bin").iterdir()):
        if file.suffix.lower() in (".dll", ".exe", ".map", ".json", ".txt", ".obj"):
            shutil.copyfile(file, binaries / file.name)
    shutil.copyfile(batch / "dependencies.json", inputs / "dependencies.json")
    shutil.copyfile(batch / "summary.json", inputs / "batch.json")
    for name in ("direct.exe", "native.exe", "Managed.dll", "Bridge.dll"):
        require((binaries / name).is_file(), f"Missing {name}")
    preserve_sources(ROOT, inputs)
    dependencies(binaries)
    work = root / "work"
    work.mkdir()
    env = {k: os.environ[k] for k in ("SystemRoot", "SystemDrive", "ProgramFiles", "ProgramData", "WINDIR",
                                     "ProgramFiles(x86)", "ComSpec", "LANG") if k in os.environ}
    env.update(PATH=os.pathsep.join((str(dotnet.parent), os.defpath)), TEMP=str(work), TMP=str(work),
               TMPDIR=str(work), HOME=str(work), USERPROFILE=str(work), DOTNET_CLI_HOME=str(work),
               DOTNET_ROOT=str(dotnet.parent), DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_NOLOGO="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(work / "packages"))
    runtime = dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16/coreclr.dll"
    plan = dict(schema=SCHEMA, games=GAMES, modes=MODES, trials=rounds, frames=FRAMES, warmup=WARMUP,
                sequence=list(order(rounds)), clock=CLOCK, percentile="nearest rank",
                scope=dict(copiedBytes="ABI payload only, not GPU uploads",
                           managedAllocBytes="current driver thread",
                           nativeAllocBytes=None, nativeAllocCount=None,
                           nativeAllocationScope="fixed adapter buffers, no allocator counters in this SDK",
                           processPeak="whole process, including warmup, CLR if used, and result writing",
                           presentation=None, worldPrivateHeap=None),
                runtime=dict(host=str(dotnet), sha256=digest(dotnet), version="10.0.16", coreclr=digest(runtime)),
                machine=dict(platform=platform.platform(), cpu=platform.processor(), logicalCpus=os.cpu_count(),
                             python=sys.version, utc=datetime.datetime.now(datetime.timezone.utc).isoformat()),
                tools={p.name: digest(p) for p in HERE.glob("*.py") if not p.name.startswith("test_")},
                inputs=inventory(inputs))
    save(root / "plan.json", plan)
    return binaries, env


class Memory(ctypes.Structure):
    # PROCESS_MEMORY_COUNTERS_EX. These are process high-water marks, not GC counters.
    _fields_ = [("cb", ctypes.c_uint32), ("faults", ctypes.c_uint32), ("peak", ctypes.c_size_t),
                ("current", ctypes.c_size_t), ("quota", ctypes.c_size_t * 4), ("charge", ctypes.c_size_t),
                ("peakCharge", ctypes.c_size_t), ("private", ctypes.c_size_t)]


def peaks(child):
    # Keep the original CPython process handle alive. Read the OS-maintained peaks
    # once after exit, avoiding polling or memory queries inside the frame loop.
    fn = ctypes.WinDLL("kernel32", use_last_error=True).K32GetProcessMemoryInfo
    fn.argtypes = [ctypes.c_void_p, ctypes.POINTER(Memory), ctypes.c_uint32]
    fn.restype = ctypes.c_int
    snapshot = Memory()
    snapshot.cb = ctypes.sizeof(snapshot)
    if not fn(int(child._handle), ctypes.byref(snapshot), snapshot.cb):
        raise ctypes.WinError(ctypes.get_last_error())
    return dict(peakWorkingSetBytes=snapshot.peak, peakCommitBytes=snapshot.peakCharge)


def execute(root, binaries, env, dotnet, game, mode, trial):
    folder = root / "raw" / game / mode / str(trial)
    folder.parent.mkdir(parents=True, exist_ok=True)
    command = ([dotnet, "--fx-version", "10.0.16", binaries / "Managed.dll"]
               if mode in ("mixed", "managed") else [binaries / (mode + ".exe")])
    command.extend(["--mode", mode, "--frames", root / "inputs" / game / "input.bin", "--out", folder])
    command = list(map(str, command))
    start = time.perf_counter_ns()
    with subprocess.Popen(command, cwd=root / "work", env=env, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          creationflags=subprocess.CREATE_NO_WINDOW) as child:
        try:
            stdout, stderr = child.communicate(timeout=120)
        except subprocess.TimeoutExpired:
            child.kill()
            stdout, stderr = child.communicate()
        wall = time.perf_counter_ns() - start
        call = dict(game=game, mode=mode, trial=trial, argv=command, pid=child.pid, exit=child.returncode,
                    wallNs=wall, stdout=stdout.decode("utf-8", "replace"), stderr=stderr.decode("utf-8", "replace"),
                    **peaks(child))
    folder.mkdir(exist_ok=True)
    save(folder / "process.json", call)
    require(call["exit"] == 0, f"{game} {mode} trial {trial} failed. See {folder / 'process.json'}")


def analyze(root):
    """Rebuild the comparison using only captured files, without launching a driver."""
    plan = read(root / "plan.json")
    rounds = plan["trials"]
    require(plan["schema"] == SCHEMA and (plan["frames"], plan["warmup"]) == (FRAMES, WARMUP)
            and plan["sequence"] == list(map(list, order(rounds))) and rounds > 0, "Unexpected sampling plan")
    inputs = root / "inputs"
    require(plan["inputs"] == inventory(inputs), "Captured inputs or measured programs changed")
    games = {}
    for game in GAMES:
        manifest, source = capture(inputs / game, game)
        routes = {}
        for mode in MODES:
            runs, calls = [], []
            for trial in range(1, rounds + 1):
                folder = root / "raw" / game / mode / str(trial)
                call = read(folder / "process.json")
                require((call["game"], call["mode"], call["trial"], call["exit"]) == (game, mode, trial, 0)
                        and min(call["peakWorkingSetBytes"], call["peakCommitBytes"]) > 0,
                        f"Invalid process record at {folder}")
                calls.append(call)
                try:
                    runs.append(load_run(folder, mode, source))
                except Difference as error:
                    error.details.update(game=game, mode=mode, trial=trial)
                    raise
            routes[mode] = dict(**route_summary(mode, runs), firstDifference=None,
                                peakWorkingSetBytes=max(c["peakWorkingSetBytes"] for c in calls),
                                peakCommitBytes=max(c["peakCommitBytes"] for c in calls))
        games[game] = dict(inputSha256=manifest["inputSha256"], sdkPin=manifest["sdkPin"],
                           width=manifest["width"], height=manifest["height"], routes=routes)
    links = dependencies(inputs / "bin")
    require({g["sdkPin"] for g in games.values()} == {links["sdkPin"]}, "Different input and driver SDKs")
    return dict(schema=SCHEMA, plan=digest(root / "plan.json"), raw=inventory(root / "raw"),
                games=games, dependencies=links, gpu=None)


def verify(root, pin=None):
    path = root / "summary.json"
    if pin:
        require(digest(path) == pin, "Original report pin differs")
    result = analyze(root)
    require(result == read(path), "Stored report differs from independently derived values or raw hashes")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("batch", "dotnet", "out", "verify", "inflight"):
        parser.add_argument("--" + key, type=Path)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--pin")
    parser.add_argument("--inflight-pin")
    args = parser.parse_args()
    if bool(args.inflight) != bool(args.inflight_pin):
        parser.error("Use --inflight and --inflight-pin together")
    if args.verify:
        if args.out or args.batch or args.dotnet:
            parser.error("--verify needs an existing report directory, optionally --pin and --inflight")
        root = args.verify.resolve(strict=True)
        report = verify(root, args.pin)
    else:
        if not (args.out and args.dotnet and args.batch) or args.pin:
            parser.error("Use --batch <build> --dotnet <path> --out <new directory>")
        dotnet, batch = args.dotnet.resolve(strict=True), args.batch.resolve(strict=True)
        root = reserve(args.out, batch, dotnet.parent)
        binaries, env = prepare(batch, dotnet, root, args.rounds)
        for game, mode, trial in order(args.rounds):
            execute(root, binaries, env, dotnet, game, mode, trial)
        try:
            report = analyze(root)
        except Difference as error:
            save(root / "first-difference.json", error.details)
            raise
        save(root / "summary.json", report)
        verify(root, digest(root / "summary.json"))
    return dict(ok=True, out=str(root), pin=digest(root / "summary.json"),
                gpu=inflight(args.inflight, report, args.inflight_pin) if args.inflight else None)


if __name__ == "__main__":
    try:
        print(json.dumps(main(), sort_keys=True))
    except (ValueError, KeyError, TypeError, OSError, csv.Error, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, reason=str(error), firstDifference=getattr(error, "details", None))))
        raise SystemExit(2)
