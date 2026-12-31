"""RFFLOW-02. Check one logical submission across four device presentations.

No game DLLs or graphics device are loaded here. The run manifest separately
pins the producer and its native redraw path. This oracle checks the receipts,
submitted commands and actual RGBA8 results, including the missing readback.
"""
import argparse
import importlib.util
from itertools import groupby
import json
from pathlib import Path

# The driver may load this module by path, without altering sys.path.
_spec = importlib.util.spec_from_file_location("view_reference", Path(__file__).with_name("visual.py"))
visual = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(visual)


NAMES = ("sample", "second", "short", "retry")
WIDTH, HEIGHT = 960, 540
SIZE = WIDTH * HEIGHT * 4
SOURCE = visual.rect(636, 212, 128, 112)
TARGET = visual.rect(8, 8, 256, 224)
BACK = dict(TARGET, guid=0, slice=0, rgba=255, row=0xffffffff)
BRUSH = (0xc300000000000012, 7)
QUAD_KEYS = set(visual.Quad._fields)


def require(ok, label):
    if not ok:
        raise ValueError(label)


def equal(got, expected, label):
    # JSON tokens distinguish false, 0 and 0.0 even in nested arrays.
    def encode(obj):
        return json.dumps(obj, sort_keys=True, allow_nan=False, separators=(",", ":"))
    require(encode(got) == encode(expected), label)


def positive(obj, fields, label):
    for key in fields.split():
        n = obj[key]
        require(type(n) is int and 0 < n < 2**64, f"{label}.{key}")


def projection(commands):
    """Clip the original half-open rectangles before doubling their extents."""
    require(type(commands) is list and 0 < len(commands) < 65536, "primary command count")
    rows, overlay, region = [], [], []
    for i, q in enumerate(commands):
        require(type(q) is dict and q.keys() == QUAD_KEYS and
                all(type(n) is int and n >= 0 for n in q.values()) and
                q["row"] <= 0xffffffff and q["rgba"] <= 0xffffffff and
                (q["guid"], q["slice"]) in ((0, 0), BRUSH), f"primary quad {i}")
        x, y = q["x"], q["y"]
        u, v = x + q["width"], y + q["height"]
        require(x < u <= WIDTH and y < v <= HEIGHT, f"primary bounds {i}")
        x, y = max(x, 636), max(y, 212)
        w, h = min(u, 764) - x, min(v, 324) - y
        if w <= 0 or h <= 0:
            continue
        rows.append(i)
        region.append(visual.Quad(**dict(q, x=x, y=y, width=w, height=h)))
        overlay.append(dict(q, x=8 + 2 * (x - 636), y=8 + 2 * (y - 212), width=2 * w, height=2 * h))
    require(rows and len(commands) + 1 + len(rows) <= 65536, "projection count")
    viewport = dict(source=SOURCE, target=TARGET, scale=2, background=255, rows=rows,
                    original=len(commands), projected=len(rows))
    return viewport, [*commands, BACK, *overlay], region


def compare_pixels(region, original, second):
    # Reuse the fixed independent red-slice / white-brush RGBA8 compositor.
    # Its per-channel intervals only relax fractional blending, never copies.
    reference = visual.Reference(region)
    expected = bytearray(original)
    for y in range(112):
        line = bytearray()
        for x in range(128):
            i = (212 + y) * WIDTH + 636 + x
            color = original[4*i:4*i+4]
            low, high = reference.limits(i)
            require(all(a <= b <= c for a, b, c in zip(low, color, high)),
                    f"source pixel ({636+x}, {212+y}) disagrees with primary commands")
            line.extend(color * 2)
        for row in (8 + 2*y, 9 + 2*y):
            start = 4 * (row * WIDTH + 8)
            expected[start:start + len(line)] = line
    require(expected != original, "second view cannot be an unchanged primary image")
    require(expected == second, "second view differs from exact 2x crop or changed outside the target")


def batches(commands):
    return sum(1 for _ in groupby(commands, key=lambda q: (q["guid"], q["slice"])))


