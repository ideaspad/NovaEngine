"""Check recorded Windows update processes and the exact local pipe transcript.

The caller supplies the expected command from the audited build and deliveries.
Never execute a recorded command. Gameplay checks use the returned event rows.
"""

import hashlib
import json
import math
from pathlib import Path
import re
import stat


LOGS = {"wire.log", "stdout.log", "stderr.log"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON key")
    return result


def finite(value):
    number = float(value)
    require(math.isfinite(number), "non-finite JSON number")
    return number


def decode(data):
    value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_float=finite, parse_constant=finite)
    require(type(value) is dict, "expected a JSON object")
    return value


def match(record, **fields):
    # Exact nested JSON types matter for frame counters and boolean flags.
    for key, value in fields.items():
        require(json.dumps(record[key], sort_keys=True) == json.dumps(value, sort_keys=True),
                f"Windows receipt mismatch for {key}")


def checked(path, pin):
    attrs = path.lstat()
    require(stat.S_ISREG(attrs.st_mode) and
            not getattr(attrs, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
            f"expected a regular file at {path}")
    data = path.read_bytes()
    require(hashlib.sha256(data).hexdigest() == pin, f"changed file {path}")
    return data


def lines(data, name):
    require(data.endswith(b"\n") and b"\r" not in data and b"\0" not in data, f"incomplete or invalid {name}")
    return data[:-1].split(b"\n")


def exchanges(folder, info, logs, run):
    archive = checked(folder / "events.jsonl", info["events"])
    commands = lines(logs["wire.log"], "wire.log")
    responses = lines(logs["stdout.log"], "stdout.log")
    events = lines(archive, "events.jsonl")
    match(info, commands=len(events))
    rows = []
    for index, (command, response, event) in enumerate(zip(commands, responses, events, strict=True), 1):
        require(0 < len(command) <= 2048 and 0 < len(response) <= 65536, f"invalid pipe sizes at {index}")
        wire = command.decode("ascii")
        require(wire.isprintable(), f"invalid command bytes at {index}")
        reply = decode(response)
        row = decode(event)
        match(row, wire=wire, reply=reply)
        match(reply, protocol=2, run=run)
        request = row["request"]
        words = wire.split(" ")
        if request["op"] == "hello":
            require(words == ["HELLO", str(request.get("protocol", 2)), request.get("run", run), request["role"]],
                    f"invalid handshake at {index}")
            match(reply, seq="0")
        else:
            require(len(words) >= 10 and words[0] == "Q" and words[3] == request.get("run", run)
                    and words[9] == request["op"], f"invalid command at {index}")
            match(reply, seq=words[2])
            require(reply["session"] in ("0", words[1]), f"session changed at {index}")
            if request["op"] == "project":
                require(words[10:] == [*request["text"].split(" "), "end"], f"changed project text at {index}")
        rows.append(row)
    return rows


def diagnostics(data, profile, mode, rows):
    # CRT stderr uses CRLF, unlike the two binary pipe logs.
    output = lines(data.replace(b"\r\n", b"\n"), "stderr.log")
    text = [line.decode("utf-8") for line in output]
    adapter = re.fullmatch(r"adapter vendor=(0x[0-9a-f]{4}) device=(0x[0-9a-f]{4})", text[0])
    require(adapter and all(int(item, 16) for item in adapter.groups()), "missing Windows hardware IDs")
    hardware = dict(vendor=adapter[1], device=adapter[2])
    devices = []
    if profile == "fault":
        device = re.fullmatch(r'D3D12 adapter="([^"]+)" validation=1 presents=([1-9][0-9]*) removed=0x00000000 '
                              r'errors=0 warnings=0 suppressed=0 leaks=0 audit=1 allocations=0 heaps=0', text.pop())
        require(device and device[1].isprintable() and device[1].strip().lower() not in ("", "unknown", "default")
                and not re.search(r"swiftshader|llvmpipe|lavapipe|software|warp|basic render|softpipe|swrast",
                                  device[1], re.I), "expected clean hardware D3D12 validation")
        devices.append(dict(renderer=device[1], presents=int(device[2]), removed="0x00000000"))
    stats = re.fullmatch(r"statistics ticks=([1-9][0-9]*) games=([1-9][0-9]*) "
                         r"submitted=([1-9][0-9]*) presented=([1-9][0-9]*)", text.pop())
    require(stats, "missing final Windows statistics")
    ticks, games, submitted, presented = map(int, stats.groups())
    require(len(rows) < ticks < 2**32 and games < 2**64 and submitted == presented < 2**64,
            "invalid tick or presentation counts")
    if devices:
        require(devices[0]["presents"] == presented, "D3D12 presentation count mismatch")
    if profile == "ship":
        require(games == submitted == 1 and len(text) == 1, "unexpected shipping frames or diagnostics")
    # The upload fault uses the original device. Only the two writable
    # development runs complete a single deferred capture across publication.
    pending = [frame for row in rows if row["request"]["op"] == "step"
               and row["request"].get("capture") == "delay" and row["reply"]["result"] == "ok"
               for frame in row["reply"]["frames"]]
    require(len(pending) == len(text) - 1 == int(profile == "dev" and mode == "--update"),
            "unexpected Windows diagnostics or delayed capture count")
    late = []
    if pending:
        delayed = re.fullmatch(r"late submission=([1-9][0-9]*) status=0", text[1])
        require(delayed and int(delayed[1]) <= submitted, "invalid delayed submission")
        match(pending[0], submission=delayed[1], readback="pending", presented=True, platform="windows")
        late.append(dict(submission=delayed[1], status=0))
    stats = dict(ticks=ticks, games=games, submitted=submitted, presented=presented)
    return dict(adapter=hardware, statistics=stats, diagnostics=devices, late=late, recovery=[])


def windows_evidence(folder, info, *, argv, cwd, executable, code=0):
    """Return the launch and diagnostic receipt plus checked events in pipe order."""
    folder = Path(folder)
    try:
        argv = list(argv)
        binary = Path(argv[0])
        profile = binary.parent.name.removeprefix("build-")
        require(binary.is_absolute() and binary.name == "nova_trace_app.exe" and
                binary.parent.name in ("build-dev", "build-fault", "build-ship"), "unexpected native application")
        checked(binary, executable)
        require(type(code) is int and code in (0, 2), "invalid expected exit status")
        mode = argv[1]
        playing = mode == "--play"
        run = "" if playing else argv[2]
        require(playing or (re.fullmatch("[0-9a-f]{16}", run) and int(run, 16)), "invalid Windows run ID")
        require(len(argv) == (8 if playing else 15), "invalid Windows launch arguments")
        if not code:
            require(playing == (profile == "ship") and mode in ("--play", "--update", "--update-read"),
                    "unexpected Windows profile or mode")
        launch = decode(checked(folder / "launch.json", info["launch"]))
        pid = info["pid"]
        require(type(pid) is int and 0 < pid < 2**32, "invalid Windows process ID")
        identity = dict(argv=argv, cwd=str(cwd), executable=executable, pid=pid, code=code)
        match(launch, **identity)
        match(info, code=code)
        for name in ("argv", "cwd", "executable"):
            if name in info:
                match(info, **{name: identity[name]})
        if "ok" in info:
            match(info, ok=True)
        if not code or "run" in info:
            match(info, run=run)
        require(set(info["logs"]) == {p.name for p in folder.glob("*.log")} == LOGS, "incomplete native logs")
        logs = {name: checked(folder / name, info["logs"][name]) for name in LOGS}
        if "logs" in launch:
            match(launch, logs=info["logs"])
        receipt = dict(identity, launch=info["launch"], run=run, logs=info["logs"])
        if playing or code:
            match(info, **identity)
            require(not logs["wire.log"] and not logs["stdout.log"] and not (folder / "events.jsonl").exists()
                    and "events" not in info and "commands" not in info, "unexpected native control exchange")
            rows = []
        else:
            rows = exchanges(folder, info, logs, run)
            receipt["events"] = info["events"]
        receipt["commands"] = len(rows)
        if code:
            require(not logs["stderr.log"], "rejected launch reached the application")
            receipt.update(adapter=None, statistics=None, diagnostics=[], late=[], recovery=[])
        else:
            receipt.update(diagnostics(logs["stderr.log"], profile, mode, rows))
        return receipt, rows
    except (KeyError, TypeError, AttributeError, IndexError, OSError, OverflowError, RecursionError) as exc:
        raise ValueError(f"invalid Windows evidence in {folder}: {exc}") from exc
