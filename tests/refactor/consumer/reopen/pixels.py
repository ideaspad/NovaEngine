"""Offline GPU checks for the fixed 960 x 540 F5/F6 exercise.

Use the visible, expired state of each reward as its own background. All
regions use half-open edges. The original recordings are never rewritten.
"""
from hashlib import sha256
import importlib.util
from pathlib import Path
import stat


HERE = Path(__file__).resolve().parent
helper = HERE / "preview_regions.py"
if not helper.is_file():
    helper = HERE.parents[3] / "tools/qa_cli/preview_regions.py"
spec = importlib.util.spec_from_file_location("reopen_regions", helper)
regions = importlib.util.module_from_spec(spec)
spec.loader.exec_module(regions)
W, H = 960, 540
COUNT = W * H * 4
STEPS = """initial held scene released sceneBad sceneFixed prefab prefabBad prefabFixed
label uiBad uiFixed width beforeDown beforeBirth beforeSample beforeEnd vfxBad
oldDown oldBirth oldEnd vfx afterDown afterBirth afterSample afterEnd scoped restored""".split()
# Floor of the published seed-42 centres in acceptance/stars.py at 125 ms.
CENTRES = ((32, 29), (41, 7), (39, 32), (49, 28), (29, 13), (39, 32),
           (30, 27), (37, 32), (43, 32), (52, 21), (44, 31), (52, 19))
LEFT, RIGHT = (183, 140, 297, 230), (643, 140, 757, 230)
FEEDBACK = (250, 407, 690, 443)
COUNTER = (770, 34, 888, 66)
GOLD = bytes.fromhex("ffcd79ff")
BLUE = bytes.fromhex("203048ff")
# Independent NovaGlyphs CPU masks, Microsoft YaHei UI zh-CN 18 px/700.
# Centre the ink box in 40 x 24, blend cream or muted text over the
# opaque button tint. The mask sizes are 36 x 18, 36 x 18 and 36 x 17.
CAPTIONS = {
    ("左卡", False): "ff81d7bd83a5eb3d23f28ca458143cf8702e60e20580243ea120df67015282a5",
    ("左卡", True): "aa64a74e20a3b6017fbb24df5f130124f2b69d9da2f9712eee27366fcd9ffe46",
    ("右卡", False): "6206b3a61f9596f111ae35a6d179c4d1f413c4e3b5702b0569bffb5be0ab9be9",
    ("星尘", False): "f9feec5c7e3398cdfa98804747701af6608adf5ab52dfe9f8c42721270d52a2e",
    ("星尘", True): "47b2cd339720634de163115f38b4b187f2e505b43665969fe7f2cb3495b68b82",
}
# Intersection of the 125 ms spark support with a one-pixel dilation of 星尘.
PROTECTED = {(717, 262), (717, 263), (717, 264), (718, 263), (719, 263)}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def strip(image, box):
    x, y, r, b = box
    return b"".join(image[(j*W+x)*4:(j*W+r)*4] for j in range(y, b))


def diff(name, a, b, x, y):
    offset = (y * W + x) * 4
    return f"{name}: ({x},{y}) {a[offset:offset+4].hex()} -> {b[offset:offset+4].hex()}"


