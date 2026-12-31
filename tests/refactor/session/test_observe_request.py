"""RFOBS-03 live named-pipe acceptance or offline replay. No arguments runs unit tests.

Use --case granted|denied|disabled|readonly --endpoint <server JSON file>
--raw <native RGBA directory> --out <new directory>. Each case needs a fresh
service. Use --replay <previous out> in place of --endpoint to check an existing
exchange without opening a service, a game, or a graphics device.
"""

import argparse
import asyncio
import hashlib
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import AsyncMock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools" / "qa_cli"))
try:
    import observe_request as api
    from nova_observe import decode, encode, require
finally:
    del sys.path[0]


def same(a, b):
    return json.dumps(a, sort_keys=True) == json.dumps(b, sort_keys=True)


class Replay:
    def __init__(self, folder):
        self.identity = api.validate_identity(decode((folder / "endpoint.json").read_bytes()))
        self.sent = (folder / "sent.jsonl").read_bytes().splitlines()
        self.received = (folder / "received.jsonl").read_bytes().splitlines()

    async def connect(self):
        pass

    async def close(self):
        pass

    async def send(self, row):
        require(self.sent and same(decode(self.sent.pop(0)), row), "unexpected outbound request")

    async def receive(self):
        require(self.received, "missing response")
        return decode(self.received.pop(0))


class Interrupted(api.Client):
    """Drop this connection on the first progress event for grant, before reading completion."""
    interrupted = False

    async def read(self, request):
        row = await super().read(request)
        if request.get("command") == "grant" and row["phase"] == "running" and not self.interrupted:
            self.interrupted = True
            await self.channel.close()
            raise EOFError("client closed after dispatch")
        return row


def pixels(raw, frame, stars):
    size = 960 * 540 * 4
    expected = [16, 17] + list(range(100, 100 + stars))
    require(frame["tags"] == expected and frame["records"] == len(expected), "unexpected visible effects")
    require(frame["requiredBytes"] == size and (frame["width"], frame["height"]) == (960, 540),
            "unexpected dimensions")
    if frame["readback"] == "failed":
        require(frame["requestedBytes"] == size - 1, "unexpected readback failure")
        return None
    require(frame["requestedBytes"] == size, "unexpected capture buffer")
    data = (raw / frame["file"]).read_bytes()
    require(len(data) == size, "missing image bytes")
    return hashlib.sha256(data).hexdigest()


