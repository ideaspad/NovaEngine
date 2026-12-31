"""Exercise the deployed development assemblies over private stdin/stdout pipes."""

import argparse
import hashlib
import json
from pathlib import Path
import queue
import re
import subprocess
import sys
import threading

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
# Only the external verifier imports RFBASE. Neither the game nor the protocol sees the truth table.
sys.path.insert(0, str(HERE.parent / "baseline"))
from oracle import same, truth

HELLO = {"op": "hello", "protocol": 1}
TICK = 16_666_667


class Host:
    def __init__(self, dotnet, game, out, name, control=True):
        self.pin = hashlib.sha256(game.read_bytes()).hexdigest()
        self.frames = queue.Queue()
        self.count = 0
        self.err = (out / f"{name}.err").open("xb")
        self.lines = (out / f"{name}.jsonl").open("xb")
        args = [dotnet, game, "--dev-session"]
        if control:
            args.append("--allow-control")
        self.child = subprocess.Popen(args, cwd=game.parent, stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=self.err)
        self.reader = threading.Thread(target=self.collect, daemon=True)
        self.reader.start()

    def collect(self):
        for line in self.child.stdout:
            self.frames.put(line)
        self.frames.put(None)

    def __enter__(self):
        return self

    def __exit__(self, kind, value, stack):
        try:
            self.child.stdin.close()
            status = self.child.wait(timeout=15)
            if not kind:
                same(status, 0, "EOF exit")
                same(self.frames.get(timeout=5), None, "unexpected response")
        finally:
            if self.child.poll() is None:
                self.child.kill()
                self.child.wait()
            self.reader.join(timeout=5)
            self.child.stdout.close()
            self.lines.close()
            self.err.close()

    def send(self, command, result="ok", **expected):
        line = command if isinstance(command, bytes) else json.dumps(command).encode()
        self.child.stdin.write(line + b"\n")
        self.child.stdin.flush()
        response = self.frames.get(timeout=15)
        if not response:
            raise ValueError("Missing response")
        reply = json.loads(response)
        self.count += 1
        self.lines.write(json.dumps(dict(sentHex=line.hex(), reply=reply)).encode() + b"\n")
        check = dict(protocol=1, result=result, buildId=self.pin, hit="unknown", presented="unknown", **expected)
        if result != "ok" or command == HELLO:
            check.update(business="unknown", state=None, observation="not_requested")
        if result != "ok":
            check.update(execution="rejected")
        for field, want in check.items():
            same(reply[field], want, f"{command!r}: {field}")
        return reply

    def open(self, control=True, business=True):
        reply = self.send(HELLO, role="control" if control else "read", op="hello", seq=0,
                          generation=1, frame=0, timeNs=0, project="Circuit", execution="read")
        if not re.fullmatch("[0-9a-f]{32}", reply["session"]):
            raise ValueError("Missing instance identity")
        caps = reply["capabilities"]
        same(caps["commands"], ["query", "reset", "step"] if control else ["query"], "rights")
        same([caps["business"], caps["pointer"], caps["graphics"]], [business, False, False], "evidence")
        same(caps["path"], "managed-game-frame", "host")
        same(caps["starts"], ["level1"], "start")
        fields = ["level", "player", "box", "socket", "steps", "matched", "won"]
        same(caps["fields"], fields if business else [], "query fields")
        return dict(session=reply["session"], buildId=self.pin, generation=1)


def play(host, variant, missing):
    target = host.open(business=not missing)
    first = dict(target, op="reset", start="level1", seq=1)
    host.send(first, generation=2, frame=0, timeNs=0, execution="applied")
    target["generation"] = 2
    query = dict(target, op="query")
    step = dict(target, op="step", elapsedNs=TICK)
    snapshots = []
    for index, phase in enumerate(("initial", "afterUndo", "afterSecondPress", "afterUndo")):
        expected = None if missing else dict(variant[phase], level=variant["level"], socket=variant["initial"]["socket"])
        observed = dict(generation=2, frame=index, timeNs=TICK * index, state=expected,
                        observation="unregistered" if missing else "available",
                        business="unknown" if missing else "known")
        if index:
            key = variant["keyPairs"][index - 1]
            request = dict(step, seq=2 * index + 1, input=key)
            receipt = host.send(request, execution="applied", input=key, elapsedNs=TICK, **observed)
            same(host.send(request), receipt, "identical replay")
        snapshots.append(host.send(dict(query, seq=2 * index + 2), execution="read", **observed)["state"])
    host.send(dict(first, seq=9), "expired", reason="generation", generation=2, frame=3)
    receipt = host.send(dict(first, seq=10, generation=2), frame=0, generation=3, timeNs=0, state=snapshots[0])
    same(host.send(dict(first, seq=10, generation=2)), receipt, "reset replay")
    host.send(dict(step, seq=11, input="Right"), "expired", reason="generation", frame=0)
    host.send(dict(step, seq=12, input="Right", generation=3), frame=1, state=snapshots[1])
    return snapshots


