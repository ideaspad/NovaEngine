"""Offline PLFIRST replay of play.json, trace.json and D3D12 PPMs without a game or SDK.

The oracle uses fixed client sizes and the original p artwork at 1dcaa0d.
Label measurements are counts and bounds of opaque glyph ink at pixel centres,
independent of button backgrounds and the capture script's "expected" strings.
"""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import re
from struct import iter_unpack


SIZES = {"Starfall": (960, 540), "Starport": (432, 720)}
MINT, CORAL, GOLD, GREEN = (83, 229, 219), (255, 122, 69), (255, 209, 107), (140, 252, 159)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate field in play.json")
    return obj


def steps(game, quick):
    """A string requests a frame. A tuple requests a preceding physical click."""
    if game == "Starport":
        return ["ground_en", ("chinese", 108, 612), "ground_zh", ("launch", 324, 612),
                "air_zh", ("english", 108, 612), "air_en", ("land", 324, 612),
                "descending", "landed", ("relaunch", 324, 612), "relaunch"]
    order = ["title", ("launch", 480, 366), ("lane1", 336, 446), "left", ("lane2", 624, 446),
             "right", ("pause", 902, 45), "paused", "frozen", ("resume", 480, 366), "resumed"]
    if not quick:
        for wave in range(3, 9):
            order.extend([(f"lane{wave}", 336 if wave % 2 else 624, 446), f"wave{wave}"])
        order.extend(["collected", "won", ("replay", 480, 366), "replay"])
    return order


def timeline(report, trace):
    frames, inputs = report["frames"], report["inputs"]
    order = steps(report["game"], report["quick"])
    names = [event for event in order if isinstance(event, str)]
    require(isinstance(frames, dict) and set(frames) == set(names), f"expected captures {names}")
    require(isinstance(inputs, list) and len(inputs) == len(order) - len(names), "wrong input count")
    # A later shot may legitimately show the same labels and position. Bind
    # its bytes and observation time to the recorder's original sequence.
    require(trace["pid"] == report["pid"] and trace["size"] == report["size"], "wrong desktop trace")
    actions = [s for s in trace["steps"] if s["action"] in ("capture", "click")]
    require(len(actions) == len(order), "incomplete capture trace")
    clicks = iter(inputs)
    end = 0
    for event, step in zip(order, actions):
        if isinstance(event, str):
            item = frames[event]
            require(item["file"] == event + ".ppm", f"{event} file mismatch")
            action, fields, clock = "capture", ("file", "sha256"), ("observedNs",)
        else:
            item = next(clicks)
            require((item["name"], item["x"], item["y"]) == event, f"expected click {event}")
            action, fields, clock = "click", ("x", "y"), ("downNs", "upNs")
        start, stop = item["atNs"], item["endNs"]
        times = [item[key] for key in clock]
        require(all(type(t) is int for t in (start, *times, stop)) and end <= start < stop
                and start <= times[0] <= times[-1] <= stop, f"bad time at {event}")
        require(step["action"] == action and all(step[k] == item[k] for k in fields)
                and all(step[k] == report["originNs"] + item[k] for k in clock),
                f"desktop trace mismatch at {event}")
        end = stop
    if "paused" in names:
        require(frames["frozen"]["observedNs"] - frames["paused"]["observedNs"] >= 400_000_000,
                "pause interval too short")
    return names