async def verify(client, case, raw):
    expected = {x["id"]: x["expect"] for x in decode((HERE.parent / "fixtures/rewards.json").read_bytes())["cases"]}
    initial = await client.open()
    require(initial["latestSeq"] == 0 and initial["role"] == ("read" if case == "readonly" else "control"),
            "not a fresh game with the requested role")
    baseline = initial["receipt"]
    baseline_image = pixels(raw, baseline, 0)
    require(baseline_image and baseline["gameFrames"] == 1, "unexpected startup")
    result = dict(case=case, session=initial["session"], initial=baseline, initialImage=baseline_image)

    async def send(op, seq, command=None, phase=None, status="ok", reason="none"):
        request = dict(op=op, seq=seq)
        if command is not None:
            request["command"] = command
        row = await client.request(request)
        require(row["result"] == status and row["reason"] == reason and
                (phase is None or row["phase"] == phase), f"unexpected {op} #{seq}: {row}")
        return row

    async def execute(seq, command):
        await send("submit", seq, command, "queued")
        return await send("execute", seq, command, "done")

    if case == "readonly":
        # Bypass the client-side permission check solely to challenge the host.
        request = dict(op="submit", seq=1, command="tap")
        await client.channel.send(client.channel.identity | request)
        row = await client.read(request)
        require(row["result"] == "denied" and row["reason"] == "read_only", "host allowed control")
        state = await send("query", 0, phase="idle")
        require(state["latestSeq"] == 0 and state["receipt"] == baseline, "read-only query changed the game")
        return result

    if case == "granted":
        await send("submit", 1, "tap", "queued")
        await send("cancel", 1, phase="cancelled", reason="cancelled")
        await send("execute", 1, "tap", "cancelled", reason="cancelled")
        await send("submit", 2, "tap", "queued")
        await client.reconnect()
        await send("query", 2, phase="cancelled", reason="disconnected")
        await send("execute", 2, "tap", "cancelled", reason="disconnected")
        current = await send("query", 0, phase="idle")
        require(current["receipt"] == baseline and same(current["state"], initial["state"]),
                "cancelled command mutated the game")

    tap = await execute(3 if case == "granted" else 1, "tap")
    pending = expected["disabled" if case == "disabled" else "pending"]
    require(same(tap["state"], pending) and tap["receipt"]["gameFrames"] == 3, "bad tap")
    result.update(tap=tap["state"], tapImage=pixels(raw, tap["receipt"], 0))
    if case == "disabled":
        return result
    if case == "denied":
        denied = await execute(2, "deny")
        replay = await send("execute", 2, "deny", "done")
        require(same(denied, replay) and same(denied["state"], expected["denied"]), "wrong denial")
        require(pixels(raw, denied["receipt"], 0) == result["tapImage"], "denial triggered feedback")
        result.update(denied=denied["state"])
        return result

    # A reply may already be in the OS pipe buffer. The client must not rely
    # on it: close immediately on progress and recover via query alone.
    grant = await execute(4, "grant")
    require(client.interrupted and client.recovered == [4] and grant["op"] == "query",
            "missing recovery query")
    require(same(grant["state"], expected["granted"]) and grant["capture"] is None,
            "missing grant or original failure")
    failure = grant["receipt"]
    require(failure["gameFrames"] == 4 and failure["present"] == 4 and pixels(raw, failure, 12) is None,
            "grant was not applied once before the readback failure")
    require(not (raw / f"{failure['frame']}.rgba").exists() or isinstance(client.channel, Replay),
            "readback succeeded before capture")
    await send("execute", 4, "deny", status="conflict", reason="payload")
    await send("cancel", 4, status="conflict", reason="too_late")
    captured = await send("capture", 4, phase="done")
    second = await send("capture", 4, phase="done")
    require(same(captured, second), "supplement was submitted twice")
    picture = captured["capture"]
    require(picture["gameFrames"] == failure["gameFrames"] and picture["present"] == 5,
            "readback advanced the game")
    image = pixels(raw, picture, 12)
    require(image and image != result["tapImage"], "no visual change after the grant")
    retried = await send("execute", 4, "grant", "done")
    require(retried["capture"] is None and same(retried["receipt"], failure), "lost original failure")
    recovery = await send("query", 4, phase="done")
    require(same(recovery["capture"], picture), "lost readback after command replay")
    result.update(granted=grant["state"], original=failure, capture=picture, captureImage=image)

    # A distinct command delivers the same project receipt again. The game,
    # independently of the development protocol, must also de-duplicate it.
    repeated = await execute(5, "grant")
    require(same(repeated["state"], grant["state"]) and repeated["receipt"]["gameFrames"] == 5
            and pixels(raw, repeated["receipt"], 12) is None, "project awarded twice")
    elapsed = await execute(6, "elapse")
    expected_end = dict(expected["granted"], stars=0)
    require(same(elapsed["state"], expected_end) and elapsed["receipt"]["gameFrames"] == 6
            and elapsed["receipt"]["present"] == 7 and pixels(raw, elapsed["receipt"], 0) == result["tapImage"],
            "effect still active or unaccounted submission")
    await send("capture", 5, status="expired", reason="frame")
    require(client.capabilities["history"] == 32, "unexpected retention window")
    for seq in range(7, 39):
        await send("submit", seq, "tap", "queued")
        await send("cancel", seq, phase="cancelled", reason="cancelled")
    await send("execute", 4, "grant", status="expired", reason="history")
    latest = await send("query", 0, phase="idle")
    require(latest["latestSeq"] == 38 and same(latest["state"], expected_end)
            and latest["receipt"] == elapsed["receipt"], "expired request replayed")
    result.update(final=latest["state"], last=latest["receipt"])
    return result