def challenge(host, previous):
    host.send(dict(HELLO, protocol=99), "invalid", reason="protocol")
    target = host.open()
    step = dict(target, op="step", input="Right", elapsedNs=0, seq=1)
    host.send(dict(step, session=previous), "expired", reason="session", frame=0)
    host.send(dict(step, buildId="0" * 64), "expired", reason="build", frame=0)
    for fault in (dict(elapsedNs=-1), dict(elapsedNs=True), dict(elapsedNs=10**9 + 1),
                  dict(x=856), dict(grant=True)):
        host.send(dict(step, **fault), "invalid", frame=0)
    for raw in (b"[" * 12, b"\xff", b'{"op":"hello","op":"hello","protocol":1}',
                json.dumps(step).encode() + b" " * 4096):
        host.send(raw, "invalid", frame=0)
    first = host.send(step, frame=1, timeNs=0)
    host.send(dict(step, input="Left"), "conflict", reason="sequence", frame=1)
    same(host.send(step), first, "replay unchanged after conflict")
    host.send(dict(step, input="Capture", seq=2), "invalid", reason="input")
    host.send(dict(step, seq=2), "conflict", reason="sequence")
    host.send(dict(target, op="reset", start="unlisted", seq=3), "invalid", reason="start")
    for seq in range(4, 37):
        host.send(dict(target, op="query", seq=seq), frame=1, state=first["state"])
    host.send(step, "expired", reason="sequence", frame=1)
    host.send(dict(step, seq=37), frame=2)
    # A torn final request must not execute on EOF.
    host.child.stdin.write(json.dumps(dict(step, seq=38)).encode())


def lost_observation(host, variant):
    target = host.open()
    step = dict(target, op="step", input="Right", elapsedNs=TICK, seq=1)
    receipt = host.send(step, execution="applied", observation="failed", business="unknown", state=None, frame=1)
    same(host.send(step), receipt, "missing evidence cannot reapply a key")
    host.send(dict(target, op="query", seq=2), frame=1, timeNs=TICK, execution="read", business="known",
              state=dict(variant["afterUndo"], socket=variant["initial"]["socket"], level=1))
    host.send(dict(step, seq=3), frame=2, timeNs=2 * TICK, business="known", execution="applied",
              state=dict(variant["afterSecondPress"], socket=variant["initial"]["socket"], level=1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    if out.exists() or out.is_relative_to(ROOT):
        parser.error("Use a fresh output outside the checkout")
    out.mkdir(parents=True)
    dotnet = args.dotnet.resolve(strict=True)
    games = {name: (args.runs / name / "app/SessionGame.dll").resolve(strict=True)
             for name in ("original", "moved", "missing")}
    variants, _ = truth()
    summary = {"scope": "managed CPU", "runs": {}}
    plain = games["original"]
    disabled = subprocess.run([dotnet, plain, "--allow-control"], cwd=plain.parent, input=b"{}\n",
                              capture_output=True, timeout=15)
    same([disabled.returncode, len(disabled.stdout)], [2, 0], "explicit opt-in")
    with Host(dotnet, plain, out, "read", control=False) as host:
        target = host.open(control=False)
        host.send(dict(target, op="step", seq=1, input="Right", elapsedNs=TICK), "denied", reason="read_only")
        host.send(dict(target, op="reset", seq=2, start="level1"), "denied", reason="read_only")
        host.send(dict(target, op="query", seq=3), frame=0, execution="read", business="known")
    summary["read"] = host.count
    with Host(dotnet, plain, out, "challenge") as host:
        challenge(host, target["session"])
    summary["challenge"] = host.count
    fault = (args.runs / "observation/app/SessionGame.dll").resolve(strict=True)
    with Host(dotnet, fault, out, "observation") as host:
        lost_observation(host, variants["A"])
    summary["observation"] = dict(assembly=host.pin, replies=host.count)
    for name, game in games.items():
        with Host(dotnet, game, out, name) as host:
            states = play(host, variants["B" if name == "moved" else "A"], name == "missing")
        summary["runs"][name] = dict(assembly=host.pin, replies=host.count, states=states)
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", "utf-8")
    print("PASS", out / "summary.json")


if __name__ == "__main__":
    main()
