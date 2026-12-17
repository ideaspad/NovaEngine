"""Shared TEST-001-00 input and oracle. No compiler or SDK needed to read a run."""
import hashlib
import json
from pathlib import Path
import re


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    if path.stat().st_size > 1024 * 1024:
        raise ValueError(f"oversized baseline file: {path.name}")
    return json.loads(path.read_text(encoding="utf-8"))


def validate_lock(lock):
    if type(lock["schema"]) is not int or lock["schema"] != 1 or lock["hz"] != 60:
        raise ValueError("unsupported baseline")
    if lock["brotli"] != {"quality": 11, "lgwin": 22}:
        raise ValueError("incompatible compression parameters")
    if set(lock["dependencies"]) != {"daScript", "RmlUi"}:
        raise ValueError("incomplete dependency lock")
    for name, dep in lock["dependencies"].items():
        if not re.fullmatch("[0-9a-f]{40}", dep["commit"]) or dep["patches"] != []:
            raise ValueError(f"{name}: expected an unpatched commit")
    if lock["exports"] != ["nova_reset", "nova_step", "nova_read"]:
        raise ValueError("incompatible exports")


def frames(log):
    """Validate the entire log before releasing any tick to a consumer."""
    runs = log["runs"]
    if type(log["schema"]) is not int or log["schema"] != 1:
        raise ValueError("unsupported replay schema")
    if not isinstance(runs, list) or not 1 <= len(runs) <= 32:
        raise ValueError("invalid replay header")
    sessions = {}
    for run in runs:
        name, end, clicks = run["name"], run["end"], run["clicks"]
        if not re.fullmatch(r"[a-z_]{1,32}", name) or name in sessions:
            raise ValueError("invalid or duplicate run name")
        if type(end) is not int or not 1 <= end <= 3600:
            raise ValueError(f"{name}: invalid end")
        if not isinstance(clicks, list) or len(clicks) > end * 32:
            raise ValueError(f"{name}: invalid clicks")
        counts = [0] * end
        previous = 1
        for tick in clicks:
            if type(tick) is not int or not previous <= tick <= end:
                raise ValueError(f"{name}: invalid tick {tick!r}")
            counts[tick - 1] += 1
            if counts[tick - 1] > 32:
                raise ValueError(f"{name}: tick {tick} over capacity")
            previous = tick
        sessions[name] = counts
    return sessions


def consume(directory, dependency):
    """Shared handoff for the script and UI probes, with no automatic fetching."""
    directory = Path(directory)
    manifest = read(directory / "manifest.json")
    if manifest["schema"] != 1 or manifest["test"] != "TEST-001-00":
        raise ValueError("incompatible manifest")
    for filename in ("baseline.lock.json", "input.json"):
        if digest(directory / filename) != manifest["sources"][filename]:
            raise ValueError(f"baseline mismatch: {filename}")
    lock = read(directory / "baseline.lock.json")
    validate_lock(lock)
    return (digest(directory / "manifest.json"), lock["dependencies"][dependency],
            frames(read(directory / "input.json")))


def compare(previous, current):
    """Build paths in CMake metadata and link maps can legitimately differ."""
    before = read(previous / "manifest.json")
    after = read(current / "manifest.json")
    for key in ("schema", "test", "host", "python", "tools", "sources", "exports"):
        if before[key] != after[key]:
            raise ValueError(f"baseline changed: {key}")
    for name in ("native/nova_m0.dll", "wasm/nova_m0.wasm", "wasm/nova_m0.wasm.br",
                 "cases.json", "native/results.json", "wasm/results.json"):
        expected = before["artifacts"][name]["sha256"]
        if digest(previous / name) != expected or digest(current / name) != expected:
            raise ValueError(f"rebuild mismatch: {name}")


def checks(sessions):
    """Generate (context, call, expected result) in execution order."""
    def snapshot(label, tick, sequence, events):
        values = (tick, 10 * sequence, 360 + 16 * sequence, 640, sequence, events)
        for field, value in enumerate(values):
            yield label, ["nova_read", field], value

    yield "cold", ["nova_read", 0], -1
    yield "cold", ["nova_step", 1, 1], -1
    for name, counts in sessions.items():
        yield name, ["nova_reset"], 0
        yield from snapshot(name, 0, 0, 0)
        sequence = 0
        for tick, clicks in enumerate(counts, 1):
            label = f"{name}/{tick}"
            yield label, ["nova_step", tick, clicks], 0
            sequence += clicks
            yield from snapshot(label, tick, sequence, clicks)

    yield "limits", ["nova_reset"], 0
    yield "full", ["nova_step", 1, 32], 0
    for label, tick, count, error in [
        ("duplicate", 1, 1, -2), ("skip", 3, 0, -2),
        ("negative", 2, -1, -3), ("overflow", 2, 33, -3),
    ]:
        yield label, ["nova_step", tick, count], error
        yield from snapshot(label, 1, 32, 32)
    yield "field", ["nova_read", 6], -4
    yield "retry", ["nova_step", 2, 1], 0
    yield from snapshot("retry", 2, 33, 1)
    for tick in range(3, 3601):
        yield "drain", ["nova_step", tick, 0], 0
    yield "end", ["nova_step", 3601, 0], -3
    yield from snapshot("end", 3600, 33, 0)
    yield "restart", ["nova_reset"], 0
    yield "next", ["nova_step", 1, 1], 0
    yield from snapshot("next", 1, 1, 1)


def verify(target, cases, results):
    if len(cases) != len(results):
        raise ValueError(f"{target}: expected {len(cases)} results, got {len(results)}")
    for (label, call, expected), actual in zip(cases, results):
        if actual != expected:
            raise ValueError(f"{target} {label} {call}: expected {expected}, got {actual}")
