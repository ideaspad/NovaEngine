"""TEST-011-09. Independent reference for the two fixed cards.

Geometry and colors come from the frozen fixture, local particles from NovaEffects
and A8 masks from DirectWrite. Submitted quads and GPU pixels are outputs under test.
"""
import base64
import hashlib
import json
import math
from pathlib import Path

WIDTH, HEIGHT = 960, 540
CLEAR = bytes((0, 0, 0, 255)) * (WIDTH * HEIGHT)
RED = 0xc300000000000012
STAR = 9007199254740992
CLIP = (664, 242, 740, 294)
FRAMES = ("disabled", "failed", "ready", "birth", "sample", "noFx", "noText", "wrong", "restore", "clip", "expired")
SHARED = ("sample", "noFx", "noText", "wrong", "restore")
QUAD_FIELDS = ("row", "guid", "slice", "x", "y", "width", "height", "rgba")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def save(output, filename, data):
    if output is not None:
        with (output / filename).open("xb") as target:
            target.write(data)
    return sha(data)


def blend(source, alpha, destination):
    return (source * alpha + destination * (255 - alpha) + 127) // 255


def indices(rectangle):
    x, y, width, height = rectangle
    for line in range(y, y + height):
        start = line * WIDTH + x
        yield from range(start, start + width)


class Canvas:
    """Linear UNORM bytes. The bounds propagate only through translucent writes."""
    def __init__(self):
        self.cpu = bytearray(CLEAR)
        self.low = bytearray(CLEAR)
        self.high = bytearray(CLEAR)
        self.maximum = 0

    def draw(self, quad):
        _, guid, _, x, y, width, height, rgba = quad
        color = rgba.to_bytes(4, "big")
        if guid == RED:  # Constant opaque red 1x1 slice multiplied by the vertex tint.
            color = bytes((color[0], 0, 0, color[3]))
        alpha = color[3]
        if not alpha:
            return
        if alpha == 255:
            row = color * width
            for line in range(y, y + height):
                start = 4 * (line * WIDTH + x)
                for target in (self.cpu, self.low, self.high):
                    target[start:start + len(row)] = row
            return
        for pixel in indices((x, y, width, height)):
            for channel, source in enumerate(color[:3]):
                i = pixel * 4 + channel
                self.cpu[i] = mid = blend(source, alpha, self.cpu[i])
                self.low[i] = lo = max(0, blend(source, alpha, self.low[i]) - 1)
                self.high[i] = hi = min(255, blend(source, alpha, self.high[i]) + 1)
                self.maximum = max(self.maximum, mid - lo, hi - mid)
        # Clear alpha is 255, so source-over always leaves A = 255 exactly.


def differences(a, b):
    require(len(a) == len(b) == len(CLEAR), "expected tightly packed 960x540 RGBA8")
    stride = WIDTH * 4
    for start in range(0, len(a), stride):
        if a[start:start + stride] != b[start:start + stride]:
            for i in range(start, start + stride, 4):
                if a[i:i+4] != b[i:i+4]:
                    yield i // 4


