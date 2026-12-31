"""TEST-011-14. Offline Windows RGBA8 oracle for the fixed two-card workload.

Inputs are capture artifacts only. No renderer, live window, pack reader, editor
or game code participates. Reference positions are in target pixels, half-open.
"""
import argparse
import base64
from hashlib import sha256
from itertools import groupby
import json
from pathlib import Path
from typing import NamedTuple


WIDTH, HEIGHT = 960, 540
CLEAR = b"\0\0\0\xff" * (WIDTH * HEIGHT)
NONE = 0xffffffff
PANEL = 0xc300000000000024
BLADE = 0xc300000000000012
# Fixed 2x2 blade PNG (de11064a1fe6...), slice 7 is its top-left texel.
TEXELS = {(0, 0): (255, 255, 255, 255), (BLADE, 7): (255, 0, 0, 255)}
COVER = (676, 254, 8, 8)
COVER_COLOR = 0x405878ff
RIGHT = (668, 246, 24, 24)
POINT = (680, 258)
SCENES = ("normal", "reordered")
LIVE = (("initial", "frame"), ("broken", "reload"), ("repaired", "reload"),
        ("stale", "reload"), ("restored", "reload"), ("occluded", "occlude"),
        ("clear", "frame"), ("applied", "reload"))


class Card(NamedTuple):
    local: int
    x: int
    width: int
    color: int
    label: str
    glyph_hash: str


# Independent same-machine RFFX-02 Windows reference, Microsoft YaHei UI
# 24 px / 400, zh-CN. Frozen before this application rendered its first frame.
CARDS = (
    Card(16, 180, 120, 0x183453ff, "左卡", "b704b3331fbc7790f6c03ea89d3dba1c4a5bb43dc510f6c81ef16ce56a1f6d19"),
    Card(17, 660, 80, 0x203048ff, "右卡", "2e99548544dbed63ad32f9066da3653772f0f6c59bb0f4445a9095a78f090504"),
)


class Quad(NamedTuple):
    row: int
    guid: int
    slice: int
    x: int
    y: int
    width: int
    height: int
    rgba: int


def require(ok, label):
    if not ok:
        raise ValueError(label)


def fields(row, label, /, **expected):
    require(type(row) is dict, f"{label}: expected object")
    for key, wanted in expected.items():
        value = row[key]
        if type(wanted) is dict:
            fields(value, f"{label}.{key}", **wanted)
        elif type(value) is not type(wanted) or value != wanted:
            raise ValueError(f"{label}.{key}: expected {wanted!r}, got {value!r}")


def digest(data):
    return sha256(data).hexdigest()


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON field")
    return result


def invalid(value):
    raise ValueError(f"invalid JSON number {value}")


def rect(x, y, w, h):
    return dict(x=x, y=y, width=w, height=h)


def check_layout(view, edited):
    rows, origins = view["rows"], view["origins"]
    require(len(rows) == len(origins) == 10, "expected five layout rows per card")
    for index, card in enumerate(CARDS):
        base, x, width = index * 5, card.x, card.width
        outer = rect(x, 238, width, 64)
        inner = rect(x + 4, 242, min(80, width - 4), 52)
        # Parent rows, absolute transforms, local bounds and inherited clips
        # are separate checks. A moved row with an unchanged image must fail.
        rules = (
            ("Button", NONE, x, 238, width, 64, outer, card.color, ""),
            ("Image", base, x + 8, 246, 24, 24, outer, 0xffffffff, "/children/0"),
            ("Panel", base, x + 4, 242, 80, 52, inner, 0xffffffff, "/children/1"),
            ("EffectSlot", base + 2, x + 4, 242, 80, 56, inner, 0xffffffff, "/children/1/children/0"),
            ("Text", base, x + 20, 248, 60, 44, outer, 0xffc434ff, "/children/2"),
        )
        for i, (kind, parent, left, top, w, h, clip, color, path) in enumerate(rules):
            row = rows[base + i]
            local = card.local * 10 + i if i else card.local
            transform = dict(m00=1, m01=0, m02=left, m10=0, m11=1, m12=top)
            fields(row, f"row {local}", rootGuid=PANEL, localId=local, kind=kind, parent=parent,
                   transform=transform, bounds=rect(0, 0, w, h), clip=clip, blend="Alpha",
                   enabled=True, enabledFlag=1, input="Pass" if i else "Receive", action=0 if i else 1,
                   color=color, payload=local if i in (1, 3) else 0,
                   opacity=0.5 if edited and local == 171 else 1)
            fields(origins[base + i], f"origin {local}", localId=local, path=f"/children/{index}{path}",
                   action=None if i else "claim", text=card.label if i == 4 else "")
            if kind == "Text":
                fields(row, f"label {local}", fontSize=24, weight=400, lines=1, textWidth=48)
                require(0 < row["baseline"] < row["textHeight"] <= h, f"label {local}: invalid metrics")
    fields(view, "view", particles=[])


