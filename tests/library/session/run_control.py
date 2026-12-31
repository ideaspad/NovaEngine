"""TEST-010-11 / LBDEV-02. Exercise V07 on a live pair of headless applications.

python -B tests/library/session/run_control.py --sdk <r01> --out <fresh external directory>
First runs the full LBDEV-01 regression, then uses those same two binaries.
No graphics, content mounts, physical devices or replayed gameplay are involved.
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading
from types import SimpleNamespace

import run_session as suite
from run_session import digest, expect, inventory, read, require, write_json


ZERO = "0000000000000000"
DEFAULT = dict(dev="running", FrameId=1, simulation=0, cleanups=0, completions=0, settlements=0,
               focus=1, focused=True, suspended=False, pending=0, pendingRequest=None, cancelledRequest=None,
               pressed=ZERO, captured=ZERO, error=None)
FRAME = dict(entered=True, ended=True, submitted=False)


class Case(suite.Batch):
    """Requests and independent expectations are retained even on the first failure."""

    def __init__(self, name, fixture=None):
        super().__init__(name, fixture=fixture)
        self.hello("a", role="controller")
        self.hello("b", "B")
        self.act("status", alias="b", **DEFAULT)

    def act(self, op, failure="", *, alias="a", repeat=None, args=None, **check):
        self.query(alias, op, failure, number=repeat, **(args or {}))
        self.expected[-1].update(check)
        return self.requests[-1]["request"]

    def edge(self, seq, error="", *, code=None, focus=1, kind="press", alias="a", repeat=None, **check):
        return self.act("inject", error, alias=alias, repeat=repeat,
                        args=dict(seq=seq, focus=focus, kind=kind, code=seq if code is None else code), **check)

    def step(self, frame, simulation, delivered=(), **extra):
        return self.act("step", dev="paused", FrameId=frame, simulation=simulation,
                        pending=0, delivered=delivered, **FRAME, **extra)

    def finish(self):
        self.act("status", alias="b", **DEFAULT)
        return self


def focus():
    c = Case("focus", "focus")
    for op in ("step", "resume"):
        c.act(op, "conflict/in_frame")
    c.edge(16, "conflict/in_frame")
    c.query("a", "write", "conflict/in_frame", field="2", value=0.25)
    c.act("pause", event="finish_open", dev="paused", FrameId=2, simulation=0, **FRAME)
    c.read("a", 1)
    first = c.edge(17, pending=1)
    c.edge(17, "stale/expired", repeat=first)
    c.edge(18, kind="capture", pending=2)
    c.act("pump", event="technical", dev="paused", FrameId=2, pending=2, completions=0, settlements=0,
          pressed="0000000000020000", captured="0000000000040000")
    c.act("pump", event="focus_lost", FrameId=2, focus=2, focused=False, pressed=ZERO, captured=ZERO,
          pending=0, delivered=[(17, "cancelled"), (18, "cancelled")], completions=0, settlements=0)
    c.edge(19, "rejected/unfocused", focus=2)
    c.act("pump", event="focus_gained", focus=2, focused=True, pending=0, FrameId=2)
    c.edge(21, "stale/focus")
    step = c.step(3, 0, completions=1, settlements=1, pressed=ZERO, captured=ZERO)
    c.act("step", "stale/expired", repeat=step)
    c.act("status", FrameId=3, simulation=0, completions=1, settlements=1, pending=0)
    c.act("resume", dev="running", FrameId=3)
    c.act("pump", dev="running", FrameId=4, simulation=1, pending=0, completions=1,
          settlements=1, pressed=ZERO, captured=ZERO, **FRAME)
    return c.finish()


def route():
    c = Case("route", "route")
    c.act("pause", dev="paused", FrameId=1)
    c.act("pump", event="suspend", suspended=True, focused=False, focus=2)
    c.act("step", "rejected/suspended")
    c.act("resume", "rejected/suspended")
    c.edge(22, "rejected/suspended", focus=2)
    c.act("pump", event="unsuspend", suspended=False, focused=False, FrameId=1)
    c.edge(22, "rejected/unfocused", focus=2)
    c.act("pump", event="focus_gained", focused=True, focus=2, pending=0, FrameId=1)
    c.edge(22, focus=2, pending=1)
    step = c.step(2, 3, [(22, "ui"), (23, "game")], event="host_input")
    c.act("step", "stale/expired", repeat=step)
    c.step(3, 3)
    return c.finish()


def refusals():
    c = Case("refuse")
    c.hello("watch")
    c.act("step", "rejected/not_paused")
    c.act("pause", dev="paused")
    for op in ("pause", "step", "resume", "pump"):
        c.act(op, "denied/read_only", alias="watch")
    c.edge(25, "denied/read_only", alias="watch")
    for key, value, reason in (("RuntimeId", 999, "runtime"), ("generation", 999, "runtime"),
                               ("BuildId", "f" * 64, "build"), ("ContentRevision", 11, "catalog"),
                               ("MountGeneration", 4, "catalog")):
        number = c.act("step", "stale/" + reason, args={key: value})
        c.act("step", "stale/expired", repeat=number)
    c.query("a", "inject", "stale/build", seq=26, focus=1, kind="press", code=26, BuildId="e" * 64)
    c.act("status", alias="watch", pending=0, FrameId=1, simulation=0)
    number = c.edge(27, pending=1)
    c.edge(28, "stale/expired", repeat=number)
    c.edge(27, "stale/sequence")
    step = c.step(2, 1, [(27, "game")])
    c.act("resume", "stale/expired", repeat=step)
    c.act("status", alias="watch", dev="paused", FrameId=2, pending=0, simulation=1)
    return c.finish()


def retry():
    c = Case("retry", "retry")
    c.act("pause", dev="paused")
    c.edge(28, pending=1)
    step = c.act("step", "rejected/begin", event="begin_refused", dev="paused", FrameId=None,
                 entered=False, ended=False, submitted=None, pending=1, error="unavailable", simulation=0)
    c.act("step", "stale/expired", repeat=step)
    c.act("status", FrameId=1, pending=1, simulation=0)
    c.step(2, 1, [(28, "game")])
    c.step(3, 2)
    return c.finish()


def deferred(mode):
    c = Case(mode, mode)
    c.act("pause", dev="paused")
    c.edge(31, pending=1)
    request = c.act("step", event="deferred", FrameId=1, pending=1)
    c.expected[-1]["pendingRequest"] = request
    c.act("step", "stale/expired", repeat=request)
    c.act("resume", "rejected/pending")
    c.edge(32, "rejected/pending")
    c.act("step", "rejected/pending")
    c.act("status", FrameId=1, pending=1, pendingRequest=request, simulation=0)
    settled = dict(FrameId=1, cancelledRequest=request, pendingRequest=None, simulation=0, pending=0,
                   delivered=[(31, "cancelled")])
    if mode == "disconnect":
        c.act("disconnect", event="detach", **settled)
        c.hello("new", role="controller")
        c.act("step", "stale/session")
        c.act("step", alias="new", FrameId=2, simulation=1, pending=0, **FRAME)
    else:
        c.act("pump", "denied/revoked", event="revoked", **settled)
        c.act("step", "stale/expired", repeat=request)
        c.step(2, 1)
    return c.finish()


def shutdown(mode, seq):
    c = Case(mode, mode)
    c.act("pause", dev="paused")
    c.edge(seq, pending=1)
    callback = mode == "callback"
    terminal = dict(dev="stopped", FrameId=2, pending=0, focused=False, cleanups=1,
                    simulation=0 if callback else 1, completions=int(callback), settlements=int(callback),
                    pressed=ZERO, captured=ZERO, error="failed" if mode == "failure" else "cancelled")
    step = c.act("step", "failed/frame" if mode == "failure" else "", event=mode, entered=not callback,
                 ended=True, delivered=[(seq, "cancelled" if callback else "game")], **terminal)
    c.act("step", "stale/expired", repeat=step)
    for op in ("resume", "step", "pump"):
        c.act(op, "stale/stopped")
    c.act("status", **terminal)
    c.hello("late", error="stale/stopped")
    c.act("status", **terminal)
    return c.finish()


def boundary_disconnect():
    c = Case("boundary", "focus")
    c.act("disconnect", event="detach", FrameId=2, simulation=0, **FRAME)
    c.hello("new", role="controller")
    c.act("step", "stale/session")
    c.act("pause", alias="new", FrameId=2, dev="paused")
    c.act("step", alias="new", FrameId=3, pending=0, dev="paused", **FRAME)
    return c.finish()


def unavailable(mode, reason):
    c = Case(mode, mode)
    for op in ("pause", "resume", "pump", "step"):
        c.act(op, reason, FrameId=None)
    c.edge(1, reason)
    c.act("status", registered=mode == "starting", ready=False, FrameId=None, control=[], object=None)
    return c.finish()


def capacity():
    c = Case("capacity")
    c.act("pause", dev="paused")
    for seq in range(1, 65):
        c.edge(seq, code=seq-1, pending=seq)
    c.edge(65, "rejected/capacity", code=63)
    c.act("status", pending=64, FrameId=1)
    c.step(2, 1, [(n, "ui" if n == 23 else "game") for n in range(1, 65)])
    c.edge(65, kind="release", code=63, pending=1)
    c.edge(66, kind="capture", code=63, pending=2)
    c.step(3, 2, [(65, "game"), (66, "game")], captured="8000000000000000")
    c.edge(67, kind="uncapture", code=63)
    c.step(4, 3, [(67, "game")], captured=ZERO)
    return c.finish()


def scenarios():
    yield focus()
    yield route()
    yield refusals()
    yield retry()
    for mode in ("disconnect", "recheck"):
        yield deferred(mode)
    for mode, seq in (("stop", 29), ("failure", 30), ("callback", 32)):
        yield shutdown(mode, seq)
    yield boundary_disconnect()
    yield unavailable("unregistered", "unsupported/not_registered")
    yield unavailable("starting", "unavailable/not_ready")
    yield capacity()


def verify(case, replies, build_id):
    """Correlate each receipt with its session and each input with one terminal result."""
    bindings = {}
    targets = {}
    queued = {}
    completed = set()
    advances = []
    for i, (req, expected, row) in enumerate(zip(case.requests, case.expected, replies, strict=True), 1):
        label = f"{case.name}:{i}"
        op = req["op"]
        want = expected.copy()
        deliveries = want.pop("delivered", [])
        expect(row, want, label)
        expect(row, dict(op=op, request=req.get("request", 0), BuildId=build_id, ContentRevision=None,
                         MountGeneration=None, presented=None, presentationState="no_graphics_target"), label)
        if row["result"] != "ok":
            require("value" not in row, label + " returned value on error")
        if row["reason"] == "session" or (op == "hello" and row["result"] != "ok"):
            expect(row, dict(session="", RuntimeId=0, generation=0, FrameId=None), label)
            continue
        identity = (row["RuntimeId"], row["generation"])
        if op == "hello":
            require(identity == targets.setdefault(req["target"], identity) and min(identity) > 0,
                    label + " runtime changed")
            require(re.fullmatch("[0-9a-f]{32}", row["session"])
                    and all(row["session"] != h["session"] for h in bindings.values()), label + " reused session")
            expect(row, dict(target=req["target"], role=req["role"]), label)
            bindings[req["as"]] = row
            hello = row
        else:
            hello = bindings[req["session"]]
            expect(row, {k: hello[k] for k in ("RuntimeId", "generation", "session")}, label)
        if op in ("hello", "status") and row["result"] == "ok":
            names = ["pause", "inject", "step", "resume", "pump"]
            permitted = hello["role"] == "controller" and row["ready"]
            require(sorted(row["control"]) == (sorted(names) if permitted else []), label + " wrong controls")
        if "dev" not in row:
            unavailable_status = op == "status" and not row["ready"]
            require(not deliveries and (op in ("hello", "read") or unavailable_status or row["result"] != "ok"),
                    label + " missing control state")
            continue

        require(row["dev"] in ("running", "paused", "stopped"), label + " invalid state")
        if "entered" not in want:
            expect(row, dict(entered=None, ended=None), label)
        elif row["ended"]:
            advances.append(row["FrameId"])
        if op == "inject" and row["result"] == "ok":
            serial = row["serial"]
            require(type(serial) is int and serial > 0 and serial not in queued and serial not in completed,
                    label + " missing or duplicate input serial")
            queued[serial] = (req["request"], req["seq"])
        else:
            expect(row, {"serial": None}, label)

        actual = row["deliveries"]
        require([(d["seq"], d["result"]) for d in actual] == list(deliveries),
                label + " wrong input route or duplicate delivery")
        for item in actual:
            serial = item["serial"]
            require(type(serial) is int and serial > 0 and serial not in completed, label + " repeated delivery")
            completed.add(serial)
            if item["request"] == 0:
                require(case.name == "route" and item["seq"] == 23, label + " unexpected host input")
            else:
                require(queued.pop(serial, None) == (item["request"], item["seq"]),
                        label + " uncorrelated input")
            expect(item, {"FrameId": row["FrameId"] if row["ended"] else None}, label)
        if hello["target"] == "A":
            require(row["pending"] == len(queued), label + " queue changed without a receipt")
    require(not queued and targets["A"] != targets["B"], case.name + " missing receipt or peer")
    require(advances == list(range(2, 2 + len(advances))), case.name + " missing or repeated frame")
    return dict(targets=targets, delivered=len(completed), frames=advances, replies=len(replies),
                refusals=sum(r["result"] != "ok" for r in replies))


def exercise(run, case, manifest):
    output = run.work / case.name
    args = suite.cli_args(run.regression, case.save(run.work), output, run.regression / "dev/manifest.json")
    args.append("--allow-write")
    if case.fixture:
        args.extend(("--fixture", case.fixture))
    process = suite.invoke(run, case.name, args)
    summary = read(output / "summary.json")
    expect(summary, dict(ok=True, exitCode=0, responses=len(case.requests), BuildId=manifest["BuildId"]), case.name)
    require(summary["pid"] > 0 and not (output / "host.stderr.log").read_bytes(), "host error")
    wire = (output / "wire.txt").read_bytes().splitlines()
    raw = list(map(json.loads, (output / "host.jsonl").read_bytes().splitlines()))
    cli = (output / "responses.jsonl").read_bytes().splitlines()
    require(cli == process.stdout.splitlines() and len(wire) == len(case.requests)
            and list(map(json.loads, cli)) == raw, case.name + " external output differs from Host")
    data = verify(case, raw, manifest["BuildId"])
    data.update(pid=summary["pid"], evidence=inventory(output))
    print(case.name, data["replies"], "replies,", data["delivered"], "inputs", flush=True)
    return data


def invalid_input(run):
    """Reject malformed inputs, including a bare inject, before starting any application."""
    hello = dict(op="hello", target="A", role="controller", **{"as": "a"})
    valid = dict(op="inject", session="a", request=1, seq=1, focus=1, code=0, kind="press")
    checks = (dict(op="inject"), dict(valid, seq=0), dict(valid, seq=2**53),
              dict(valid, focus=0), dict(valid, kind="fake"), dict(valid, code=True),
              dict(valid, code=-1), dict(valid, code=64))
    for i, request in enumerate(checks):
        name = f"reject-input-{i}"
        path = run.work / (name + ".jsonl")
        path.write_text(json.dumps(hello) + "\n" + json.dumps(request) + "\n", encoding="utf-8")
        out = run.work / name
        args = suite.cli_args(run.regression, path, out, run.regression / "dev/manifest.json")
        reply = suite.invoke(run, name, args + ["--allow-write"], code=2)
        data = read(out / "summary.json")
        expect(data, dict(pid=None, exitCode=None, responses=0, ok=False), name)
        expect(data["error"], dict(stage="request", reason="invalid_input", line=2), name)
        require(not reply.stdout and json.loads(reply.stderr) == data["error"], name)
    return len(checks)


def direct(run):
    """Replay an old step after a fresh handshake and use the new session for a real step."""
    for profile in ("dev", "ship"):
        binary = (run.regression / profile / "nova_session_host.exe").read_bytes()
        for name in (b'"pendingRequest"', b'"cancelledRequest"', b'"completions"', b'"settlements"'):
            require((name in binary) == (profile == "dev"), f"{profile}: control marker {name}")
    wire = (run.work / "retry/wire.txt").read_bytes().splitlines()
    responses = list(map(json.loads, (run.work / "retry/host.jsonl").read_bytes().splitlines()))
    old_step = next(line for line, r in zip(wire, responses, strict=True)
                    if r["op"] == "step" and r["result"] == "ok")
    channel = ["--local-session", "--allow-write"]
    shipping = run.regression / "ship/nova_session_host.exe"
    result = suite.invoke(run, "ship-control", [shipping, *channel], b"\n".join([wire[0], old_step, b""]), 2)
    require(not result.stdout, "shipping answered a control request")
    dev = run.regression / "dev/nova_session_host.exe"
    args = [str(dev), *channel]
    with ((run.logs / "direct.stdin").open("wb") as sent,
          (run.logs / "direct.stdout").open("wb") as received,
          (run.logs / "direct.stderr").open("wb") as err,
          subprocess.Popen(args, cwd=run.work, env=run.env, stdin=subprocess.PIPE,
                           stdout=subprocess.PIPE, stderr=err) as host):
        def exchange(line, result="ok", reason="none", **wanted):
            sent.write(line + b"\n")
            host.stdin.write(line + b"\n")
            host.stdin.flush()
            line = host.stdout.readline()
            received.write(line)
            value = json.loads(line)
            expect(value, dict(result=result, reason=reason, **wanted), "direct")
            return value

        def query(request, words, *error, **wanted):
            command = f"Q {hello['session']} {request} {hello['RuntimeId']} {hello['generation']} "
            return exchange((command + hello["BuildId"] + " - - " + words).encode(), *error,
                            request=request, session=hello["session"], **wanted)

        timer = threading.Timer(90, host.kill)
        timer.start()
        try:
            hello = exchange(wire[0], target="A", role="controller", FrameId=1)
            exchange(old_step, "stale", "session", session="", FrameId=None)
            query(1, "pause", dev="paused", FrameId=1)
            query(2, "inject", "invalid", "syntax")
            query(2, "step", "stale", "expired")
            query(3, "inject 17 1 press 17", pending=1)
            frame = query(4, "step", FrameId=2, simulation=1, pending=0, **FRAME)
            receipt, = frame["deliveries"]
            expect(receipt, dict(request=3, seq=17, FrameId=2, result="game"), "direct delivery")
            query(4, "step", "stale", "expired")
            query(5, "resume", dev="running", FrameId=2)
            query(6, "pump", FrameId=3, simulation=2, deliveries=[], **FRAME)
            host.stdin.close()
            require(host.wait() == 0 and not host.stdout.read(), "direct cleanup failed")
        finally:
            timer.cancel()
            if host.poll() is None:
                host.kill()
    with (run.work / "commands.jsonl").open("a", encoding="utf-8") as out:
        print(json.dumps(dict(argv=args, pid=host.pid, exit=host.returncode, log="direct.{stdin,stdout,stderr}")),
              file=out)
    require(suite.invoke(run, "ship-recover", [shipping]).stdout.count(b"frame=1") == 2,
            "shipping did not run after refusing development commands")
    return host.pid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="Absolute path to an unregistered VS 2022 v143 installation")
    args = parser.parse_args()
    sdk, work = args.sdk.resolve(strict=True), args.out.resolve()
    require(args.out.is_absolute() and not work.is_relative_to(sdk) and not work.is_relative_to(suite.ROOT),
            "choose a fresh absolute directory outside the source and SDK trees")
    work.mkdir(parents=True)
    runner = Path(__file__).resolve()
    shutil.copyfile(runner, work / runner.name)
    regression = work / "regression"
    command = [sys.executable, "-B", "-X", "utf8", str(runner.with_name("run_session.py")),
               "--sdk", str(sdk), "--out", str(regression)]
    if args.vs_root is not None:
        command.extend(["--vs-root", str(args.vs_root)])
    write_json(work / "regression-command.json", command)
    subprocess.run(command, cwd=work, check=True)
    original = read(regression / "summary.json")
    run = SimpleNamespace(work=work, regression=regression, logs=work / "logs",
                          env=read(regression / "toolchain.json")["environment"])
    run.logs.mkdir()
    rejected = invalid_input(run)
    batches = {case.name: exercise(run, case, original["manifest"]) for case in scenarios()}
    direct_pid = direct(run)
    require(digest(runner) == digest(work / runner.name), "control runner changed")
    require(all(digest(suite.ROOT / p) == original["inputs"][p] for p in suite.SOURCES), "source changed")
    require(all(digest(regression / p / "nova_session_host.exe") == original["artifacts"][p]["nova_session_host.exe"]
                for p in ("dev", "ship")), "host changed")
    require(suite.deployment(regression)[0] == original["manifest"], "deployment changed")
    summary = dict(task="LBDEV-02", platform=original["platform"], run=work.name,
                   BuildId=original["manifest"]["BuildId"], inputs=original["inputs"],
                   runner=digest(runner), regression=digest(regression / "summary.json"),
                   batches=batches, rejectedBeforeLaunch=rejected, directPID=direct_pid,
                   replies=sum(x["replies"] for x in batches.values()),
                   refusals=sum(x["refusals"] for x in batches.values()),
                   delivered=sum(x["delivered"] for x in batches.values()),
                   commands=digest(work / "commands.jsonl"), logs=inventory(run.logs))
    write_json(work / "summary.json", summary)
    print("PASS", work, summary["replies"], "control replies,", summary["refusals"], "refusals")


if __name__ == "__main__":
    main()
