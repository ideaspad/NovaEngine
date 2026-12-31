"""Read-only RFEDIT-01 observations from a pinned dual-card capture.

The point is in top-left framebuffer pixels. The recorder, its pins and the
requested point are separate inputs. A latest-frame binding can identify an
editable layer even after CLOSE. It never grants permission to change it.
"""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "load/windows"))
try:
    import inspect_frame as replay
    from inspect_frame import ObservationError, require
finally:
    del sys.path[0]


def _encode(value):
    return json.dumps(value, allow_nan=False, sort_keys=True,
                      ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def _pinned(root, pin):
    raw = (root / "summary.json").read_bytes()
    require(type(pin) is str and replay.sha(raw) == pin, "expected independent summary pin")
    summary = replay.decode(raw)
    require(summary["task"] in ("RFLOAD-02-DRIVE", "RFEDIT-01-LIVE"), "unknown capture")
    require("processes.jsonl" in summary["records"], "missing process evidence")
    if summary["task"] == "RFEDIT-01-LIVE":
        replay.match(summary, dict(hostClosed=True, frames=1, commands=2, clicks=0, saves=0,
                                   before=summary["after"]), "fresh capture")
    return summary


def _sample(root, pin, mode, trace, frame, x, y):
    selected = replay.locate(trace, frame, x, y)
    row = trace["frames"][frame]
    require(len(row["instances"]) == 4, "incomplete active instances")
    pixel = None
    if row["readback"] is not None:
        require(row["draws"] == row["instances"], "displayed bindings differ")
        raw = (root / "readbacks" / f"{frame}.rgba").read_bytes()
        require(len(raw) == replay.WIDTH * replay.HEIGHT * 4
                and replay.sha(raw) == selected["readback"], "changed readback")
        start = (y * replay.WIDTH + x) * 4
        pixel = list(raw[start:start + 4])
    else:
        require(not selected["writable"] and not selected["contributors"]
                and "unpresented" in selected["reasons"], "unexpected failed presentation")
    result = dict(schema=1, summaryPin=pin, mode=mode, hostClosed=True,
                  latest=trace["latest"], layout=trace["layout"],
                  sourceDigest=row["activeDigest"], projectDigest=row["projectDigest"],
                  selection=selected, instances=row["instances"], complete=pixel is not None,
                  pixel=pixel)
    # Break aliases between the address, active set and contributor records.
    return replay.decode(_encode(result))


def observe(root: Path, *, pin: str, frame: int, x: int, y: int) -> dict:
    """Replay source snapshots, command order, GPU submissions and full readbacks."""
    try:
        root = Path(root)
        summary = _pinned(root, pin)
        trace = replay.inspect_trace(root, pin=pin)
        mode = "current" if summary["task"] == "RFEDIT-01-LIVE" else "archive"
        if mode == "current":
            _check_live_receipt(root, summary, trace)
        result = _sample(root, pin, mode, trace, frame, x, y)
        _pinned(root, pin)
        return result
    except ObservationError:
        raise
    except (OSError, ValueError, TypeError, LookupError, ArithmeticError, RecursionError) as exc:
        raise ObservationError(f"invalid recording: {exc}") from exc


def verify_observation(root: Path, payload: dict | bytes, *, pin: str) -> dict:
    """Return the replayed observation only on a complete typed match."""
    try:
        item = replay.decode(payload.decode("utf-8") if isinstance(payload, bytes) else _encode(payload))
        selected = item["selection"]
        x, y = selected["point"]
        actual = observe(root, pin=pin, frame=selected["frame"], x=x, y=y)
        require(_encode(item) == _encode(actual), "observation differs from original frame")
        return actual
    except ObservationError:
        raise
    except (ValueError, TypeError, LookupError, RecursionError) as exc:
        raise ObservationError(f"invalid observation: {exc}") from exc


def _check_live_receipt(root, summary, trace):
    raw = (root / "commands.jsonl").read_bytes()
    require(replay.sha(raw) == summary["records"]["commands.jsonl"], "changed live commands")
    commands = [replay.decode(line) for line in raw.splitlines()]
    require([row["command"] for row in commands] == ["1 OPEN", "2 CLOSE"], "unexpected live commands")
    observed, rechecked = summary["observedQpc"], summary["recheckedQpc"]
    require(type(observed) is type(rechecked) is int
            and commands[0]["receivedQpc"] <= observed <= rechecked <= commands[1]["sendQpc"],
            "observation outside live interval")
    require(trace["latest"] == trace["layout"] == 1
            and trace["sourceDigest"] == trace["projectDigest"] == summary["before"],
            "stale capture")
    encoded = json.dumps(trace, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()
    require(replay.sha(encoded) == summary["livePin"], "live observation mismatch")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--point", required=True, nargs=3, type=int, metavar=("FRAME", "X", "Y"))
    args = parser.parse_args()
    frame, x, y = args.point
    try:
        value = observe(args.root, pin=args.pin, frame=frame, x=x, y=y)
    except ObservationError as exc:
        parser.error(str(exc))
    sys.stdout.buffer.write(_encode(value) + b"\n")


if __name__ == "__main__":
    main()
