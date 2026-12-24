"""RGBA8 PNG import and deterministic closed-shelf atlas packing."""
import struct
import zlib

from .registry import CookError, document, guid

MAX_DIMENSION = 4096
MAX_PAGES = 64
MAX_TILES = 4096
PNG = b"\x89PNG\r\n\x1a\n"
_DEPTHS = {0: (1, 2, 4, 8, 16), 2: (8, 16), 3: (1, 2, 4, 8), 4: (8, 16), 6: (8, 16)}
_CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
_ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
          (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def _paeth(a, b, c):
    p = a + b - c
    da, db, dc = abs(p - a), abs(p - b), abs(p - c)
    return a if da <= db and da <= dc else b if db <= dc else c


def _rgba_row(row, width, color, depth, palette, alpha, path):
    if color == 6 and depth == 8:
        return row
    rgba = bytearray(width * 4)
    mask = (1 << depth) - 1
    samples = _CHANNELS[color]
    for x in range(width):
        if depth < 8:
            bit = x * depth
            values = ((row[bit // 8] >> (8 - depth - bit % 8)) & mask,)
        else:
            values = struct.unpack_from(">" + ("H" if depth == 16 else "B") * samples,
                                        row, x * samples * (depth // 8))
        if color == 3:
            index = values[0]
            if index >= len(palette) // 3:
                raise CookError("invalid_png_index", path=path, index=index)
            r, g, b = palette[index * 3:index * 3 + 3]
            a = alpha[index] if index < len(alpha) else 255
        else:
            # Compare tRNS in the original sample domain, before RGBA8 conversion.
            a = 0 if values == alpha else 255
            parts = [(v * 255 + mask // 2) // mask for v in values]
            if color in (0, 4):
                r = g = b = parts[0]
            else:
                r, g, b = parts[:3]
            if color in (4, 6):
                a = parts[-1]
        struct.pack_into("4B", rgba, x * 4, r, g, b, a)
    return rgba


def texture(asset):
    """Decode the builder's PNG profiles into straight-alpha RGBA8 texels."""
    data = asset.data
    if not data.startswith(PNG) or asset.deps:
        raise CookError("expected_png", path=asset.name)
    offset, header, ended = 8, None, False
    palette, alpha = b"", ()
    seen_data = data_closed = False
    compressed = bytearray()
    while offset + 12 <= len(data):
        size, kind = struct.unpack_from(">I4s", data, offset)
        if any(not (65 <= b <= 90 or 97 <= b <= 122) for b in kind):
            raise CookError("invalid_png_chunk", path=asset.name)
        end = offset + 8 + size
        if end + 4 > len(data) or zlib.crc32(data[offset+4:end]) != int.from_bytes(data[end:end+4], "big"):
            raise CookError("invalid_png_chunk", path=asset.name)
        body = data[offset+8:end]
        offset = end + 4
        if seen_data and kind != b"IDAT":
            data_closed = True
        if kind == b"IHDR" and not header and size == 13:
            header = struct.unpack(">IIBBBBB", body)
            width, height, depth, color, compression, filtering, interlaced = header
            if depth not in _DEPTHS.get(color, ()) or compression or filtering or interlaced > 1:
                raise CookError("unsupported_png", path=asset.name)
        elif not header or kind == b"IHDR":
            raise CookError("invalid_png_header", path=asset.name)
        elif kind == b"PLTE":
            if (seen_data or palette or alpha or color in (0, 4) or not 0 < size <= 768 or size % 3
                    or (color == 3 and size // 3 > 1 << depth)):
                raise CookError("invalid_png_palette", path=asset.name)
            palette = body
        elif kind == b"tRNS":
            if seen_data or alpha:
                raise CookError("invalid_png_transparency", path=asset.name)
            if color == 3 and 0 < size <= len(palette) // 3:
                alpha = body
            elif color in (0, 2) and size == _CHANNELS[color] * 2:
                alpha = struct.unpack(">" + "H" * _CHANNELS[color], body)
                if max(alpha) >= 1 << depth:
                    raise CookError("invalid_png_transparency", path=asset.name)
            else:
                raise CookError("invalid_png_transparency", path=asset.name)
        elif kind == b"IDAT":
            if data_closed or (color == 3 and not palette):
                raise CookError("invalid_png_chunk", path=asset.name)
            seen_data = True
            compressed.extend(body)
        elif kind == b"IEND" and size == 0 and seen_data:
            ended = True
            break
        elif kind[0] < 97 and kind != b"PLTE":
            raise CookError("unsupported_png_chunk", path=asset.name)
    if not ended or offset != len(data):
        raise CookError("invalid_png_chunk", path=asset.name)
    if not (0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION):
        raise CookError("texture_bounds", path=asset.name, width=width, height=height)
    bits = depth * _CHANNELS[color]
    bpp = (bits + 7) // 8
    passes = []
    expected = 0
    for x0, y0, dx, dy in (_ADAM7 if interlaced else ((0, 0, 1, 1),)):
        if x0 >= width or y0 >= height:
            continue
        columns = len(range(x0, width, dx))
        stride = (columns * bits + 7) // 8
        rows = range(y0, height, dy)
        expected += (stride + 1) * len(rows)
        passes.append((x0, dx, columns, stride, rows))
    inflater = zlib.decompressobj()
    try:
        raw = inflater.decompress(compressed, expected + 1)
    except zlib.error as exc:
        raise CookError("invalid_deflate", path=asset.name) from exc
    if not inflater.eof or inflater.unused_data or len(raw) != expected:
        raise CookError("invalid_png_size", path=asset.name)
    pixels = bytearray(width * height * 4)
    base = 0
    for x0, dx, columns, stride, rows in passes:
        previous = bytearray(stride)
        for y in rows:
            mode = raw[base]
            if mode > 4:
                raise CookError("png_filter", path=asset.name)
            row = bytearray(raw[base+1:base+1+stride])
            base += stride + 1
            if mode:
                for x in range(stride):
                    a = row[x-bpp] if x >= bpp else 0
                    b = previous[x]
                    c = previous[x-bpp] if x >= bpp else 0
                    predictor = a if mode == 1 else b if mode == 2 else (a+b)//2 if mode == 3 else _paeth(a, b, c)
                    row[x] = (row[x] + predictor) & 255
            previous = row
            rgba = _rgba_row(row, columns, color, depth, palette, alpha, asset.name)
            start = (y * width + x0) * 4
            if dx == 1:
                pixels[start:start + len(rgba)] = rgba
            else:
                for channel in range(4):
                    pixels[start + channel:(y + 1) * width * 4:dx * 4] = rgba[channel::4]
    return struct.pack("<4sHH", b"NRG1", width, height) + pixels


def _blit_tile(pixels, page_w, x, y, w, h, src_bytes, sx, sy, sw, premultiply, extrude):
    for j in range(h):
        src = 8 + ((sy + j) * sw + sx) * 4
        row = bytearray(src_bytes[src:src + w * 4])
        if premultiply:
            for k in range(0, len(row), 4):
                a = row[k + 3]
                row[k] = (row[k] * a + 127) // 255
                row[k + 1] = (row[k + 1] * a + 127) // 255
                row[k + 2] = (row[k + 2] * a + 127) // 255
        dst = ((y + j) * page_w + x) * 4
        pixels[dst:dst + w * 4] = row
        if extrude:
            pixels[dst - 4:dst] = row[:4]
            pixels[dst + w * 4:dst + (w + 1) * 4] = row[-4:]
    if extrude:
        span_bytes = (w + 2) * 4
        top_src = (y * page_w + (x - 1)) * 4
        top_dst = ((y - 1) * page_w + (x - 1)) * 4
        pixels[top_dst:top_dst + span_bytes] = pixels[top_src:top_src + span_bytes]
        bot_src = ((y + h - 1) * page_w + (x - 1)) * 4
        bot_dst = ((y + h) * page_w + (x - 1)) * 4
        pixels[bot_dst:bot_dst + span_bytes] = pixels[bot_src:bot_src + span_bytes]


def atlas(asset, assets, outputs, check_size):
    config = document(asset.data, asset.name)
    allowed_cfg = {"maxSize", "premultiply", "crops", "extrude", "maxPages", "multiPage"}
    allowed_params = {"maxSize", "premultiply", "extrude", "maxPages", "multiPage"}
    if set(config) - allowed_cfg or set(asset.params) - allowed_params:
        raise CookError("atlas_parameters", path=asset.name)
    config.update(asset.params)
    limit = config.get("maxSize", 2048)
    premultiply = config.get("premultiply", False)
    extrude = config.get("extrude", False)
    multi_page = config.get("multiPage", False)
    max_pages = config.get("maxPages", MAX_PAGES if multi_page else 1)
    crops = config.get("crops", {})
    if (type(limit) is not int or not 3 <= limit <= MAX_DIMENSION or type(premultiply) is not bool
            or type(extrude) is not bool or type(multi_page) is not bool
            or type(max_pages) is not int or not 1 <= max_pages <= MAX_PAGES
            or not isinstance(crops, dict) or not asset.deps or len(asset.deps) > MAX_TILES):
        raise CookError("atlas_parameters", path=asset.name)
    if len(set(asset.deps)) != len(asset.deps):
        raise CookError("duplicate_dependency", path=asset.name)
    normalized = {guid(key): value for key, value in crops.items()}
    if len(normalized) != len(crops) or normalized.keys() - set(asset.deps):
        raise CookError("unknown_crop", path=asset.name)
    tiles = []
    for key in asset.deps:
        if key not in assets or assets[key].kind != "Texture" or key not in outputs:
            raise CookError("expected_texture", path=asset.name, guid=key)
        src = outputs[key]
        if not isinstance(src, (bytes, bytearray, memoryview)) or len(src) < 8 or bytes(src[:4]) != b"NRG1":
            raise CookError("invalid_texture_output", path=asset.name, guid=key)
        sw, sh = struct.unpack_from("<HH", src, 4)
        if not (0 < sw <= MAX_DIMENSION and 0 < sh <= MAX_DIMENSION) or len(src) != 8 + sw * sh * 4:
            raise CookError("invalid_texture_output", path=asset.name, guid=key, width=sw, height=sh, size=len(src))
        rect = normalized.get(key, [0, 0, sw, sh])
        if not isinstance(rect, list) or len(rect) != 4 or any(type(v) is not int for v in rect):
            raise CookError("crop_format", guid=key)
        sx, sy, w, h = rect
        if min(sx, sy) < 0 or min(w, h) <= 0 or sx + w > sw or sy + h > sh:
            raise CookError("crop_bounds", guid=key, rect=rect, source=[sw, sh])
        if max(w, h) + 2 > limit:
            raise CookError("oversized_tile", guid=key, size=[w, h], maxSize=limit)
        tiles.append((key, w, h, sx, sy, sw))

    pages = []
    x = y = shelf = width = 0
    packed = []
    for key, w, h, sx, sy, sw in sorted(tiles, key=lambda t: (-t[2], -t[1], t[0])):
        if x + w + 2 > limit:
            x, y, shelf = 0, y + shelf, 0
        if y + h + 2 > limit:
            if len(pages) + 1 >= max_pages:
                raise CookError("atlas_full", guid=key, maxSize=limit, maxPages=max_pages)
            pages.append((width, y + shelf, packed))
            x = y = shelf = width = 0
            packed = []
        packed.append((key, x + 1, y + 1, w, h, sx, sy, sw))
        x += w + 2
        width, shelf = max(width, x), max(shelf, h + 2)
    pages.append((width, y + shelf, packed))

    # A valid shelf plan can still exceed the artifact limit. Check the entire
    # layout before allocating pixel storage or encoding 32-bit NAT2 offsets.
    legacy = len(pages) == 1 and not multi_page
    page_count = len(pages)
    tile_count = len(tiles)
    tile_offset = 16 if legacy else 20 + page_count * 16
    pixel_offset = tile_offset + tile_count * (16 if legacy else 20)
    total = pixel_offset + sum(w * h * 4 for w, h, _ in pages)
    if total > 0xFFFFFFFF:
        raise CookError("artifact_size", path=asset.name, size=total, limit=0xFFFFFFFF)
    check_size(total)
    result = bytearray(total)
    if legacy:
        struct.pack_into("<4sHHII", result, 0, b"NAT1", pages[0][0], pages[0][1], int(premultiply), tile_count)
    else:
        flags = int(premultiply) | (int(extrude) << 1)
        struct.pack_into("<4sIIII", result, 0, b"NAT2", flags, page_count, tile_count, 0)
    all_tiles = []
    for page_idx, (page_w, page_h, page_tiles) in enumerate(pages):
        page_bytes = page_w * page_h * 4
        if not legacy:
            struct.pack_into("<HHIII", result, 20 + page_idx * 16, page_w, page_h, pixel_offset, page_bytes, 0)
        pixels = memoryview(result)[pixel_offset:pixel_offset + page_bytes]
        for key, tx, ty, w, h, sx, sy, sw in page_tiles:
            all_tiles.append((key, tx, ty, w, h, page_idx))
            _blit_tile(pixels, page_w, tx, ty, w, h, outputs[key], sx, sy, sw, premultiply, extrude)
        pixel_offset += page_bytes
    for key, tx, ty, w, h, page_idx in sorted(all_tiles):
        struct.pack_into("<QHHHH", result, tile_offset, int(key, 16), tx, ty, w, h)
        tile_offset += 16
        if not legacy:
            struct.pack_into("<HH", result, tile_offset, page_idx, 0)
            tile_offset += 4
    return bytes(result)
