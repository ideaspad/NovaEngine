"""RFFLOW-02. Run the Windows interaction and a fresh 01 regression in one device slot.

Use run.py prepare first, then capture and verify, or all with the prepare
arguments. Only verify can run entirely from a sealed recording, without a GPU.
"""
from __future__ import annotations

import argparse
import importlib.util
import os
from pathlib import Path, PureWindowsPath
import platform
from queue import Empty, Queue
import subprocess
import sys
from threading import Thread
from time import perf_counter_ns as now
import traceback
from uuid import UUID

HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location("consumer_run", HERE / "run.py")
base = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(base)
require = base.require

TASK = "RFFLOW-02"
CHECKS = ("interactions", "stars", "viewports")
PHASES = ("save", "broken", "repair", "done")
FRAMES = ("initial", "held", "edited", "released", "broken", "repaired", "disabled-ready",
          "disabled", "denied-ready", "denied-down", "denied-pending", "denied", "ready",
          "stale", "down", "pending", "birth", "duplicate", "sample", "second", "short",
          "retry", "fade", "boundary", "expired")
PIXELS = 960 * 540 * 4
LIMIT = 4096


def checks(*, replay=False):
    paths = [HERE / "interact.py", HERE / "save_cycle.py"]
    if replay:
        paths.extend(HERE.parent / "acceptance" / (name + ".py") for name in CHECKS)
    return base.checks() | {path.relative_to(base.ROOT).as_posix(): base.digest(path) for path in paths}


def command(record):
    source = record / "regression/source"
    folder = record / "exercise"
    argv = [source / "runtime/dotnet.exe", "Counter.dll", "--exercise", "--input", folder / "work",
            "--out", folder / "evidence"]
    return list(map(str, argv)), str(source / "app")


def message(raw, phase, pid, session):
    require(raw and raw.endswith(b"\n") and len(raw) <= LIMIT, f"{phase}: incomplete game message")
    request = base.decode(raw)
    require(base.matching(request, phase=phase, pid=pid) and type(request.get("session")) is str and
            UUID(request["session"]).int and session in (None, request["session"]),
            f"{phase}: wrong phase, PID or session")
    if phase == "done":
        require(base.matching(request, file="interaction.json"), "unexpected recording name")
    return request


def exercise(record, cycle):
    """Only acknowledge a save after the single writer has checked its full read and write sets."""
    folder = record / "exercise"
    argv, cwd = command(record)
    require(cycle.project == folder / "work", "save target differs from game input")
    queue = Queue()
    info = dict(argv=argv, cwd=cwd, session=None, startedNs=now())

    def receive():
        try:
            while raw := process.stdout.readline(LIMIT + 1):
                stdout.write(raw)
                stdout.flush()
                queue.put(raw)
        finally:
            queue.put(None)

    with (folder / "stdout.log").open("xb") as stdout, (folder / "stdin.log").open("xb") as stdin, \
            (folder / "stderr.log").open("xb") as stderr, (folder / "commands.jsonl").open("xb") as log:
        process = subprocess.Popen(argv, cwd=cwd, env=base.environment(record / "regression/source"),
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr)
        info["pid"] = process.pid
        thread = Thread(target=receive, daemon=True)
        thread.start()
        try:
            for phase in PHASES:
                try:
                    raw = queue.get(timeout=60)
                except Empty:
                    raise TimeoutError(f"game stalled at {phase}") from None
                received = now()
                require(raw is not None, f"game exited before {phase}, see {folder / 'stderr.log'}")
                request = message(raw, phase, process.pid, info["session"])
                info["session"] = request["session"]
                reply = sent = None
                if phase != "done":
                    reply = cycle.step(request, pid=process.pid)
                    line = base.encode(reply)
                    process.stdin.write(line)
                    process.stdin.flush()
                    sent = now()
                    stdin.write(line)
                    stdin.flush()
                log.write(base.encode(dict(request=request, receivedNs=received, reply=reply, sentNs=sent)))
                log.flush()
            process.stdin.close()
            process.wait(timeout=15)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            if not process.stdin.closed:
                try:
                    process.stdin.close()
                except BrokenPipeError:
                    pass
            thread.join(timeout=5)
            process.stdout.close()
            info.update(exit=process.returncode, finishedNs=now())
            base.write(folder / "process.json", info)
    require(not thread.is_alive() and queue.qsize() == 1 and queue.get() is None and info["exit"] == 0,
            "game failed or sent unexpected output")
    base.pinned(folder / "evidence/interaction.json", request["sha256"])
    base.write(folder / "save.json", cycle.finish(request, pid=process.pid))


