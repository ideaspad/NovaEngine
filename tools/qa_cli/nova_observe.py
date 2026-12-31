"""Discover and drive a project's local managed development session.

python -B nova_observe.py --host path/to/SessionGame.dll --out new-directory
Add --requests file.jsonl to send commands after discovery. Control requires
--allow-control and support from the project. Example input:

  {"op":"reset","start":"level1"}
  {"op":"step","input":"Right","elapsedNs":16666667}
  {"op":"query"}

Pin the assembly with --pin SHA256 when comparing a specific build. Exit 0
means discovery or all requested business observations succeeded, 3 means
missing business evidence and 2 means refusal, transport or protocol failure.
The managed frame path cannot prove a window hit or presentation.
"""

import argparse
import asyncio
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys


MAX_SEQ = (1 << 53) - 1
MAX_BATCH = 1 << 20
MAX_REPLY = 65536
MAX_COMMANDS = 1024
TIMEOUT = 15


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def integer(value, low=0, high=MAX_SEQ):
    return type(value) is int and low <= value <= high


def encode(row):
    return (json.dumps(row, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n").encode("utf-8")


def decode(line):
    def unique(pairs):
        result = dict(pairs)
        require(len(result) == len(pairs), "duplicate property")
        return result

    row = json.loads(line.decode("utf-8"), object_pairs_hook=unique)
    require(type(row) is dict, "expected a JSON object")
    encode(row)  # Check nested numbers and Unicode, including project state.
    return row


def read_commands(path, control):
    if path is None:
        return []
    require(path.is_file(), "request file missing")
    with path.open("rb") as stream:
        raw = stream.read(MAX_BATCH + 1)
    require(len(raw) <= MAX_BATCH, "request file too large")
    lines = raw.splitlines()
    require(0 < len(lines) <= MAX_COMMANDS, "invalid command count")
    fields = {"query": set(), "reset": {"start"}, "step": {"input", "elapsedNs"}}
    commands = []
    for line in lines:
        require(len(line) <= 2048, "request too long")
        row = decode(line)
        op = row.get("op")
        require(type(op) is str and op in fields and set(row) == {"op"} | fields[op], "invalid operation or fields")
        require(control or op == "query", "control requires --allow-control")
        for key in ("start", "input"):
            if key in row:
                require(isinstance(row[key], str) and row[key], f"invalid {key}")
        if op == "step":
            require(integer(row["elapsedNs"]), "invalid elapsedNs")
        commands.append(row)
    return commands


def validate_status(reply, op, seq, build, session):
    require(type(reply.get("protocol")) is int and reply["protocol"] == 1 and reply.get("op") == op
            and integer(reply.get("seq")) and reply["seq"] == seq, "wrong protocol, op or sequence")
    require(reply.get("session") == session and reply.get("buildId") == build, "wrong session or build")
    require(reply.get("hit") == reply.get("presented") == "unknown", "unproven device evidence")
    require(integer(reply.get("generation"), 1) and integer(reply.get("frame"))
            and integer(reply.get("timeNs")), "invalid generation, frame or time")
    require(reply.get("result") == "ok" and reply.get("reason") == "none",
            f"session did not succeed at {op} #{seq}: {reply.get('result')} / {reply.get('reason')}")


class Session:
    """Match the executable and advance the cursor only on validated receipts."""

    def __init__(self, hello, build, control):
        session = hello.get("session")
        require(isinstance(session, str) and re.fullmatch("[0-9a-f]{32}", session), "bad session id")
        validate_status(hello, "hello", 0, build, session)
        require(hello.get("role") == ("control" if control else "read")
                and isinstance(hello.get("project"), str) and hello["project"], "bad project or role")
        require(hello["generation"] == 1 and hello["frame"] == hello["timeNs"] == 0
                and hello.get("execution") == "read" and hello.get("business") == "unknown"
                and hello.get("observation") == "not_requested"
                and "state" in hello and hello["state"] is None, "bad initial state")
        caps = hello.get("capabilities")
        require(isinstance(caps, dict) and caps.get("path") == "managed-game-frame"
                and caps.get("pointer") is False and caps.get("graphics") is False
                and type(caps.get("business")) is bool and integer(caps.get("maxElapsedNs"), 1),
                "invalid capabilities")
        for key in ("commands", "starts", "inputs", "fields"):
            items = caps.get(key)
            require(isinstance(items, list) and all(type(x) is str and x.strip() for x in items)
                    and len(set(items)) == len(items), f"invalid {key}")
        require(bool(caps["fields"]) == caps["business"], "inconsistent business catalog")
        allowed = {"query", "reset", "step"} if control else {"query"}
        require("query" in caps["commands"] and set(caps["commands"]) <= allowed, "invalid commands for role")
        self.caps = caps
        self.project = hello["project"]
        self.role = hello["role"]
        self.session = session
        self.build = build
        self.generation = 1
        self.frame = self.time = self.seq = 0

    def preflight(self, commands):
        # Check the whole batch before the first mutation.
        for cmd in commands:
            op = cmd["op"]
            require(op in self.caps["commands"], f"unavailable operation: {op}")
            if op == "reset":
                require(cmd["start"] in self.caps["starts"], "unknown start")
            if op == "step":
                require(cmd["input"] in self.caps["inputs"], "unknown input")
                require(cmd["elapsedNs"] <= self.caps["maxElapsedNs"], "elapsed time exceeds project limit")

    def request(self, command):
        return dict(command, seq=self.seq + 1, generation=self.generation, session=self.session, buildId=self.build)

    def accept(self, command, reply):
        op = command["op"]
        validate_status(reply, op, self.seq + 1, self.build, self.session)
        require(reply.get("project") == self.project and reply.get("role") == self.role,
                "project or role changed")
        require(reply.get("execution") == ("read" if op == "query" else "applied"), "execution mismatch")
        require(reply.get("start") == command.get("start"), "wrong start")
        if op != "step":
            require(reply.get("input") is None and reply.get("elapsedNs") is None, "unexpected input")
        generation, frame, time_ns = self.generation, self.frame, self.time
        if op == "reset":
            generation, frame, time_ns = generation + 1, 0, 0
        elif op == "step":
            require(reply.get("input") == command["input"] and integer(reply.get("elapsedNs"))
                    and reply["elapsedNs"] == command["elapsedNs"], "wrong input or elapsed time")
            frame += 1
            time_ns += command["elapsedNs"]
        require((reply["generation"], reply["frame"], reply["timeNs"]) == (generation, frame, time_ns),
                "stale or inconsistent generation, frame or elapsed time")
        known = reply.get("business") == "known"
        if known:
            require(reply.get("observation") == "available" and self.caps["business"]
                    and isinstance(reply.get("state"), dict)
                    and set(reply["state"]) == set(self.caps["fields"])
                    and all(value is not None for value in reply["state"].values()),
                    "unsubstantiated business state")
        else:
            reasons = ("failed", "unavailable") if self.caps["business"] else ("unregistered",)
            require(reply.get("observation") in reasons and reply.get("business") == "unknown"
                    and "state" in reply and reply["state"] is None,
                    "bad unknown state")
        self.generation, self.frame, self.time = generation, frame, time_ns
        self.seq += 1
        return known


async def exchange(args, commands, summary):
    host = args.host.resolve(strict=True)
    dotnet = shutil.which(str(args.dotnet))
    require(host.is_file() and host.suffix.lower() == ".dll" and dotnet, "supply a managed DLL and dotnet")
    with host.open("rb") as stream:
        build = hashlib.file_digest(stream, "sha256").hexdigest()
    require(args.pin is None or args.pin == build, "host pin mismatch")
    argv = [str(Path(dotnet).resolve()), str(host), "--dev-session"]
    if args.allow_control:
        argv.append("--allow-control")
    summary.update(argv=argv, buildId=build)
    with ((args.out / "sent.jsonl").open("xb") as sent, (args.out / "received.jsonl").open("xb") as received,
          (args.out / "host.err").open("xb") as errors):
        host_process = await asyncio.create_subprocess_exec(
            *argv, cwd=host.parent, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=errors, limit=MAX_REPLY)

        async def call(row):
            async with asyncio.timeout(TIMEOUT):
                data = encode(row)
                sent.write(data)
                sent.flush()
                host_process.stdin.write(data)
                await host_process.stdin.drain()
                answer = await host_process.stdout.readline()
                received.write(answer)
                received.flush()
                require(answer.endswith(b"\n") and len(answer) <= MAX_REPLY, "missing or incomplete reply")
                return decode(answer)

        try:
            hello = await call({"op": "hello", "protocol": 1})
            connection = Session(hello, build, args.allow_control)
            summary.update(session=connection.session, project=hello["project"], role=hello["role"],
                           capabilities=connection.caps)
            connection.preflight(commands)
            for command in commands:
                answer = await call(connection.request(command))
                known = connection.accept(command, answer)
                if not known:
                    summary["missingBusiness"].append(connection.seq)
                    summary["missingReasons"][str(connection.seq)] = answer["observation"]
                summary.update(accepted=connection.seq, generation=connection.generation, frame=connection.frame)
            host_process.stdin.close()
            async with asyncio.timeout(TIMEOUT):
                require(not await host_process.stdout.read(1), "unexpected trailing host output")
                require(await host_process.wait() == 0, "host failed to exit normally")
        finally:
            if host_process.returncode is None:
                host_process.kill()
                # A peer violating the reply bound can leave pending bytes in its pipe.
                async with asyncio.timeout(TIMEOUT):
                    while await host_process.stdout.read(MAX_REPLY):
                        pass
                    await host_process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", required=True, type=Path)
    parser.add_argument("--dotnet", default="dotnet")
    parser.add_argument("--pin")
    parser.add_argument("--requests", type=Path)
    parser.add_argument("--allow-control", action="store_true")
    parser.add_argument("--out", required=True, type=Path, help="New directory for the exchange and summary")
    args = parser.parse_args()
    try:
        args.out.mkdir(parents=True, exist_ok=False)
    except OSError as error:
        parser.error(str(error))
    summary = dict(result="failed", accepted=0, hit="unknown", presented="unknown",
                   missingBusiness=[], missingReasons={})
    exit_code = 2
    try:
        commands = read_commands(args.requests, args.allow_control)
        asyncio.run(exchange(args, commands, summary))
        if summary["missingBusiness"]:
            summary.update(result="incomplete")
            exit_code = 3
        else:
            summary.update(result="observed" if commands else "discovered")
            exit_code = 0
    except (OSError, ValueError, RecursionError, TimeoutError) as error:
        summary.update(reason=str(error) or type(error).__name__)
    data = encode(summary)
    (args.out / "summary.json").write_bytes(data)
    sys.stdout.buffer.write(data)
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
