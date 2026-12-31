"""Diagnose time between recorded FX frames after the ordinary verifier has passed.

RawLog writes one frame record per tick and zero or more completed queries.
A change of 128 KiB block is a position in the stream, not proof of I/O latency.
"""
from bisect import bisect_right
from contextlib import ExitStack
from hashlib import sha256
import json
import mmap
import struct

from effects.compare.metrics import FIELDS, FRAME, STAMP_FIELDS, STAMP


def _crossed(old, new, block):
    # Ending exactly on a boundary has not entered the next block yet.
    return max(old - 1, 0) // block != max(new - 1, 0) // block


def scan(frames, stamps, frequency, block=131072):
    """Scan little-endian streams. Durations stay in QPC ticks."""
    first = FIELDS.index("beginQpc") * 8
    last = FIELDS.index("endQpc") * 8
    row = struct.Struct(f"<{first}xQ{last - first - 8}xQ{FRAME.size - last - 8}x")
    poll = STAMP_FIELDS.index("pollQpc") * 8
    if (not frames or len(frames) % FRAME.size or len(stamps) % STAMP.size or
            type(frequency) is not int or frequency <= 0 or type(block) is not int or block <= 0):
        raise ValueError("invalid raw counters or clock")

    def polled(index):
        return struct.unpack_from("<Q", stamps, index * STAMP.size + poll)[0]

    def completed(until, count):
        # GPU results are ordered. Batched polls can share a timestamp.
        return bisect_right(range(min(count, len(stamps) // STAMP.size)), until, key=polled)

    total = max_interval = max_gap = 0
    peak_after = None
    prior = start = 0
    previous = None
    events = []
    for index, (begin, end) in enumerate(row.iter_unpack(frames)):
        if begin > end or (previous is not None and begin < previous):
            raise ValueError("out-of-order frame")
        if previous is not None:
            gap = begin - previous
            total += gap
            max_interval = max(max_interval, begin - start)
            if peak_after is None or gap > max_gap:
                max_gap, peak_after = gap, index
            if gap * 1000 > frequency:
                old = completed(prior, index - 1)
                new = completed(previous, index)
                events.append(dict(afterTick=index, gapTicks=gap,
                                   frameBlock=_crossed((index - 1) * FRAME.size, index * FRAME.size, block),
                                   stampBlock=_crossed(old * STAMP.size, new * STAMP.size, block)))
        prior, previous, start = previous or 0, end, begin
    return dict(frequency=frequency, frameCount=len(frames) // FRAME.size, blockBytes=block,
                maxStartIntervalTicks=max_interval, maxGapTicks=max_gap, maxGapAfter=peak_after,
                outsideTicks=total, gapsOverOneMs=events)


def analyze(root, expected):
    content = (root / "metrics.json").read_bytes()
    if sha256(content).hexdigest() != expected:
        raise ValueError("changed FX metrics")
    runs = json.loads(content)["runs"]
    result = {}
    for name, run in runs.items():
        with ExitStack() as files:
            data = []
            for filename in ("frames.bin", "stamps.bin"):
                stream = files.enter_context((root / "runs" / name / filename).open("rb"))
                view = b""
                if stream.seek(0, 2):
                    view = files.enter_context(mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ))
                if sha256(view).hexdigest() != run["rawSha256"][filename]:
                    raise ValueError(f"changed FX recording: {name}/{filename}")
                data.append(view)
            interval = scan(*data, run["evidence"]["frequency"])
            peak_us = round(interval["maxStartIntervalTicks"] * 1_000_000 / interval["frequency"], 6)
            if peak_us != run["cpuUs"]["startInterval"]["max"] or interval["frameCount"] != run["frames"]:
                raise ValueError(f"interval mismatch: {name}")
            result[name] = interval
    return result
