"""Send JSONL commands to one development game and preserve the original replies.

Example with --host GAME --data FIXTURES --requests steps.jsonl --out NEW --allow-control:
  {"op":"hello","role":"control","as":"c"}
  {"op":"pause","session":"c"}
  {"op":"step","session":"c","mode":"overlay","capture":"pixels","as":"before"}
  {"op":"image","session":"c","frame":"before"}
  {"op":"region","session":"c","frame":"before","x":8,"y":8,"width":1,"height":1}
  {"op":"detach","session":"c"}

Sequences default to the next number for that session. Pass seq explicitly to
test a duplicate. No command is retried automatically. The executable receives
only --trace, a fresh run ID and two checked local development deliveries.
Successful image and region requests also produce PNGs and per-record sources.
For larger images use {"op":"image","session":"c","frame":"before","parts":true}.
This consumes one sequence per 4096 pixels and archives each wire reply in host.jsonl.
The Host must retain the entire submission within its configured history budget.
An exchanged refusal remains a JSON reply. CLI or transport failures exit 2.
"""

import argparse
from collections import OrderedDict
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import queue
import re
import secrets
import subprocess
import sys
import threading

if __package__:
    from . import trace_images, trace_sources
else:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    try:
        import trace_images
        import trace_sources
    finally:
        sys.path.pop(0)


MAX_LINE = 2048
MAX_REPLY = 65536
MAX_PROJECT_WORDS = 89  # 100 tokens including Q through project and the final end.
MAX_PROPERTIES = 96
MAX_ROWS = 4096
MAX_BYTES = 1 << 20
U32 = (1 << 32) - 1
U64 = (1 << 64) - 1
DIGESTS = ("buildId", "contentRevision", "delivery", "sourceMap")
VERSION = (*DIGESTS, "platform", "mount")
TICKET = ("frame", "submission", "target", "targetGeneration", "device", "epoch", "value")
FROZEN = (*VERSION, *TICKET, "width", "height", "records", "presented")
IDENTITY = ("run", "id", "generation", "buildId", "contentRevision", "mount")
PARAMETERS = {
    "query": (), "pause": (), "resume": (), "pump": (), "detach": (), "stop": (),
    "inject": ("focus", "kind", "code"), "focus": ("value",), "suspend": ("value",),
    "step": ("mode", "capture", "as"), "move": ("delivery", "sourceMap"),
    "project": ("text",),
    "image": ("frame", "first", "count"), "region": ("frame", "x", "y", "width", "height", "first", "limit"),
}


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _dump(obj):
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def _decode(data):
    def unique(items):
        obj = dict(items)
        _require(len(obj) == len(items), "duplicate JSON key")
        return obj

    def finite(text):
        number = float(text)
        _require(math.isfinite(number), "non-finite JSON number")
        return number

    obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_float=finite, parse_constant=finite)
    _require(isinstance(obj, dict), "expected a JSON object")
    return obj


def _u32(value, minimum=0):
    _require(type(value) is int and minimum <= value <= U32, "expected uint32")
    return value


def _decimal(text, minimum=1):
    _require(isinstance(text, str) and re.fullmatch(r"0|[1-9][0-9]{0,19}", text)
             and minimum <= int(text) <= U64, "expected a canonical uint64 string")
    return text


def _number(value):
    return _decimal(str(value) if type(value) is int else value)


def _hex(text, width=64):
    _require(isinstance(text, str) and re.fullmatch(rf"[0-9a-f]{{{width}}}", text), "invalid lowercase hex")
    return text


def _run(text):
    _require(_hex(text, 16) != "0" * 16, "missing run ID")
    return text


def _alias(name):
    _require(isinstance(name, str) and re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]{0,63}", name), "invalid alias")
    return name


def _wire(line):
    # Raw transports may deliberately send malformed token spacing to the
    # parser. The high-level Client below always emits single separators.
    _require(isinstance(line, str) and 0 < len(line) <= MAX_LINE and line.isascii() and line.isprintable(),
             "expected one bounded ASCII request")
    return line.encode("ascii") + b"\n"