def exact(name, a, b):
    if a != b:
        i = next(j for j, pair in enumerate(zip(a, b)) if pair[0] != pair[1]) // 4
        raise ValueError(diff(name, a, b, i % W, i // W))


def scope(images, before, after, **boxes):
    a, b = images[before], images[after]
    name = f"{before}->{after}"
    report = regions.compare_rgba(a, b, width=W, height=H, regions=boxes, allowed=tuple(boxes))
    if report["firstOutside"]:
        raise ValueError(diff(name, a, b, *report["firstOutside"]))
    require(report["matches"], f"{name}: unchanged {report['missing']}")
    return report["byRegion"]


def blend(bg, ink, alpha):
    return bytes((s*alpha + d*(255-alpha) + 127)//255 for d, s in zip(bg, ink))


def check_opacity(image, cx, left, alpha):
    # A single stroke on each independent layer, clear of stacked highlights.
    fill = bytes.fromhex("11273fff" if left else "281e33ff")
    steel = bytes.fromhex("67deefff" if left else "ffb166ff")
    button = bytes.fromhex("183453ff") if left else BLUE
    for x, y, wanted in ((cx-54, 203, blend(fill, bytes.fromhex("ffedc5ff"), alpha)),
                         (cx-50, 170, blend(fill, steel, alpha)),
                         (cx-33, 268, blend(button, bytes.fromhex("ffdbadff"), alpha))):
        actual = strip(image, (x, y, x+1, y+1))
        require(actual == wanted, f"opacity {alpha} ({x},{y}): {wanted.hex()} != {actual.hex()}")


def shifted(a, b):
    for x, y, r, bottom in ((590, 98, 810, 237), (660, 238, 740, 302), (590, 303, 810, 365)):
        require(strip(a, (x, y, r, bottom)) == strip(b, (x+20, y, r+20, bottom)),
                f"width: content did not shift by 20 px from ({x},{y})")
    for x in (660, 760):
        require(strip(b, (x, 238, x+20, 302)) == BLUE * (20 * 64), "width: missing new button fill")
    for image, end in ((a, 740), (b, 780)):
        for x in (659, end):
            require(strip(image, (x, 238, x+1, 302)) == GOLD * 64, f"width: missing rim at {x}")


def spark(base, actual, name, left, count, sample):
    # Uncovered caption pixels are drawn last with a one-pixel safety margin.
    # The fixed 120px card places the gem at cx-20 and the caption at cx+14.
    cx = 240 if left else 720
    points = CENTRES[:count] if sample else [(40, 20)] * count
    radius, alpha = (3, 191) if sample else (4, 255)
    expected = bytearray(base)
    changed = set()
    for u, v in points:
        for dx in range(-radius, radius+1):
            for dy in range(-radius, radius+1):
                distance = max(abs(dx), abs(dy))
                if dx * dy and distance > 1:
                    continue
                x, y = cx - 56 + u + dx, 242 + v + dy
                if (x, y) in PROTECTED:
                    continue
                i = 4 * (y * W + x)
                ink = ("fffff0ff", "ffe28aff", "ffb632ff")[min(2, distance)]
                expected[i:i+4] = blend(expected[i:i+4], bytes.fromhex(ink), alpha)
                changed.add(i)
    require(changed and base != expected, f"{name}: no visible spark")
    exact(name, expected, actual)
    return sum(base[i:i+4] != expected[i:i+4] for i in changed)


def compare(images):
    i = images
    changes = {}
    # Subsequent frames either match those checked here or are checked over
    # their expired background with the independently projected stars.
    for name, cx, text, claimed in (
            ("initial", 240, "左卡", False), ("oldEnd", 240, "左卡", True),
            ("initial", 700, "右卡", False), ("label", 700, "星尘", False),
            ("width", 720, "星尘", False), ("beforeEnd", 720, "星尘", True)):
        caption = strip(i[name], (cx-6, 258, cx+34, 282))
        require(sha256(caption).hexdigest() == CAPTIONS[text, claimed],
                f"{name}: wrong projected caption {text} at {cx+14},270")
    for before, after in (("scene", "sceneBad"), ("scene", "sceneFixed"),
                          ("prefab", "prefabBad"), ("prefab", "prefabFixed"),
                          ("label", "uiBad"), ("label", "uiFixed"),
                          ("beforeEnd", "vfxBad"), ("width", "vfx"),
                          ("beforeDown", "afterDown"), ("beforeBirth", "afterBirth"),
                          ("beforeEnd", "afterEnd"), ("initial", "restored")):
        exact(f"{before}->{after}", i[before], i[after])
    for before, after, cx, sword, old, new in (
            ("initial", "scene", 700, RIGHT, 255, 128),
            ("scene", "prefab", 240, LEFT, 255, 191),
            ("afterEnd", "scoped", 720, (663, 140, 777, 230), 128, 77)):
        changes[after] = scope(i, before, after, sword=sword, gem=(cx-33, 258, cx-7, 282))
        check_opacity(i[before], cx, cx == 240, old)
        check_opacity(i[after], cx, cx == 240, new)

    changes["label"] = scope(i, "prefab", "label", caption=(695, 259, 734, 281))
    changes["width"] = scope(i, "label", "width", right=(569, 90, 851, 377))
    shifted(i["label"], i["width"])
    for before, after, cx in (("initial", "held", 700), ("scene", "released", 700),
                              ("width", "beforeDown", 720), ("vfxBad", "oldDown", 240)):
        changes[after] = scope(i, before, after, focus=(cx-130, 96, cx+130, 368))
        # Holding shows a four-pixel cream rim, release shows the hover accent.
        x = 180 if cx == 240 else 660
        color = GOLD if after == "released" else bytes.fromhex("ffedc5ff")
        require(strip(i[after], (x-3, 260, x, 280)) == color*60, f"{after}: wrong focus")
    for before, after, x in (("width", "beforeEnd", 660), ("beforeEnd", "oldEnd", 180)):
        changes[after] = scope(i, before, after, counter=COUNTER,
                               button=(x-1, 237, x+121, 303), status=(x+14, 314, x+106, 346))
    lit = {}
    for stem, count in (("before", 12), ("old", 12), ("after", 6)):
        for phase in (("Birth",) if stem == "old" else ("Birth", "Sample")):
            key = stem + phase
            lit[key] = spark(i[stem+"End"], i[key], key, stem == "old", count, phase == "Sample")
    changes["stars"] = scope(i, "beforeSample", "afterSample", spark=(664, 242, 744, 294))
    return dict(changed=changes, visible=lit)


def verify(root, trace):
    """Check complete archived readbacks only. No access to the live project."""
    try:
        frames = trace["frames"]
        require((trace["width"], trace["height"]) == (W, H)
                and [r["name"] for r in frames] == STEPS, "wrong frame sequence or dimensions")
        images, messages = {}, {}
        empty = bytes((FEEDBACK[2]-FEEDBACK[0])*4)
        for row, name in zip(frames, STEPS, strict=True):
            require(row["file"] == name + ".rgba", f"{name}: unexpected path")
            path = Path(root) / row["file"]
            info = path.lstat()
            require(stat.S_ISREG(info.st_mode) and info.st_size == COUNT
                    and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                    f"{name}: expected regular RGBA8")
            with path.open("rb") as stream:
                image = stream.read(COUNT+1)
            require(len(image) == COUNT and sha256(image).hexdigest() == row["sha256"],
                    f"{name}: wrong image bytes or digest")
            require(image[3::4].count(255) == W*H, f"{name}: nonopaque output")
            ink = sha256(strip(image, FEEDBACK)).hexdigest()
            label = (row["feedback"], row["game"]["grants"] > 0)
            require(messages.setdefault(label, ink) == ink, f"{name}: inconsistent feedback")
            masked = bytearray(image)
            for y in range(FEEDBACK[1], FEEDBACK[3]):
                pos = 4 * (y*W + FEEDBACK[0])
                masked[pos:pos+len(empty)] = empty
            images[name] = bytes(masked)
        require(len(set(messages.values())) == len(messages), "replayed feedback")
        return dict(frames=len(images), messages=len(messages), **compare(images))
    except (KeyError, IndexError, OSError, TypeError, AttributeError) as exc:
        raise ValueError(f"invalid reopening evidence: {exc}") from exc
