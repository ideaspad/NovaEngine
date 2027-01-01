"""Measure Starport's submitted sparks and independently check RGBA8 readbacks."""
import argparse
from functools import cache
from hashlib import sha256
import json
from math import ceil, floor, isfinite
from pathlib import Path
import struct
import sys
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tests/library/platform/mobile_web"))
try:
    from check_screenshots import decode_png
finally:
    sys.path.pop(0)


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


class Quad(NamedTuple):
    x: float
    y: float
    w: float
    h: float
    tint: int
    tag: int
    slot: int


def quads(rows):
    """Decode the ten little-endian words submitted by GameFrame.Transform."""
    # The S3 host can append UI glyph runs beyond GameFrame's own 128 rows.
    require(0 < len(rows) <= 65536 * 10 and len(rows) % 10 == 0, "sprite buffer size")
    require(all(type(w) is int and 0 <= w < 2**32 for w in rows), "invalid sprite word")
    result = []
    for offset in range(0, len(rows), 10):
        row = rows[offset:offset + 10]
        require((100 <= row[7] < 148) == (row[8] == 6), "particle tag and texture disagree")
        if not 1 <= row[8] <= 6:
            continue
        w, xy, x, yx, h, y = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
        require(all(map(isfinite, (x, y, w, h))) and min(w, h) > 0 and xy == yx == 0,
                f"unexpected transform at tag {row[7]}")
        if row[8] == 6:
            require(row[9] == 0 and w == h, "particle identity or shape")
        else:
            require(row[7] == row[8], "wrong scene texture")
        result.append(Quad(x, y, w, h, row[6], row[7], row[8]))
    return result


def meter(rows, width, height, *, steady=True):
    """Measure centers in design pixels. A single wide quad cannot satisfy both sides."""
    require(width > 0 and height > 0, "viewport")
    scale = min(width / 1080, height / 1800)
    scene = quads(rows)
    live = len(scene) - 5
    require(0 <= live <= 48 and [p.slot for p in scene] == [1, 2, 3] + [6] * live + [5, 4],
            "sky, planet, pad, particles, flame, ship draw order or capacity")
    flame, ship = scene[-2:]
    cy = ship.y + ship.h / 2
    require(abs(flame.y - cy - 111 * scale) < .01 and abs(flame.x + flame.w / 2 - width / 2) < .01
            and abs(ship.x + ship.w / 2 - width / 2) < .01, "nozzle alignment")
    left = right = visible = 0
    for index, p in enumerate(scene[3:-2]):
        require(p.tag == 100 + index and 8.99 <= p.w / scale <= 28.01, "particle tag or size")
        if (p.tint & 255) < 64:
            continue
        visible += 1
        require(p.y > flame.y and 0 <= p.x + p.w / 2 < width and p.y + p.h / 2 < height,
                "spark above nozzle or outside viewport")
        dx = (p.x + p.w / 2 - width / 2) / scale
        left += dx < -14
        right += dx > 14
    if steady:
        require(abs(cy - .31 * height) <= 6.01 * scale, "not fully airborne")
        require(min(left, right) >= 3, f"bilateral exhaust missing: left={left}, right={right}")
    return dict(left=left, right=right, visible=visible, live=live, shipY=cy, nozzle=flame.y)


@cache
def _texture(theme, slot):
    return decode_png((ROOT / f"games/Starport/Assets/{theme}/{slot:02}.png").read_bytes())


def _texel(quad, image, x, y):
    u = (x + .5 - quad.x) * image.width / quad.w
    v = (y + .5 - quad.y) * image.height / quad.h
    if 0 <= u < image.width and 0 <= v < image.height:
        return image.pixel(floor(u), floor(v))
    return None


def _compose(scene, x, y):
    # The quad shader point-samples straight alpha. Also render with every
    # particle removed so a bright planet or the central flame cannot pass.
    full = bare = (0, 0, 0)
    for p, texture in scene:
        sample = _texel(p, texture, x, y)
        if sample is None or not sample[3]:
            continue
        alpha = sample[3] * (p.tint & 255) / 65025
        rgb = [sample[i] * (p.tint >> (24 - 8 * i) & 255) / 255 for i in range(3)]
        full = tuple(round(a * alpha + b * (1 - alpha)) for a, b in zip(rgb, full))
        if p.slot != 6:
            bare = tuple(round(a * alpha + b * (1 - alpha)) for a, b in zip(rgb, bare))
    return full, bare


