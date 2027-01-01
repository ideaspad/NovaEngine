"""Check labels, rocket and exhaust from sampled canvas pixels and visible client P6s."""
from __future__ import annotations

from functools import lru_cache
from hashlib import sha256
import math
from pathlib import Path
import sys

from itinerary import ROOT, require


sys.path.insert(0, str(ROOT / "tests/play/view/plume"))
try:
    import inspect_plume
    from verify_plume import trajectory
finally:
    sys.path.pop(0)

ART = ROOT / "games/Starport/Assets/p"


@lru_cache(maxsize=16)
def image(slot):
    return inspect_plume.decode_png((ART / f"{slot:02}.png").read_bytes())


def _check_art(rgba, width, height, slot, x, y, scale):
    src = image(slot)
    ink = ((66, 222, 221) if slot == 4 else (255, 237, 172) if slot <= 8 else
           (255, 255, 255) if slot <= 10 else (16, 43, 74))
    w, h = src.width * scale, src.height * scale
    x, y = x - w / 2, y - h / 2
    # Point samples. Skip texel boundaries so that fractional hover and the
    # actual GPU rasterizer cannot turn one boundary tie into a bad label.
    def axis(anchor, size, limit, stride):
        for i in range(max(0, math.floor(anchor)), min(limit, math.ceil(anchor + size)), stride):
            sample = (i + .5 - anchor) / scale
            if 0 <= sample < size / scale and abs(sample - round(sample)) > .02:
                yield i, int(sample)
    xs = list(axis(x, w, width, max(1, int(w / 100))))
    matched = total = ink_total = ink_matched = 0
    for j, v in axis(y, h, height, max(1, int(h / 55))):
        for i, u in xs:
            expected = src.pixel(u, v)
            if expected[3] != 255:
                continue
            start = 4 * (j * width + i)
            ok = all(abs(rgba[start+k] - expected[k]) <= 5 for k in range(3))
            matched += ok
            total += 1
            if expected[:3] == ink:
                ink_total += 1
                ink_matched += ok
    require(matched >= .97 * total > 50 and ink_matched >= .95 * ink_total > 8,
            f"texture slot {slot}: opaque {matched}/{total}, ink {ink_matched}/{ink_total}")
    return {"slot": slot, "matches": matched, "opaque": total, "ink": ink_matched, "inkTotal": ink_total}


def verify_pixels(raw, canvas, slots, center):
    width, height = canvas
    require(len(raw) == width * height * 4, "RGBA extent")
    scale = min(width / 1080, height / 1800)
    return [_check_art(raw, width, height, slot, width * fraction, y, factor * scale)
            for slot, fraction, y, factor in ((4, .5, center, 6), (slots[0], .5, height * .123, 1),
                                              (slots[1], .25, height * .85, 1),
                                              (slots[2], .75, height * .85, 1))]


def project(data, canvas, divisor):
    """This suite deliberately fixes a zero phase, with an integer client reduction."""
    w, h = canvas
    require(len(data) == w*h*4 and w % divisor == h % divisor == 0, "bad canvas for projection")
    if divisor > 1:
        data = b"".join(data[i:i+w*4] for i in range(0, len(data), 4*w*divisor))
    rgb = bytearray(3 * (w // divisor) * (h // divisor))
    for channel in range(3):
        rgb[channel::3] = data[channel::4*divisor]
    return f"P6\n{w//divisor} {h//divisor}\n255\n".encode() + rgb


def _read(folder, filename, pin):
    base = folder.resolve(strict=True)
    path = (base / filename).resolve(strict=True)
    require(path.is_relative_to(base) and path.is_file(), "external capture path")
    data = path.read_bytes()
    require(sha256(data).hexdigest() == pin, "changed capture " + filename)
    return data


def sample(folder, frame, canvas, divisor, slots, center, steady):
    raw = _read(folder / "output", frame["filename"], frame["sha256"])
    pixels = _read(folder, frame["file"], frame["screen"])
    require(project(raw, canvas, divisor) == pixels, "client pixels differ from GPU readback")
    result = {"art": verify_pixels(raw, canvas, slots, center)}
    if steady:
        result["exhaust"] = inspect_plume.pixels(raw, frame["rows"], *canvas)
    return result