def read_image(folder, name, render):
    path = folder / f"{name}.rgba"
    require(not path.is_symlink(), f"{name}: linked readback")
    if name == "short":
        require(not path.exists() and render["file"] is None and render["sha256"] is None,
                "short: failed readback has an image")
        return None
    require(render["file"] == path.name and path.is_file() and path.stat().st_size == SIZE,
            f"{name}: missing, wrong or truncated image")
    pixels = path.read_bytes()
    require(len(pixels) == SIZE and visual.digest(pixels) == render["sha256"], f"{name}: RGBA digest")
    return pixels


def check_links(frame, viewport):
    render = frame["render"]
    game, view = frame["game"], render["view"]
    visual.fields(game, "game", requests=1, grants=1, bursts=1)
    positive(game, "world scene", "game")
    require(game["left"]["instance"] != game["right"]["instance"], "shared card")
    for binding, side, row, button in zip(view["bindings"], ("left", "right"), (1, 6), ("16", "17"), strict=True):
        card = game[side]
        positive(card, "instance componentInstance", side)
        visual.fields(binding, "binding", instance=card["instance"], row=row, button=button, localId=button+"1")
        visual.fields(card, "card", placements=[button, "4"])
        visual.fields(binding["address"], "origin", placements=card["placements"], node=card["node"],
                      component=card["component"], typeGuid=card["typeGuid"],
                      field=card["field"], stableId=card["fieldId"])
    visual.fields(render["left"]["report"], "idle", live=0, generation=16, tick=19, clockUs=126000)
    effect = render["right"]
    visual.fields(effect["report"], "sparks", live=12, generation=17, tick=19, clockUs=126000)
    stars = render["stars"]
    require(len(stars) == len(effect["particles"]) == len(view["particles"]) == 12, "missing particle links")
    indices = set(viewport["rows"])
    visible = 0
    for i, (star, trace, particle) in enumerate(zip(stars, view["particles"], effect["particles"])):
        for entry in (star, trace):
            visual.fields(entry, "particle", row=8, particle=i, generation=effect["report"]["generation"],
                          tick=19, emitter=particle["localId"])
        start, count = star["firstQuad"], star["quadCount"]
        require(type(start) is int and type(count) is int and
                0 <= start <= start + count <= viewport["original"], "bad particle span")
        for j in range(start, start + count):
            visual.fields(render["quads"][j], "star cell", row=8, width=1, height=1)
            require(j in indices, "missing projected star")
            visible += 1
    require(visible and any(render["quads"][i]["guid"] == BRUSH[0] for i in indices),
            "crop lacks visible stars or crystal")
    return visible


