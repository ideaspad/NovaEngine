"""PLLOOP-04. Decode and independently check the captured CPU work and timings."""
from __future__ import annotations

import csv
from hashlib import sha256
from pathlib import Path
import re
import struct


GAMES = ("Starfall", "Starport")
MODES = ("native", "managed", "mixed", "direct")
FRAMES = 240
WARMUP = 16
HEADER = struct.Struct("<I")
SPRITE = struct.Struct("<10I")
FIELDS = ("frame sprites canonicalDigest crossings converted copiedBytes managedAllocBytes "
          "nativeAllocBytes nativeAllocCount startNs elapsedNs gcPauseNs gcCollections entities").split()
COUNTERS = ("sprites", "crossings", "converted", "copiedBytes", "managedAllocBytes",
            "nativeAllocBytes", "nativeAllocCount", "gcPauseNs", "gcCollections", "entities")


class Difference(ValueError):
    def __init__(self, frame, field, expected, actual):
        self.details = dict(frame=frame, field=field, expected=expected, actual=actual)
        super().__init__(f"frame {frame}, {field}: expected {expected!r}, got {actual!r}")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def same(frame, field, expected, actual):
    if actual != expected:
        raise Difference(frame, field, expected, actual)


def digest(path: Path):
    return sha256(path.read_bytes()).hexdigest()


def split_frames(raw):
    """Keep count and row bytes together. Never round-trip float bit patterns."""
    cursor = 0
    for frame in range(1, FRAMES + 1):
        if cursor + HEADER.size > len(raw):
            raise Difference(frame, "countBytes", HEADER.size, len(raw) - cursor)
        count, = HEADER.unpack_from(raw, cursor)
        end = cursor + HEADER.size + count * SPRITE.size
        if end > len(raw):
            raise Difference(frame, "frameBytes", end - cursor, len(raw) - cursor)
        yield raw[cursor:end]
        cursor = end
    same(FRAMES + 1, "trailingBytes", 0, len(raw) - cursor)


def fnv64(block):
    value = 0xcbf29ce484222325
    for byte in block:
        value = (value ^ byte) * 0x100000001b3 & 0xffffffffffffffff
    return f"{value:016x}"


def reference(path):
    blocks = list(split_frames(path.read_bytes()))
    require(any(len(block) > HEADER.size for block in blocks), "Empty workload")
    return [(block, fnv64(block)) for block in blocks]


def compare(frame, expected, observed):
    if expected == observed:
        return
    same(frame, "spriteCount", HEADER.unpack_from(expected)[0], HEADER.unpack_from(observed)[0])
    for i, (left, right) in enumerate(zip(SPRITE.iter_unpack(expected[HEADER.size:]),
                                           SPRITE.iter_unpack(observed[HEADER.size:]), strict=True)):
        for word, (a, b) in enumerate(zip(left, right, strict=True)):
            same(frame, f"sprite[{i}].word[{word}]", f"{a:08x}", f"{b:08x}")


def parse_row(frame, values):
    same(frame, "columnCount", len(FIELDS), len(values))
    result = {}
    for key, text in zip(FIELDS, values, strict=True):
        if key == "canonicalDigest":
            result[key] = text
        else:
            if not re.fullmatch(r"[0-9]{1,20}", text) or int(text) >= 1 << 64:
                raise Difference(frame, key, "uint64", text)
            result[key] = int(text)
    same(frame, "frame", frame, result["frame"])
    return result


