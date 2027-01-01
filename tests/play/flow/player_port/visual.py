"""Starport player. Measure only visible P6 frames using the frozen PLCASE artwork."""
from dataclasses import dataclass
from functools import cache
from hashlib import sha256
import json
from pathlib import Path
import sys


ROOT = Path(__file__).resolve().parents[4]
ORIGIN = ROOT / "tests/play/acceptance/origins/starport.json"
sys.path.insert(0, str(ROOT / "tests/library/platform/mobile_web"))
try:
    from check_screenshots import decode_png
finally:
    sys.path.pop(0)


def require(ok, message):
    if not ok:
        raise ValueError(message)


@cache
def art(slot):
    # This is the pre-existing, independently frozen image set. The executable
    # has finished before we read any of these files. No application DLL is used.
    item = json.loads(ORIGIN.read_bytes())["textures"][slot]
    data = (ROOT / f"games/Starport/Assets/p/{slot:02}.png").read_bytes()
    require(item["slot"] == slot and item["p"]["pngSha256"] == sha256(data).hexdigest(),
            f"PLCASE-01 artwork changed in slot {slot}")
    return decode_png(data)


def close(rgb, index, color):
    return (abs(rgb[index] - color[0]) <= 5 and abs(rgb[index + 1] - color[1]) <= 5
            and abs(rgb[index + 2] - color[2]) <= 5)