class Local:
    """One child, one request in flight. Optional log arguments are caller-owned binary streams."""

    def __init__(self, argv, *, cwd, timeout=10, stderr=None, wire=None, raw=None):
        _require(math.isfinite(timeout) and 0 < timeout <= 3600, "invalid timeout")
        _require(isinstance(argv, (list, tuple)) and argv, "expected a local argument vector")
        self.argv, self.cwd, self.timeout = list(map(str, argv)), cwd, timeout
        self.stderr, self.wire, self.raw = stderr, wire, raw
        self.pid = self.exit_code = None
        self.last_reply = b""
        self._send, self._receive = queue.SimpleQueue(), queue.SimpleQueue()
        self._busy = threading.Lock()
        self._closed = False

    def __enter__(self):
        _require(self.pid is None, "cannot restart a local channel")
        self._host = subprocess.Popen(self.argv, cwd=self.cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=self.stderr, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.pid = self._host.pid
        self._worker = threading.Thread(target=self._io, daemon=True)
        self._worker.start()
        return self

    def _io(self):
        # Both writes and reads can block on Windows anonymous pipes.
        host = self._host
        try:
            while True:
                data = self._send.get()
                if data is None:
                    host.stdin.close()
                else:
                    host.stdin.write(data)
                    host.stdin.flush()
                line = host.stdout.readline(MAX_REPLY + 2)
                self._receive.put(line)
                if data is None or not line.endswith(b"\n"):
                    return
        except (OSError, ValueError) as exc:
            self._receive.put(exc)

    def _transfer(self, data):
        self._send.put(data)
        try:
            response = self._receive.get(timeout=self.timeout)
        except queue.Empty as exc:
            raise TimeoutError("local trace exchange timed out") from exc
        if isinstance(response, Exception):
            raise RuntimeError("local trace pipe failed") from response
        if response:
            self.last_reply = response
        if self.raw is not None:
            self.raw.write(response)
            self.raw.flush()
        return response

    def exchange(self, line):
        data = _wire(line)
        _require(self.pid and not self._closed, "inactive local channel")
        _require(self._busy.acquire(blocking=False), "concurrent trace command")
        try:
            if self.wire is not None:
                self.wire.write(data)
                self.wire.flush()
            response = self._transfer(data)
            _require(response.endswith(b"\n"), "truncated reply or unexpected EOF")
            body = response[:-1].removesuffix(b"\r")
            _require(len(body) <= MAX_REPLY and b"\r" not in body, "invalid reply line")
            return _decode(body)
        except Exception:
            self._closed = True
            raise
        finally:
            self._busy.release()

    def __exit__(self, kind, exc, tb):
        host = self._host
        try:
            if kind is None and not self._closed:
                _require(not self._transfer(None), "unexpected trailing reply")
                _require(host.wait(timeout=self.timeout) == 0, "local game exit failed")
        except subprocess.TimeoutExpired as error:
            raise TimeoutError("local trace shutdown timed out") from error
        finally:
            self._closed = True
            if host.poll() is None:
                host.kill()
            self.exit_code = host.wait()
            self._send.put(None)
            self._worker.join(timeout=self.timeout)
            host.stdin.close()
            host.stdout.close()


def _version(obj, target):
    _require(isinstance(obj, dict) and obj.get("platform") == target, "wrong delivery platform")
    _decimal(obj["mount"])
    for key in DIGESTS:
        _hex(obj[key])
    return {key: obj[key] for key in VERSION}


def _frame(obj, target):
    _version(obj, target)
    for key in TICKET:
        _decimal(obj[key])
    for key in ("width", "height"):
        _u32(obj[key], 1)
    _u32(obj["records"])
    _require(type(obj["presented"]) is bool and obj["readback"] in
             ("not_requested", "ready", "pending", "failed", "lost", "timeout"), "invalid frame receipt")
    return {key: obj[key] for key in (*FROZEN, "readback")}


def _inputs(items):
    _require(type(items) is list and len(items) <= 64, "invalid input receipts")
    for item in items:
        _require(type(item) is dict, "invalid input receipt")
        _decimal(item["serial"])
        _decimal(item["frame"], 0)
        _require(item["result"] in ("queued", "ui", "game", "ignored", "cancelled"), "invalid input outcome")
        if item["session"] == item["seq"] == "0":
            _require(item["result"] != "queued" and all(item[k] is None for k in ("kind", "code", "focus")),
                     "unexpected local input metadata")
        else:
            for name in ("session", "seq", "focus"):
                _decimal(item[name])
            _require(item["kind"] in ("press", "release") and _u32(item["code"]) <= 63, "invalid input")
        if item["result"] == "queued":
            _require(item["frame"] == "0", "queued input already delivered")


def _envelope(reply, run, target, seq):
    _require(type(reply) is dict and len(_dump(reply).encode("utf-8")) <= MAX_REPLY, "invalid reply")
    _require(_u32(reply["protocol"]) == 2 and reply["run"] == run and _decimal(reply["seq"], 0) == seq,
             "protocol, run or request mismatch")
    _require(reply["result"] in ("ok", "invalid", "denied", "incompatible", "expired", "conflict",
                                 "unavailable", "pending", "failed")
             and re.fullmatch("[a-z_]+", reply["reason"])
             and (reply["reason"] == "none") == (reply["result"] == "ok"), "invalid result")
    _decimal(reply["session"], 0)
    if "project" in reply:
        properties = reply["project"]
        _require(reply["session"] != "0" and type(properties) is dict and 1 <= len(properties) <= MAX_PROPERTIES,
                 "invalid project properties")
        for name, value in properties.items():
            _require(type(name) is str and re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,30}", name),
                     "invalid project property name")
            _decimal(value, 0)
    _u32(reply["id"])
    _u32(reply["generation"])
    _decimal(reply["games"], 0)
    _decimal(reply["focus"], 0)
    _require(reply["role"] in ("read", "control")
             and reply["state"] in ("running", "paused", "stopping", "stopped")
             and all(type(reply[k]) is bool for k in ("focused", "suspended", "truncated")), "invalid state")
    _inputs(reply["input"])
    _u32(reply["next"])
    _require(type(reply["frames"]) is list and len(reply["frames"]) <= 2 and type(reply["records"]) is list
             and len(reply["records"]) <= 16 and all(isinstance(x, dict) for x in reply["records"]),
             "invalid trace collection")
    for frame in reply["frames"]:
        _frame(frame, target)
    return _version(reply["current"], target) if reply["current"] is not None else None


