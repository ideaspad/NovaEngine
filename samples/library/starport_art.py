"""Bake Starport's original atlas and button art into the LIB texture slots.

Pass --art pointing to the art directory from tests/library/starport/extract.py.
Use --out for a fresh pair of texture folders or --verify to check existing PNGs.
No platform fonts, screenshots, or graphics libraries are needed.
"""
import argparse
import json
from pathlib import Path
import struct
import sys
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools/asset_baker"))
from nova_baker import atlas
from nova_baker.registry import Asset


def decode(name, data):
    packet = atlas.texture(Asset("", name, "Texture", data, (), {}))
    width, height = struct.unpack_from("<HH", packet, 4)
    return width, height, packet[8:]


def png(width, height, pixels):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    stride = width * 4
    if len(pixels) != height * stride:
        raise ValueError("Wrong pixel count")
    raw = b"".join(b"\0" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return atlas.PNG + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def alphabet(art):
    width, height, pixels = decode("alphabet", (art / "alphabet.png").read_bytes())
    slices = json.loads((art / "alphabet.png.meta").read_text(encoding="utf-8"))["import"]["slices"]
    glyphs = {}
    for item in slices:
        char = chr(int(item["localId"]))
        x, y, w, h = item["rect"]
        size = (5, 7) if char.isascii() else (9, 9)
        if char in glyphs or (w, h) != size or x < 0 or y < 0 or x+w > width or y+h > height:
            raise ValueError(f"Invalid glyph {char}")
        glyphs[char] = [pixels[4*(row*width+x)+3:4*(row*width+x+w):4] for row in range(y, y+h)]
    return glyphs


def stamp(pixels, width, glyphs, text, xs, ys, rgba):
    # Glyphs are monochrome bitmaps, separated by one blank atlas cell.
    pen = 0
    ink = bytes.fromhex(rgba)
    for char in text:
        rows = glyphs[char]
        for j, row in enumerate(rows):
            for i, alpha in enumerate(row):
                if alpha:
                    x0, x1 = xs[pen+i:pen+i+2]
                    for y in range(ys[j], ys[j+1]):
                        start = (y * width + x0) * 4
                        pixels[start:start + (x1-x0)*4] = ink * (x1-x0)
        pen += len(rows[0]) + 1
    if pen != len(xs) or len(glyphs[text[0]]) + 1 != len(ys):
        raise ValueError(f"Layout mismatch for {text}")


def title(glyphs, text):
    # Baselines are snapped independently for foreground and shadow. The
    # original 1080 x 2200 layout uses 13.8 px per cell, centered on x=540.
    if text == "STARPORT":
        width, height, cells = 648, 109, 47
        foreground = (0, 13, 27, 41, 55, 69, 83, 96)
        shadow = (13, 26, 40, 54, 67, 81, 95, 109)
        round_left = {1, 6, 11, 31, 36, 41}
    else:
        width, height, cells = 262, 140, 19
        foreground = (0, 14, 27, 41, 55, 69, 83, 97, 110, 124)
        shadow = (16, 30, 44, 57, 71, 85, 99, 113, 126, 140)
        round_left = {2, 12}
    # Match the old per-glyph rasterizer's half-pixel ties.
    xs = [(5 * width + 69 * (2*i - cells) + 5) // 10 - (i in round_left)
          for i in range(cells + 1)]
    pixels = bytearray(width * height * 4)
    stamp(pixels, width, glyphs, text, xs, shadow, "974f91ff")
    stamp(pixels, width, glyphs, text, xs, foreground, "ffedacff")
    return png(width, height, pixels)


def button(glyphs, text, source, purple):
    w, h, plate = decode("button", source)
    if (w, h) != (96, 24):
        raise ValueError("Expected 96 x 24 button")
    width, height = 378, 152
    # The original plate covers 378 x 151.2 px. Sample at pixel centers.
    pixels = bytearray()
    for y in range(height):
        row = (10*y + 1) // 63
        for x in range(width):
            offset = 4 * (row * w + (2*x+1) * w // (2*width))
            pixels.extend(plate[offset:offset+4])
    cells = sum(len(glyphs[c][0]) + 1 for c in text) - 1
    # 46 cells across the old button, with half-pixel ties to the left.
    xs = [189 + ((2*i - cells) * 189 + 22) // 46 for i in range(cells + 1)]
    ys = (41, 49, 58, 66, 74, 82, 90, 99) if text.isascii() else (33, 41, 49, 58, 66, 74, 82, 90, 99, 107)
    stamp(pixels, width, glyphs, text, xs, ys, "ffffffff" if purple else "102b4aff")
    return png(width, height, pixels)


def bake(art):
    glyphs = alphabet(art)
    slots = [png(1, 1, b"\xff" * 4)]
    for name in ("dusk", "planet", "runway", "rocket", "jet", "spark"):
        slots.append((art / f"{name}.png").read_bytes())
    slots.extend(title(glyphs, text) for text in ("STARPORT", "星港"))
    green = (art / "green.png").read_bytes()
    purple = (art / "purple.png").read_bytes()
    slots.extend(button(glyphs, text, purple, True) for text in ("中文", "EN"))
    slots.extend(button(glyphs, text, green, False) for text in ("LAUNCH", "LAND", "升空", "降落"))
    return {"p": slots + [green], "q": slots + [purple]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--art", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=HERE.parents[1] / "games/Starport/Assets")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    themes = bake(args.art)
    if not args.verify:
        args.out.mkdir(parents=True, exist_ok=False)
    for name, slots in themes.items():
        folder = args.out / name
        if not args.verify:
            folder.mkdir()
        if args.verify and {p.name for p in folder.iterdir()} != {f"{i:02d}.png" for i in range(16)}:
            raise ValueError(f"Unexpected texture set in {folder}")
        for i, expected in enumerate(slots):
            path = folder / f"{i:02d}.png"
            if not args.verify:
                path.write_bytes(expected)
            if decode(path.name, path.read_bytes()) != decode(path.name, expected):
                raise ValueError(f"Pixel mismatch in {path}")
    print(f"Starport verified 32 textures in {args.out}")


if __name__ == "__main__":
    main()