class Frame:
    def __init__(self, folder, item, size):
        self.width, height = size
        header = f"P6\n{self.width} {height}\n255\n".encode("ascii")
        length = len(header) + self.width * height * 3
        with (folder / item["file"]).open("rb") as file:
            raw = file.read(length + 1)
        require(len(raw) == length and raw.startswith(header), f"expected RGB client PPM {size}")
        require(sha256(raw).hexdigest() == item["sha256"], "PPM digest mismatch")
        self.pixels = raw[len(header):]

    def crop(self, left, top, right, bottom):
        return b"".join(self.pixels[(y*self.width+left)*3:(y*self.width+right)*3]
                        for y in range(top, bottom))

    def ink(self, box, color):
        """Return area and inclusive bounding box. Allow 2 levels of RGB rounding."""
        red, green, blue = color
        width = box[2] - box[0]
        hits = [i for i, (r, g, b) in enumerate(iter_unpack("BBB", self.crop(*box)))
                if abs(r-red) <= 2 and abs(g-green) <= 2 and abs(b-blue) <= 2]
        if not hits:
            return 0, None
        xs = [box[0] + i % width for i in hits]
        return len(hits), (min(xs), box[1] + hits[0] // width,
                           max(xs), box[1] + hits[-1] // width)

    def check(self, label, box, color, low, high, bounds=None):
        area, actual = self.ink(box, color)
        located = bounds is None or actual and all(abs(a-b) <= 1 for a, b in zip(actual, bounds))
        require(low <= area <= high and located,
                f"{label} RGB {color}: got {area} pixels at {actual}, expected {low}..{high} at {bounds}")
        return area


def crystals(image, total):
    for i in range(6):
        x = 368 + 38*i
        box = x, 33, x+34, 67
        expected = (95, 135) if i < total else (0, 0)
        image.check(f"crystal {i+1}", box, (0, 255, 218), *expected)
        if i >= total:
            # The unlit texture is translucent over either the dark HUD or
            # the paused sky. An absent socket is not a reset to zero.
            dim = sum(r <= 20 and 91 <= g <= 114 and 108 <= b <= 130
                      for r, g, b in iter_unpack("BBB", image.crop(*box)))
            require(90 <= dim <= 145, f"missing dim socket {i+1}: {dim} pixels")
    for i in range(2):
        x = 600 + 22*i
        expected = (60, 95) if i+6 < total else (0, 0)
        image.check(f"bonus {i+1}", (x, 39, x+22, 61), GOLD, *expected)


def panel(image, name, changed):
    # Labels in the fixed 576x224 panel and 240x72 button use different ink.
    if name == "title":
        accent, total = CORAL if changed else MINT, 0
        text, button = (6549, 303, 654), ("LAUNCH", 694, 439, 544)
    elif name == "won":
        accent, total = GREEN, 8
        text, button = (5675, 335, 634), ("PLAY AGAIN", 993, 413, 570)
    else:
        accent, total = GOLD, 1
        text, button = (5814, 341, 618), ("RESUME", 874, 439, 547)
    image.check("accent", (424, 308, 536, 314), accent, 672, 672)
    # Row 301 also contains the panel's opaque bottom border. It matches
    # the star tint on pause/victory and would add 20 false star pixels.
    for x in (393, 547):
        image.check("accent star", (x, 302, x+20, 321), accent, 48, 80)
    count, left, right = text
    image.check("panel", (232, 116, 728, 257), (241, 252, 255), count-60, count+60,
                (left, 137, right, 186))
    label, count, left, right = button
    image.check(label, (405, 342, 575, 389), (6, 36, 58), count-20, count+20,
                (left, 352, right, 369))
    if name != "title":
        crystals(image, total)
    if name in ("title", "won"):
        image.check("hover ship", (435, 415, 525, 520), (249, 253, 255), 740, 860)
        image.check("theme p sky", (870, 120, 890, 140), (45, 80, 129), 300, 370)
    return dict(accentRgb=tuple(image.crop(480, 311, 481, 312)), button=label, crystals=total)


def battle(image, name):
    counts = {"left": 0, "right": 1, "resumed": 1, "collected": 8, "replay": 0}
    total = int(name[-1])-1 if name.startswith("wave") else counts[name]
    x = 624 if total % 2 or total == 8 else 336
    image.check("ship", (x-34, 410, x+34, 482), (249, 253, 255), 510, 620,
                (x-13, 415, x+13, 465))
    image.check("wing", (x-34, 410, x+34, 482), (255, 214, 101), 120, 165)
    image.check("pause icon", (876, 19, 928, 71), (169, 255, 242), 290, 350)
    image.check("HUD", (364, 23, 596, 29), MINT, 1392, 1392)
    for left in (30, 69, 108):
        image.check("heart", (left, 28, left+34, 62), (255, 88, 132), 490, 575)
    image.check("shield", (155, 25, 195, 65), MINT, 600, 800)
    crystals(image, total)
    # The moving white marker spans the gold/blue join of the 25 second track.
    area, bounds = image.ink((274, 511, 686, 519), (255, 255, 255))
    require(40 <= area <= 105 and bounds[2]-bounds[0] <= 21, "progress marker missing")
    seconds = ((bounds[0]+bounds[2]+1)/2 - 274) * 25 / 412
    target = {"left": 1, "resumed": 4.1, "collected": 24}.get(name, total*3 + .5)
    require(abs(seconds-target) <= .7, f"track shows {seconds:.2f}s, expected about {target}s")
    return dict(lane="R" if x == 624 else "L", crystals=total, lives=3, shield=True,
                progressSeconds=round(seconds, 2))


# Slot 07..14. Counts distinguish the two Chinese action glyphs that have
# identical bounds. Separately require both button plates to be present.
PORT_LABELS = {
    "STARPORT": (3619, (86, 67, 345, 104)), "星港": (2490, (164, 61, 267, 109)),
    "中文": (595, (77, 595, 138, 623)), "EN": (369, (90, 598, 125, 620)),
    "LAUNCH": (1024, (266, 598, 381, 620)), "LAND": (717, (286, 598, 361, 620)),
    "升空": (710, (293, 595, 354, 623)), "降落": (943, (293, 595, 354, 623)),
}
AIR = ("air_zh", "air_en", "relaunch")
GROUND = ("ground_en", "ground_zh", "landed")
EXHAUST = (150, 430, 282, 480)


def port(image, name, changed):
    air = name in AIR
    if name.endswith("_zh"):
        labels = ("星港", "EN", "降落" if air else "升空")
    else:
        labels = ("STARPORT", "中文", "LAND" if air else "LAUNCH")
    title = (70, 48, 362, 124)
    left, right = (30, 580, 186, 645), (246, 580, 402, 645)
    for label, box, color in zip(labels, (title, left, right),
                                 ((255, 237, 172), (255, 255, 255), (16, 43, 74))):
        count, bounds = PORT_LABELS[label]
        image.check(label, box, color, int(.96*count), int(1.04*count), bounds)
    image.check("language plate", left, (98, 84, 204), 5300, 6300)
    image.check("action plate", right, (76, 228, 202), 4900, 6000)
    image.check("planet", (24, 205, 140, 283), (255, 160, 124), 865, 965)
    image.check("landing pad", (96, 476, 336, 511), (159, 131, 172), 1950, 2150)

    # Scan the whole travel range, independent of the reported button state.
    # At 0.4x scale the 60-unit window spans a continuous 24 pixels.
    glass = (66, 222, 221)
    rows, bounds = image.ink((216, 165, 217, 430), glass)
    require(23 <= rows <= 25 and bounds[3]-bounds[1]+1 == rows, "missing or split cockpit")
    y = (bounds[1]+bounds[3]+1)/2
    hull = (168, round(y)-58, 264, round(y)+58)
    image.check("cockpit", hull, glass, 415, 480, (204, bounds[1], 227, bounds[3]))
    image.check("red hull", hull, (230, 78, 94), 740, 860)
    image.check("white hull", hull, (255, 243, 217), 820, 940)
    # A fully raised rocket hovers +/- 6 design pixels. Include half a
    # raster pixel of rounding, leaving a gap between .20 and .18 bands.
    ground = 720 * .51
    raised = ground - 720 * (.18 if changed else .20)
    if name == "descending":
        require(raised+3 < y < ground-3, f"expected in-flight descent at y={y}")
    else:
        expected = raised if air else ground
        require(abs(y-expected) <= 3, f"rocket y={y}, expected {expected:.1f} +/- 3")
    jet = (202, round(y)+63, 230, round(y)+87)
    pixels = sum(image.ink(jet, rgb)[0] for rgb in ((255, 136, 73), (255, 250, 177)))
    if air:
        require(pixels >= 120, f"short jet ({pixels} pixels)")
    if name in GROUND:
        require(pixels == 0, f"extended jet on ground ({pixels} pixels)")
    return dict(title=labels[0], language=labels[1], action=labels[2], windowY=y,
                liftPx=round(ground-y, 1), jetPixels=pixels)


def stable_regions(image, game, name):
    """Compare only invariant pixels across runs with separate wall clocks."""
    if game == "Starport":
        # Exclude the moving rocket, plume and particles.
        boxes = [(0, 0, 432, 150), (0, 150, 150, 480), (282, 150, 432, 480), (0, 480, 432, 720)]
    elif name == "title":
        # Exclude the accent strip, its two stars and the hovering ship.
        boxes = [(0, 0, 960, 301), (0, 301, 393, 321), (567, 301, 960, 321),
                 (413, 301, 547, 308), (413, 308, 424, 314), (536, 308, 547, 314),
                 (413, 314, 547, 321), (0, 321, 960, 420), (0, 420, 438, 514),
                 (522, 420, 960, 514), (0, 514, 960, 540)]
    elif name in ("paused", "frozen", "won"):
        # No underlying battle pixels on these opaque panel and button faces.
        boxes = [(232, 116, 728, 257), (424, 308, 536, 314), (385, 342, 575, 389)]
    else:
        boxes = [(20, 19, 208, 71), (876, 19, 928, 71), (364, 23, 596, 29)]
    digest = sha256()
    for box in boxes:
        digest.update(image.crop(*box))
    return digest.hexdigest()


def initial_color_drift(first, settled):
    """Measure a whole-client colour shift seen on some first desktop captures.

    The rocket can move between ground shots. Use the two full-height strips
    outside its path as independent controls. Every distinct RGB transition
    below the nozzle must also occur in BOTH controls. Keep colour boundaries
    separate from flat fills, since shifts confined to edges are not evidence
    for a changed pixel inside a flat region. This never relaxes the exact
    comparison of the second pre-launch shot with the landing.
    """
    def transitions(box):
        left, top, right, bottom = box

        def row(frame, y):
            return iter_unpack("BBB", frame.crop(left, y, right, y+1))

        counts = Counter()
        for y in range(top, bottom):
            samples = zip(row(first, y), row(settled, y),
                          row(settled, max(0, y-1)), row(settled, min(719, y+1)))
            counts.update((a, b, above == b == below)
                          for a, b, above, below in samples if a != b)
        return counts

    left = transitions((0, 0, 150, 720))
    right = transitions((282, 0, 432, 720))
    sky = transitions(EXHAUST)
    require(min(left.total(), right.total()) > 150 * 720 // 2,
            "ground_en: localized change outside the moving rocket")
    require(all(pair in left and pair in right for pair in sky),
            "ground_en: unexplained colour change below nozzle")
    centre = transitions((150, 0, 282, 300)) + transitions((150, 480, 282, 720))
    maximum = max(abs(x-y) for region in (left, right, sky, centre)
                  for a, b, _ in region for x, y in zip(a, b))
    require(maximum <= 2, f"ground_en: initial colour drift exceeds RGB rounding ({maximum})")
    return dict(maxChannelDelta=maximum, leftPixels=left.total(), rightPixels=right.total(),
                skyPixels=sky.total(), corroboratedSkyPairs=len({(a, b) for a, b, _ in sky}))


def inspect(folder):
    raw = (folder / "play.json").read_bytes()
    report = json.loads(raw, object_pairs_hook=unique)
    require(report["ok"] is True and report["postVerified"] is True and report["returncode"] == 0,
            "capture failed or package changed")
    game, variant = report["game"], report["variant"]
    require(game in SIZES and variant in ("original", "changed"), "unknown game or variant")
    require(type(report["quick"]) is bool and report["profile"] in ("development", "shipping"),
            "invalid capture mode")
    require(report["size"] == list(SIZES[game]) and report["host"]["theme"] == "p",
            "wrong client size or theme")
    require(re.fullmatch("[0-9a-f]{64}", report["pin"]), "invalid receipt SHA-256")
    trace = (folder / "trace.json").read_bytes()
    require(sha256(trace).hexdigest() == report["host"]["trace"], "trace digest mismatch")
    observations = {}
    for name in timeline(report, json.loads(trace, object_pairs_hook=unique)):
        item = report["frames"][name]
        try:
            image = Frame(folder, item, SIZES[game])
            if game == "Starport":
                data = port(image, name, variant == "changed")
                if name == "ground_en":
                    first = image
                elif name == "ground_zh":
                    # Same unobstructed sky after the language switch, before
                    # any launch. A single changed channel on landing fails.
                    clear_sky = image.crop(*EXHAUST)
                elif name == "landed":
                    require(clear_sky == image.crop(*EXHAUST), "residual exhaust")
                    data["residualPixels"] = 0
                    initial = observations["ground_en"]
                    if (first.crop(*EXHAUST) != clear_sky or
                            initial["stableSha256"] != stable_regions(image, game, name)):
                        initial["colorDrift"] = initial_color_drift(first, image)
            elif name in ("title", "paused", "frozen", "won"):
                data = panel(image, name, variant == "changed")
            else:
                data = battle(image, name)
            if name == "frozen":
                require(item["sha256"] == observations["paused"]["sha256"], "paused frame drift")
            if name == "resumed":
                require(data["progressSeconds"] > observations["right"]["progressSeconds"],
                        "battle did not advance")
            if name == "replay":
                require(data["progressSeconds"] < observations["left"]["progressSeconds"],
                        "replayed old opening frame")
            observations[name] = dict(data, sha256=item["sha256"],
                                      stableSha256=stable_regions(image, game, name))
        except ValueError as error:
            raise ValueError(f"{name}: {error}") from error
    if game == "Starport":
        require(any(len({observations[n]["windowY"] for n in group}) > 1 for group in (AIR, GROUND)),
                "no rocket hover observed")
        for names in (("descending", "landed"), ("air_en", "relaunch")):
            require(len({observations[n]["stableSha256"] for n in names}) == 1,
                    f"unrelated UI changes between {names}")
    return dict(game=game, profile=report["profile"], variant=variant, quick=report["quick"],
                surface=SIZES[game], pin=report["pin"], playSha256=sha256(raw).hexdigest(), frames=observations)


def verify(folder, reference=None):
    result = inspect(folder)
    if reference is not None:
        base = inspect(reference)
        require(base["game"] == result["game"] and base["variant"] == "original",
                "reference must be the same game's original")
        a, b = base["frames"], result["frames"]
        common = [name for name in a if name in b]
        comparison = dict(playSha256=base["playSha256"], matched=[])
        for name in common:
            if name == "ground_en" and ("colorDrift" in a[name] or "colorDrift" in b[name]):
                # Both runs must still match byte-for-byte at the later
                # English LAUNCH observations, including the landed frame.
                comparison["initialColorDrift"] = dict(reference=a[name].get("colorDrift"),
                                                        run=b[name].get("colorDrift"))
                continue
            require(a[name]["stableSha256"] == b[name]["stableSha256"],
                    f"{name}: invariant pixels changed")
            comparison["matched"].append(name)
        if result["game"] == "Starport":
            comparison["windowDeltaPx"] = {n: b[n]["windowY"]-a[n]["windowY"] for n in GROUND + AIR}
        else:
            comparison["originalAccentRgb"] = a["title"]["accentRgb"]
        result["comparison"] = comparison
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--reference", type=Path, help="original play.py report directory")
    args = parser.parse_args()
    try:
        result = verify(args.run, args.reference)
    except (OSError, ValueError, KeyError, TypeError, RecursionError) as error:
        print(json.dumps(dict(ok=False, stage="frames", error=dict(code="frame_mismatch", reason=str(error)))))
        return 2
    print(json.dumps(dict(ok=True, stage="frames", result=result), ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