def _arguments(row, frame):
    op = row["op"]
    if op == "inject":
        _require(row["kind"] in ("press", "release") and _u32(row["code"]) <= 63, "invalid input")
        return [_number(row["focus"]), row["kind"], str(row["code"])]
    if op in ("suspend", "focus"):
        _require(_u32(row["value"]) <= 1, "expected 0 or 1")
        return [str(row["value"])]
    if op == "step":
        _require(row["mode"] in ("plain", "overlay", "shift", "double", "fail", "exit")
                 and row["capture"] in ("off", "records", "pixels", "delay"), "invalid step")
        return [row["mode"], row["capture"]]
    if op == "move":
        return [_hex(row["delivery"]), _hex(row["sourceMap"])]
    if op == "project":
        text = row["text"]
        _require(type(text) is str and 0 < len(text) <= MAX_LINE, "expected bounded project text")
        words = text.split(" ")
        _require(len(words) <= MAX_PROJECT_WORDS and "end" not in words
                 and all(re.fullmatch(r"[a-z0-9]+", word) for word in words), "invalid project text")
        return [*words, "end"]
    if op in ("image", "region"):
        fields = [frame[k] for k in (*TICKET, "delivery", "sourceMap")]
        if op == "region":
            fields.extend(str(_u32(row[k])) for k in ("x", "y", "width", "height"))
            fields.extend((str(_u32(row.get("first", 0))), str(_u32(row.get("limit", 16)))))
        elif "first" in row or "count" in row:
            first, count = _u32(row["first"]), _u32(row["count"], 1)
            _require(count <= trace_images.PART_PIXELS and first + count <= frame["width"] * frame["height"],
                     "invalid image range")
            fields.extend((str(first), str(count)))
        return fields
    return []