def strokes(mask, card, row):
    """Read A8 coverage, not the submitted run list or the rendered colors."""
    x, y, w, h = card.x + 20, 248, 60, 44
    fields(mask, f"glyph {card.label}", row=row, x=x, y=y, width=w, height=h)
    coverage = base64.b64decode(mask["coverage"], validate=True)
    require(len(coverage) == w * h and digest(coverage) == card.glyph_hash,
            f"{card.label}: A8 does not match the frozen DirectWrite profile")
    for line in range(h):
        left = x
        for alpha, group in groupby(coverage[line * w:(line + 1) * w]):
            width = len(bytes(group))
            if alpha:
                yield Quad(row, 0, 0, left, y + line, width, 1, 0xffc43400 | alpha)
            left += width


def layers(masks, edited, covered):
    require(type(masks) is list and len(masks) == 2, "one glyph mask per card required")
    for i, card in enumerate(CARDS):
        base = i * 5
        yield Quad(base, 0, 0, card.x, 238, card.width, 64, card.color)
        tint = 0xffffff80 if edited and card.local == 17 else 0xffffffff
        yield Quad(base + 1, BLADE, 7, card.x + 8, 246, 24, 24, tint)
        yield from strokes(masks[i], card, base + 4)
    if covered:
        yield Quad(NONE, 0, 0, *COVER, COVER_COLOR)


def check_batch(view, expected, receipt):
    commands = view["quads"]
    require(len(commands) == len(expected), "wrong number of submitted quads")
    for i, (command, quad) in enumerate(zip(commands, expected)):
        fields(command, f"quad {i}", **quad._asdict())
    # Only adjacent equal brushes may merge. Reordering across a text layer
    # changes the overlap even when it would reduce the number of calls.
    batches = [len(list(items)) for _, items in groupby(expected, key=lambda q: (q.guid, q.slice))]
    fields(receipt, "receipt", records=len(expected), drawCalls=len(batches),
           submitted=1, readback=1, presented=1, status=0)
    return batches


def pixels(box):
    x, y, w, h = box
    for line in range(y, y + h):
        start = line * WIDTH + x
        yield from range(start, start + w)


def pixel(image, index):
    return image[index * 4:index * 4 + 4]


def point(index):
    return index % WIDTH, index // WIDTH


def differences(a, b):
    require(len(a) == len(b) == len(CLEAR), "expected tightly packed 960x540 RGBA8")
    stride = WIDTH * 4
    for start in range(0, len(a), stride):
        if a[start:start + stride] != b[start:start + stride]:
            for i in range(start, start + stride, 4):
                if a[i:i + 4] != b[i:i + 4]:
                    yield i // 4


def mix(src, dst, alpha, expansion=0):
    result = bytearray(4)
    for i in range(3):
        value = (alpha * src[i] + (255 - alpha) * dst[i] + 127) // 255
        result[i] = min(255, max(0, value + expansion))
    result[3] = 255
    return bytes(result)