def inspect_capture(folder, document):
    visual.fields(document, "capture", schema=1, width=WIDTH, height=HEIGHT)
    positive(document, "frequency pid", "capture")
    frames = document["frames"]
    names = [f["name"] for f in frames]
    require(len(set(names)) == len(names) == 25 and
            names[17:23] == ["duplicate", *NAMES, "fade"], "incorrect replay order")
    require(len(document["inputs"]) == 14 and len(document["events"]) == 10, "extra input or event")
    for serial, message in ((13, 513), (14, 514)):
        visual.fields(document["inputs"][serial-1], "last click", serial=serial, message=message,
                      injected=1, key=0, x=704, y=262)
    for event, frame in zip(document["events"][-2:], frames[16:18]):
        birth = frame["name"] == "birth"
        visual.fields(event, "last reply", frame=frame["name"], request=2, kind="response",
                      reason="" if birth else "duplicate", accepted=True, applied=birth)
        require(frame["originQpc"] <= event["qpc"] <= frame["qpc"], "response outside action")
    base = frames[18]
    render = base["render"]
    viewport, projected, region = projection(render["quads"])
    cells = check_links(base, viewport)
    previous = frames[17]["render"]
    visual.fields(previous["view"], "before", version=18, submission=18)
    origin = base["originQpc"]
    require(type(origin) is int and 0 < origin <= previous["beginQpc"], "simulation origin")
    stable = {k: base[k] for k in ("game", "revision", "hashes", "mode", "hover", "pressed", "feedback")}
    retained = {k: render[k] for k in ("view", "left", "right", "labels", "stars")}
    identity = {k: render["receipt"][k] for k in ("device", "epoch", "vendor", "adapter", "texture")}
    for boundary in (frames[17], frames[22]):
        visual.fields(boundary["render"]["receipt"], boundary["name"], **identity)
        visual.fields(boundary, "input boundary", inputCount=14, eventCount=10, originQpc=origin)
        equal({k: boundary[k] for k in stable}, stable, "game or revision changed across diagnostic views")
    pixels, presentations = {}, []
    for index, name in enumerate(NAMES, 19):
        frame = frames[index - 1]
        r = frame["render"]
        rc = r["receipt"]
        delta = 125000 if name == "sample" else 0
        short = name == "short"
        commands = projected if name == "second" else render["quads"]
        visual.fields(frame, name, inputCount=14, eventCount=10, request=2, pending=False, claimed=True,
                      reads=[], fault=None, live=12, targetUs=125000, elapsedUs=delta, originQpc=origin)
        equal({k: frame[k] for k in stable}, stable, f"{name}: game or revision changed")
        visual.fields(r, name, source="sample", deltaUs=delta, leftEvent=0, rightEvent=0,
                      capacity=SIZE - int(short))
        visual.fields(r["view"], name, version=19, submission=19)
        equal({k: r[k] for k in retained}, retained, f"{name}: retained frame changed")
        equal(r["viewport"], viewport if name == "second" else None, f"{name}: viewport")
        equal(r["quads"], commands, f"{name}: display command mismatch")
        visual.fields(rc, name, frame=index, records=len(commands), drawCalls=batches(commands),
                      submitted=1, presented=1, readback=int(not short), status=3 if short else 0,
                      mount=0, **identity)
        positive(rc, "device epoch completion texture vendor adapter beginQpc endQpc", name)
        positive(frame, "waitStartQpc qpc", name)
        positive(r, "beginQpc endQpc", name)
        require(previous["endQpc"] <= frame["waitStartQpc"] <= frame["qpc"] <= r["beginQpc"] <=
                rc["beginQpc"] < rc["endQpc"] <= r["endQpc"] and
                8 * (frame["qpc"] - origin) >= document["frequency"], f"{name}: capture chronology")
        require(rc["completion"] > previous["receipt"]["completion"], f"{name}: reused GPU completion")
        pixels[name] = read_image(folder, name, r)
        presentations.append(dict(name=name, frame=index, completion=rc["completion"],
                                  records=rc["records"], sha256=r["sha256"]))
        previous = r
    after = frames[22]
    visual.fields(after["render"]["view"], "resume", version=20, submission=20)
    visual.fields(after, "resume", elapsedUs=250000, targetUs=375000)
    require(after["waitStartQpc"] >= previous["endQpc"] and
            after["render"]["receipt"]["completion"] > previous["receipt"]["completion"],
            "resume precedes retry")
    require(pixels["sample"] == pixels["retry"], "redraw did not reproduce the original")
    compare_pixels(region, pixels["sample"], pixels["second"])
    return dict(task="RFFLOW-02-VIEWS", passed=True, submission=19,
                presentations=presentations, projected=len(region),
                projectedStarCells=cells, shortCapacity=SIZE - 1, verifiedPixels=WIDTH * HEIGHT)


def verify(record: Path) -> dict:
    folder = record / "exercise" / "evidence"
    try:
        document = json.loads((folder / "interaction.json").read_bytes(),
                              object_pairs_hook=visual.unique, parse_constant=visual.invalid)
        return inspect_capture(folder, document)
    except (OSError, KeyError, TypeError, IndexError, OverflowError) as error:
        raise ValueError(f"malformed viewport capture: {error}") from error


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", type=Path, required=True)
    print(json.dumps(verify(parser.parse_args().record), sort_keys=True))
