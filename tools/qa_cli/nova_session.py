"""Query and control one development Host through local pipes (LBDEV-01/02).

Example JSONL (add --allow-write and choose controller for authorized edits):
  {"op":"hello","target":"A","role":"observer","as":"live"}
  {"op":"describe","session":"live","request":1}
  {"op":"read","session":"live","request":2,"field":"2"}
  {"op":"disconnect","session":"live","request":3}

Example control batch (--allow-write; read the focus generation before injecting):
  {"op":"hello","target":"A","role":"controller","as":"test"}
  {"op":"pause","session":"test","request":1}
  {"op":"inject","session":"test","request":2,"seq":17,"focus":1,"kind":"press","code":23}
  {"op":"step","session":"test","request":3}
  {"op":"resume","session":"test","request":4}
  {"op":"pump","session":"test","request":5}

Each response is a JSON line. Inspect result and reason for Host refusals.
Exit 0 means all exchanges completed and the Host shut down normally.
Exit 2 means a CLI, input, transport or protocol error. Never replay a batch
automatically: earlier requests may already have taken effect.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import queue
import re
import struct
import subprocess
import sys
import threading

MAX_FILE = 1 << 20
MAX_ROWS = 4096
MAX_REPLY = 32768
MAX_SEQUENCE = (1 << 53) - 1
MAX_INPUTS = 64
CONTROL_OPS = ("pause", "inject", "step", "resume", "pump")
CONTROL_FIXTURES = ("focus", "route", "disconnect", "recheck", "retry", "stop", "callback", "failure")
U32 = (1 << 32) - 1
U64 = (1 << 64) - 1
HELLO_KEYS = ("protocol", "BuildId", "version", "signature", "digest", "developmentDigest")
QUERY_KEYS = {"session", "request", "RuntimeId", "generation", "BuildId", "ContentRevision", "MountGeneration"}


class Failure(Exception):
    def __init__(self, stage, reason, **details):
        super().__init__(reason)
        self.diagnostic = dict(stage=stage, result="error", reason=reason, **details)


def require(condition, stage, reason, **details):
    if not condition:
        raise Failure(stage, reason, **details)


def json_object(data, stage):
    def unique(items):
        obj = {}
        for key, value in items:
            require(key not in obj, stage, "duplicate_key")
            obj[key] = value
        return obj

    def number(text):
        value = float(text)
        require(math.isfinite(value), stage, "nonfinite")
        return value

    try:
        obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_float=number, parse_constant=number)
    except (ValueError, RecursionError) as exc:
        raise Failure(stage, "invalid_json") from exc
    require(isinstance(obj, dict), stage, "expected_object")
    return obj


def bounded_file(path, stage):
    try:
        require(path.is_file(), stage, "missing_file", file=path.name)
        with path.open("rb") as stream:
            data = stream.read(MAX_FILE + 1)
    except OSError as exc:
        raise Failure(stage, "unreadable_file", file=path.name) from exc
    require(len(data) <= MAX_FILE, stage, "file_too_large", file=path.name)
    return data


def is_hex(value, width):
    return isinstance(value, str) and re.fullmatch(rf"[0-9a-f]{{{width}}}", value) is not None


def positive(value, limit=U32):
    return type(value) is int and 0 < value <= limit


def decimal(value, minimum=1):
    return (isinstance(value, str) and re.fullmatch(r"0|[1-9][0-9]{0,19}", value) is not None
            and minimum <= int(value) <= U64)


def load_schema(path):
    """Read the exact files copied from the installed SDK. No user-provided resource paths."""
    spec = json_object(bounded_file(path, "manifest"), "manifest")
    require(type(spec.get("protocol")) is int and spec["protocol"] == 1 and positive(spec.get("version"))
            and is_hex(spec.get("signature"), 16)
            and all(is_hex(spec.get(k), 64) for k in ("BuildId", "digest", "developmentDigest", "exampleDigest")),
            "manifest", "invalid_contract")

    def checked(key, name, digest):
        file = path.parent / name
        require(spec.get(key) == name and file.resolve().parent == path.parent and not file.is_symlink(),
                "manifest", "invalid_path", file=name)
        data = bounded_file(file, "manifest")
        require(hashlib.sha256(data).hexdigest() == spec[digest], "manifest", "digest_mismatch", file=name)
        return data

    public = json_object(checked("description", "halo.json", "digest"), "manifest")
    dev = json_object(checked("developmentDescription", "halo_dev.json", "developmentDigest"), "manifest")
    source = checked("example", "example.cpp", "exampleDigest")
    try:
        (base,) = public["types"]
        (kind,) = dev["types"]
        require(public["signature"] == spec["signature"] and dev["digest"] == spec["digest"]
                and positive(public["version"]) and positive(dev["version"])
                and public["version"] == dev["version"] == spec["version"]
                and is_hex(kind["guid"], 16) and kind["example"] == spec["example"]
                and all(base[k] == kind[k] for k in ("guid", "provider", "name", "methods", "example", "retiredIds")),
                "manifest", "schema_mismatch")
        fields = {f["stableId"]: f for f in kind["fields"]}
        require(len(fields) == len(kind["fields"]) and all(decimal(k) for k in fields)
                and all(isinstance(f["permissions"], list) and all(isinstance(p, str) for p in f["permissions"])
                        for f in fields.values()),
                "manifest", "schema_mismatch")
        for field in base["fields"]:
            live = fields[field["stableId"]]
            require(all(live[k] == v for k, v in field.items() if k != "permissions")
                    and set(field["permissions"]) <= set(live["permissions"]), "manifest", "schema_mismatch")
        operations = base["methods"] + dev["operations"]
        require(isinstance(operations, list) and len({op["name"] for op in operations}) == len(operations),
                "manifest", "schema_mismatch")
        example = dict(path=spec["example"], digest=spec["exampleDigest"], source=source.decode("utf-8"))
    except (ValueError, KeyError, TypeError) as exc:
        raise Failure("manifest", "schema_mismatch") from exc
    return spec, dict(type=kind, operations=operations, example=example)


def write_bits(row):
    require(("value" in row) != ("valueHex" in row), "request", "expected_write_value")
    if "valueHex" in row:
        require(is_hex(row["valueHex"], 8), "request", "invalid_float_bits")
        return row["valueHex"]
    value = row["value"]
    require(type(value) in (float, int), "request", "invalid_float")
    try:
        return struct.pack(">f", value).hex()
    except (OverflowError, struct.error) as exc:
        raise Failure("request", "float_overflow") from exc


def validate(row):
    op = row.get("op")
    require(op in ("hello", "describe", "read", "write", "status", "disconnect", *CONTROL_OPS),
            "request", "unknown_operation")
    allowed = {"op"}
    if op == "hello":
        allowed.update(("target", "role", "as", *HELLO_KEYS))
        require(row.get("target") in ("A", "B") and row.get("role") in ("observer", "controller"),
                "request", "invalid_target_or_role")
        alias = row.setdefault("as", row["target"])
        require(isinstance(alias, str) and re.fullmatch(r"[a-zA-Z][a-zA-Z0-9_-]{0,30}", alias),
                "request", "invalid_alias")
    else:
        allowed.update(QUERY_KEYS)
        if op == "inject":
            allowed.update(("seq", "focus", "kind", "code"))
            require(positive(row.get("seq"), MAX_SEQUENCE) and positive(row.get("focus"), MAX_SEQUENCE)
                    and row.get("kind") in ("press", "release", "capture", "uncapture")
                    and type(row.get("code")) is int and 0 <= row["code"] <= 63, "request", "invalid_input")
        require(isinstance(row.get("session"), str) and positive(row.get("request"), MAX_SEQUENCE),
                "request", "invalid_identity")
        if op in ("describe", "read", "write"):
            allowed.add("typeGuid")
        if op in ("read", "write"):
            allowed.update(("field", "object"))
            obj = row.get("object", {})
            require(decimal(row.get("field")) and isinstance(obj, dict)
                    and obj.keys() <= {"owner", "slot", "generation"}
                    and ("owner" not in obj or decimal(obj["owner"]))
                    and all(positive(v) for k, v in obj.items() if k != "owner"), "request", "invalid_object_or_field")
        if op == "write":
            allowed.update(("value", "valueHex"))
            write_bits(row)
        for key in ("ContentRevision", "MountGeneration"):
            require(row.get(key) is None or positive(row[key], U64), "request", "invalid_catalog")
    require(row.keys() <= allowed, "request", "unknown_attribute")
    for key in ("version", "protocol", "RuntimeId", "generation"):
        require(key not in row or positive(row[key]), "request", "invalid_number", attribute=key)
    for key in ("BuildId", "digest", "developmentDigest", "signature", "typeGuid"):
        size = 16 if key in ("signature", "typeGuid") else 64
        require(key not in row or is_hex(row[key], size), "request", "invalid_hex", attribute=key)


def requests(path):
    # Preflight every line before the first possible write. A failed handshake
    # still cannot be used as a live alias when we encode the dependent Q.
    rows = []
    aliases = set()
    data = bounded_file(path, "request").removeprefix(b"\xef\xbb\xbf")
    for n, line in enumerate(data.splitlines(), 1):
        try:
            require(n <= MAX_ROWS and len(line) <= 16384, "request", "input_limit")
            row = json_object(line, "request")
            validate(row)
            if row["op"] == "hello":
                aliases.add(row["as"])
            elif row["session"] not in aliases:
                require(is_hex(row["session"], 32) and {"RuntimeId", "generation"} <= row.keys(),
                        "request", "unbound_session")
            rows.append(row)
        except Failure as exc:
            exc.diagnostic["line"] = n
            raise
    require(rows, "request", "empty_batch")
    return rows


def encode_request(row, spec, schema, sessions):
    op = row["op"]
    if op == "hello":
        require(row["as"] not in sessions, "request", "alias_in_use")
        tokens = ["HELLO", row.get("protocol", spec["protocol"]), row["target"], row["role"]]
        tokens.extend(row.get(k, spec[k]) for k in HELLO_KEYS[1:])
    else:
        binding = sessions.get(row["session"], {})
        identity = {**binding, **row}
        session = binding.get("session", row["session"])
        require(is_hex(session, 32), "request", "unbound_session")
        tokens = ["Q", session, row["request"], identity["RuntimeId"], identity["generation"],
                  row.get("BuildId", spec["BuildId"]), row.get("ContentRevision") or "-",
                  row.get("MountGeneration") or "-", op]
        if op in ("describe", "read", "write"):
            tokens.append(row.get("typeGuid", schema["type"]["guid"]))
        if op in ("read", "write"):
            obj = {**(binding.get("object") or {}), **row.get("object", {})}
            require({"owner", "slot", "generation"} <= obj.keys(), "request", "missing_object")
            tokens.extend((obj["owner"], obj["slot"], obj["generation"], row["field"]))
        if op == "write":
            tokens.append(write_bits(row))
        if op == "inject":
            tokens.extend((row["seq"], row["focus"], row["kind"], row["code"]))
    wire = " ".join(str(t) for t in tokens).encode("ascii")
    require(len(wire) <= 1024, "request", "line_too_long")
    return wire + b"\n"


def check_control(reply, row, outstanding):
    """Verify the observed frame and the terminal disposition of each queued input."""
    ok = reply["result"] == "ok"
    if "dev" not in reply:
        # Rejected commands may fail validation before the Host callback runs.
        needs_state = row["op"] in CONTROL_OPS or (row["op"] == "status" and "control" in reply
                                                 and reply.get("ready") is True)
        require(not (ok and needs_state)
                and not {"serial", "deliveries", "entered", "ended", "pending"} & reply.keys(),
                "reply", "missing_control")
        return
    require(row["op"] in (*CONTROL_OPS, "status", "disconnect")
            and reply["dev"] in ("running", "paused", "stopped")
            and isinstance(reply.get("event"), str) and reply["event"]
            and "error" in reply and (reply["error"] is None or isinstance(reply["error"], str))
            and positive(reply.get("focus"), U64)
            and all(type(reply.get(k)) is bool for k in ("focused", "suspended"))
            and all(is_hex(reply.get(k), 16) for k in ("pressed", "captured")),
            "reply", "invalid_control")
    require(all(type(reply.get(k)) is int and 0 <= reply[k] <= U64
                for k in ("simulation", "cleanups", "completions", "settlements", "pending"))
            and reply["pending"] <= MAX_INPUTS
            and all(k in reply and (reply[k] is None or positive(reply[k], MAX_SEQUENCE))
                    for k in ("pendingRequest", "cancelledRequest")),
            "reply", "invalid_progress")

    # A request with no frame attempt carries the last closed frame. A failed
    # Begin carries neither that old frame number nor a fictitious submission.
    frame = reply["FrameId"]
    require({"entered", "ended", "submitted", "presented"} <= reply.keys() and reply["presented"] is None
            and (reply["submitted"] is None if frame is None else type(reply["submitted"]) is bool),
            "reply", "invalid_frame")
    entered, ended = reply["entered"], reply["ended"]
    if entered is None:
        require(ended is None and reply["reason"] != "begin", "reply", "invalid_frame")
    else:
        require(type(entered) is bool and type(ended) is bool and ended == (frame is not None)
                and (ended or (not entered and reply["reason"] == "begin"))
                # Detaching a controller can also close an already-open application frame.
                and row["op"] in ("step", "pause", "pump", "disconnect"), "reply", "invalid_frame")

    accepted = row["op"] == "inject" and ok
    require("serial" in reply and (positive(reply["serial"], U64) if accepted else reply["serial"] is None),
            "reply", "invalid_input_serial")
    deliveries = reply.get("deliveries")
    require(isinstance(deliveries, list) and len(deliveries) <= MAX_INPUTS, "reply", "invalid_deliveries")
    # Only an accepted injection creates a client-owned serial. The application
    # may also submit ordinary input (request 0) to the very same SDK queue.
    for delivery in deliveries:
        require(isinstance(delivery, dict) and positive(delivery.get("serial"), U64)
                and positive(delivery.get("seq"), MAX_SEQUENCE)
                and type(delivery.get("request")) is int and 0 <= delivery["request"] <= MAX_SEQUENCE
                and delivery.get("result") in ("ui", "game", "ignored", "cancelled")
                and "FrameId" in delivery, "reply", "invalid_delivery")
        if delivery["FrameId"] is None:
            require(delivery["result"] == "cancelled", "reply", "invalid_delivery_frame")
        else:
            require(ended and positive(delivery["FrameId"], U64) and delivery["FrameId"] == frame,
                    "reply", "invalid_delivery_frame")
    require(len({d["serial"] for d in deliveries}) == len(deliveries), "reply", "duplicate_delivery")
    if outstanding is not None:
        key = (reply["RuntimeId"], reply["generation"])
        pending = outstanding.setdefault(key, {})
        if accepted:
            require(reply["serial"] not in pending, "reply", "duplicate_serial")
            pending[reply["serial"]] = (reply["session"], row["request"], row["seq"])
        for delivery in deliveries:
            if delivery["request"] != 0:
                identity = (reply["session"], delivery["request"], delivery["seq"])
                require(pending.pop(delivery["serial"], None) == identity, "reply", "delivery_mismatch")
        require(len(pending) == reply["pending"], "reply", "pending_mismatch")


def check_reply(reply, row, spec, schema, sessions, outstanding=None):
    op = row["op"]
    ok = reply.get("result") == "ok"
    require(reply.get("op") == op and all(isinstance(reply.get(k), str) and reply[k]
                                         for k in ("stage", "result", "reason"))
            and (reply["reason"] == "none") == ok and decimal(reply.get("field"), 0)
            and is_hex(reply.get("BuildId"), 64) and "schema" not in reply, "reply", "invalid_envelope")
    require(type(reply.get("request")) is int and reply["request"] == row.get("request", 0)
            and "ContentRevision" in reply and reply["ContentRevision"] is None
            and "MountGeneration" in reply and reply["MountGeneration"] is None
            and "FrameId" in reply and (reply["FrameId"] is None or positive(reply["FrameId"], U64)),
            "reply", "identity_mismatch")
    if not ok:
        require("value" not in reply, "reply", "value_on_error")
        # A rejected hello may be the first evidence of a mismatched build.
        # A disconnected client is deliberately not reflected by the Host.
        if op == "hello" or (reply["result"], reply["reason"]) == ("stale", "session"):
            require(reply.get("session") == "" and reply.get("RuntimeId") == reply.get("generation") == 0
                    and reply["FrameId"] is None and "dev" not in reply and "deliveries" not in reply,
                    "reply", "session_mismatch")
            return reply

    binding = sessions.get(row.get("session"), {})
    require(reply["BuildId"] == spec["BuildId"] and is_hex(reply.get("session"), 32)
            and positive(reply.get("RuntimeId")) and positive(reply.get("generation")),
            "reply", "identity_mismatch")
    if op == "hello":
        require(not any(s["session"] == reply["session"] for s in sessions.values()),
                "reply", "session_mismatch")
    else:
        # A rejected override of RuntimeId/generation reports the bound target.
        identity = row if ok else binding
        require(reply["session"] == binding.get("session", row["session"])
                and all(reply[k] == identity.get(k, binding.get(k)) for k in ("RuntimeId", "generation")),
                "reply", "session_mismatch")
    check_control(reply, row, outstanding)
    if not ok:
        return reply
    if op in ("hello", "describe", "status"):
        require(all(type(reply.get(k)) is type(spec[k]) and reply[k] == spec[k]
                    for k in (*HELLO_KEYS, "exampleDigest"))
                and reply.get("typeGuid") == schema["type"]["guid"], "reply", "schema_mismatch")
        identity = row if op == "hello" else binding
        require(all(reply.get(k) == identity.get(k) for k in ("target", "role"))
                and all(type(reply.get(k)) is bool for k in ("declared", "registered", "ready")),
                "reply", "invalid_capabilities")
        for access in ("inspect", "write"):
            allowed = {f["stableId"] for f in schema["type"]["fields"] if access in f["permissions"]}
            if not reply["ready"] or (access == "write" and reply["role"] != "controller"):
                allowed.clear()
            require(isinstance(reply.get(access), list)
                    and all(decimal(field) and field in allowed for field in reply[access]),
                    "reply", "invalid_capabilities")
        if "control" in reply:
            controls = reply["control"]
            allowed = CONTROL_OPS if reply["ready"] and reply["role"] == "controller" else ()
            require(isinstance(controls, list) and all(op in allowed for op in controls)
                    and len(set(controls)) == len(controls), "reply", "invalid_capabilities")
        obj = reply.get("object")
        require("object" in reply and reply["ready"] == (obj is not None)
                and (obj is None or (isinstance(obj, dict) and decimal(obj.get("owner"))
                and positive(obj.get("slot")) and positive(obj.get("generation")))), "reply", "invalid_object")
        if op == "hello":
            sessions[row["as"]] = reply
        elif op == "describe":
            return {**reply, "schema": schema}
    if op in ("read", "write"):
        require(reply.get("field") == row["field"] and "value" in reply and reply["value"] is not None,
                "reply", "missing_value")
    return reply


def receive(stream, output):
    # Windows anonymous pipes cannot be used with select(). Keep at most
    # one response and one EOF notification queued, never an unbounded log.
    try:
        while True:
            data = stream.readline(MAX_REPLY + 1)
            output.put_nowait(data)
            if not data or len(data) > MAX_REPLY:
                return
    except (OSError, ValueError, queue.Full):
        return


def exchange(args, out, summary, spec, schema, rows):
    command = [str(args.host), "--local-session"]
    if args.allow_write:
        command.append("--allow-write")
    if args.fixture:
        command.extend(["--fixture", args.fixture])
    sessions = {}
    outstanding = {}
    incoming = queue.Queue(maxsize=2)

    def take():
        try:
            return incoming.get(timeout=args.timeout)
        except queue.Empty as exc:
            raise Failure("transport", "timeout") from exc

    with ExitStack() as stack:
        def log(name):
            return stack.enter_context((out / name).open("xb", buffering=0))

        sent, raw, answered = log("wire.txt"), log("host.jsonl"), log("responses.jsonl")
        host = stack.enter_context(subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log("host.stderr.log"),
            cwd=out, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)))
        summary["pid"] = host.pid
        reader = threading.Thread(target=receive, args=(host.stdout, incoming), daemon=True)
        try:
            reader.start()
            for n, row in enumerate(rows, 1):
                try:
                    data = encode_request(row, spec, schema, sessions)
                    sent.write(data)
                    host.stdin.write(data)
                    host.stdin.flush()
                    data = take()
                    raw.write(data)
                    require(data, "transport", "unexpected_eof")
                    require(len(data) <= MAX_REPLY and data.endswith(b"\n"), "transport", "invalid_reply_line")
                    reply = check_reply(json_object(data, "reply"), row, spec, schema, sessions, outstanding)
                    encoded = json.dumps(reply, ensure_ascii=True, allow_nan=False, separators=(",", ":"))
                    answered.write((encoded + "\n").encode("ascii"))
                    summary["responses"] += 1
                    print(encoded, flush=True)
                except Failure as exc:
                    exc.diagnostic["line"] = n
                    raise
            host.stdin.close()
            trailing = take()
            raw.write(trailing)
            require(not trailing, "transport", "unexpected_reply")
            require(host.wait(timeout=args.timeout) == 0, "transport", "host_failed")
        except subprocess.TimeoutExpired as exc:
            raise Failure("transport", "timeout") from exc
        except BrokenPipeError as exc:
            raise Failure("transport", "pipe_closed") from exc
        finally:
            if host.poll() is None:
                host.kill()
            summary["exitCode"] = host.wait()
            reader.join(timeout=args.timeout)


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Failure("cli", "invalid_arguments", message=message)


def parse_args():
    parser = Arguments(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    parser.add_argument("--host", required=True, type=Path, help="local development executable")
    parser.add_argument("--manifest", required=True, type=Path, help="build manifest with adjacent SDK descriptions")
    parser.add_argument("--requests", required=True, type=Path, help="UTF-8 JSONL, one command per line")
    parser.add_argument("--out", required=True, type=Path, help="new evidence directory outside the repository")
    parser.add_argument("--allow-write", action="store_true", help="let the Host grant one controller session")
    parser.add_argument("--fixture", choices=("unregistered", "starting", "dirty", "reused", "missing",
                                             *CONTROL_FIXTURES))
    parser.add_argument("--timeout", type=float, default=10.0, help="seconds per reply and for shutdown")
    args = parser.parse_args()
    require(0 < args.timeout <= 3600, "cli", "invalid_timeout")
    for key in ("host", "manifest", "requests", "out"):
        path = getattr(args, key)
        require(not str(path).startswith(("\\\\", "//")), "cli", "local_paths_only")
        setattr(args, key, path.resolve())
    return args


def main():
    out = None
    summary = dict(ok=False, pid=None, exitCode=None, responses=0)
    try:
        args = parse_args()
        # A deployed standalone copy need not have the source tree's depth.
        here = Path(__file__).resolve().parent
        if here.name == "qa_cli" and here.parent.name == "tools":
            require(not args.out.is_relative_to(here.parent.parent), "cli", "output_in_repository")
        require(not args.out.exists(), "cli", "output_exists")
        args.out.mkdir(parents=True)
        out = args.out
        spec, schema = load_schema(args.manifest)
        rows = requests(args.requests)
        require(args.host.is_file() and (os.name != "nt" or args.host.suffix.lower() == ".exe"),
                "cli", "invalid_host")
        summary.update(BuildId=spec["BuildId"], requests=len(rows))
        exchange(args, out, summary, spec, schema, rows)
        summary["ok"] = True
    except Failure as exc:
        summary["error"] = exc.diagnostic
    except OSError as exc:
        summary["error"] = dict(stage="io", result="error", reason="io_failure", errno=exc.errno)
    if out is not None:
        try:
            with (out / "summary.json").open("x", encoding="utf-8") as report:
                json.dump(summary, report, indent=2)
                report.write("\n")
        except OSError:
            summary.setdefault("error", dict(stage="io", result="error", reason="summary_failed"))
    if "error" in summary:
        print(json.dumps(summary["error"]), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