class Reference:
    """Straight alpha over an opaque target. Track bounds only at fractional coverage."""

    def __init__(self, quads):
        self.image = bytearray(CLEAR)
        self.bounds = {}
        self.foreground = {}
        for quad in quads:
            tint = quad.rgba.to_bytes(4, "big")
            texel = TEXELS[quad.guid, quad.slice]
            source = bytes((a * b + 127) // 255 for a, b in zip(texel, tint))
            alpha = source[3]
            for index in pixels(quad[3:7]):
                if quad.row == 9:
                    self.foreground[index] = alpha
                if alpha == 255:
                    self.bounds.pop(index, None)
                    value = source
                elif alpha:
                    old = pixel(self.image, index)
                    low, high = self.bounds.get(index, (old, old))
                    self.bounds[index] = (mix(source, low, alpha, -1), mix(source, high, alpha, 1))
                    value = mix(source, old, alpha)
                else:
                    continue
                self.image[4 * index:4 * index + 4] = value

    def limits(self, index):
        exact = pixel(self.image, index)
        return self.bounds.get(index, (exact, exact))

    def compare(self, actual):
        count = peak = 0
        for index in differences(actual, self.image):
            count += 1
            low, high = self.limits(index)
            sample = pixel(actual, index)
            wanted = pixel(self.image, index)
            for channel, value in enumerate(sample):
                peak = max(peak, abs(value - wanted[channel]))
                if not low[channel] <= value <= high[channel]:
                    raise ValueError(f"pixel {point(index)} expected {list(wanted)}, "
                                     f"bounds {list(low)}..{list(high)}, got {list(sample)}")
        return dict(cpuSha256=digest(self.image), quantizedPixels=count, maxChannelError=peak)


def exact(a, b, label):
    index = next(differences(a, b), None)
    if index is not None:
        raise ValueError(f"{label}: first change at {point(index)} from "
                         f"{list(pixel(a, index))} to {list(pixel(b, index))}")


def contrast(before, after, reference_a, reference_b, covered=False):
    box = COVER if covered else RIGHT
    region = set(pixels(box))
    # Fully opaque ink hides the sword. Antialiased ink can reduce a visible
    # difference below one quantization unit. Derive compulsory changes from
    # non-overlapping channel intervals, independently of the observed diff.
    hidden = set() if covered else {i for i in region if reference_a.foreground.get(i) == 255}
    partial = set() if covered else region.intersection(reference_a.foreground) - hidden
    allowed = region - hidden
    required = set()
    for i in allowed:
        a_min, a_max = reference_a.limits(i)
        b_min, b_max = reference_b.limits(i)
        if any(a_min[c] > b_max[c] or b_min[c] > a_max[c] for c in range(3)):
            required.add(i)
    changed = set(differences(before, after))
    outside = changed - allowed
    missing = required - changed
    if outside:
        raise ValueError(f"changed outside visible region at {point(min(outside))}")
    if missing:
        raise ValueError(f"missing expected change at {point(min(missing))}")
    pick = POINT[1] * WIDTH + POINT[0]
    require(pick in required and pick in changed, f"no definite selection change at {POINT}")
    if not covered:
        require(hidden and partial and changed.intersection(partial), "missing sword and glyph overlap")
    first = min(changed)
    return dict(rect=list(box), first=list(point(first)), changedPixels=len(changed), outsideChanges=0,
                required=len(required), allowed=len(allowed), opaqueInk=len(hidden), partialInk=len(partial),
                selected=dict(x=POINT[0], y=POINT[1], before=list(pixel(before, pick)), after=list(pixel(after, pick))))


def check_receipt(frame, sequence, pack, previous):
    receipt = frame["receipt"]
    fields(frame["view"], "view", version=sequence, submission=sequence)
    fields(receipt, "receipt", frame=sequence)
    for name in ("device", "epoch", "completion", "texture", "vendor", "adapter", "beginQpc", "endQpc"):
        require(type(receipt[name]) is int and receipt[name] > 0, f"invalid {name}")
    mount = receipt["mount"]
    require(type(mount) is int and (mount > 0 if pack else mount == 0), "unexpected mount")
    require(receipt["beginQpc"] <= receipt["endQpc"], "reversed capture timing")
    if previous:
        fields(frame, "process", session=previous["session"], pid=previous["pid"])
        old = previous["receipt"]
        require(receipt["beginQpc"] >= old["endQpc"] and receipt["completion"] > old["completion"],
                "reused or reordered GPU receipt")
        for key in ("device", "epoch", "vendor", "adapter"):
            require(receipt[key] == old[key], f"unexpected change in {key}")


def check_frame(frame, image, name, action, sequence, role, previous):
    pack = role == "pack"
    edited = role != "live" or name == "applied"
    covered = name == "occluded"
    fields(frame, "capture", schema=1, mode="pack" if pack else "source", sequence=sequence,
           name=name, action=action, file=name + ".rgba", width=WIDTH, height=HEIGHT,
           sha256=digest(image))
    require(len(image) == len(CLEAR), "wrong RGBA8 byte count")
    if name in ("broken", "stale"):
        require(type(frame["fault"]) is dict and frame["fault"]["code"], "missing rejection")
    else:
        require(frame["fault"] is None, "unexpected load rejection")
    if pack:
        require(frame["reads"] == [] and frame["hashes"] == {}, "unexpected source dependency")
    fields(frame["game"], "game", requests=0, grants=0, bursts=0,
           left=dict(opacity=1), right=dict(opacity=0.5 if edited else 1))
    check_receipt(frame, sequence, pack, previous)
    view = frame["view"]
    check_layout(view, edited)
    fields(view["pick"], "selection", x=POINT[0], y=POINT[1], occluded=covered)
    require((view["pick"]["address"] is None) == covered, "selection contradicts occlusion")
    expected = list(layers(view["glyphs"], edited, covered))
    batches = check_batch(view, expected, frame["receipt"])
    reference = Reference(expected)
    report = reference.compare(image)
    report.update(rgbaSha256=digest(image), records=len(expected), batchSizes=batches,
                  frame=sequence, version=view["version"], submission=view["submission"],
                  completion=frame["receipt"]["completion"])
    return reference, report


def process(root, role):
    folder = root / "evidence" if role == "live" else root / role / "evidence"
    commands = LIVE if role == "live" else LIVE[:1]
    inventory = {name + ext for name, _ in commands for ext in (".json", ".rgba")}
    frames = {}
    previous = None
    try:
        require({p.name for p in folder.iterdir()} == inventory, "missing or extra evidence file")
        for sequence, (name, action) in enumerate(commands, 1):
            document = (folder / (name + ".json")).read_bytes()
            frame = json.loads(document, object_pairs_hook=unique, parse_constant=invalid)
            image = (folder / (name + ".rgba")).read_bytes()
            reference, report = check_frame(frame, image, name, action, sequence, role, previous)
            report["frameSha256"] = digest(document)
            frames[name] = (image, reference, report)
            previous = frame
    except (OSError, ValueError, KeyError, IndexError, TypeError, OverflowError) as exc:
        raise ValueError(f"{root.name}/{role} frame {len(frames) + 1}: {exc}") from exc
    return frames


def scenario(folder):
    live = process(folder, "live")
    a, reference_a, _ = live["initial"]
    b, reference_b, _ = live["applied"]
    obscured, cover, _ = live["occluded"]
    reports = {name: frame[2] for name, frame in live.items()}
    for name in ("broken", "repaired", "stale", "restored", "clear"):
        exact(a, live[name][0], f"{folder.name}/{name} must restore A")
    for role in ("preview", "restart"):
        other, _, report = process(folder, role)["initial"]
        exact(b, other, f"{folder.name}/{role} must reproduce B")
        reports[role] = report
    left = (180, 238, 120, 64)
    original_left = b"".join(pixel(a, i) for i in pixels(left))
    applied_left = b"".join(pixel(b, i) for i in pixels(left))
    require(original_left == applied_left, f"{folder.name}: left card changed")
    summary = dict(frames=reports, leftSha256=digest(original_left), restored=True,
                   edit=contrast(a, b, reference_a, reference_b),
                   occlusion=contrast(a, obscured, reference_a, cover, covered=True))
    return summary, (a, b, obscured)


def verify(record: Path) -> dict:
    """Read-only. The separate source checker validates project and process identity."""
    root = Path(record)
    normal, first = scenario(root / "normal")
    reordered, second = scenario(root / "reordered")
    for label, a, b in zip(("initial", "applied", "occluded"), first, second):
        exact(a, b, f"scene reorder changed {label}")
    packed, _, delivery = process(root, "pack")["initial"]
    exact(first[1], packed, "source and pack B")
    return dict(task="RFFLOW-01-PIXEL", passed=True, format="RGBA8", width=WIDTH, height=HEIGHT,
                glyphSha256={str(c.local): c.glyph_hash for c in CARDS},
                normal=normal, reordered=reordered, pack=delivery, reorderedIdentical=True,
                packIdentical=True, frameCount=len(normal["frames"]) + len(reordered["frames"]) + 1)


def output_folder(root, out):
    path = out.resolve()
    require(not path.is_relative_to(Path(__file__).resolve().parents[3]) and
            not path.is_relative_to(root.resolve()), "output must be external and separate from the record")
    path.mkdir(parents=True, exist_ok=False)
    return path


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", "--record", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    destination = output_folder(args.root, args.out)
    try:
        result = verify(args.root)
    except ValueError as exc:
        (destination / "failure.json").write_text(json.dumps({"firstDifference": str(exc)}) + "\n", encoding="utf-8")
        parser.error(str(exc))
    (destination / "summary.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