def point(index, expected, actual):
    i = 4 * index
    return dict(x=index % WIDTH, y=index // WIDTH, expected=list(expected[i:i+4]), actual=list(actual[i:i+4]))


def compare(canvas, image, name, output=None):
    diff = bytearray(CLEAR)
    first = outside = None
    peak = [0] * 4
    changed = rejected = 0
    for index in differences(canvas.cpu, image):
        changed += 1
        first = first or point(index, canvas.cpu, image)
        i = 4 * index
        accepted = True
        for c in range(4):
            value = image[i+c]
            delta = abs(value - canvas.cpu[i+c])
            peak[c] = max(peak[c], delta)
            if c < 3:
                diff[i+c] = delta
            if not canvas.low[i+c] <= value <= canvas.high[i+c]:
                accepted = False
        if not accepted:
            diff[i:i+4] = b"\xff\x00\xff\xff"
            rejected += 1
            outside = outside or point(index, canvas.cpu, image)
    result = dict(cpuSha256=save(output, name + ".rgba", canvas.cpu), deviceSha256=sha(image),
                  diffSha256=save(output, name + ".diff.rgba", diff), changed=changed,
                  maxChannelError=peak, maxAllowedRGB=canvas.maximum, first=first, outside=rejected)
    require(not rejected, f"{name}: {rejected} out-of-bound pixels, first {outside}")
    return result


def glyph_runs(mask, row, x):
    require((mask["row"], mask["x"], mask["y"], mask["width"], mask["height"]) == (row, x, 248, 60, 44),
            f"glyph {row} geometry")
    data = base64.b64decode(mask["coverage"], validate=True)
    require(len(data) == 60 * 44 and max(data) > 0, f"invalid glyph {row}")
    for y in range(44):
        start = 0
        while start < 60:
            alpha = data[y * 60 + start]
            end = start + 1
            while end < 60 and data[y * 60 + end] == alpha:
                end += 1
            if alpha:
                yield (row, 0, 0, x + start, 248 + y, end - start, 1, 0xffc43400 | alpha)
            start = end


def particles(rows, clipped):
    for p in rows:
        require(p["localId"] == STAR and type(p["rgba"]) is int and 0 <= p["rgba"] <= 0xffffffff, "particle identity")
        x, y = 664 + p["x"], 242 + p["y"]
        w, h = p["width"], p["height"]
        require(0 < w <= 8 and 0 < h <= 8, "particle extent")
        # A pixel belongs iff its centre lies in [lo, hi). Use both inherited clips.
        left, top, right, bottom = (math.ceil(edge - .5) for edge in (x-w/2, y-h/2, x+w/2, y+h/2))
        require(0 <= left <= right <= WIDTH and 0 <= top <= bottom <= HEIGHT, "off-screen fixture particle")
        if clipped:
            left, top = max(CLIP[0], left), max(CLIP[1], top)
            right, bottom = min(CLIP[2], right), min(CLIP[3], bottom)
        if left < right and top < bottom:
            yield (8, RED, 7, left, top, right - left, bottom - top, p["rgba"])


def layers(frame, clipped=True):
    name = frame["name"]
    left, right = frame["glyphs"]
    yield (0, 0, 0, 180, 238, 120, 64, 0x183453ff)
    yield (1, RED, 7, 188, 246, 24, 24, 0xffffffff)
    yield from glyph_runs(left, 4, 200)
    yield (5, 0, 0, 660, 238, 80, 64, 0x203048ff)
    yield (6, RED, 7, 668, 246, 24, 24, 0xffffff80)
    if name == "wrong":
        yield from glyph_runs(right, 9, 680)
    if name != "noFx":
        yield from particles(frame["particles"], clipped)
    if name not in ("noText", "wrong"):
        yield from glyph_runs(right, 9, 680)


def render(frame, clipped=True):
    canvas = Canvas()
    effects = set()
    letters = set()
    expected = list(layers(frame, clipped))
    if clipped:
        require(len(expected) == len(frame["quads"]), f"{frame['name']}: mismatch in submitted quad count")
    for n, quad in enumerate(expected):
        if clipped:
            actual = tuple(frame["quads"][n][k] for k in QUAD_FIELDS)
            require(actual == quad and all(type(v) is int for v in actual),
                    f"{frame['name']} quad {n}: expected {quad}, got {actual}")
        canvas.draw(quad)
        if quad[0] in (8, 9) and quad[7] & 255:
            (effects if quad[0] == 8 else letters).update(indices(quad[3:7]))
    return canvas, effects, letters


# Seed 42 regression points in device pixels, independently sampled before the UI run.
SAMPLE_ORIGINS = ((693, 269), (703, 247), (700, 271), (710, 268), (690, 252), (701, 271),
                  (691, 267), (698, 271), (704, 271), (713, 260), (706, 271), (713, 258))
CLIP_ORIGINS = ((679, 290), (709, 224), (701, 298), (730, 287), (671, 241), (702, 298),
                (674, 285), (695, 298), (712, 297), (740, 264), (718, 296), (740, 259))


def check_snapshot(frame, sample):
    name = frame["name"]
    stars = frame["particles"]
    origins, size, age = (), 0, 0
    if name == "birth":
        origins, size = ((700, 258),) * 12, 8
    elif name in SHARED:
        origins, size, age = SAMPLE_ORIGINS, 6, .125
        for key in ("particles", "report", "states", "rows", "version", "bursts", "grants", "requests"):
            require(frame[key] == sample[key], f"{name}: redraw changed {key}")
    elif name == "clip":
        origins, size, age = CLIP_ORIGINS, 2, .375
    require(len(stars) == frame["report"]["live"] == len(origins) and frame["leftLive"] == 0,
            f"{name}: particle count")
    color = 0xffffff00 | math.floor((1 - age / .5) * 255 + .5)
    for p in stars:
        require(p["age"] == age and p["rgba"] == color and p["width"] == p["height"] == size,
                f"{name}: particle color, extent or age")
    for n, quad in enumerate(particles(stars, False)):
        require(quad[3:7] == (*origins[n], size, size), f"{name}: seed 42 particle {n}")
    require(frame["glyphs"] == sample["glyphs"], f"{name}: changed text coverage")
    require(frame["glyphs"][0]["coverage"] != frame["glyphs"][1]["coverage"], "identical label masks")
    rows = frame["rows"]
    require([r["localId"] for r in rows] == [16, 161, 162, 163, 164, 17, 171, 172, 173, 174],
            f"{name}: wrong row identities")
    require(rows[1]["opacity"] == 1 and rows[6]["opacity"] == .5, f"{name}: sword opacity")
    clip = rows[8]["clip"]
    require(tuple(clip[k] for k in ("x", "y", "width", "height")) == (664, 242, 76, 52),
            f"{name}: wrong inherited clip")
    require(rows[5]["enabled"] is (name != "disabled"), f"{name}: button enabled")


def check_hits(frame, overlap):
    name = frame["name"]
    probes = [(704, 262), (224, 262), (739, 262), (740, 262), (704, 293), (704, 294), (704, 302)]
    if name == "sample":
        hit = frame["hits"][-1]
        x, y = hit["x"], hit["y"]
        require(type(x) is int and type(y) is int and 0 <= x < WIDTH and y * WIDTH + x in overlap,
                "sample: extra probe must hit foreground ink over a particle")
        probes.append((x, y))
    require(len(frame["hits"]) == len(probes), f"{name}: hit count")
    for (x, y), hit in zip(probes, frame["hits"]):
        expected = ("Pass", 0xffffffff, 0)
        if 180 <= x < 300 and 238 <= y < 302:
            expected = ("Receive", 0, 1)
        if 660 <= x < 740 and 238 <= y < 302:
            expected = ("Block", 5, 0) if name == "disabled" else ("Receive", 5, 1)
        actual = tuple(hit[k] for k in ("x", "y", "input", "row", "action"))
        require(actual == (x, y, *expected), f"{name}: hit at ({x},{y}) expected {expected}, got {actual}")


def contrast(label, reference, image, allowed, output=None):
    changed = set(differences(reference, image))
    require(changed, f"{label}: no visible difference")
    outside = changed - allowed
    if outside:
        raise ValueError(f"{label}: first difference outside coverage {point(min(outside), reference, image)}")
    diff = bytearray(CLEAR)
    for index in changed:
        i = index * 4
        diff[i:i+3] = bytes(abs(reference[i+c] - image[i+c]) for c in range(3))
    return dict(first=point(min(changed), reference, image), changed=len(changed), allowed=len(allowed),
                diffSha256=save(output, label + ".diff.rgba", diff))


def verify(evidence_dir: Path, output: Path | None = None) -> dict:
    """Verify a capture. Omit output to repeat the checks without writing anything."""
    try:
        if output is not None:
            output.mkdir(parents=True)
        return _verify(evidence_dir, output)
    except (KeyError, TypeError, IndexError, OverflowError, OSError) as exc:
        raise ValueError(f"incomplete or malformed pixel evidence: {exc}") from exc


def _verify(root, output):
    doc = json.loads((root / "evidence.json").read_bytes())
    require((doc["width"], doc["height"]) == (WIDTH, HEIGHT), "viewport mismatch")
    require((doc["requests"], doc["grants"], doc["bursts"]) == (2, 1, 1), "unexpected reward count")
    require(tuple(f["name"] for f in doc["frames"]) == FRAMES, "unexpected frame sequence")
    frames = {f["name"]: f for f in doc["frames"]}
    images, results, hit, light, ink = {}, {}, {}, {}, {}
    for name in FRAMES:
        frame = frames[name]
        require(frame["file"] == name + ".rgba", f"{name}: wrong filename")
        image = images[name] = (root / frame["file"]).read_bytes()
        check_snapshot(frame, frames["sample"])
        canvas, light[name], ink[name] = render(frame)
        check_hits(frame, light[name] & ink[name])
        hit[name] = frame["hits"]
        results[name] = compare(canvas, image, name, output)
        if name == "clip":
            full, unbounded, _ = render(frame, clipped=False)
            outside = unbounded - light[name]
            # Two of the 48 pre-clip samples overlap other particles below the panel.
            require(len(light[name]) == 14 and len(outside) == 32, "expected both clip edges to matter")
            unclipped = contrast("unclipped", canvas.cpu, full.cpu, outside, output)
            unclipped["cpuSha256"] = save(output, "unclipped.rgba", full.cpu)
        del canvas

    for name in ("disabled", "failed", "ready", "expired"):
        require(images[name] == images["noFx"], f"{name}: changed static panel")
    sample = images["sample"]
    require(sample == images["restore"], "restore: not a byte-identical redraw")
    require(frames["sample"]["bursts"] == frames["restore"]["bursts"] == 1, "wrong emission count")
    effects, letters = light["sample"], ink["sample"]
    return dict(frames=results, hit=hit, recovered=True,
                wrongOrder=contrast("wrong-order", sample, images["wrong"], effects & letters, output),
                noFx=contrast("no-fx", sample, images["noFx"], effects, output),
                noText=contrast("no-text", sample, images["noText"], letters, output),
                clip=dict(unclipped=unclipped, visible=len(light["clip"]),
                          device=contrast("clip-only", images["noFx"], images["clip"], light["clip"], output)))
