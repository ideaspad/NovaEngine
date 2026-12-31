"""Replay STARPORT portrait PNG observations using the repository PNG decoder.

Pass a capture directory with observed.jsonl or events.jsonl. Specify --top in
physical pixels for a status bar. --particles additionally tests plume spread.
No device, stored app state or installed Python packages are used.
"""
import argparse
from datetime import datetime
from functools import cache
from hashlib import sha256
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/platform/mobile_web"))
from check_screenshots import decode_png


# Capture names and states in the two recorded interaction orders. A repeat
# observation of flight must still pass every test, including its button labels.
EN_FIRST = ("en0", "en_launch", "en_land", "zh1", "zh2", "zh3", "en1")
ZH_FIRST = ("start", "zh1", "zh2", "zh2_flare", "zh3", "en1", "play0", "play0_flare", "en2")
FLIGHTS = tuple(f"flight{i}" for i in range(5))
AIR = {"en_launch", "zh2", "zh2_flare", "play0", "play0_flare", *FLIGHTS}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def sequence(folder):
    logs = [folder / name for name in ("observed.jsonl", "events.jsonl") if (folder / name).is_file()]
    require(len(logs) == 1, "expected one observation log")
    stamps, names, pins = [], [], []
    for line in logs[0].read_text(encoding="utf-8-sig").splitlines():
        row = json.loads(line)
        if logs[0].name == "observed.jsonl":
            name, pin, time = row["caption"], row["sha"], row["time"]
        elif row.get("event") == "screenshot":
            require(row["file"].endswith(".png"), "invalid screenshot name")
            name, pin, time = row["file"][:-4], row["sha256"], row["utc"]
        else:
            continue
        stamps.append(datetime.fromisoformat(time))
        names.append(name)
        pins.append(pin)
    require(tuple(names) in (EN_FIRST, EN_FIRST[:2] + FLIGHTS + EN_FIRST[2:], ZH_FIRST),
            f"missing or out-of-order interaction: {names}")
    require(all(a < b for a, b in zip(stamps, stamps[1:])), "out-of-order timestamps")
    return zip(names, pins)


@cache
def art(slot):
    return decode_png((ROOT / f"samples/library/StarportArt/p/{slot:02}.png").read_bytes())


def close(a, b):
    return max(abs(a[i] - b[i]) for i in range(3)) <= 8


@cache
def probes(slot):
    image = art(slot)
    # Ignore transparent edges and half-pixel ties. Check glyph ink separately
    # so the large identical button plates cannot hide a different command.
    ink = (255, 255, 255) if slot in (9, 10) else (16, 43, 74)
    samples = []
    for y in range(1, image.height - 1, 3):
        for x in range(1, image.width - 1, 3):
            pixel = image.pixel(x, y)
            if pixel[3] == 255 and all(image.pixel(x + i, y + j) == pixel
                                       for i in (-1, 0, 1) for j in (-1, 0, 1)):
                samples.append((x + .5 - image.width / 2, y + .5 - image.height / 2,
                                pixel[:3], pixel[:3] == ink))
    return samples


def label(image, slot, x, y, scale):
    samples = probes(slot)
    hits = ink = ink_hits = 0
    for dx, dy, expected, text in samples:
        match = close(image.pixel(int(x + scale * dx), int(y + scale * dy)), expected)
        hits += match
        ink += text
        ink_hits += text and match
    require(hits >= .97 * len(samples) > 0 and (slot < 9 or ink_hits >= .97 * ink > 0),
            f"wrong label {slot}: {hits}/{len(samples)} pixels, {ink_hits}/{ink} ink")
    return {"slot": slot, "matches": hits, "total": len(samples), "ink": ink_hits}


def cockpit(image, top, height, scale, up):
    x = image.width // 2
    color = art(4).pixel(20, 24)
    rows = [y for y in range(top + height // 4, top + height * 3 // 5)
            if close(image.pixel(x, y), color)]
    require(abs(len(rows) - 60 * scale) <= 2 and rows and rows[-1] - rows[0] + 1 == len(rows),
            "missing or discontinuous porthole")
    y = (rows[0] + rows[-1] + 1) / 2
    require(abs(y - top - height * (.31 if up else .51)) <= 7 * scale + 1, "incorrect altitude")
    # Sample the window and surrounding hull in the original 40x48 rocket.
    hits = total = 0
    for j in range(14, 34):
        for i in range(9, 31):
            pixel = art(4).pixel(i, j)
            if pixel[3] == 255:
                total += 1
                hits += close(image.pixel(int(x + (i - 19.5) * 6 * scale),
                                          int(y + (j - 23.5) * 6 * scale)), pixel)
    require(hits >= .98 * total > 0, "incorrect rocket art")
    return y, hits


def plume(image, ground, y, scale):
    # Compare against the same background in a grounded shot. Ignore the central
    # jet sprite. The old single-column particles cannot reach both sides.
    x = image.width // 2
    wings = [0, 0]
    for j in range(round(y + 212 * scale), round(y + 299 * scale)):
        for i in range(round(x - 110 * scale), round(x + 110 * scale)):
            if abs(i - x) >= 20 * scale and image.pixel(i, j)[0] - ground.pixel(i, j)[0] >= 12:
                wings[int(i >= x)] += 1
    return wings


def verify(folder, top, particles):
    frames = []
    ground = size = None
    for name, pin in sequence(folder):
        raw = (folder / (name + ".png")).read_bytes()
        require(sha256(raw).hexdigest() == pin, "wrong screenshot digest " + name)
        image = decode_png(raw)
        width, height = image.width, image.height - top
        if size is None:
            size = (width, height)
            ground = image
        require((width, height) == size and 0 <= top and height > width, "wrong surface geometry")
        scale = min(width / 1080, height / 1800)
        zh, up = name.startswith("zh"), name in AIR
        y, hits = cockpit(image, top, height, scale, up)
        item = {"name": name, "sha256": pin, "windowY": y - top, "cockpitMatches": hits,
                "title": label(image, 8 if zh else 7, width / 2, top + height * .123, scale),
                "language": label(image, 10 if zh else 9, width / 4, top + height * .85, scale),
                "action": label(image, (13 if zh else 11) + up, width * .75, top + height * .85, scale)}
        if up:
            item["wings"] = plume(image, ground, y, scale)
        frames.append(item)
    wings = [f["wings"] for f in frames if "wings" in f]
    if particles:
        # Require repeat flight samples and at least 1% of each 90x87 side
        # region brighter than the ground reference. A single flare is insufficient.
        require(len(wings) >= 4 and len(set(map(tuple, wings))) > 1 and
                all(min(pair) >= .01 * 90 * 87 * scale ** 2 for pair in wings),
                f"insufficient repeated bilateral exhaust: {wings}")
    return {"surface": size, "top": top, "particlesRequired": particles, "frames": frames}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--top", type=int, default=0)
    parser.add_argument("--particles", action="store_true")
    args = parser.parse_args()
    try:
        report = verify(args.folder, args.top, args.particles)
    except (ValueError, KeyError, OSError, TypeError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
