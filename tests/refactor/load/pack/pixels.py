"""RFLOAD-03. Verify paired Windows RGBA8 archives without running either host.

Freeze the sample's card layout, input schedule and effect projection here. The
inspector separately establishes which source and package produced each run.
"""
from collections import Counter
from hashlib import sha256
import json
import math
from pathlib import Path
from struct import pack, unpack
from typing import NamedTuple


WIDTH, HEIGHT = 960, 540
STEPS = 13
# Four rejected publications between A and B each keep the first view alive.
VERSIONS = ("A", "A", "A", "A", "A", "B", "A")
FRAMES = STEPS * len(VERSIONS)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def single(value):
    return unpack("<f", pack("<f", value))[0]


class Quad(NamedTuple):
    tag: int
    x: float
    y: float
    width: int
    height: int
    rgba: int

    def pixels(self):
        # D3D12 snaps the edges to 1/256 pixel. Sample at centers with the
        # top-left fill rule. All sample rectangles are inside the viewport.
        left = math.ceil(round(self.x * 256) / 256 - .5)
        top = math.ceil(round(self.y * 256) / 256 - .5)
        for y in range(top, top + self.height):
            start = y * WIDTH + left
            yield from range(start, start + self.width)


def expected(version, step):
    wide = version == "B"
    alpha = 191 if wide else 255
    yield Quad(16, 180, 238, 120, 64, 0x60ffff00 | alpha)
    yield Quad(1016, 188, 246, 24, 24, 0xffffff00 | alpha)
    yield Quad(17, 660, 238, 120 if wide else 80, 64, 0x60ffff00 | alpha)
    yield Quad(1017, 668, 246, 24, 24, 0xffffff80 if wide else 0xffffffff)

    # A 760px release hits B only. 780 misses both. The last two releases
    # always hit left and right. A particle expires before drawing at 500ms.
    births = [(6, 2000, 240), (8, 3000, 720 if wide else 700)]
    if wide:
        births.append((2, 3000, 720))
    count = 8 if wide else 12
    phase = single(((42 * 0x9e3779b9) & 0xffffffff) * (math.tau / 2**32))
    for birth, tag, center in births:
        age = step - birth
        if 0 <= age < 4:
            size = 8 - age * 2
            color = 0xffffff00 | (255, 191, 128, 64)[age]
            for i in range(count):
                theta = phase + ((i + .5) / count - .5) * single(math.tau)
                x = center + math.cos(theta) * 12.5 * age - size / 2
                # Draw's +16 offset keeps the 125ms ring below the red sword.
                y = 270 + 16 + math.sin(theta) * 12.5 * age - size / 2
                yield Quad(tag + i, single(x), single(y), size, size, color)


def check_draws(actual, quads, label):
    require(isinstance(actual, list) and len(actual) == len(quads), f"{label}: draw count")
    for item, q in zip(actual, quads, strict=True):
        require(type(item) is dict and item.keys() == {*q._fields, "slot"}, f"{label}: draw fields")
        for key, value in dict(slot=0, tag=q.tag, rgba=q.rgba).items():
            require(type(item[key]) is int and item[key] == value, f"{label}: wrong {key} for tag {q.tag}")
        for key in ("x", "y", "width", "height"):
            # %.9g round trips the native float. Reject bools, infinity and NaN.
            v = item[key]
            require(type(v) in (int, float) and 0 <= v <= WIDTH and single(v) == getattr(q, key),
                    f"{label}: wrong {key} for tag {q.tag}")


def reference(quads):
    """Independent source-over prediction for slice 7's opaque red texel."""
    red = bytearray(WIDTH * HEIGHT)
    tolerance = bytearray(len(red))
    for q in quads:
        intensity, alpha = q.rgba >> 24, q.rgba & 255
        for p in q.pixels():
            red[p] = (intensity * alpha + red[p] * (255 - alpha) + 127) // 255
            tolerance[p] = 0 < alpha < 255
    return red, tolerance


def check_image(raw, quads, label):
    require(len(raw) == WIDTH * HEIGHT * 4, f"{label}: truncated or oversized RGBA8")
    red, tolerance = reference(quads)
    require(raw[1::4] == raw[2::4] == bytes(len(red)) and raw[3::4] == b"\xff" * len(red),
            f"{label}: unexpected green, blue or alpha")
    actual = raw[::4]
    if actual != red:
        for start in range(0, len(red), WIDTH):
            if actual[start:start + WIDTH] == red[start:start + WIDTH]:
                continue
            for p in range(start, start + WIDTH):
                if abs(actual[p] - red[p]) > tolerance[p]:
                    raise ValueError(f"{label}: red mismatch at {p % WIDTH},{p // WIDTH}, "
                                     f"expected {red[p]}, got {actual[p]}")
    return actual


def witnesses(base, red, effects, frame):
    """One measured pixel per 125ms particle, disjoint from all other particles."""
    coverage = Counter(p for q in effects for p in q.pixels())
    unchanged = bytearray(red)
    for p in coverage:
        unchanged[p] = base[p]
    require(unchanged == base, f"frame {frame}: change outside particle coverage")
    samples = []
    for q in effects:
        if q.width != 6:
            continue
        for p in q.pixels():
            if coverage[p] == 1 and red[p] > base[p]:
                samples.append(dict(frame=frame, tag=q.tag, x=p % WIDTH, y=p // WIDTH,
                                    before=base[p], after=red[p]))
                break
        else:
            raise ValueError(f"frame {frame}: no independent contribution for tag {q.tag}")
    return samples


