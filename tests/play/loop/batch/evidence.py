"""Replay receipts. Compare the submitted row order even for pixel-identical sprites."""
import csv
import hashlib
import json
import re
import struct

from build import audit_links
from capture import FRAMES, GAMES, HERE, ROOT, ROW, require, sha, split


ROUTES = ("native", "direct", "managed", "mixed")
SWAP = {"Starfall": (56, 37, 2800, 2801), "Starport": (6, 4, 101, 102)}
FIELDS = ("m00", "m01", "x", "m10", "m11", "y", "rgba", "tag", "texture", "objectId")
COLUMNS = ("frame,sprites,canonicalDigest,crossings,converted,copiedBytes,managedAllocBytes,nativeAllocBytes,"
           "nativeAllocCount,startNs,elapsedNs,gcPauseNs,gcCollections,entities").split(",")


def load(path):
    return json.loads(path.read_bytes())


def fnv(packet):
    digest = 14695981039346656037
    for byte in packet:
        digest = ((digest ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{digest:016x}"


def difference(expected, actual):
    """Frame indices are 1-based, rows are 0-based. Compare floats by their original bits."""
    for index, (left, right) in enumerate(zip(expected, actual, strict=True), 1):
        if left == right:
            continue
        for word in range(min(len(left), len(right)) // 4):
            a, = struct.unpack_from("<I", left, 4 * word)
            b, = struct.unpack_from("<I", right, 4 * word)
            if a != b:
                row, column = divmod(word - 1, 10)
                return dict(frame=index, row=row if word else None, field=FIELDS[column] if word else "count",
                            expected=a, actual=b)
        raise ValueError(f"truncated packet at frame {index}")
    return None


def challenge(game, source):
    frames = split(source)
    tick, row, left, right = SWAP[game]
    data = bytearray(frames[tick - 1])
    start = 4 + row * ROW.size
    second = start + ROW.size
    end = second + ROW.size
    # All visible data must stay identical. The tags distinguish the two draws.
    require(data[start:start + 28] == data[second:second + 28] and data[start + 32:second] == data[second + 32:end],
            f"{game}: invisible swap fixture changed")
    data[start:second], data[second:end] = data[second:end], data[start:second]
    changed = list(frames)
    changed[tick - 1] = bytes(data)
    expected = dict(frame=tick, row=row, field="tag", expected=left, actual=right)
    require(difference(frames, changed) == expected, f"{game}: identity error escaped")
    invalid = bytearray(source)
    struct.pack_into("<I", invalid, len(invalid) - 8, 16)
    return b"".join(changed), bytes(invalid), expected


def entities(mode, count):
    if mode == "direct":
        return 0
    return (count + 1) // 2 if mode == "mixed" else count


def route(folder, expected, mode):
    binary, path = folder / "frames.bin", folder / "stats.csv"
    frames = split(binary.read_bytes())
    diff = difference(expected, frames)
    require(diff is None, f"{binary}: firstDifference={diff}")
    with path.open("r", encoding="utf-8", newline="") as file:
        reader = csv.DictReader(file)
        require(reader.fieldnames == COLUMNS, f"{path} schema")
        samples = list(reader)
    require(len(samples) == FRAMES, f"{path} sample count")
    managed = int(mode in ("managed", "mixed"))
    previous = 0
    counts = []
    for tick, (packet, record) in enumerate(zip(frames, samples, strict=True), 1):
        count, = struct.unpack_from("<I", packet)
        label = f"{path} frame {tick}"
        require(record.pop("canonicalDigest") == fnv(packet), f"{label}: FNV-1a")
        require(all(isinstance(v, str) and v.isascii() and v.isdecimal() for v in record.values()),
                f"{label}: malformed counter")
        values = {k: int(v) for k, v in record.items()}
        required = dict(frame=tick, sprites=count, crossings=managed, converted=managed * count,
                        copiedBytes=managed * len(packet), entities=entities(mode, count),
                        nativeAllocBytes=0, nativeAllocCount=0)
        if not managed:
            required.update(managedAllocBytes=0, gcCollections=0, gcPauseNs=0)
        for name, value in required.items():
            require(values[name] == value, f"{label}: {name} expected {value}, actual {values[name]}")
        require(values["startNs"] >= previous and values["elapsedNs"] > 0, f"{label}: non-monotonic sample")
        previous = values["startNs"] + values["elapsedNs"]
        counts.append(values["entities"])
    return dict(framesSha256=sha(binary), statsSha256=sha(path), poolCapacity=max(counts),
                activeEntityRows=sum(counts), firstDifference=diff, frames=len(frames))


def game_report(root, game, pin):
    folder, work = root / game, root / "work" / game
    replay = folder / "input.bin"
    source = replay.read_bytes()
    packets = split(source)
    counts = [(len(packet) - 4) // ROW.size for packet in packets]
    width, height, clicks = GAMES[game]
    origins = ROOT / "games" / game
    inputs = {p.relative_to(origins).as_posix(): sha(p) for p in (origins / "Scripts").rglob("*.cs")}
    expected = dict(game=game, width=width, height=height, clicks=[list(item) for item in clicks],
                    elapsedNs=16666667, frames=FRAMES, sdkPin=pin, dotnet="10.0.405",
                    inputSha256=sha(replay), driverSha256=sha(HERE / "Capture.cs"),
                    captureSha256=sha(work / "bin/Release/net10.0/Capture.dll"), sources=inputs,
                    sprites=counts, totalSprites=sum(counts))
    require(load(folder / "capture.json") == expected, f"{game}: capture provenance")
    require((work / "repeat.bin").read_bytes() == source, f"{game}: second capture changed")
    for path, digest in inputs.items():
        require(sha(work / "source" / path) == digest, f"{game}: stale {path}")
    modes = {mode: route(folder / mode, packets, mode) for mode in ROUTES}
    case = root / "challenges" / game
    swapped, invalid, wanted = challenge(game, source)
    require((case / "swapped.bin").read_bytes() == swapped and (case / "invalid.bin").read_bytes() == invalid,
            f"{game}: changed negative input")
    for mode in ROUTES:
        require(not (case / ("rejected-" + mode)).exists(), f"{game}: partial batch published")
        rejection = load(case / (mode + ".json"))
        require(rejection["exit"] == 4 and "240" in rejection["message"], f"{game}: rejection {mode}")
        actual = (case / mode / "frames.bin").read_bytes()
        require(actual == swapped and difference(packets, split(actual)) == wanted, f"{game}: {mode} lost swap")
    return dict(inputSha256=sha(replay), frames=FRAMES, sprites=sum(counts), minSprites=min(counts),
                maxSprites=max(counts), routes=modes, firstDifference=None,
                identityControl=dict(firstDifference=wanted, swappedSha256=hashlib.sha256(swapped).hexdigest(),
                                     sameVisibleFields=True, rejectedFinalFrame=FRAMES, routes=list(ROUTES)))


def summary(root):
    deps = load(root / "dependencies.json")
    folder = root / "bin"
    require(audit_links(folder) == deps["native"], "link evidence changed")
    require({p.name: sha(p) for p in folder.glob("*.dll")} == deps["managed"], "managed dependency changed")
    for mode in ("direct", "Bridge"):
        mapping = (folder / (mode + ".map")).read_bytes()
        require(b"UDrawRecord@world@nova@@" in mapping and b"UDrawRun@world@nova@@" in mapping,
                f"{mode}: missing Direct value types")
    control = folder / "observe.without-world.txt"
    require("LNK2019" in control.read_text("utf-8") and "?SubmitDraws@world@nova@@" in control.read_text("utf-8"),
            "full observer missing World diagnostic")
    games = {game: game_report(root, game, deps["sdkPin"]) for game in GAMES}
    return dict(schema="nova.play.batch.v1", sdkPin=deps["sdkPin"], projectPin=deps["projectPin"],
                dependenciesSha256=sha(root / "dependencies.json"), observerFailureSha256=sha(control),
                games=games, firstDifference=None, warmupFrames=16, sampleFrames=224,
                nativeAllocationScope="fixed application buffers only, SDK internals unobserved")


def pixels(cpu, gpu):
    """Bind the already-verified inflight evidence to each CPU producer."""
    require(gpu["schema"] == "nova.play.inflight.v1" and gpu["backend"] == "D3D12", "expected D3D12 readback")
    result = {}
    for game in GAMES:
        reference = cpu["games"][game]
        readback = gpu["games"][game]
        require(reference["inputSha256"] == readback["inputSha256"] and set(readback["routes"]) == set(ROUTES)
                and readback["capturedFrames"] == list(range(1, FRAMES + 1)), f"{game}: GPU workload")
        for mode in ROUTES:
            output = readback["routes"][mode]
            require(output["framesSha256"] == reference["routes"][mode]["framesSha256"], f"{game}/{mode}: wrong rows")
            images = output["rgbaSha256"]
            require(len(images) == FRAMES and all(re.fullmatch("[0-9a-f]{64}", item) for item in images)
                    and len(set(images)) > 1, f"{game}/{mode}: incomplete images")
        expected = readback["routes"]["native"]["rgbaSha256"]
        for tick, digest in enumerate(expected, 1):
            for mode in ROUTES[1:]:
                actual = readback["routes"][mode]["rgbaSha256"][tick - 1]
                require(actual == digest, f"{game}/{mode}: firstDifference frame {tick}, {digest} vs {actual}")
        require(readback["matchedPixels"] is True and readback["firstDifference"] is None,
                f"{game}: GPU reported a mismatch")
        result[game] = dict(frames=FRAMES, routes=len(ROUTES), distinctImages=len(set(expected)),
                            firstDifference=None, inputSha256=reference["inputSha256"])
    return result
