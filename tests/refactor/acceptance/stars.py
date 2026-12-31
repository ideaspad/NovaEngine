"""TEST-011-14. Offline checks of both effect players, projection and actual button pixels."""
import argparse
import base64
from functools import lru_cache
import importlib.util
from itertools import groupby
import json
import math
from pathlib import Path

# Shared independent RGBA8 compositor from the fixed-card acceptance test.
_spec = importlib.util.spec_from_file_location("flow_pixels", Path(__file__).with_name("visual.py"))
v = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(v)
fields, require, Quad = v.fields, v.require, v.Quad


NAMES = ("initial", "held", "edited", "released", "broken", "repaired", "disabled-ready", "disabled",
         "denied-ready", "denied-down", "denied-pending", "denied", "ready", "stale", "down", "pending",
         "birth", "duplicate", "sample", "second", "short", "retry", "fade", "boundary", "expired")
REUSE = ("second", "short", "retry")
DELTA = {"birth": 1000, "sample": 125000, "fade": 250000, "boundary": 125000, "expired": 1000}
AGE = {"birth": 0, "duplicate": 0, "sample": 125000, "fade": 375000, "boundary": 500000, "expired": 501000}
EMITTER = 9007199254740992
# RFFX-02, seed 42. Independent reference centres in effect-local units.
CENTRES = {
    0: ((40, 20),) * 12,
    125000: ((32.009804, 29.612833), (41.8485, 7.6382217), (39.36317, 32.48232), (49.062458, 28.609404),
             (29.403536, 13.369392), (39.77816, 32.496265), (30.324486, 27.914188), (37.340515, 32.2133),
             (43.08674, 32.112488), (52.452133, 21.092894), (44.839695, 31.524937), (52.47611, 19.22751)),
    375000: ((16.02941, 48.8385), (45.545498, -17.085335), (38.08951, 57.446957), (67.18738, 45.82821),
             (8.210608, 0.108177185), (39.334476, 57.488792), (10.973455, 43.742565), (32.02154, 56.639893),
             (49.260216, 56.33746), (77.3564, 23.27868), (54.51909, 54.574814), (77.42832, 17.68253)),
}
# A8 ink boxes independently rasterized via the RFFX-02 and RFFLOW-01
# Windows glyph libraries. Microsoft YaHei UI, zh-CN, 18 px, weight 700.
MASKS = ("cd6bb24b0691ed361a906a523cdb31a429fd1bdfb8546651cbe5f277ea09e15c",
         "837854e87dea229e5c81ef5b1f57c4db4cd22b357e0f5f9cf1e792c5199d0380")
BUTTONS = ((180, 238, 120, 64), (660, 238, 80, 64))
CLIP = (664, 242, 740, 294)


def snapshots(render, name, tick):
    source = "sample" if name in REUSE else name
    age = AGE.get(source)
    clock = 0 if age is None else age + 1000  # spawn at the end of the first nonpaused step
    fields(render, "input", source=source, deltaUs=DELTA.get(name, 0),
           leftEvent=0, rightEvent=2 if name == "birth" else 0)
    for side, generation in (("left", 16), ("right", 17)):
        snapshot = render[side]
        positions = CENTRES.get(age, ()) if side == "right" else ()
        born = 12 if side == "right" and name == "birth" else 0
        fields(snapshot["report"], side, generation=generation, tick=tick, clockUs=clock,
               live=len(positions), duplicate=False)
        require(len(snapshot["states"]) == 1, f"{side} emitter count")
        fields(snapshot["states"][0], f"{side} emitter", localId=EMITTER,
               requested=born, accepted=born, dropped=0, live=len(positions))
        particles = snapshot["particles"]
        require(type(particles) is list and len(particles) == len(positions), f"{side} actual live count")
        for i, (p, centre) in enumerate(zip(particles, positions)):
            width, alpha = {0: (8, 255), 125000: (6, 191), 375000: (2, 64)}[age]
            fields(p, f"particle {i}", localId=EMITTER, age=0 if not age else age / 1_000_000,
                   width=width, height=width, rgba=0xffffff00 | alpha)
            for axis, expected in zip(("x", "y"), centre):
                require(type(p[axis]) in (int, float) and abs(p[axis] - expected) < 0.0001,
                        f"particle {i} wrong {axis} or seed/order")
    return render["right"]["particles"]