def fields(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON field")
    return result


def match(row, label, **wanted):
    for key, value in wanted.items():
        require(type(row.get(key)) is type(value) and row[key] == value, f"{label}: wrong {key}")


def captures(root):
    """Read only the untrusted archive. The caller checks its external pin."""
    summary = json.loads((root / "summary.json").read_bytes(), object_pairs_hook=fields)
    require(type(summary["session"]) is str and summary["session"], "missing capture session")
    events = (root / "events.jsonl").read_bytes()
    require(sha256(events).hexdigest() == summary["records"]["events.jsonl"], "changed events")
    rows = events.splitlines()
    require(len(rows) == FRAMES * 2 + 1, "wrong event count")
    pins = summary["readbacks"]
    directory = root / "readbacks"
    require(directory.resolve() == root.resolve() / "readbacks", "redirected readback directory")
    expected_files = {f"{i}.rgba" for i in range(1, FRAMES + 1)}
    require(pins.keys() == expected_files == {p.name for p in directory.iterdir()}, "wrong readback set")

    def event(line, seq, kind):
        entry = json.loads(rows[line], object_pairs_hook=fields)
        match(entry, kind, seq=seq)
        prefix, data = entry["raw"].split(" ", 1)
        require(prefix == kind, f"{root.name} frame {seq}: expected {kind}")
        result = json.loads(data, object_pairs_hook=fields)
        match(result, kind, seq=seq, session=summary["session"])
        return result

    last_value = 0
    for i in range(FRAMES):
        n = i + 1
        segment, step = divmod(i, STEPS)
        label = f"{root.name} frame {n}"
        game = event(i * 2, n, "RF_GAME")
        gpu = event(i * 2 + 1, n, "RF_FRAME")
        path = directory / f"{n}.rgba"
        match(game, label, frame=n, segment=segment, step=step)
        match(gpu, label, frame=n, gameFrames=n, width=WIDTH, height=HEIGHT, file=path.name,
              timeNs=i * 125000000, elapsedNs=125000000 if i else 0, vendor=0x10de, adapter=0x24c9,
              submitted=True, readback=True, presented=True, submission=n, present=n)
        device = tuple(gpu[k] for k in ("device", "target", "targetGeneration", "textureGeneration", "epoch"))
        if not i:
            first = device
        require(device == first and all(type(x) is int and x > 0 for x in device)
                and type(gpu["value"]) is int and gpu["value"] > last_value, f"{label}: device or submission")
        last_value = gpu["value"]
        quads = list(expected(VERSIONS[segment], step))
        check_draws(gpu["draws"], quads, label)
        counts = [sum(tag <= q.tag < tag + 48 for q in quads) for tag in (2000, 3000)]
        require(game["drawn"] == counts and all(type(q) is int for q in game["drawn"]),
                f"{label}: managed draw counts")
        require(path.is_file() and not path.is_symlink() and path.stat().st_size == WIDTH * HEIGHT * 4,
                f"{label}: invalid readback")
        raw = path.read_bytes()
        require(sha256(raw).hexdigest() == pins[path.name], f"{label}: readback digest")
        yield raw
    match(event(2 * FRAMES, FRAMES + 1, "RF_REPLY"), "close", command="CLOSE", ok=True)


def compare(source, package):
    """Both archives must agree byte for byte, even where blending allows ±1."""
    initial, samples = [], []
    stream = sha256()
    effect_frames = effect_draws = 0
    points = {}
    frames = 0
    for frames, (original, delivered) in enumerate(zip(source, package, strict=True), 1):
        segment, step = divmod(frames - 1, STEPS)
        require(segment < len(VERSIONS), "extra frame")
        version = VERSIONS[segment]
        require(original == delivered, f"frame {frames}: source/package readbacks differ")
        stream.update(original)
        if segment == 0:
            initial.append(original)
        elif version == "A":
            require(initial[step] == original, f"frame {frames}: retained or restored A differs")
        quads = list(expected(version, step))
        actual = check_image(original, quads, f"frame {frames}")
        if step == 0:
            base = actual
            points[version] = [actual[y * WIDTH + x] for x, y in
                               ((190, 250), (670, 250), (720, 270), (760, 270), (780, 270))]
        samples.extend(witnesses(base, actual, quads[4:], frames))
        if len(quads) > 4:
            effect_frames += 1
            effect_draws += len(quads) - 4
    # A has two 12-particle bursts. B has three 8-particle bursts. Every
    # accepted particle draws at 0, 125, 250 and 375ms, then expires.
    require(frames == FRAMES and len(samples) == 24 * len(VERSIONS) and
            effect_draws == len(samples) * 4, "incomplete particle sequence")
    return dict(frames=FRAMES, pixels=FRAMES * WIDTH * HEIGHT, differingPixels=0,
                streamSha256=stream.hexdigest(), particleFrames=effect_frames, particleDraws=effect_draws,
                visibleAt125ms=len(samples), witnesses=samples, baseRed=points)


def verify(source: Path, bundle: Path) -> dict:
    """Compare DRIVE's two deployments. Raise ValueError on malformed evidence."""
    try:
        require(not source.samefile(bundle), "expected two independent runs")
        return compare(captures(source), captures(bundle))
    except (KeyError, TypeError, AttributeError, OSError, OverflowError) as exc:
        raise ValueError(f"invalid readback archive: {exc}") from exc