def _distance(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def pixels(rgba, rows, width, height, *, theme="p"):
    """Check a steady frame at native canvas size. Presentation is verified by the host."""
    require(theme in ("p", "q") and len(rgba) == 4 * width * height, "theme or RGBA8 size")
    result = meter(rows, width, height)
    scene = [(p, _texture(theme, p.slot)) for p in quads(rows)]
    scale = min(width / 1080, height / 1800)
    probes = set()
    for p, image in scene:
        if p.slot != 6 or (p.tint & 255) < 64:
            continue
        for y in range(max(0, floor(p.y)), min(height, ceil(p.y + p.h))):
            for x in range(max(0, floor(p.x)), min(width, ceil(p.x + p.w))):
                if abs(x + .5 - width / 2) <= 14 * scale:
                    continue
                texel = _texel(p, image, x, y)
                if texel and texel[3]:
                    probes.add((x, y))
    expected, matched = [0, 0], [0, 0]
    for x, y in probes:
        full, bare = _compose(scene, x, y)
        if _distance(full, bare) < 12:
            continue
        side = int(x + .5 > width / 2)
        expected[side] += 1
        offset = 4 * (y * width + x)
        matched[side] += _distance(full, rgba[offset:offset + 3]) <= 5
    # Allow a few texel ties and fixed-function blend rounding differences.
    for side in (0, 1):
        require(matched[side] >= max(3, .01 * 90 * 87 * scale**2, .95 * expected[side]),
                f"particle readback mismatch: expected={expected}, matched={matched}")
    return {**result, "expected": expected, "matched": matched}


def _receipt(frame):
    receipt = frame["receipt"]
    require(frame["ok"] and receipt["submitted"] == receipt["readback"] == receipt["presented"] == 1
            and receipt["frame"] > 0 and receipt["completion"] > 0
            and receipt["records"] * 10 == len(frame["rows"]),
            "incomplete GPU receipt")
    return receipt


def _image(folder, frame, filename, width, height):
    require(frame["filename"] == filename, "frame file")
    path = Path(folder) / filename
    require(path.stat().st_size == width * height * 4, "GPU canvas size")
    rgba = path.read_bytes()
    require(sha256(rgba).hexdigest() == frame["sha256"], "GPU digest")
    return rgba


def window_frame(folder, frame, width, height, *, steady=True, theme="p"):
    """Verify one S3 Program.cs reply, using logicalWidth and logicalHeight."""
    receipt = _receipt(frame)
    number = frame["number"]
    require(type(number) is int and number > 0 and not frame["reject"]
            and frame["lastTicket"] == receipt["completion"], "rejected or stale frame")
    # Step numbers count even rejected steps. Device frames do not.
    if frame["sample"]:
        data = _image(folder, frame, f"{number:04}.rgba", width, height)
        if steady:
            return pixels(data, frame["rows"], width, height, theme=theme)
    else:
        require(frame["filename"] is None and frame["sha256"] is None, "unexpected readback")
    return meter(frame["rows"], width, height, steady=steady)


def read_frame(observed, pin, name):
    """Read one pinned S2-style capture, without using its expected gameplay values."""
    raw = observed.read_bytes()
    require(sha256(raw).hexdigest() == pin, "observation digest")
    log = json.loads(raw)
    frames = [f for f in log["frames"] if f["name"] == name]
    require(len(frames) == 1 and log["game"] == "Starport", "ambiguous frame or project")
    frame = frames[0]
    width, height = log["size"]
    number = _receipt(frame)["frame"]
    rgba = _image(observed.parent, frame, f"{number:03}.rgba", width, height)
    return rgba, frame["rows"], width, height


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observed", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="archived SHA-256 of observed.json")
    parser.add_argument("--frame", action="append", required=True, help="airborne frame name, repeatable")
    parser.add_argument("--theme", choices=("p", "q"), default="p")
    args = parser.parse_args()
    for name in args.frame:
        data = read_frame(args.observed, args.pin, name)
        print(json.dumps(dict(frame=name, gpu=sha256(data[0]).hexdigest(), **pixels(*data, theme=args.theme))))