def check_map(entries, tick, particle, first, count):
    fields(entries[particle], f"projection {particle}", row=8, generation=17, tick=tick,
           emitter=EMITTER, particle=particle, firstQuad=first, quadCount=count)


def inside(x, y):
    return CLIP[0] <= x < CLIP[2] and CLIP[1] <= y < CLIP[3]


def raw_particle(p):
    x, y = 664 + p["x"], 242 + p["y"]
    r = p["width"] / 2
    edges = (x - r, y - r, x + r, y + r)
    x0, y0, x1, y1 = [math.ceil(edge - .5) for edge in edges]
    x0, y0 = max(x0, CLIP[0]), max(y0, CLIP[1])
    x1, y1 = min(x1, CLIP[2]), min(y1, CLIP[3])
    if x0 < x1 and y0 < y1:
        return Quad(8, v.BLADE, 7, x0, y0, x1 - x0, y1 - y0, p["rgba"])
    return None


def raw_projection(view, particles, tick, edited, enabled):
    fields(view, "view", version=tick, submission=tick)
    # A disabled card still draws. Validate its input state separately from
    # the geometry, colors, clips and glyph identities shared with RFFLOW-01.
    rows = view["rows"]
    for i, row in enumerate(rows):
        fields(row, f"UI {i}", enabled=enabled[i // 5], enabledFlag=int(enabled[i // 5]))
    normalized = [dict(r, enabled=True, enabledFlag=1) for r in rows]
    v.check_layout(dict(view, rows=normalized, particles=[]), edited)
    static = list(v.layers(view["glyphs"], edited, False))
    before = next(i for i, q in enumerate(static) if q.row == 9)
    expected = static[:before]
    mapping = view["particles"]
    require(type(mapping) is list and len(mapping) == len(particles), "raw projection count")
    area = 0
    for i, p in enumerate(particles):
        q = raw_particle(p)
        check_map(mapping, tick, i, len(expected), int(q is not None))
        if q:
            expected.append(q)
            area += q.width * q.height
    expected.extend(static[before:])
    require(len(view["quads"]) == len(expected), "raw command count")
    for i, q in enumerate(expected):
        fields(view["quads"][i], f"raw quad {i}", **q._asdict())
    return area


def label(item, index, enabled):
    row, x = (4, 236) if index == 0 else (9, 696)
    rgb = 0xffedc5ff if enabled else 0xb7bfd0ff
    fields(item, f"label {index}", row=row, text=v.CARDS[index].label, x=x, y=261,
           width=36, height=18, rgba=rgb)
    mask = base64.b64decode(item["coverage"], validate=True)
    require(v.digest(mask) == MASKS[index], f"label {index}: wrong A8 coverage")
    ink, commands = set(), []
    for j in range(18):
        left = x
        for alpha, group in groupby(mask[j * 36:(j + 1) * 36]):
            w = len(bytes(group))
            if alpha:
                commands.append(Quad(row, 0, 0, left, 261 + j, w, 1, (rgb & 0xffffff00) | alpha))
                ink.update((i, 261 + j) for i in range(left, left + w))
            left += w
    return ink, commands


def stars(p, protected):
    # Equal positive scales, fixed by the independently checked slot transform.
    cx, cy = math.floor(664 + p["x"]), math.floor(242 + p["y"])
    radius = math.ceil(min(p["width"], p["height"]) / 2)
    clipped = masked = 0
    commands = []
    for y in range(cy - radius, cy + radius + 1):
        for x in range(cx - radius, cx + radius + 1):
            d = max(abs(x - cx), abs(y - cy))
            if x != cx and y != cy and (radius < 2 or d > 1):
                continue
            if not inside(x, y):
                clipped += 1
            elif (x, y) in protected:
                masked += 1
            else:
                rgb = 0xfffff000 if d == 0 else 0xffe28a00 if d == 1 else 0xffb63200
                commands.append(Quad(8, 0, 0, x, y, 1, 1, rgb | (p["rgba"] & 255)))
    return commands, clipped, masked


def decorations(edited):
    """Reconstruct both opaque button bases and the faceted one-texel jewels."""
    for i, (x, y, width, height) in enumerate(BUTTONS):
        yield Quad(5 * i, 0, 0, x, y, width, height, v.CARDS[i].color)
        alpha = 128 if i and edited else 255
        cx = x + width // 2 - 20

        def solid(left, top, w, h, color):
            opacity = ((color & 255) * alpha + 127) // 255
            return Quad(v.NONE, 0, 0, left, top, w, h, (color & 0xffffff00) | opacity)

        for j in range(12):
            r, top = 2 * min(j + 1, 12 - j), 258 + 2 * j
            yield Quad(5 * i + 1, v.BLADE, 7, cx - r, top, 2 * r, 2, 0xffffff00 | alpha)
            yield solid(cx - r, top, r, 2, 0xffb787ab if j < 6 else 0x742643bb)
            yield solid(cx, top, r, 2, 0xcb468dbc if j < 6 else 0x452956ca)
            yield solid(cx - r - 1, top, 1, 2, 0xffdbadff)
            yield solid(cx + r, top, 1, 2, 0xe4767dff)
        yield solid(cx - 6, 265, 6, 2, 0xfff3dfff)
        yield solid(cx - 4, 263, 2, 6, 0xfff3dfff)


def presentation(render, tick, edited, enabled, second=False):
    quads, mapping, labels = render["quads"], render["stars"], render["labels"]
    particles = render["right"]["particles"]
    require(len(mapping) == len(particles) and len(labels) == 2, "wrong star or label count")
    lettering = [label(item, i, enabled[i]) for i, item in enumerate(labels)]
    protected = {(x + dx, y + dy) for ink, _ in lettering for x, y in ink
                 for dx in (-1, 0, 1) for dy in (-1, 0, 1)}
    # The scenery precedes both opaque button bases. The independent VIEWS
    # checker handles the magnified copy appended after the primary view.
    start = next((i for i, q in enumerate(quads) if q["row"] != v.NONE), None)
    require(start is not None, "missing button layer")
    expected = list(decorations(edited))
    lit = set()
    counts = []
    clipped = masked = 0
    for i, particle in enumerate(particles):
        commands, outside, under_text = stars(particle, protected)
        check_map(mapping, tick, i, start + len(expected), len(commands))
        counts.append(len(commands))
        clipped += outside
        masked += under_text
        lit.update(q.y * v.WIDTH + q.x for q in commands)
        expected.extend(commands)
    for item, (_, commands) in zip(labels, lettering):
        fields(item, "caption", firstQuad=start + len(expected), quadCount=len(commands))
        expected.extend(commands)
    end = start + len(expected)
    require(end == (render["viewport"]["original"] if second else len(quads)), "primary view layer count")
    for i, q in enumerate(expected, start):
        fields(quads[i], f"display quad {i}", **q._asdict())
    return (v.Reference(expected), lit,
            dict(starQuads=counts, projectedParticles=sum(bool(n) for n in counts),
                 pixels=len(lit), clippedSamples=clipped, protectedSamples=masked,
                 glyphPixels=[len(ink) for ink, _ in lettering]))


def button_pixels(image):
    require(len(image) == len(v.CLEAR), "expected 960x540 RGBA8")
    result = bytearray(v.CLEAR)
    for x, y, w, h in BUTTONS:
        for line in range(y, y + h):
            begin = (line * v.WIDTH + x) * 4
            result[begin:begin + 4 * w] = image[begin:begin + 4 * w]
    return result


@lru_cache(maxsize=2048)
def channel_table(src, alpha):
    """Map one destination byte to its exact straight-alpha UNORM blend."""
    return bytes((src * alpha + dst * (255 - alpha) + 127) // 255 for dst in range(256))


def full_screen(commands):
    """Replay the entire submitted order, including the scenery and any second viewport."""
    target = bytearray(v.CLEAR)
    fields_expected = set(Quad._fields)
    stride = 4 * v.WIDTH
    for i, q in enumerate(commands):
        if (type(q) is not dict or q.keys() != fields_expected or
                any(type(value) is not int for value in q.values())):
            raise ValueError(f"screen quad {i}: expected integer fields")
        x, y, w, h = q["x"], q["y"], q["width"], q["height"]
        if not (0 <= x < x + w <= v.WIDTH and 0 <= y < y + h <= v.HEIGHT):
            raise ValueError(f"screen quad {i}: rectangle outside the target")
        texel = v.TEXELS.get((q["guid"], q["slice"]))
        if texel is None or not 0 <= q["rgba"] <= 0xffffffff or not 0 <= q["row"] <= v.NONE:
            raise ValueError(f"screen quad {i}: invalid brush, color or row")
        tint = q["rgba"].to_bytes(4, "big")
        source = bytes((s * t + 127) // 255 for s, t in zip(texel, tint))
        alpha = source[3]
        start = y * stride + 4 * x
        ends = range(start, start + h * stride, stride)
        if alpha == 255:
            band = source * w
            for dest in ends:
                target[dest:dest + 4 * w] = band
        elif alpha:
            # The clear is opaque. Source-over preserves its alpha exactly.
            for channel in range(3):
                table = channel_table(source[channel], alpha)
                for dest in ends:
                    indices = slice(dest + channel, dest + 4 * w, 4)
                    target[indices] = target[indices].translate(table)
    return target


def check_screens(root, frames, reports):
    # Run after the independent effect and button checks. Never derive the
    # identity or expected business outcome of a frame from a matching image.
    checked = 0
    for frame in frames:
        name, render = frame["name"], frame["render"]
        try:
            expected = full_screen(render["quads"])
            if name == "short":
                continue
            actual = (root / (name + ".rgba")).read_bytes()
            fields(render, "screen", sha256=v.digest(actual))
            v.exact(expected, actual, "full screen")
            reports[name]["screenSha256"] = v.digest(expected)
            checked += 1
        except (OSError, TypeError, ValueError, KeyError, IndexError) as exc:
            raise ValueError(f"{name}: {exc}") from exc
    require(checked == len(NAMES) - 1, "wrong number of full readbacks")
    return checked


def readback(root, render, name, expected):
    short = name == "short"
    quads = render["quads"]
    batches = sum(1 for _ in groupby(quads, key=lambda q: (q["guid"], q["slice"])))
    fields(render["receipt"], "receipt", status=3 if short else 0, readback=0 if short else 1,
           submitted=1, presented=1, records=len(quads), drawCalls=batches)
    fields(render, "buffer", capacity=len(v.CLEAR) - int(short))
    path = root / (name + ".rgba")
    if short:
        fields(render, "missing readback", file=None, sha256=None)
        require(not path.exists(), "short readback cannot supply pixels")
        return None, None
    raw = path.read_bytes()
    fields(render, "readback", file=path.name, sha256=v.digest(raw))
    image = button_pixels(raw)
    return image, dict(**expected.compare(image), buttonSha256=v.digest(image), originalSha256=render["sha256"])


def timeline(frame, index, frequency, origin, previous_end):
    name = NAMES[index]
    source = "sample" if name in REUSE else name
    target = AGE.get(source, 0)
    fields(frame, "step", name=name, elapsedUs=DELTA.get(name, 0), targetUs=target)
    render = frame["render"]
    times = [frame["waitStartQpc"], frame["qpc"], render["beginQpc"], render["receipt"]["beginQpc"],
             render["receipt"]["endQpc"], render["endQpc"]]
    require(all(type(t) is int and t > 0 for t in times) and times == sorted(times)
            and times[0] >= previous_end, "nonmonotone capture ticks")
    if name == "birth":
        origin = frame["originQpc"]
        require(type(origin) is int and 0 < previous_end <= origin <= times[0], "invalid birth clock")
    fields(frame, "clock", originQpc=origin)
    if origin:
        require((frame["qpc"] - origin) * 1_000_000 >= target * frequency,
                "capture predates its wall clock target")
    return origin, times[-1]


def frame_result(root, frame, name, tick):
    render = frame["render"]
    edited = name not in ("initial", "held")
    awarded = name in AGE or name in REUSE
    disabled = name in ("disabled-ready", "disabled")
    enabled = (not disabled, not disabled and not awarded and name not in ("denied-pending", "pending"))
    particles = snapshots(render, name, tick)
    fields(frame, "liveness", live=len(particles), claimed=awarded)
    fields(frame["game"], "business", grants=int(awarded), bursts=int(awarded))
    raw_area = raw_projection(render["view"], particles, tick, edited, enabled)
    reference, lit, report = presentation(render, tick, edited, enabled, name == "second")
    image, actual = readback(root, render, name, reference)
    report.update(tick=tick, clockUs=render["right"]["report"]["clockUs"], live=len(particles),
                  accepted=render["right"]["states"][0]["accepted"], rawSamples=raw_area,
                  reachedUs=frame["targetUs"], buttons=actual)
    return report, image, lit


def appearance(images, lights):
    # Late unawarded, denied and disabled controls may use a different ink.
    # Contrast against the expired image of the *same* successful transaction.
    baseline = images["expired"]
    v.exact(images["boundary"], baseline, "stars at lifetime boundary")
    v.exact(images["birth"], images["duplicate"], "duplicate reply changed buttons")
    for name in ("second", "retry"):
        v.exact(images["sample"], images[name], f"{name} changed source buttons")
    for name in ("birth", "duplicate", "sample", "second", "retry", "fade"):
        changed = set(v.differences(images[name], baseline))
        mismatch = changed ^ lights[name]
        if mismatch:
            raise ValueError(f"{name} wrong visible star coverage at {v.point(min(mismatch))}")
        require(changed, f"{name}: no visible stars")
    return {name: len(lights[name]) for name in ("birth", "sample", "fade", "boundary", "expired")}


def check(root, document):
    fields(document, "record", schema=1, width=v.WIDTH, height=v.HEIGHT)
    frequency = document["frequency"]
    require(type(frequency) is int and frequency > 0, "invalid QPC frequency")
    frames = document["frames"]
    require(type(frames) is list and len(frames) == len(NAMES), "incomplete frame schedule")
    reports, images, lights = {}, {}, {}
    tick = origin = end = 0
    for i, (frame, name) in enumerate(zip(frames, NAMES)):
        try:
            origin, end = timeline(frame, i, frequency, origin, end)
            tick += name not in REUSE
            reports[name], image, lights[name] = frame_result(root, frame, name, tick)
            if image is not None and (name in AGE or name in REUSE):
                images[name] = image
            if origin:
                reports[name]["wallUs"] = (frame["qpc"] - origin) * 1_000_000 // frequency
        except (ValueError, TypeError, OSError, KeyError, IndexError, OverflowError) as exc:
            raise ValueError(f"{name}: {exc}") from exc
    screens = check_screens(root, frames, reports)
    return dict(task="RFFLOW-02-STARS", passed=True, frames=reports, primaryButtonRects=list(BUTTONS),
                scope="Both effect players, independent button projections and exact full-screen RGBA replay.",
                fullReadbacks=screens, comparedBytes=screens * len(v.CLEAR),
                accepted=sum(f["accepted"] for f in reports.values()), simulationTicks=tick,
                actualChangedPixels=appearance(images, lights), frequency=frequency)


def verify(record: Path) -> dict:
    root = Path(record) / "exercise/evidence"
    try:
        raw = (root / "interaction.json").read_bytes()
        data = json.loads(raw, object_pairs_hook=v.unique, parse_constant=v.invalid)
        return dict(check(root, data), interactionSha256=v.digest(raw))
    except (TypeError, OSError, KeyError, IndexError, OverflowError) as exc:
        raise ValueError(f"invalid exercise record: {exc}") from exc


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = v.output_folder(args.record, args.out)
    try:
        summary = verify(args.record)
    except ValueError as exc:
        (out / "failure.json").write_text(json.dumps({"firstDifference": str(exc)}) + "\n", encoding="utf-8")
        parser.error(str(exc))
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
