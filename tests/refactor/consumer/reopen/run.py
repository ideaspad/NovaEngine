"""Exercise a pinned offline Windows kit on a new private copy, or verify a sealed recording.

Reserve the Windows host and GPU before capture. verify() never starts a process or writes files.
"""

import argparse
from hashlib import sha256
import importlib.util
import os
from pathlib import Path, PureWindowsPath
from queue import Empty, Queue
import re
import shutil
import subprocess
import sys
from threading import Thread
import traceback
from uuid import UUID


HERE = Path(__file__).resolve().parent
PORTABLE = HERE.parent / "portable/portable.py"
TASK = "RFFLOW-02-REOPEN"
LIMIT = 4096


def load(path):
    # Both parent and child have run.py and project.py. Never resolve either via sys.path.
    spec = importlib.util.spec_from_file_location("reopen_" + path.stem, path)
    module = importlib.util.module_from_spec(spec)
    previous = sys.dont_write_bytecode
    try:
        sys.dont_write_bytecode = True
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = previous
    return module


kit = load(PORTABLE)
base = kit.run
require = base.require
project = load(HERE / "project.py")
PHASES = (*project.SAVES, "done")


def tools():
    require(not (HERE / "preview_regions.py").exists(), "local helper shadows tools/qa_cli/preview_regions.py")
    paths = [HERE / name for name in ("run.py", "project.py", "verify.py", "pixels.py")]
    paths.extend((PORTABLE, HERE.parent / "run.py", base.ROOT / "tools/qa_cli/preview_regions.py"))
    return {p.relative_to(base.ROOT).as_posix(): base.digest(p) for p in paths}


def hashes(files):
    return {name: sha256(raw).hexdigest() for name, raw in files.items()}


def subset(files, folder):
    prefix = folder + "/"
    return {k[len(prefix):]: v for k, v in files.items() if k.startswith(prefix)}


def installation(doc, files):
    require(base.matching(doc, schema=1, task="RFFLOW-02-KIT") and re.fullmatch("[0-9a-f]{64}", doc["buildPin"])
            and files == doc["offline"]["files"],
            "wrong kit or changed offline installation")
    require(set(subset(files, "app")) == base.MANAGED | base.NATIVE | {base.PREVIEW}
            and {n for n in files if not n.startswith(("app/", "runtime/", "project/"))}
            == {"Play.cmd", "messages.txt", "试玩说明.txt"}, "unexpected installation")
    for folder, pin in (("project", kit.PROJECT), ("runtime", kit.RUNTIME)):
        require(sha256(base.encode(subset(files, folder))).hexdigest() == pin, f"wrong {folder}")
    require(doc["slim"]["files"] | {"Play.cmd": files["Play.cmd"]} ==
            {k: v for k, v in files.items() if not k.startswith("runtime/")}, "different application versions")


def command(root):
    app = root / kit.FOLDER
    args = [app / "runtime" / "dotnet.exe", "Counter.dll", "--exercise-assets", "--input",
            app / "project", "--out", root / "evidence"]
    return list(map(str, args)), str(app / "app")


def message(line, phase, pid, session):
    require(line and line.endswith(b"\n") and len(line) <= LIMIT, f"{phase}: incomplete game message")
    row = base.decode(line)
    final = phase == "done"
    keys = {"phase", "session", "pid", "qpc"} | ({"file", "sha256"} if final else {"revision"})
    pin = row.get("sha256" if final else "revision")
    require(set(row) == keys and base.matching(row, phase=phase, pid=pid)
            and type(pin) is str and re.fullmatch("[0-9a-f]{64}", pin)
            and type(row["qpc"]) is int and row["qpc"] > 0 and type(row["session"]) is str
            and session in (None, row["session"]) and UUID(row["session"]).int
            and (not final or row["file"] == "assets.json"), f"{phase}: wrong handshake")
    return row


def qpc():
    # The host uses Stopwatch and the renderer uses raw Windows QPC ticks.
    import ctypes
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)

    def read(fn=kernel.QueryPerformanceCounter):
        value = ctypes.c_longlong()
        if not fn(ctypes.byref(value)):
            raise ctypes.WinError(ctypes.get_last_error())
        return value.value

    return read(kernel.QueryPerformanceFrequency), read


def save(root, phase, before, changes, tick):
    work = root / kit.FOLDER / "project"
    allowed = set(project.SAVES.values()) if phase == "restored" else {project.SAVES[phase]}
    require(set(changes) == allowed and base.inventory(work) == before, f"{phase}: unexpected write set or drift")
    for name, data in changes.items():
        target = work / name
        pending = root / "pending"
        with pending.open("xb") as stream:
            stream.write(data)
        pending.replace(target)
    written = tick()
    after = base.inventory(work)
    require(after == before | hashes(changes) and all(after[name] != before[name] for name in changes),
            f"{phase}: save mismatch")
    for name in changes:
        archive = root / "saves" / phase / name
        archive.parent.mkdir(parents=True, exist_ok=True)
        with archive.open("xb") as stream:
            stream.write((work / name).read_bytes())
        require(base.digest(archive) == after[name], f"{phase}: changed saved bytes")
    return after, written