def _page(row, frame, reply):
    # next counts examined records, including the ones outside the rectangle.
    first, limit = row.get("first", 0), row.get("limit", 16)
    end, count = reply["next"], frame["records"]
    items = reply["records"]
    _require(0 < row["width"] <= frame["width"] - row["x"]
             and 0 < row["height"] <= frame["height"] - row["y"], "accepted an invalid region")
    _require(first <= end <= count and 0 < limit <= 16 and len(items) <= limit
             and reply["truncated"] == (end < count) and (end == count or len(items) == limit),
             "invalid region page")
    previous = first - 1
    for item in items:
        index = _u32(item["index"])
        _require(previous < index < end and item["kind"] in ("scene", "direct", "ui"),
                 "invalid region record")
        previous = index
    _require(len(items) < limit or end == previous + 1, "cursor skipped unexamined records")


class Client:
    """State belongs to a single game run. The transport accepts one line without LF."""

    def __init__(self, exchange, *, run, target):
        _require(callable(exchange) and target in trace_images.PLATFORMS, "invalid transport or platform")
        self._exchange = exchange
        self.run, self.target = _run(run), target
        self._runtime = self._current = None
        self._sessions = {}
        self._frames = {}
        self._catalogs = {}
        self._receipts = OrderedDict()
        self._lock = threading.Lock()

    def register(self, catalog):
        """Register a verified trace_catalog.load result. Retain old and moved maps separately."""
        _require(catalog["target"] == self.target and catalog["profile"] == "development", "wrong catalog")
        key = tuple(_hex(catalog[name]) for name in DIGESTS)
        if key in self._catalogs:
            _require(self._catalogs[key] == catalog, "conflicting catalog")
        else:
            self._catalogs[key] = catalog

    def _lookup(self, frame):
        if isinstance(frame, str):
            _require(frame in self._frames, "unknown frame alias")
            frame = self._frames[frame]
        if self._runtime:
            identity = dict(run=self.run, id=self._runtime[0], generation=self._runtime[1])
            _require(all(k not in frame or (type(frame[k]) is type(v) and frame[k] == v)
                         for k, v in identity.items()), "frame belongs to a different game instance")
        return _frame(frame, self.target)

    def _receipt(self, reply, op):
        key = (op, reply.get("session"), reply.get("seq"))
        _require(key in self._receipts and self._receipts[key] == hashlib.sha256(_dump(reply).encode()).digest(),
                 "missing, expired or modified trace receipt")

    def sources(self, reply):
        """Resolve each item on this exact verified region page, preserving ambiguous results."""
        self._receipt(reply, "region")
        frame = reply["frames"][0]
        catalog = self._catalogs.get(tuple(frame[key] for key in DIGESTS))
        return [trace_sources.resolve(frame, record, catalog) for record in reply["records"]]

    def save_image(self, reply, frame, output):
        self._receipt(reply, "image")
        identity = {k: reply[k] for k in ("run", "id", "generation", "session", "seq")}
        return trace_images.save_readback(reply, {**self._lookup(frame), **identity}, Path(output))

    def export_image(self, session, frame, output, *, catalogs=None):
        """Read a frozen frame in consecutive parts. Fail without retry on any refused or missing part."""
        _require(self._lock.acquire(blocking=False), "concurrent trace command")
        try:
            binding = self._sessions[_alias(session)]
            frozen = self._lookup(frame)
            expected = dict(frozen, run=self.run, id=self._runtime[0], generation=self._runtime[1],
                            session=binding["session"], seq=_number(binding["seq"] + 1))

            def replies():
                for first, count in trace_images.image_parts(frozen):
                    reply = self._dispatch(dict(op="image", session=session, frame=frozen, first=first, count=count))
                    _require(reply["result"] == "ok", f"image part {first} refused: {reply['reason']}")
                    if catalogs is not None:
                        _check_delivery(reply["current"], catalogs)
                    yield reply

            metadata = trace_images.save_parts(replies(), expected, Path(output))
            return dict(metadata, session=binding["session"], firstSeq=expected["seq"], lastSeq=str(binding["seq"]))
        except (KeyError, TypeError, IndexError, RecursionError) as exc:
            raise ValueError(f"malformed image request or reply: {exc}") from exc
        finally:
            self._lock.release()

    def command(self, row):
        """Send one command and return the Host reply, including refusals, without retry.

        For a project-enabled Host, pass op="project" with text consisting of
        lowercase ASCII words or digits separated by single spaces. The client
        appends the end marker. Optional project properties remain decimal strings.
        """
        _require(self._lock.acquire(blocking=False), "concurrent trace command")
        try:
            _require(type(row) is dict and isinstance(row.get("op"), str), "expected a command")
            return self._dispatch(row)
        except (KeyError, TypeError, IndexError, RecursionError) as exc:
            raise ValueError(f"malformed trace request or reply: {exc}") from exc
        finally:
            self._lock.release()

    def _dispatch(self, row):
        op = row["op"]
        hello = op == "hello"
        run = _run(row.get("run", self.run))
        aliases = []
        frame = binding = expected = None
        if hello:
            _require(row.keys() <= {"op", "as", "run", "role", "protocol"}, "unexpected hello fields")
            role = row["role"]
            _require(role in ("read", "control"), "invalid requested role")
            name = _alias(row.get("as", role))
            _require(name not in self._sessions, "session alias already used")
            protocol = _u32(row.get("protocol", 2))
            seq = "0"
            line = f"HELLO {protocol} {run} {role}"
        else:
            _require(op in PARAMETERS and row.keys() <= {"op", "session", "seq", *IDENTITY, *PARAMETERS[op]},
                     "unknown operation or unexpected fields")
            name = _alias(row["session"])
            _require(name in self._sessions, "unknown session alias")
            binding = self._sessions[name]
            seq = _number(row.get("seq", binding["seq"] + 1))
            if op in ("image", "region"):
                frame = self._lookup(row["frame"])
            if op == "step" and "as" in row:
                labels = row["as"] if isinstance(row["as"], list) else [row["as"]]
                aliases = [_alias(label) for label in labels]
                replay = int(seq) <= binding["seq"]
                _require(1 <= len(aliases) <= 2 and len(aliases) == len(set(aliases))
                         and (replay or not self._frames.keys() & set(aliases)), "invalid or duplicate frame alias")
            version = frame or self._current
            expected = (run, _u32(row.get("id", self._runtime[0])),
                        _u32(row.get("generation", self._runtime[1])),
                        _hex(row.get("buildId", version["buildId"])),
                        _hex(row.get("contentRevision", version["contentRevision"])),
                        _number(row.get("mount", version["mount"])))
            line = " ".join(["Q", binding["session"], seq, *map(str, expected), op, *_arguments(row, frame)])
        _wire(line)
        reply = self._exchange(line)
        current = _envelope(reply, self.run, self.target, seq)
        ok = reply["result"] == "ok"
        if reply["session"] == "0":
            _require(not ok and not reply["id"] and not reply["generation"] and reply["role"] == "read"
                     and current is None and not reply["input"] and not reply["frames"] and not reply["records"]
                     and reply["rgba"] is None and not reply["next"] and not reply["truncated"],
                     "invalid unbound refusal")
            return reply
        runtime = (_u32(reply["id"], 1), _u32(reply["generation"], 1))
        _require(run == self.run and self._runtime in (None, runtime), "runtime or run changed")
        _require(current or not ok or reply["state"] in ("stopping", "stopped"), "missing active version")
        if self._current and current:
            _require(current["buildId"] == self._current["buildId"]
                     and (int(current["mount"]) > int(self._current["mount"]) or current == self._current),
                     "inconsistent active version")
        if hello:
            _require(ok and protocol == 2 and reply["role"] == role and current
                     and all(int(s["session"]) < int(reply["session"]) for s in self._sessions.values()),
                     "invalid negotiation")
            binding = {"session": reply["session"], "role": role, "seq": 0, "detached": False}
        else:
            _require(not binding["detached"] and binding["session"] == reply["session"]
                     and binding["role"] == reply["role"], "wrong session")
            if ok:
                _require(int(seq) > binding["seq"], "replayed request was applied")
                _require(binding["role"] == "control" or op in ("query", "image", "region", "detach"),
                         "unauthorized command succeeded")
                version = frame or self._current
                _require(expected == (self.run, *runtime, version["buildId"],
                                      version["contentRevision"], version["mount"]), "wrong accepted version")
                if op not in ("step", "pump", "detach", "stop", "project") and frame is None:
                    _require(current == self._current, "unexpected version change")

        frames = reply["frames"]
        if op not in ("region", "image", "step"):
            _require(not frames, "unexpected submission")
        if op != "region" or not ok:
            _require(not reply["records"] and not reply["truncated"] and reply["next"] == 0,
                     "unexpected record page")
        if op != "image" or not ok:
            _require(reply["rgba"] is None and "first" not in reply and "count" not in reply, "unexpected pixels")
        if frame is not None:
            if frames or ok:
                _require(len(frames) == 1 and all(frames[0][k] == frame[k] for k in FROZEN),
                         "historical frame mismatch")
            if ok:
                if op == "image":
                    expected_image = dict(frame, run=run, id=runtime[0], generation=runtime[1],
                                          session=binding["session"], seq=seq)
                    trace_images.readback_rgba(reply, expected_image, first=row.get("first"), count=row.get("count"))
                else:
                    _page(row, frame, reply)
                self._receipts[op, binding["session"], seq] = hashlib.sha256(_dump(reply).encode()).digest()
                if len(self._receipts) > MAX_ROWS:
                    self._receipts.popitem(last=False)
        if op == "step":
            _require(all(_version(x, self.target) == current for x in frames), "submission version mismatch")
            if aliases and ok:
                _require(len(aliases) == len(frames), "alias count differs from submitted frame count")
                self._frames.update({key: _frame(x, self.target) for key, x in zip(aliases, frames)})
        binding["seq"] = max(binding["seq"], int(seq))
        binding["detached"] = ok and op == "detach"
        self._sessions[name] = binding
        self._runtime = runtime
        if current:
            self._current = current
        return reply