def lines(path, count):
    rows = path.read_bytes().splitlines(keepends=True)
    require(len(rows) == count and all(row.endswith(b"\n") for row in rows), f"wrong message count: {path}")
    return rows


def transcript(folder, proc):
    """Bind the driver's clock and command order to the raw pipes and exact saved records."""
    pid, session = proc["pid"], proc["session"]
    require(base.matching(proc, exit=0) and type(pid) is int and pid > 0, "invalid process")
    cwd = PureWindowsPath(proc["cwd"])
    require(cwd.is_absolute() and len(cwd.parents) >= 4 and command(cwd.parents[2]) == (proc["argv"], str(cwd)),
            "unexpected interaction command")
    commands = lines(folder / "commands.jsonl", 4)
    outgoing = lines(folder / "stdout.log", 4)
    incoming = lines(folder / "stdin.log", 3)
    log = lines(folder / "saves.jsonl", 3)
    require(not (folder / "stderr.log").stat().st_size, "game emitted diagnostics")
    start = proc["startedNs"]
    end = proc["finishedNs"]
    require(type(start) is type(end) is int and 0 < start < end, "invalid process lifetime")
    for i, phase in enumerate(PHASES):
        request = message(outgoing[i], phase, pid, session)
        row = base.decode(commands[i])
        received, sent = row["receivedNs"], row["sentNs"]
        require(type(received) is int and start <= received <= end, "out-of-order game message")
        reply = None
        if phase != "done":
            reply = base.decode(incoming[i])
            require(type(sent) is int and received <= sent <= end and base.encode(reply) == incoming[i],
                    "invalid acknowledgement")
            save = base.decode(log[i])
            expected = dict(phase=phase, session=session, sha256=save["after"][base.SCENE])
            require(base.encode(expected) == base.encode(reply) == base.encode(save["reply"])
                    and base.encode(request) == base.encode(save["request"]), "save differs from conversation")
            start = sent
        else:
            require(sent is None, "terminal receipt cannot trigger a save")
        require(commands[i] == base.encode(dict(request=request, receivedNs=received, reply=reply, sentNs=sent)),
                "command differs from raw process streams")
    return request


def readbacks(evidence, frames):
    files = base.inventory(evidence)
    require(set(files) == {"interaction.json", *(n + ".rgba" for n in FRAMES if n != "short")},
            "unexpected image inventory")
    sample = None
    for row, name in zip(frames, FRAMES, strict=True):
        require(row["name"] == name, "missing or out-of-order frame")
        render = row["render"]
        failed = name == "short"
        require(base.matching(render, capacity=PIXELS - int(failed)) and
                base.matching(render["receipt"], status=3 if failed else 0, readback=int(not failed),
                              submitted=1, presented=1), f"wrong receipt: {name}")
        if failed:
            require(render["file"] is None and render["sha256"] is None, "image claimed on failed readback")
        else:
            image = name + ".rgba"
            require(base.matching(render, file=image, sha256=files[image]) and
                    (evidence / image).stat().st_size == PIXELS, f"wrong image: {name}")
            if name == "sample":
                sample = files[image]
            elif name == "retry":
                require(files[image] == sample, "retry changed the image")


def audit(record, regression_pin, build_pin):
    folder = record / "exercise"
    regression = record / "regression"
    previous = base.pinned(regression / "summary.json", regression_pin)
    require(base.matching(previous, task=base.TASK, schema=1, buildPin=build_pin, evidenceFrames=21)
            and "playB" in previous and base.inventory(regression) == previous["files"] | {"summary.json": regression_pin},
            "modified or incomplete 01 regression")
    proc = base.decode((folder / "process.json").read_bytes())
    done = transcript(folder, proc)
    require(previous["finishedNs"] <= proc["startedNs"], "exercise began before regression finished")
    save = base.decode((folder / "save.json").read_bytes())
    identity = dict(pid=proc["pid"], session=proc["session"])
    require(base.matching(save, schema=1, **identity, done=done, steps=3,
                          logPin=base.digest(folder / "saves.jsonl"),
                          editPin=base.digest(regression / "normal/edit.json"))
            and base.inventory(folder / "work") == save["hashes"] == base.inventory(regression / "normal/work"),
            "save receipt or repaired project mismatch")
    evidence = folder / "evidence"
    trace = base.pinned(evidence / "interaction.json", done["sha256"])
    require(base.matching(trace, **identity, schema=1, width=960, height=540), "wrong game recording")
    readbacks(evidence, trace["frames"])
    return dict(**identity, buildId=previous["buildId"], tracePin=done["sha256"], frames=len(FRAMES),
                images=len(FRAMES) - 1, inputs=len(trace["inputs"]), events=len(trace["events"]))