class Offline(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.identity = dict(protocol=2, pipe="nova-local-abc", session="a"*32, buildId="b"*64,
                             contentRevision="c"*64, runtimeId=1, generation=1, mountGeneration=1)
        self.target = api.validate_identity(self.identity)
        self.frame = dict(session="a"*32, build="b"*64, revision="c"*64, id=1, runtimeGeneration=1, mount=1,
                          width=2, height=2, frame=2, submission=3, device=1, target=1, targetGeneration=1,
                          viewport=1, epoch=1, value=10, version=0, present=2, redrawn=False, gameFrames=2,
                          records=1, tags=[16], applicationBuild="f"*64, readback="failed",
                          reason="capacity", file=None)
        self.capture = dict(self.frame, value=11, present=3, readback="available", reason=None,
                            redrawn=True, file="2.rgba")
        self.request = dict(op="execute", seq=1, command="grant")
        self.response = dict(self.target, protocol=2, op="execute", seq=1, command="grant", result="ok",
                             role="control", execution="applied", phase="done", business="known",
                             receipt=self.frame, state={"right": 1}, capture=None)

    def test_control_and_scope(self):
        api.check_request(dict(op="query", seq=0), False)
        for request in (self.request, dict(op="capture", seq=1), dict(op="cancel", seq=1)):
            with self.assertRaises(ValueError):
                api.check_request(request, False)
        for extra in (dict(seq=False), dict(seq=0), dict(seq=2**53), dict(command=""), dict(session="extra")):
            with self.assertRaises(ValueError):
                api.check_request(self.request | extra, True)
        for extra in (dict(pipe=r"\\remote\pipe\abc"), dict(buildId=""), dict(generation=True)):
            with self.assertRaises(ValueError):
                api.validate_identity(self.identity | extra)

    def test_wrong_status_or_origin(self):
        api.validate_reply(self.response, self.request, self.target)
        for extra in (dict(seq=2), dict(op="submit"), dict(business="unknown"), dict(state=None),
                      dict(phase="running"), dict(command="deny"), dict(generation=True),
                      dict(receipt=dict(self.frame, mount=2))):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                api.validate_reply(self.response | extra, self.request, self.target)

    def test_missing_frame_receipt(self):
        for request, row in ((self.request, self.response),
                             (dict(op="capture", seq=1), dict(self.response, op="capture", capture=self.capture))):
            absent = row.copy()
            del absent["receipt"]
            for bad in (absent, dict(row, receipt=None), dict(row, receipt={})):
                with self.subTest(op=request["op"]), self.assertRaisesRegex(ValueError, "missing original frame receipt"):
                    api.validate_reply(bad, request, self.target)
        with self.assertRaisesRegex(ValueError, "missing replacement frame receipt"):
            api.check_capture(self.frame, None, self.target)

    def test_redraw_must_not_resubmit(self):
        api.check_capture(self.frame, self.capture, self.target)
        for field in ("frame", "submission", "width", "height", "targetGeneration", "epoch", "device",
                      "gameFrames", "records", "tags"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                api.check_capture(self.frame, self.capture | {field: 99}, self.target)
        for extra in (dict(value=10), dict(present=2), dict(redrawn=False), dict(file="../2.rgba")):
            with self.assertRaises(ValueError):
                api.check_capture(self.frame, self.capture | extra, self.target)

    async def test_loss_only_queries(self):
        client = api.Client(AsyncMock(), True)
        query = dict(op="query", seq=1)
        recovered = dict(self.response, op="query")
        client.exchange = AsyncMock(side_effect=[EOFError(), recovered])
        client.reconnect = AsyncMock()
        self.assertEqual(await client.request(self.request), recovered)
        self.assertEqual([c.args[0] for c in client.exchange.await_args_list], [self.request, query])

    async def test_lost_query_does_not_loop(self):
        client = api.Client(AsyncMock(), True)
        client.exchange = AsyncMock(side_effect=TimeoutError())
        client.reconnect = AsyncMock()
        with self.assertRaises(TimeoutError):
            await client.request(self.request)
        self.assertEqual(client.exchange.await_count, 2)

    async def test_original_is_immutable(self):
        channel = AsyncMock()
        channel.identity = self.target
        channel.receive.side_effect = [self.response, dict(self.response, state={"right": 2})]
        client = api.Client(channel, True)
        await client.read(self.request)
        with self.assertRaisesRegex(ValueError, "receipt changed"):
            await client.read(self.request)


async def run(args):
    args.out.mkdir(parents=True)
    control = args.case != "readonly"
    if args.replay:
        channel = Replay(args.replay)
        result = await verify(Interrupted(channel, control), args.case, args.raw)
        require(not channel.sent and not channel.received, "unused messages")
        require(same(decode((args.replay / "summary.json").read_bytes()), result), "changed result")
    else:
        endpoint = decode(args.endpoint.read_bytes())
        (args.out / "endpoint.json").write_bytes(encode(endpoint))
        with (args.out / "sent.jsonl").open("xb") as sent, (args.out / "received.jsonl").open("xb") as received:
            channel = api.Channel(endpoint, sent, received)
            try:
                result = await verify(Interrupted(channel, control), args.case, args.raw)
            finally:
                await channel.close()
    data = encode(result)
    (args.out / "summary.json").write_bytes(data)
    print(hashlib.sha256(data).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--endpoint", type=Path)
    group.add_argument("--replay", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--raw", type=Path, required=True)
    parser.add_argument("--case", choices=["readonly", "granted", "disabled", "denied"], required=True)
    asyncio.run(run(parser.parse_args()))


if __name__ == "__main__":
    if any(x.startswith(("--endpoint", "--replay", "--case", "--raw", "--out")) for x in sys.argv):
        main()
    else:
        unittest.main()
