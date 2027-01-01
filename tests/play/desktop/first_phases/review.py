"""Replay the S1 host phase trace offline, without executing a game or altering the evidence."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "acceptance"))
from play import launch_timing
from evidence import num, one, parse, require, select


# DispatchFrame returns after work.game. EndFrame invokes work.submit and closes the frame.
ORDER = ("start prepared opened dispatch input managedBegin readBegin readEnd writeBegin writeEnd "
         "managedEnd project dispatched submit drawBegin drawEnd closed inspected content finish").split()
POINT = re.compile(r"S1_PHASE frame=(\d+) stage=([A-Za-z]+) qpc=(\d+) cycles=(\d+)", re.ASCII)


def split_points(lines):
    frames = {}
    pending = []
    previous = (0, 0)
    for line in lines:
        match = POINT.fullmatch(line)
        require(match, "bad S1_PHASE record")
        frame, stage, stamp, cycles = match.groups()
        frame = int(frame)
        current = (int(stamp), int(cycles))
        require(all(a <= b for a, b in zip(previous, current)), "reversed probe clock")
        previous = current
        # PrepareFrame may return Pending before BeginFrame allocates a token.
        if frame == 0:
            require(not frames and stage == ("finish" if len(pending) % 2 else "start"),
                    "unexpected pre-frame point")
            pending.append(current)
            continue
        require(1 <= frame <= 128 and len(frames) <= frame <= len(frames) + 1, "invalid or reordered probe frame")
        points = frames.setdefault(frame, {})
        require(stage not in points, f"duplicate stage {stage} in frame {frame}")
        points[stage] = current
    require(len(pending) % 2 == 0, "unfinished startup attempt")
    return frames, len(pending) // 2


def detail(sample, points, hz):
    frame = num(sample, "frame")
    require(list(points) == ORDER, f"wrong probe order at frame {frame}")
    require(hz > 0, "empty QPC frequency")

    def interval(first, last):
        ticks = points[last][0] - points[first][0]
        cycles = points[last][1] - points[first][1]
        require(ticks >= 0 and cycles >= 0, f"reversed clock at {frame} {last}")
        return {"ns": (ticks * 1_000_000_000 + hz // 2) // hz, "cycles": cycles}

    steps = {b: interval(a, b) for a, b in zip(ORDER, ORDER[1:])}
    whole = interval("start", "finish")
    tick = num(sample, "tickNs")
    require(0 < whole["ns"] <= tick and 0 < whole["cycles"] <= num(sample, "cpuCycles"),
            f"probe exceeds host sample at {frame}")
    return dict(frame=frame, tickNs=tick, residualNs=tick - whole["ns"], cpuCycles=num(sample, "cpuCycles"),
                readback=num(sample, "readback"), steps=steps, managed=interval("managedBegin", "managedEnd"),
                gameBetweenCalls=interval("readEnd", "writeBegin"), graphics=interval("drawBegin", "drawEnd"))


def review(raw, build, digest):
    require(hashlib.sha256(raw).hexdigest() == digest, "changed log")
    lines = raw.decode("utf-8").splitlines()
    rows = [parse(line) for line in lines if line.startswith("WIN_")]
    start = one(rows, "START")
    require(re.fullmatch("[0-9a-f]{64}", build) and start["build"] == build and start["mode"] == "managed"
            and start["profile"] == "shipping" and start["backend"] == "d3d12", "unexpected diagnostic host")
    stop = one(rows, "STOP")
    samples = select(rows, "SAMPLE")
    require(num(stop, "ok") == num(stop, "released") == num(stop, "closed") == 1
            and num(stop, "dropped") == 0 and num(stop, "samples") == num(stop, "frames") == len(samples)
            and [num(s, "frame") for s in samples] == list(range(1, len(samples) + 1)), "missing samples")
    timing = launch_timing(rows)
    require(timing is not None, "no LAUNCH release")
    frame = timing["frame"]
    for serial, edge in ((1, "capture"), (2, "uncapture")):
        event = one(rows, "INPUT", serial=serial)
        receipt = one(rows, "RECEIPT", serial=serial)
        require(event["action"] == edge and num(event, "x") == 480 and num(event, "y") == 366
                and receipt["result"] == "game" and 0 < num(receipt, "frame") <= frame, "wrong LAUNCH input")
    phases, pending = split_points(line for line in lines if line.startswith("S1_PHASE"))
    require(len(phases) == min(128 - pending, len(samples)) and frame in phases, "incomplete phase trace")
    hz = num(start, "qpcHz")
    records = {i: detail(samples[i - 1], points, hz) for i, points in phases.items()}
    launch = records[frame]
    present = one(rows, "PRESENT", frame=frame)
    require(launch["readback"] == 1 and launch["tickNs"] == timing["tickNs"]
            and num(present, "nowNs") == num(samples[frame - 1], "startNs"), "wrong launch sample")
    return dict(kind="S1_DIAGNOSTIC_ONLY", pid=num(start, "pid"), build=build, sha256=digest,
                samples=len(samples), measured=len(phases), pending=pending, launch=launch, offsetNs=timing["offsetNs"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--log", required=True, type=Path)
    parser.add_argument("--build", required=True, help="independent diagnostic NOVA_LIBRARY_BUILD_ID")
    parser.add_argument("--sha256", required=True, help="retained stdout.log digest from the desktop trace")
    args = parser.parse_args()
    print(json.dumps(review(args.log.read_bytes(), args.build, args.sha256), indent=2))