def capture(out, build, pin):
    require(os.name == "nt", "requires Windows")
    started = now()
    tools = checks()
    regression = base.output(out / "regression", build)
    regression_pin = base.capture(regression, build, pin)
    cycle = base.load("save_cycle").SaveCycle(out / "exercise", regression / "normal",
                                              regression / "project/broken/project")
    exercise(out, cycle)
    facts = audit(out, regression_pin, pin)
    require(base.build_check(build, pin)["buildId"] == facts["buildId"] and checks() == tools,
            "changed build or scripts")
    report = dict(schema=1, task=TASK, buildPin=pin, regressionPin=regression_pin, tools=tools,
                  argv=sys.orig_argv, python=sys.version, platform=platform.platform(),
                  startedNs=started, finishedNs=now(), files=base.inventory(out), **facts)
    return base.write(out / "summary.json", report)


def verify(out, record, pin):
    report = base.pinned(record / "summary.json", pin)
    require(base.matching(report, schema=1, task=TASK), "unexpected recording")
    expected = report["files"] | {"summary.json": pin}
    require(base.inventory(record) == expected, "recording differs from manifest")
    tools = checks(replay=True)
    facts = audit(record, report["regressionPin"], report["buildPin"])
    require(base.matching(report, **facts), "recording facts mismatch")
    regression = base.verify(base.output(out / "regression", record), record / "regression",
                             report["regressionPin"])
    results = {}
    for name in CHECKS:
        module = base.load("../acceptance/" + name)
        value = module.verify(record, pin=pin) if name == "interactions" else module.verify(record)
        require(type(value) is dict and value, f"empty {name} result")
        results[name] = base.write(out / (name + ".json"), value)
    require(base.inventory(record) == expected and checks(replay=True) == tools, "changed verification input")
    return base.write(out / "results.json", dict(task=TASK, recordPin=pin, buildPin=report["buildPin"],
                                               regressionPin=report["regressionPin"], regression=regression,
                                               tools=tools, reports=results, **facts))


def stage(name, operation, folder, *args):
    try:
        pin = operation(folder, *args)
    except Exception:
        base.write(folder / "failure.json", dict(task=TASK, stage=name, argv=sys.orig_argv,
                                                error=traceback.format_exc()))
        raise
    print(base.encode(dict(stage=name, out=str(folder), pin=pin)).decode().strip(), flush=True)
    return pin


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_subparsers(required=True, dest="stage")
    for name, source in (("capture", "build"), ("verify", "record"), ("all", None)):
        sub = stages.add_parser(name)
        sub.add_argument("--out", required=True, type=Path)
        if source:
            sub.add_argument("--pin", required=True)
            sub.add_argument("--" + source, required=True, type=Path)
        else:
            for key in ("dotnet", "types", "vs-root", "dxc", "ui-root"):
                sub.add_argument("--" + key, type=Path, required=key not in ("dxc", "ui-root"))
    args = parser.parse_args(argv)
    for key, value in vars(args).items():
        if isinstance(value, Path) and key != "out":
            setattr(args, key, value.resolve(strict=True))
    if args.stage == "all":
        root = base.output(args.out, args.dotnet.parent, args.types.parent, args.vs_root, args.ui_root)
        build = base.output(root / "build")
        pin = stage("prepare", base.prepare, build, args.dotnet, args.types, args.vs_root, args.dxc, args.ui_root)
        record = base.output(root / "record", build)
        pin = stage("capture", capture, record, build, pin)
        stage("verify", verify, base.output(root / "results", record), record, pin)
    elif args.stage == "capture":
        stage("capture", capture, base.output(args.out, args.build), args.build, args.pin)
    else:
        stage("verify", verify, base.output(args.out, args.record), args.record, args.pin)


if __name__ == "__main__":
    main()
