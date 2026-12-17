"""RGBA8 PNG import and deterministic closed-shelf atlas packing."""
import struct
import zlib

from .registry import CookError, document, guid

MAX_DIMENSION = 4096
PNG = b"\x89PNG\r\n\x1a\n"


def _paeth(a, b, c):
    p = a + b - c
    da, db, dc = abs(p - a), abs(p - b), abs(p - c)
    return a if da <= db and da <= dc else b if db <= dc else c


def texture(asset):
    """Decode a non-interlaced 8-bit RGBA PNG, preserving straight-alpha texels."""
    data = asset.data
    if not data.startswith(PNG) or asset.deps:
        raise CookError("expected_png", path=asset.name)
    offset, header, ended = 8, None, False
    compressed = bytearray()
    while offset + 12 <= len(data):
        size, kind = struct.unpack_from(">I4s", data, offset)
        end = offset + 8 + size
        if end + 4 > len(data) or zlib.crc32(data[offset+4:end]) != int.from_bytes(data[end:end+4], "big"):
            raise CookError("invalid_png_chunk", path=asset.name)
        body = data[offset+8:end]
        offset = end + 4
        if kind == b"IHDR" and not header and size == 13:
            header = struct.unpack(">IIBBBBB", body)
        elif not header or kind == b"IHDR":
            raise CookError("invalid_png_header", path=asset.name)
        elif kind == b"IDAT":
            compressed.extend(body)
        elif kind == b"IEND" and size == 0:
            ended = True
            break
        elif kind[0] < 97 and kind != b"PLTE":
            raise CookError("unsupported_png_chunk", path=asset.name)
    if not ended or offset != len(data):
        raise CookError("invalid_png_chunk", path=asset.name)
    if header[2:] != (8, 6, 0, 0, 0):
        raise CookError("unsupported_png", path=asset.name)
    width, height = header[:2]
    if not (0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION):
        raise CookError("texture_bounds", path=asset.name, width=width, height=height)
    stride = width * 4
    expected = (stride + 1) * height
    inflater = zlib.decompressobj()
    try:
        raw = inflater.decompress(compressed, expected + 1)
    except zlib.error as exc:
        raise CookError("invalid_deflate", path=asset.name) from exc
    if not inflater.eof or inflater.unused_data or len(raw) != expected:
        raise CookError("invalid_png_size", path=asset.name)
    pixels = bytearray()
    previous = bytearray(stride)
    for base in range(0, len(raw), stride + 1):
        mode = raw[base]
        if mode > 4:
            raise CookError("png_filter", path=asset.name)
        row = bytearray(raw[base+1:base+1+stride])
        if mode:
            for x in range(stride):
                a, b, c = row[x-4] if x >= 4 else 0, previous[x], previous[x-4] if x >= 4 else 0
                predictor = a if mode == 1 else b if mode == 2 else (a+b)//2 if mode == 3 else _paeth(a, b, c)
                row[x] = (row[x] + predictor) & 255
        pixels.extend(row)
        previous = row
    return struct.pack("<4sHH", b"NRG1", width, height) + pixels


def atlas(asset, assets, outputs):
    config = document(asset.data, asset.name)
    if set(config) - {"maxSize", "premultiply", "crops"} or set(asset.params) - {"maxSize", "premultiply"}:
        raise CookError("atlas_parameters", path=asset.name)
    config.update(asset.params)
    limit = config.get("maxSize", 2048)
    premultiply = config.get("premultiply", False)
    crops = config.get("crops", {})
    if (type(limit) is not int or not 3 <= limit <= MAX_DIMENSION or type(premultiply) is not bool
            or not isinstance(crops, dict) or not asset.deps):
        raise CookError("atlas_parameters", path=asset.name)
    normalized = {guid(key): value for key, value in crops.items()}
    if len(normalized) != len(crops) or normalized.keys() - set(asset.deps):
        raise CookError("unknown_crop", path=asset.name)
    tiles = []
    for key in asset.deps:
        if assets[key].kind != "Texture":
            raise CookError("expected_texture", path=asset.name, guid=key)
        sw, sh = struct.unpack_from("<HH", outputs[key], 4)
        rect = normalized.get(key, [0, 0, sw, sh])
        if not isinstance(rect, list) or len(rect) != 4 or any(type(v) is not int for v in rect):
            raise CookError("crop_format", guid=key)
        sx, sy, w, h = rect
        if min(sx, sy) < 0 or min(w, h) <= 0 or sx+w > sw or sy+h > sh:
            raise CookError("crop_bounds", guid=key, rect=rect, source=[sw, sh])
        if max(w, h) + 2 > limit:
            raise CookError("oversized_tile", guid=key, size=[w, h], maxSize=limit)
        tiles.append((key, w, h, sx, sy, sw))

    x = y = shelf = width = 0
    packed = []
    for key, w, h, sx, sy, sw in sorted(tiles, key=lambda t: (-t[2], -t[1], t[0])):
        if x+w+2 > limit:
            x, y, shelf = 0, y+shelf, 0
        if y+h+2 > limit:
            raise CookError("atlas_full", guid=key, maxSize=limit)
        packed.append((key, x+1, y+1, w, h, sx, sy, sw))
        x += w+2
        width, shelf = max(width, x), max(shelf, h+2)
    height = y+shelf
    pixels = bytearray(width * height * 4)
    result = bytearray(struct.pack("<4sHHII", b"NAT1", width, height, int(premultiply), len(packed)))
    for key, x, y, w, h, sx, sy, sw in sorted(packed):
        result.extend(struct.pack("<QHHHH", int(key, 16), x, y, w, h))
        for j in range(h):
            src = 8 + ((sy+j)*sw+sx)*4
            row = bytearray(outputs[key][src:src+w*4])
            if premultiply:
                for k in range(0, len(row), 4):
                    for channel in range(k, k+3):
                        row[channel] = (row[channel]*row[k+3]+127)//255
            dst = ((y+j)*width+x)*4
            pixels[dst:dst+w*4] = row
    return bytes(result + pixels)