def load_run(folder, mode, source):
    """Fail on the first mismatch, including warmup and late/trailing records."""
    require(mode in MODES and len(source) == FRAMES, "Expected a complete reference and a known path")
    managed = mode in ("mixed", "managed")
    blocks = split_frames((folder / "frames.bin").read_bytes())
    with (folder / "stats.csv").open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.reader(stream, strict=True)
        same(0, "header", FIELDS, next(reader, None))
        rows = []
        end = 0
        for frame, (block, fingerprint) in enumerate(source, 1):
            compare(frame, block, next(blocks))
            row = parse_row(frame, next(reader, []))
            count, = HEADER.unpack_from(block)
            same(frame, "sprites", count, row["sprites"])
            same(frame, "canonicalDigest", fingerprint, row["canonicalDigest"])
            same(frame, "crossings", int(managed), row["crossings"])
            same(frame, "converted", count if managed else 0, row["converted"])
            same(frame, "copiedBytes", len(block) if managed else 0, row["copiedBytes"])
            entities = {"native": count, "managed": count, "mixed": (count + 1) // 2, "direct": 0}
            same(frame, "entities", entities[mode], row["entities"])
            if not managed:
                for key in ("managedAllocBytes", "gcPauseNs", "gcCollections"):
                    same(frame, key, 0, row[key])
            if row["startNs"] < end:
                raise Difference(frame, "startNs", f">= {end}", row["startNs"])
            end = row["startNs"] + row["elapsedNs"]
            rows.append(row)
        next(blocks, None)  # Also check the final byte span.
        same(FRAMES + 1, "trailingRow", None, next(reader, None))
    return rows[WARMUP:]


def distribution(values):
    """Nearest rank on the original integer timestamps, including the endpoints."""
    ordered = sorted(values)
    n = len(ordered)
    require(n > 0, "No observations")
    return dict(count=n, total=sum(ordered), max=ordered[-1], **{
        f"p{p}": ordered[(p * n + 99) // 100 - 1] for p in (50, 95, 99)})


def tails(intervals, limit):
    counts = dict(inside=0, outside=0, both=0, combined=0)
    for inner, gap in intervals:
        if inner + gap <= limit:
            continue
        part = ("both" if inner > limit and gap > limit else "inside" if inner > limit
                else "outside" if gap > limit else "combined")
        counts[part] += 1
    return dict(total=sum(counts.values()), **counts)


def summarize(series):
    """Pool frame samples. Never create an interval across independent processes."""
    frames = []
    intervals = []
    longest = None
    span = 0
    for trial, rows in enumerate(series, 1):
        require(len(rows) >= 2, "Need adjacent frames")
        frames.extend(rows)
        span += rows[-1]["startNs"] + rows[-1]["elapsedNs"] - rows[0]["startNs"]
        for row, following in zip(rows, rows[1:]):
            interval = following["startNs"] - row["startNs"]
            gap = interval - row["elapsedNs"]
            require(gap >= 0, "Frame spans overlap")
            intervals.append((row["elapsedNs"], gap))
            if longest is None or interval > longest["intervalNs"]:
                longest = dict(trial=trial, afterFrame=row["frame"], intervalNs=interval,
                               insideNs=row["elapsedNs"], outsideNs=gap)
    inside = distribution(row["elapsedNs"] for row in frames)
    outside = distribution(gap for _, gap in intervals)
    require(inside["total"] + outside["total"] == span, "Clock decomposition mismatch")
    return dict(frames=len(frames), spanNs=span, elapsedNs=inside, outsideNs=outside,
                startIntervalNs=distribution(inner + gap for inner, gap in intervals),
                over16ms=tails(intervals, 16_000_000), over100ms=tails(intervals, 100_000_000),
                longest=longest, counters={key: sum(row[key] for row in frames) for key in COUNTERS},
                gcPauseNs=distribution(row["gcPauseNs"] for row in frames),
                managedAllocBytes=distribution(row["managedAllocBytes"] for row in frames))


def route_summary(mode, series):
    result = summarize(series)
    # The ABI fixture reserves fixed arrays. The CSV placeholders do not measure
    # allocations made by the private native World or the CRT.
    for field in ("nativeAllocBytes", "nativeAllocCount"):
        result["counters"][field] = None
    result["nativeAllocBytes"] = None
    if mode in ("native", "direct"):
        for field in ("managedAllocBytes", "gcPauseNs", "gcCollections"):
            result["counters"][field] = None
        result["managedAllocBytes"] = result["gcPauseNs"] = None
    return result