def _file(path):
    _require(path.is_file() and path.stat().st_size <= MAX_BYTES, f"missing or oversized file: {path}")
    with path.open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    _require(len(data) <= MAX_BYTES, "oversized file")
    return data


def _launch(host, data, run):
    # Only load the asset builder for the standalone CLI. The Python Client
    # also supports a remote game for which no local catalog is available.
    if __package__:
        from . import trace_catalog
    else:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        try:
            import trace_catalog
        finally:
            sys.path.pop(0)

    argv = [str(host), "--trace", run]
    catalogs = []
    for name in ("A", "M"):
        key = "d/windows/" + name
        catalog = trace_catalog.load(data / "out" / key, target="windows")
        catalogs.append(catalog)
        argv.extend([key, "windows", "development", str(catalog["abi"]),
                     catalog["compatibility"], catalog["delivery"]])
    return argv, catalogs


def _check_delivery(version, catalogs):
    _require(version and any(all(version[k] == c[k] for k in DIGESTS) for c in catalogs),
             "game reported a different development delivery")


def _batch(args, out, report):
    source = _file(args.requests)
    rows = [_decode(line) for line in source.splitlines()]
    _require(0 < len(rows) <= MAX_ROWS, "empty or oversized command batch")
    _require(args.allow_control or all(row.get("role") != "control" for row in rows),
             "control requires --allow-control")
    run = secrets.token_hex(8)
    argv, catalogs = _launch(args.host, args.data, _run(run))
    cwd = args.data / "out"
    report.update(command=argv, cwd=str(cwd), run=run, requests=hashlib.sha256(source).hexdigest(), replies=0)
    (out / "requests.jsonl").write_bytes(source)
    (out / "images").mkdir()
    with ExitStack() as stack:
        def binary(name):
            return stack.enter_context((out / name).open("xb"))

        local = Local(argv, cwd=cwd, timeout=args.timeout, stderr=binary("host.stderr.log"),
                      wire=binary("wire.txt"), raw=binary("host.jsonl"))
        results = binary("responses.jsonl")
        try:
            with local:
                report["pid"] = local.pid
                client = Client(local.exchange, run=run, target="windows")
                for catalog in catalogs:
                    client.register(catalog)
                connected = False
                for index, row in enumerate(rows, 1):
                    report["line"] = index
                    if row.get("op") == "image" and row.get("parts") is True:
                        _require(row.keys() == {"op", "session", "frame", "parts"}, "unexpected multipart fields")
                        name = f"images/{index}.png"
                        image = client.export_image(row["session"], row["frame"], out / name, catalogs=catalogs)
                        result = dict(op="image", frame=row["frame"], image=dict(path=name, **image))
                    else:
                        reply = client.command(row)
                        if row["op"] == "hello" and reply["result"] == "ok" and not connected:
                            _check_delivery(reply["current"], catalogs[:1])
                            connected = True
                        elif reply["current"]:
                            _check_delivery(reply["current"], catalogs)
                        result = dict(reply)
                        if reply["result"] == "ok" and row["op"] == "image" and "first" not in row:
                            name = f"images/{index}.png"
                            result["image"] = dict(path=name, **client.save_image(reply, row["frame"], out / name))
                        if reply["result"] == "ok" and row["op"] == "region":
                            result["sources"] = client.sources(reply)
                    line = _dump(result)
                    results.write((line + "\n").encode("utf-8"))
                    results.flush()
                    print(line, flush=True)
                    report["replies"] = index
        finally:
            report["exitCode"] = local.exit_code


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    parser.add_argument("--host", type=Path, required=True, help="local development game")
    parser.add_argument("--data", type=Path, required=True, help="trace fixtures root containing out/d/windows/A and M")
    parser.add_argument("--requests", type=Path, required=True, help="UTF-8 JSONL commands")
    parser.add_argument("--out", type=Path, required=True, help="fresh output directory")
    parser.add_argument("--allow-control", action="store_true", help="allow a control handshake")
    parser.add_argument("--timeout", type=float, default=10, help="per-exchange timeout in seconds")
    args = parser.parse_args()
    out = None
    report = {"ok": False}
    try:
        for key in ("host", "data", "requests", "out"):
            path = getattr(args, key)
            _require(not str(path).startswith(("\\\\", "//")), "local paths required")
            setattr(args, key, path.resolve())
        _require(args.host.is_file() and (os.name != "nt" or args.host.suffix.lower() == ".exe"),
                 "expected a local game executable")
        here = Path(__file__).resolve().parent
        if here.name == "qa_cli" and here.parent.name == "tools":
            _require(not args.out.is_relative_to(here.parent.parent), "use an output directory outside the checkout")
        _require(not args.out.is_relative_to(args.data), "output cannot be inside the deliveries")
        args.out.mkdir(parents=True)
        out = args.out
        _batch(args, out, report)
        report["ok"] = True
    except (KeyError, ValueError, TypeError, RuntimeError, OSError, ImportError) as exc:
        report["error"] = str(exc)
        print(_dump(report), file=sys.stderr)
    if out is not None:
        with (out / "summary.json").open("x", encoding="utf-8") as stream:
            stream.write(_dump(report) + "\n")
    return 0 if report["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
