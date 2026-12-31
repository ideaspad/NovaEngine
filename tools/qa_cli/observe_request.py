"""Inspect an existing local protocol-2 development game on Windows.

Use --endpoint <server greeting JSON file> and --out <fresh directory> for
discovery. Add --requests <JSONL> to query sequence numbers. Mutations need
--allow-control as well as a control session. A broken connection never causes
this client to resubmit or execute a command. Recovery only queries its status.
Each batch opens one connection. Closing it cancels still queued operations.
Exit 2 means refusal or protocol error. Exit 3 indicates an incomplete result,
including a failed readback without a verified supplement in this exchange.
"""

import argparse
import asyncio
from pathlib import Path
import re
import sys

from nova_observe import MAX_BATCH, MAX_COMMANDS, MAX_REPLY, decode, encode, integer, require


IDENTITY = ("session", "buildId", "runtimeId", "generation", "contentRevision", "mountGeneration")
OPERATIONS = ("submit", "execute", "cancel", "query", "capture")
LIMIT = 45


def validate_identity(endpoint):
    require(integer(endpoint["protocol"], 2, 2), "expected protocol 2")
    require(re.fullmatch(r"[a-zA-Z0-9_.-]{1,128}", endpoint["pipe"]), "invalid local pipe")
    require(re.fullmatch(r"[a-f0-9-]{32,36}", endpoint["session"]), "invalid session")
    for k in ("buildId", "contentRevision"):
        require(re.fullmatch("[0-9a-f]{64}", endpoint[k]), f"invalid {k}")
    require(all(integer(endpoint[k], 1) for k in ("runtimeId", "generation", "mountGeneration")),
            "invalid runtime or mount")
    return {k: endpoint[k] for k in IDENTITY}


def check_request(row, control):
    op = row["op"]
    require(op in OPERATIONS and integer(row["seq"], 0 if op == "query" else 1), "invalid operation or sequence")
    require(control or op == "query", "control not authorized")
    fields = {"op", "seq"}
    if op in ("submit", "execute"):
        fields.add("command")
        require(isinstance(row["command"], str) and row["command"].strip(), "invalid command")
    require(set(row) == fields, "unexpected request field")


def read_requests(path, control):
    if path is None:
        return []
    with path.open("rb") as handle:
        data = handle.read(MAX_BATCH + 1)
    lines = data.splitlines()
    require(len(data) <= MAX_BATCH and 0 < len(lines) <= MAX_COMMANDS, "invalid batch size")
    requests = [decode(line) for line in lines]
    for row in requests:
        check_request(row, control)
    return requests


class Channel:
    """One connection at a time, always to the same local endpoint."""

    def __init__(self, endpoint, sent, received):
        self.identity = validate_identity(endpoint)
        self.name = endpoint["pipe"]
        self.sent = sent
        self.received = received
        self.reader = self.writer = None

    async def connect(self):
        require(self.writer is None, "connection already open")
        loop = asyncio.get_running_loop()
        if not hasattr(loop, "create_pipe_connection"):
            raise OSError("requires Windows named pipes")
        async with asyncio.timeout(LIMIT):
            while True:
                self.reader = asyncio.StreamReader(limit=MAX_REPLY)
                protocol = asyncio.StreamReaderProtocol(self.reader)
                try:
                    transport, _ = await loop.create_pipe_connection(lambda: protocol, "\\\\.\\pipe\\" + self.name)
                    self.writer = asyncio.StreamWriter(transport, protocol, self.reader, loop)
                    return
                except OSError as error:
                    # A server replacing its single pipe instance can briefly have none.
                    if not isinstance(error, FileNotFoundError) and getattr(error, "winerror", None) != 231:
                        raise
                    await asyncio.sleep(.05)

    async def send(self, row):
        data = encode(row)
        self.sent.write(data)
        self.sent.flush()
        async with asyncio.timeout(LIMIT):
            self.writer.write(data)
            await self.writer.drain()

    async def receive(self):
        async with asyncio.timeout(LIMIT):
            answer = await self.reader.readline()
        if not answer.endswith(b"\n"):
            raise EOFError("disconnected before receipt")
        require(len(answer) <= MAX_REPLY, "oversized response")
        self.received.write(answer)
        self.received.flush()
        return decode(answer)

    async def close(self):
        if self.writer:
            writer, self.writer = self.writer, None
            writer.close()
            try:
                async with asyncio.timeout(LIMIT):
                    await writer.wait_closed()
            except (OSError, TimeoutError):
                writer.transport.abort()