@dataclass(frozen=True)
class View:
    width: int
    height: int
    divisor: int
    phase_x: int = 0
    phase_y: int = 0

    def __post_init__(self):
        d = self.divisor
        require(all(type(i) is int for i in (self.width, self.height, d, self.phase_x, self.phase_y))
                and 0 < d and 0 <= self.phase_x < d and 0 <= self.phase_y < d
                and 0 < self.width < self.height and self.width % d == self.height % d == 0
                and self.scale / d >= .25, "invalid or undersampled client")

    @property
    def size(self):
        return self.width // self.divisor, self.height // self.divisor

    @property
    def scale(self):
        return min(self.width / 1080, self.height / 1800)

    def rgb(self, data):
        w, h = self.size
        header = f"P6\n{w} {h}\n255\n".encode()
        require(data.startswith(header) and len(data) == len(header) + w * h * 3, "wrong P6 or client size")
        return data[len(header):]

    def _grid(self, x, y, width, height):
        # Each physical client pixel comes from one logical D3D12 texel.
        w, h = self.size
        d = self.divisor
        for j in range(max(0, int(y / d) - 1), min(h, int((y + height) / d) + 1)):
            py = j * d + self.phase_y + .5
            if y <= py < y + height:
                for i in range(max(0, int(x / d) - 1), min(w, int((x + width) / d) + 1)):
                    px = i * d + self.phase_x + .5
                    if x <= px < x + width:
                        yield px, py, 3 * (j * w + i)

    @cache
    def labels(self, slot, pressed=False):
        im = art(slot)
        scale = self.scale
        cx = self.width * (.5 if slot < 9 else .25 if slot < 11 else .75)
        cy = self.height * (.123 if slot < 9 else .85)
        x, y = cx - im.width * scale / 2, cy - im.height * scale / 2
        ink = (255, 237, 172) if slot < 9 else (255, 255, 255) if slot < 11 else (16, 43, 74)
        plate, letters = [], []
        for px, py, index in self._grid(x, y, im.width * scale, im.height * scale):
            if pressed and 8 * scale <= py - cy <= 16 * scale:
                # Skip the thin highlight across the pressed button.
                continue
            u, v = (px - x) / scale, (py - y) / scale
            # At a boundary either texel may be selected after float rounding.
            if abs(u - round(u)) < .001 or abs(v - round(v)) < .001:
                continue
            rgba = im.pixel(int(u), int(v))
            if rgba[3] == 255:
                expected = rgba[:3]
                if pressed:
                    expected = (round(rgba[0] * 203 / 255), round(rgba[1] * 210 / 255), rgba[2])
                (letters if rgba[:3] == ink else plate).append((index, expected))
        require(min(len(letters), len(plate)) >= 45, f"insufficient label coverage in slot {slot}")
        return letters, plate

    def label(self, rgb, slot, pressed=False):
        letters, plate = self.labels(slot, pressed)
        ink = sum(close(rgb, i, c) for i, c in letters)
        rest = sum(close(rgb, i, c) for i, c in plate)
        require(ink >= .98 * len(letters) and rest >= .98 * len(plate),
                f"wrong label {slot}, ink {ink}/{len(letters)}, surrounds {rest}/{len(plate)}")
        result = dict(slot=slot, ink=ink, expectedInk=len(letters), surrounds=rest, expectedSurrounds=len(plate))
        if pressed:
            result["pressed"] = True
        return result

    def cockpit(self, rgb):
        w, h = self.size
        s, d = self.scale, self.divisor
        # Source columns 20..22 carry all ten continuous porthole texels.
        x = round((self.width / 2 + 8 * s - self.phase_x - .5) / d)
        rows = [y for y in range(h // 4, 3 * h // 5) if close(rgb, (y * w + x) * 3, (66, 222, 221))]
        require(rows and rows[-1] - rows[0] + 1 == len(rows) and abs(len(rows) * d - 60 * s) <= d,
                "missing, split or mis-scaled cockpit")
        cy = (rows[0] + rows[-1]) * d / 2 + self.phase_y + .5
        counts = []
        for color, texels in (((230, 78, 94), 136), ((255, 243, 217), 157)):
            n = sum(close(rgb, i, color) for _, _, i in
                    self._grid(self.width / 2 - 120 * s, cy - 146 * s, 240 * s, 292 * s))
            require(abs(n / (texels * (6 * s / d)**2) - 1) <= .13, f"wrong rocket hull {color} ({n})")
            counts.append(n)
        return cy, counts

    def exhaust(self, rgb, cy):
        # Isolate the jet and both strips of moving sparks. Ignore deck and
        # sky colours even when they are brighter than a particle would be.
        sky = art(1)
        s = self.scale
        wings, core = [0, 0], 0
        top = cy + 150 * s
        bottom = min(cy + 298 * s, self.height * .685 - 45 * s)
        for x, y, i in self._grid(self.width / 2 - 110 * s, top, 220 * s, bottom - top):
            dx = (x - self.width / 2) / s
            if close(rgb, i, (255, 136, 73)) or close(rgb, i, (255, 250, 177)):
                core += abs(dx) <= 36 and y > cy + 157 * s
            elif abs(dx) > 20:
                u, v = x * sky.width / self.width, y * sky.height / self.height
                if abs(u - round(u)) > .001 and abs(v - round(v)) > .001:
                    wings[int(dx > 0)] += rgb[i] - sky.pixel(int(u), int(v))[0] >= 12
        return core, wings

    def inspect(self, data, language, launch, pose, held_right=False):
        rgb = self.rgb(data)
        require(language in ("en", "zh") and type(launch) is bool, "unknown controls")
        zh = language == "zh"
        labels = [self.label(rgb, 8 if zh else 7), self.label(rgb, 10 if zh else 9),
                  self.label(rgb, (13 if zh else 11) + launch, held_right)]
        cy, hull = self.cockpit(rgb)
        core, wings = self.exhaust(rgb, cy)
        radius = 6 * self.scale + self.divisor * .5 + .01
        ground, air = self.height * .51, self.height * .31
        density = (self.scale / self.divisor)**2
        if pose == "ground":
            require(abs(cy - ground) <= radius, f"label changed before landing ({cy})")
            require(core == 0 and wings == [0, 0], f"residual exhaust on pad ({core}, {wings})")
        elif pose == "air":
            require(abs(cy - air) <= radius, f"not at flight altitude ({cy})")
            require(core >= 650 * density and min(wings) >= 78.3 * density,
                    f"missing bilateral exhaust ({core}, {wings})")
        else:
            require(pose == "between" and air + radius < cy < ground - radius,
                    f"expected a moving rocket between pad and full height ({cy})")
        return dict(language=language, launch=launch, pose=pose, labels=labels, centerY=cy,
                    hull=hull, liftPx=round(ground - cy, 4), corePixels=core, wings=wings)