def exercise(root, original):
    changes = project.variants(original)
    before = hashes(original)
    argv, cwd = command(root)
    app = root / kit.FOLDER
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("DOTNET_", "CORECLR_", "COR_", "COMPLUS_"))}
    env.update(DOTNET_ROOT=str(app / "runtime"), DOTNET_MULTILEVEL_LOOKUP="0",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    frequency, tick = qpc()
    queue = Queue()

    def receive():
        try:
            while raw := child.stdout.readline(LIMIT + 1):
                stdout.write(raw)
                stdout.flush()
                queue.put(raw)
        finally:
            queue.put(None)

    with (root / "stdout.log").open("xb") as stdout, (root / "stdin.log").open("xb") as stdin, \
            (root / "stderr.log").open("xb") as stderr, (root / "events.jsonl").open("xb") as events:
        proc = dict(argv=argv, cwd=cwd, frequency=frequency, startedQpc=tick(), session=None)
        child = subprocess.Popen(argv, cwd=cwd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr)
        proc["pid"] = child.pid
        reader = Thread(target=receive, daemon=True)
        reader.start()
        try:
            for phase in PHASES:
                try:
                    raw = queue.get(timeout=60)
                except Empty:
                    raise TimeoutError(f"stalled at {phase}") from None
                received = tick()
                request = message(raw, phase, child.pid, proc["session"])
                proc["session"] = request["session"]
                event = dict(phase=phase, receivedQpc=received)
                if phase != "done":
                    after, written = save(root, phase, before, changes[phase], tick)
                    reply = base.encode(dict(phase=phase, session=proc["session"], sha256=after[project.SAVES[phase]]))
                    sending = tick()
                    child.stdin.write(reply)
                    child.stdin.flush()
                    stdin.write(reply)
                    stdin.flush()
                    event.update(writtenQpc=written, replyQpc=sending, before=before, after=after)
                    before = after
                events.write(base.encode(event))
                events.flush()
            child.stdin.close()
            child.wait(timeout=15)
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
            reader.join(timeout=5)
            child.stdout.close()
            try:
                child.stdin.close()
            except BrokenPipeError:
                pass
            proc.update(exit=child.returncode, finishedQpc=tick())
            base.write(root / "process.json", proc)
    require(not reader.is_alive() and queue.qsize() == 1 and queue.get() is None and proc["exit"] == 0,
            "game failed or sent unexpected output")


def rows(path, count):
    lines = path.read_bytes().splitlines(keepends=True)
    require(len(lines) == count and all(line.endswith(b"\n") for line in lines), f"invalid transcript: {path}")
    return lines


def transcript(root, original, files):
    proc = base.decode((root / "process.json").read_bytes())
    pid, session, frequency = proc["pid"], proc["session"], proc["frequency"]
    start, finish = proc["startedQpc"], proc["finishedQpc"]
    cwd = PureWindowsPath(proc["cwd"])
    require(cwd.is_absolute() and len(cwd.parents) >= 2 and command(cwd.parents[1]) == (proc["argv"], str(cwd))
            and all(type(n) is int and n > 0 for n in (pid, frequency, start, finish))
            and type(session) is str and base.matching(proc, exit=0)
            and not (root / "stderr.log").stat().st_size, "invalid process or diagnostics")
    requests = [message(line, phase, pid, session) for line, phase in
                zip(rows(root / "stdout.log", len(PHASES)), PHASES, strict=True)]
    replies = rows(root / "stdin.log", len(project.SAVES))
    events = rows(root / "events.jsonl", len(PHASES))
    done = requests[-1]
    trace = base.pinned(root / "evidence/assets.json", done["sha256"])
    require(base.matching(trace, schema=1, pid=pid, session=session, frequency=frequency, width=960, height=540)
            and tuple(f["name"] for f in trace["frames"]) == project.STEPS, "unrelated game recording")
    frames = trace["frames"]
    require(start <= frames[0]["receipt"]["beginQpc"] and
            frames[-1]["receipt"]["endQpc"] <= done["qpc"] <= finish, "frames outside process lifetime")
    changes = project.variants(original)
    expected = {f"{phase}/{name}": digest for phase, data in changes.items() for name, digest in hashes(data).items()}
    require(subset(files, "saves") == expected, "different saved bytes")
    before = hashes(original)
    timings = {}

    def us(ticks):
        return ticks * 1_000_000 // frequency

    for i, (phase, primary) in enumerate(project.SAVES.items()):
        index = project.STEPS.index(phase)
        previous, frame = frames[index - 1:index + 1]
        request, event = requests[i], base.decode(events[i])
        after = before | hashes(changes[phase])
        ack = after[primary]
        require(request["revision"] == previous["revision"] and frame["ack"] == ack and
                replies[i] == base.encode(dict(phase=phase, session=session, sha256=ack)),
                f"{phase}: stale revision or wrong acknowledgement")
        received, written, reply = event["receivedQpc"], event["writtenQpc"], event["replyQpc"]
        begin, end = frame["receipt"]["beginQpc"], frame["receipt"]["endQpc"]
        require(events[i] == base.encode(dict(phase=phase, receivedQpc=received, writtenQpc=written,
                                              replyQpc=reply, before=before, after=after))
                and all(type(n) is int for n in (received, written, reply, begin, end))
                and previous["receipt"]["endQpc"] <= request["qpc"] <= received <= written <= reply <= begin <= end,
                f"{phase}: inconsistent save or timestamps")
        timings[phase] = dict(accepted=frame["error"] is None, handshakeUs=us(reply - request["qpc"]),
                              saveToReceiptUs=us(end - written), drawUs=us(end - begin))
        before = after
    received = base.decode(events[-1])["receivedQpc"]
    require(events[-1] == base.encode(dict(phase="done", receivedQpc=received)) and type(received) is int
            and done["qpc"] <= received <= finish and before == hashes(original), "bad completion or restoration")
    return trace, timings


def source(root):
    project_root = root / kit.FOLDER / "project"
    return {name: (project_root / name).read_bytes() for name in sorted(base.PROJECT)}


def audit(root, kit_pin, files):
    manifest = base.pinned(root / "kit.json", kit_pin)
    installation(manifest, subset(files, kit.FOLDER))
    evidence = root / "evidence"
    require(set(subset(files, "evidence")) == {"assets.json", *(name + ".rgba" for name in project.STEPS)}
            and {name.split("/")[0] for name in files} == {
                "kit.json", kit.FOLDER, "process.json", "stdin.log", "stdout.log", "stderr.log",
                "events.jsonl", "saves", "evidence"}, "unexpected recording contents")
    original = source(root)
    trace, timings = transcript(root, original, files)
    checks = {"verify": load(HERE / "verify.py").verify(evidence, original, trace),
              "pixels": load(HERE / "pixels.py").verify(evidence, trace)}
    require(all(type(v) is dict and v for v in checks.values()), "empty verification result")
    return dict(schema=1, task=TASK, kitPin=kit_pin, buildPin=manifest["buildPin"],
                tracePin=files["evidence/assets.json"], pid=trace["pid"], session=trace["session"],
                frequency=trace["frequency"], frames=len(trace["frames"]), saves=len(timings),
                timings=timings, checks=checks)


def capture(root, folder, pin):
    """root is a new empty external directory created by main()."""
    require(os.name == "nt", "capture requires Windows")
    require(root.resolve(strict=True) == root and not root.is_relative_to(folder.resolve(strict=True))
            and not root.is_relative_to(base.ROOT) and not any(root.iterdir()), "expected an empty private recording")
    scripts = tools()
    manifest = base.pinned(folder / "summary.json", pin)
    offline = folder / "offline" / kit.FOLDER
    installation(manifest, base.inventory(offline))
    shutil.copyfile(folder / "summary.json", root / "kit.json")
    shutil.copytree(offline, root / kit.FOLDER)
    base.pinned(root / "kit.json", pin)
    installation(manifest, base.inventory(root / kit.FOLDER))
    exercise(root, source(root))
    files = base.inventory(root)
    report = audit(root, pin, files)
    require(base.digest(folder / "summary.json") == pin and base.inventory(offline) == manifest["offline"]["files"]
            and files == base.inventory(root) and tools() == scripts, "inputs changed during capture")
    return base.write(root / "summary.json", dict(**report, tools=scripts, files=files))


def verify(root: Path, pin: str) -> dict:
    """Read only the pinned record and the local verification scripts, even when the kit has moved."""
    root = root.resolve(strict=True)
    report = base.pinned(root / "summary.json", pin)
    scripts = tools()
    require(base.matching(report, schema=1, task=TASK, tools=scripts), "wrong recording or verification tools")
    files = report["files"]
    expected = files | {"summary.json": pin}
    require(base.inventory(root) == expected, "recording changed")
    facts = audit(root, report["kitPin"], files)
    require(base.encode(report) == base.encode(dict(**facts, tools=scripts, files=files)), "recorded result mismatch")
    require(base.inventory(root) == expected and tools() == scripts, "changed verification inputs")
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="stage", required=True)
    for stage, source_name in (("capture", "kit"), ("verify", "record")):
        sub = commands.add_parser(stage)
        sub.add_argument("--" + source_name, type=Path, required=True, dest="source")
        sub.add_argument("--pin", required=True)
        sub.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)
    source_root = args.source.resolve(strict=True)
    out = base.output(args.out, source_root)
    try:
        if args.stage == "capture":
            pin = capture(out, source_root, args.pin)
        else:
            report = verify(source_root, args.pin)
            pin = base.write(out / "results.json", dict(recordPin=args.pin, **report))
    except Exception:
        base.write(out / "failure.json", dict(task=TASK, stage=args.stage, argv=sys.orig_argv,
                                               error=traceback.format_exc()))
        raise
    print(base.encode(dict(stage=args.stage, out=str(out), pin=pin)).decode().strip(), flush=True)


if __name__ == "__main__":
    main()