def check_frame(frame, identity, redrawn):
    name = "replacement" if redrawn else "original"
    require(isinstance(frame, dict) and frame, f"missing {name} frame receipt")
    links = dict(session="session", id="runtimeId", runtimeGeneration="generation",
                 build="buildId", revision="contentRevision", mount="mountGeneration")
    require(all(type(frame[k]) is type(identity[v]) and frame[k] == identity[v] for k, v in links.items()),
            "unrelated frame")
    require(all(integer(frame[k], 1, 2**64 - 1) for k in (
        "frame", "submission", "width", "height", "device", "target", "targetGeneration",
        "viewport", "epoch", "value", "present")), "invalid presentation")
    require(frame["redrawn"] is redrawn and re.fullmatch("[0-9a-f]{64}", frame["applicationBuild"]),
            "invalid frame origin")
    if frame["readback"] == "available":
        require(frame["reason"] is None and frame["file"] == f"{frame['frame']}.rgba", "bad capture path")
    else:
        require(not redrawn and frame["readback"] == "failed" and frame["reason"] == "capacity"
                and frame["file"] is None, "unclassified readback")


def check_capture(receipt, capture, identity):
    check_frame(receipt, identity, False)
    check_frame(capture, identity, True)
    require(receipt["readback"] == "failed" and all(capture[k] == receipt[k] for k in (
        "frame", "submission", "width", "height", "device", "target", "targetGeneration", "viewport",
        "epoch", "applicationBuild", "version", "gameFrames", "records", "tags")),
        "capture changed the frozen frame")
    require(capture["present"] > receipt["present"] and capture["value"] > receipt["value"],
            "no new readback")


def validate_reply(row, request, identity):
    require(integer(row["protocol"], 2, 2) and row["op"] == request["op"] and
            integer(row["seq"]) and row["seq"] == request.get("seq", 0) and
            all(type(row[k]) is type(v) and row[k] == v for k, v in identity.items()),
            "mismatched operation, sequence or game")
    require(row["role"] in ("read", "control") and row["result"] in
            ("ok", "invalid", "expired", "denied", "conflict", "missing", "busy", "failed"),
            "unrecognized reply")
    if row["result"] != "ok":
        require(row["execution"] in ("none", "unknown") and row["phase"] in ("idle", "unknown"),
                "inconsistent rejection")
    else:
        phases = {"idle": "read", "queued": "none", "running": "unknown", "done": "applied",
                  "cancelled": "none", "unknown": "unknown"}
        require(row["execution"] == phases[row["phase"]], "inconsistent status")
        allowed = {"submit": ("queued", "cancelled", "done"), "execute": ("running", "done", "cancelled"),
                   "cancel": ("cancelled",), "query": ("queued", "running", "cancelled", "done"),
                   "capture": ("done",)}
        require(row["phase"] in (allowed[row["op"]] if row["seq"] else ("idle",)), "wrong command phase")
        require(row["capture"] is None or row["op"] in ("query", "capture"), "overwritten original")
        if "command" in request:
            require(row["command"] == request["command"], "wrong command receipt")
    snapshot = row["execution"] in ("read", "applied")
    if not snapshot:
        require(row["business"] == "unknown" and row["state"] is None
                and row["receipt"] is None and row["capture"] is None, "unproven business or visual claim")
        return
    require(row["business"] == "known" and isinstance(row["state"], dict), "unknown business state")
    if row["op"] == "capture" or row.get("capture") is not None:
        check_capture(row.get("receipt"), row.get("capture"), identity)
    else:
        check_frame(row.get("receipt"), identity, False)


class Client:
    def __init__(self, channel, control):
        self.channel = channel
        self.control = control
        self.role = self.application = self.capabilities = None
        self.completed = {}
        self.recovered = []

    async def read(self, request):
        row = await self.channel.receive()
        validate_reply(row, request, self.channel.identity)
        require(self.role is None or self.role == row["role"], "role changed")
        if row["receipt"] is not None:
            build = row["receipt"]["applicationBuild"]
            require(self.application in (None, build), "application changed")
            self.application = build
        if row["phase"] == "done":
            key = row["seq"]
            frozen = encode({k: row[k] for k in ("command", "state", "receipt")})
            require(self.completed.setdefault(key, frozen) == frozen, "business receipt changed")
        return row

    async def open(self):
        await self.channel.connect()
        request = dict(op="hello", protocol=2, session=self.channel.identity["session"])
        await self.channel.send(request)
        row = await self.read(request)
        require(row["result"] == "ok" and row["phase"] == "idle", "discovery failed")
        caps = row["capabilities"]
        require(caps["control"] is (row["role"] == "control") and integer(caps["history"], 1)
                and isinstance(caps["commands"], list)
                and all(isinstance(item, str) and item for item in caps["commands"]), "invalid capabilities")
        require(not self.control or caps["control"], "host did not grant control")
        require(self.capabilities in (None, caps), "capabilities changed")
        self.capabilities, self.role = caps, row["role"]
        return row

    async def reconnect(self):
        await self.channel.close()
        return await self.open()

    def preflight(self, request):
        check_request(request, self.control)
        if "command" in request:
            require(request["command"] in self.capabilities["commands"], "unsupported command")

    async def exchange(self, request):
        self.preflight(request)
        await self.channel.send(request | self.channel.identity)
        row = await self.read(request)
        if request["op"] == "execute" and row["phase"] == "running":
            row = await self.read(request)
        return row

    async def request(self, request):
        try:
            return await self.exchange(request)
        except (OSError, EOFError, TimeoutError):
            # A lost response proves neither rejection nor success. Never resend
            # a mutation. Reconnect to this endpoint, then inspect the same key.
            self.recovered.append(request["seq"])
            await self.reconnect()
            row = await self.exchange(dict(op="query", seq=request["seq"]))
            if "command" in request and row["result"] == "ok":
                require(row["command"] == request["command"], "different recovered command")
            return row


async def batch(args, summary):
    requests = read_requests(args.requests, args.allow_control)
    endpoint = decode(args.endpoint.read_bytes())
    with (args.out / "sent.jsonl").open("xb") as sent, (args.out / "received.jsonl").open("xb") as received:
        channel = Channel(endpoint, sent, received)
        client = Client(channel, args.allow_control)
        try:
            hello = await client.open()
            summary.update(identity=channel.identity, role=hello["role"], capabilities=client.capabilities,
                           recovered=client.recovered)
            for request in requests:
                client.preflight(request)
            missing = summary["missingReadback"]
            captured = set()
            for request in requests:
                row = await client.request(request)
                summary["responses"].append(row)
                require(row["result"] == "ok", f"{row['result']} / {row['reason']}")
                phase = row["phase"]
                seq = row["seq"]
                if phase == "done" and row["receipt"]["readback"] == "failed":
                    if row["capture"] is not None:
                        captured.add(seq)
                        if seq in missing:
                            missing.remove(seq)
                    elif seq not in captured and seq not in missing:
                        missing.append(seq)
                if phase in ("running", "unknown") or request["op"] == "execute" and phase != "done":
                    return 3
                if request["op"] == "submit" and phase == "cancelled":
                    return 3
                if request["op"] == "cancel" and phase != "cancelled":
                    return 3
                if request["op"] == "capture" and row["capture"] is None:
                    return 3
            return 3 if missing else 0
        finally:
            await channel.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", type=Path, required=True)
    parser.add_argument("--requests", type=Path)
    parser.add_argument("--allow-control", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        args.out.mkdir(parents=True, exist_ok=False)
    except OSError as error:
        parser.error(str(error))
    summary = dict(responses=[], missingReadback=[])
    try:
        code = asyncio.run(batch(args, summary))
    except (OSError, EOFError, ValueError, KeyError, TypeError, RecursionError, TimeoutError) as error:
        summary.update(error=str(error) or type(error).__name__)
        code = 2
    summary["result"] = {0: "observed", 2: "refused", 3: "incomplete"}[code]
    data = encode(summary)
    (args.out / "summary.json").write_bytes(data)
    sys.stdout.buffer.write(data)
    return code


if __name__ == "__main__":
    raise SystemExit(main())
