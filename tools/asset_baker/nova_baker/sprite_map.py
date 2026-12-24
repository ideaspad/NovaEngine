"""Deterministic NSM1 SpriteMap and rotated/scaled NAT2 atlas packer & validator.

Strictly follows docs/architecture/presentation/sprite.md §2 and §4.2.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import math
import struct
from typing import Sequence

from .atlas import MAX_DIMENSION, MAX_PAGES, MAX_TILES
from .catalog import format_guid, parse_guid_u64
from .registry import MAX_FILE_BYTES, CookError, document

NSM1_MAGIC = b"NSM1"
NSM1_VERSION = 1
NSM1_HEADER_SIZE = 64
NSM1_ROW_STRIDE = 80

NSM1_FLAG_ROTATED_CW = 1 << 0
NSM1_FLAG_TRANSPARENT = 1 << 1
NSM1_VALID_FLAGS = NSM1_FLAG_ROTATED_CW | NSM1_FLAG_TRANSPARENT

NAT2_MAGIC = b"NAT2"
NAT2_FLAG_PREMULTIPLY = 1 << 0
NAT2_FLAG_EXTRUDE = 1 << 1
NAT2_VALID_FLAGS = NAT2_FLAG_PREMULTIPLY | NAT2_FLAG_EXTRUDE

NSM1_HEADER_STRUCT = struct.Struct("<4sHHIIQ32sII")  # 64 bytes
NSM1_ROW_STRUCT = struct.Struct("<QQHHHHHHHHfffHHHHIIIIIII")  # 80 bytes
NAT2_HEADER_STRUCT = struct.Struct("<4sIIII")  # 20 bytes
NAT2_PAGE_STRUCT = struct.Struct("<HHIII")  # 16 bytes
NAT2_TILE_STRUCT = struct.Struct("<QHHHHHH")  # 20 bytes

MAX_CONTOUR_VERTICES = 256
MAX_CONTOUR_WORK = 4096


_UINT64_MAX = 0xFFFFFFFFFFFFFFFF


def _is_neg_zero(val: float) -> bool:
    return val == 0.0 and math.copysign(1.0, val) < 0.0


def _is_f32_finite(val: float) -> bool:
    if not math.isfinite(val):
        return False
    try:
        f32 = struct.unpack("<f", struct.pack("<f", val))[0]
    except OverflowError:
        return False
    return math.isfinite(f32)


def _clean_f32(value: float, field: str, **ctx) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise CookError("invalid_float", field=field, value=value, **ctx)
    try:
        f = float(value)
    except OverflowError as exc:
        raise CookError("non_finite_float", field=field, value=repr(value), **ctx) from exc
    if not math.isfinite(f):
        raise CookError("non_finite_float", field=field, value=value, **ctx)
    # Quantize to IEEE-754 float32 and normalize -0.0 to +0.0.
    try:
        f32 = struct.unpack("<f", struct.pack("<f", f))[0]
    except OverflowError as exc:
        raise CookError("non_finite_float", field=field, value=value, **ctx) from exc
    if not math.isfinite(f32):
        raise CookError("non_finite_float", field=field, value=value, **ctx)
    return 0.0 if f32 == 0.0 else f32


def _checked_scaled_dim(d: int, scale_num: int, scale_den: int, **ctx) -> int:
    """Compute max(1, floor((2*d*m + n) / (2*n))) per sprite.md §2.3 with checked u64 math."""
    if d <= 0 or scale_num <= 0 or scale_den <= 0:
        raise CookError("invalid_scale", dim=d, scaleNum=scale_num, scaleDen=scale_den, **ctx)
    dm = d * scale_num
    two_dm = 2 * dm
    num = two_dm + scale_den
    den = 2 * scale_den
    if dm > _UINT64_MAX or two_dm > _UINT64_MAX or num > _UINT64_MAX or den > _UINT64_MAX:
        raise CookError("scale_overflow", dim=d, scaleNum=scale_num, scaleDen=scale_den, **ctx)
    scaled = max(1, num // den)
    if scaled > MAX_DIMENSION - 2:
        raise CookError("oversized_tile", scaled=scaled, maxDimension=MAX_DIMENSION, **ctx)
    return scaled


def _reduce_scale(scale_num: int, scale_den: int, **ctx) -> tuple[int, int]:
    if (isinstance(scale_num, bool) or isinstance(scale_den, bool)
            or not isinstance(scale_num, int) or not isinstance(scale_den, int)
            or scale_num <= 0 or scale_den <= 0
            or scale_num > 0xFFFFFFFF or scale_den > 0xFFFFFFFF):
        raise CookError("invalid_scale", scaleNum=scale_num, scaleDen=scale_den, **ctx)
    g = math.gcd(scale_num, scale_den)
    return scale_num // g, scale_den // g


def _cross(o: tuple[float, float], a: tuple[float, float], b: tuple[float, float]) -> float:
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])


def _point_on_segment(p: tuple[float, float], a: tuple[float, float], b: tuple[float, float], eps: float = 1e-6) -> bool:
    if abs(_cross(a, b, p)) > eps:
        return False
    return (min(a[0], b[0]) - eps <= p[0] <= max(a[0], b[0]) + eps
            and min(a[1], b[1]) - eps <= p[1] <= max(a[1], b[1]) + eps)


def _segments_intersect_proper_or_touch(
    a1: tuple[float, float],
    a2: tuple[float, float],
    b1: tuple[float, float],
    b2: tuple[float, float],
    eps: float = 1e-6,
) -> bool:
    c1 = _cross(a1, a2, b1)
    c2 = _cross(a1, a2, b2)
    c3 = _cross(b1, b2, a1)
    c4 = _cross(b1, b2, a2)
    if (c1 > eps and c2 < -eps or c1 < -eps and c2 > eps) and (c3 > eps and c4 < -eps or c3 < -eps and c4 > eps):
        return True
    return (_point_on_segment(b1, a1, a2, eps) or _point_on_segment(b2, a1, a2, eps)
            or _point_on_segment(a1, b1, b2, eps) or _point_on_segment(a2, b1, b2, eps))


def _point_in_triangle_or_edge(
    p: tuple[float, float],
    a: tuple[float, float],
    b: tuple[float, float],
    c: tuple[float, float],
    eps: float = 1e-6,
) -> bool:
    # Assumes (a, b, c) is positively oriented (cross(a, b, c) > 0).
    c1 = _cross(a, b, p)
    c2 = _cross(b, c, p)
    c3 = _cross(c, a, p)
    return c1 >= -eps and c2 >= -eps and c3 >= -eps


def triangulate_contour(
    points: Sequence[Sequence[float]],
    bounds_w: int,
    bounds_h: int,
    *,
    min_x: int = 0,
    min_y: int = 0,
    sprite_guid: str = "",
) -> tuple[list[tuple[float, float]], list[int]]:
    """Validate and ear-clip triangulate a simple polygon contour per sprite.md §4.2."""
    for bv in (min_x, min_y, bounds_w, bounds_h):
        if isinstance(bv, bool) or not isinstance(bv, int):
            raise CookError("invalid_contour", guid=sprite_guid, reason="bounds must be ints")
    if min_x < 0 or min_y < 0 or bounds_w <= min_x or bounds_h <= min_y:
        raise CookError("invalid_contour", guid=sprite_guid, reason="invalid contour bounds")
    if not isinstance(points, (list, tuple)) or len(points) < 3:
        raise CookError("invalid_contour", guid=sprite_guid, reason="need at least 3 vertices")
    if len(points) > MAX_CONTOUR_VERTICES:
        raise CookError("contour_vertex_limit", guid=sprite_guid, count=len(points), limit=MAX_CONTOUR_VERTICES)

    cleaned: list[tuple[float, float]] = []
    for pt in points:
        if not isinstance(pt, (list, tuple)) or len(pt) != 2:
            raise CookError("invalid_contour", guid=sprite_guid, reason="point must be [x, y]")
        px = _clean_f32(pt[0], "contour.x", guid=sprite_guid)
        py = _clean_f32(pt[1], "contour.y", guid=sprite_guid)
        if not (min_x <= px <= bounds_w and min_y <= py <= bounds_h):
            raise CookError("contour_out_of_bounds", guid=sprite_guid, point=[px, py],
                            bounds=[min_x, min_y, bounds_w, bounds_h])
        if not cleaned or cleaned[-1] != (px, py):
            cleaned.append((px, py))

    # Merge closing duplicate if last == first.
    while len(cleaned) > 1 and cleaned[0] == cleaned[-1]:
        cleaned.pop()

    # Remove collinear interior points lying between neighbors.
    changed = True
    while changed and len(cleaned) >= 3:
        changed = False
        nxt: list[tuple[float, float]] = []
        m = len(cleaned)
        for i in range(m):
            prev_pt = cleaned[(i - 1) % m]
            cur_pt = cleaned[i]
            next_pt = cleaned[(i + 1) % m]
            if _point_on_segment(cur_pt, prev_pt, next_pt):
                changed = True
            else:
                nxt.append(cur_pt)
        cleaned = nxt

    if len(cleaned) < 3:
        raise CookError("degenerate_contour", guid=sprite_guid, reason="fewer than 3 non-collinear vertices")

    # Reject non-adjacent edge intersections (self-intersecting / bow-tie polygons).
    m = len(cleaned)
    for i in range(m):
        a1 = cleaned[i]
        a2 = cleaned[(i + 1) % m]
        for j in range(i + 2, m):
            if i == 0 and j == m - 1:
                continue
            b1 = cleaned[j]
            b2 = cleaned[(j + 1) % m]
            if _segments_intersect_proper_or_touch(a1, a2, b1, b2):
                raise CookError("self_intersecting_contour", guid=sprite_guid, edges=[i, j])

    # Compute signed area (2*A) and normalize to positive orientation.
    area2 = sum(
        cleaned[i][0] * cleaned[(i + 1) % m][1] - cleaned[(i + 1) % m][0] * cleaned[i][1]
        for i in range(m)
    )
    if abs(area2) <= 1e-6:
        raise CookError("zero_area_contour", guid=sprite_guid)
    if area2 < 0.0:
        cleaned.reverse()

    # Ear-clipping choosing smallest available ear index in original order.
    remaining = list(range(len(cleaned)))
    indices: list[int] = []
    work = 0
    while len(remaining) > 3:
        found_ear = False
        k = len(remaining)
        for pos in range(k):
            work += 1
            if work > MAX_CONTOUR_WORK:
                raise CookError("contour_work_limit", guid=sprite_guid, limit=MAX_CONTOUR_WORK)
            i_prev = remaining[(pos - 1) % k]
            i_cur = remaining[pos]
            i_next = remaining[(pos + 1) % k]
            a, b, c = cleaned[i_prev], cleaned[i_cur], cleaned[i_next]
            if _cross(a, b, c) <= 1e-6:
                continue
            blocked = False
            for other_pos in range(k):
                i_other = remaining[other_pos]
                if i_other in (i_prev, i_cur, i_next):
                    continue
                if _point_in_triangle_or_edge(cleaned[i_other], a, b, c):
                    blocked = True
                    break
            if not blocked:
                indices.extend((i_prev, i_cur, i_next))
                remaining.pop(pos)
                found_ear = True
                break
        if not found_ear:
            raise CookError("ear_clip_failed", guid=sprite_guid)

    indices.extend((remaining[0], remaining[1], remaining[2]))
    return cleaned, indices


def _decode_nrg1(nrg1_bytes: bytes, tex_guid: str) -> tuple[int, int, memoryview]:
    if not isinstance(nrg1_bytes, (bytes, bytearray, memoryview)):
        raise CookError("invalid_nrg1", guid=tex_guid)
    if len(nrg1_bytes) < 8 or bytes(nrg1_bytes[:4]) != b"NRG1":
        raise CookError("invalid_nrg1", guid=tex_guid)
    w, h = struct.unpack_from("<HH", nrg1_bytes, 4)
    if not (0 < w <= MAX_DIMENSION and 0 < h <= MAX_DIMENSION):
        raise CookError("invalid_nrg1_bounds", guid=tex_guid, width=w, height=h)
    if len(nrg1_bytes) != 8 + w * h * 4:
        raise CookError("invalid_nrg1_size", guid=tex_guid, actual=len(nrg1_bytes), expected=8 + w * h * 4)
    return w, h, memoryview(nrg1_bytes)[8:]


def _auto_trim_slice(
    src_px: memoryview, src_w: int, sx: int, sy: int, sw: int, sh: int
) -> tuple[int, int, int, int]:
    """Find tightest non-zero alpha bounding box relative to slice top-left."""
    min_x, min_y = sw, sh
    max_x, max_y = -1, -1
    for y in range(sh):
        row_base = ((sy + y) * src_w + sx) * 4
        for x in range(sw):
            if src_px[row_base + x * 4 + 3] != 0:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y
    if max_x < min_x:
        return 0, 0, 0, 0
    return min_x, min_y, max_x - min_x + 1, max_y - min_y + 1


def _extract_and_scale_rgba(
    src_px: memoryview,
    src_w: int,
    abs_x: int,
    abs_y: int,
    crop_w: int,
    crop_h: int,
    out_w: int,
    out_h: int,
    premultiply: bool,
) -> bytearray:
    """Resample crop region in premultiplied color space and output RGBA8.

    Per sprite.md §2.3:
    - Filter transparent edges in premultiplied space so transparent RGB never bleeds.
    - When premultiply=False, un-premultiply only for positive alpha; zero RGB when alpha==0.
    """
    out = bytearray(out_w * out_h * 4)

    # Fast exact 1:1 path.
    if out_w == crop_w and out_h == crop_h:
        for y in range(crop_h):
            src_row = ((abs_y + y) * src_w + abs_x) * 4
            dst_row = y * out_w * 4
            for x in range(crop_w):
                r = src_px[src_row + x * 4]
                g = src_px[src_row + x * 4 + 1]
                b = src_px[src_row + x * 4 + 2]
                a = src_px[src_row + x * 4 + 3]
                if a == 0:
                    r = g = b = 0
                elif premultiply:
                    r = (r * a + 127) // 255
                    g = (g * a + 127) // 255
                    b = (b * a + 127) // 255
                out[dst_row + x * 4] = r
                out[dst_row + x * 4 + 1] = g
                out[dst_row + x * 4 + 2] = b
                out[dst_row + x * 4 + 3] = a
        return out

    # General exact area-box resampling in premultiplied space.
    # Convert cropped region to premultiplied float channels once.
    pm_r = [0.0] * (crop_w * crop_h)
    pm_g = [0.0] * (crop_w * crop_h)
    pm_b = [0.0] * (crop_w * crop_h)
    pm_a = [0.0] * (crop_w * crop_h)
    for y in range(crop_h):
        src_row = ((abs_y + y) * src_w + abs_x) * 4
        dst_idx = y * crop_w
        for x in range(crop_w):
            r = src_px[src_row + x * 4]
            g = src_px[src_row + x * 4 + 1]
            b = src_px[src_row + x * 4 + 2]
            a = src_px[src_row + x * 4 + 3]
            af = a / 255.0
            pm_r[dst_idx + x] = (r / 255.0) * af
            pm_g[dst_idx + x] = (g / 255.0) * af
            pm_b[dst_idx + x] = (b / 255.0) * af
            pm_a[dst_idx + x] = af

    scale_x = crop_w / out_w
    scale_y = crop_h / out_h

    for dy in range(out_h):
        y0 = dy * scale_y
        y1 = (dy + 1) * scale_y
        iy0 = max(0, int(math.floor(y0)))
        iy1 = min(crop_h, int(math.ceil(y1)))
        if iy1 <= iy0:
            iy1 = min(crop_h, iy0 + 1)
        for dx in range(out_w):
            x0 = dx * scale_x
            x1 = (dx + 1) * scale_x
            ix0 = max(0, int(math.floor(x0)))
            ix1 = min(crop_w, int(math.ceil(x1)))
            if ix1 <= ix0:
                ix1 = min(crop_w, ix0 + 1)

            acc_r = acc_g = acc_b = acc_a = acc_w = 0.0
            for sy in range(iy0, iy1):
                wy = min(y1, sy + 1.0) - max(y0, float(sy))
                if wy <= 0.0:
                    continue
                row_off = sy * crop_w
                for sx in range(ix0, ix1):
                    wx = min(x1, sx + 1.0) - max(x0, float(sx))
                    if wx <= 0.0:
                        continue
                    w = wx * wy
                    idx = row_off + sx
                    acc_r += pm_r[idx] * w
                    acc_g += pm_g[idx] * w
                    acc_b += pm_b[idx] * w
                    acc_a += pm_a[idx] * w
                    acc_w += w

            if acc_w > 0.0:
                pr = acc_r / acc_w
                pg = acc_g / acc_w
                pb = acc_b / acc_w
                pa = acc_a / acc_w
            else:
                pr = pg = pb = pa = 0.0

            a_byte = min(255, max(0, int(math.floor(pa * 255.0 + 0.5))))
            if a_byte == 0:
                r_byte = g_byte = b_byte = 0
            elif premultiply:
                r_byte = min(a_byte, max(0, int(math.floor(pr * 255.0 + 0.5))))
                g_byte = min(a_byte, max(0, int(math.floor(pg * 255.0 + 0.5))))
                b_byte = min(a_byte, max(0, int(math.floor(pb * 255.0 + 0.5))))
            else:
                inv_a = 255.0 / pa if pa > 0.0 else 0.0
                r_byte = min(255, max(0, int(math.floor(pr * inv_a + 0.5))))
                g_byte = min(255, max(0, int(math.floor(pg * inv_a + 0.5))))
                b_byte = min(255, max(0, int(math.floor(pb * inv_a + 0.5))))

            dst = (dy * out_w + dx) * 4
            out[dst] = r_byte
            out[dst + 1] = g_byte
            out[dst + 2] = b_byte
            out[dst + 3] = a_byte
    return out


def rotate_cw_rgba(pixels: bytes | bytearray, w: int, h: int) -> bytearray:
    """Rotate an RGBA8 image 90 degrees clockwise.

    Maps (sx, sy) in w x h to (rx, ry) = (h - 1 - sy, sx) in h x w,
    matching normalized UV mapping (s, t) -> (1 - t, s) in sprite.md §4.
    """
    out_w, out_h = h, w
    out = bytearray(out_w * out_h * 4)
    for sy in range(h):
        rx = h - 1 - sy
        for sx in range(w):
            ry = sx
            src = (sy * w + sx) * 4
            dst = (ry * out_w + rx) * 4
            out[dst:dst + 4] = pixels[src:src + 4]
    return out


def _blit_prepared_tile(
    page_pixels: memoryview,
    page_w: int,
    tx: int,
    ty: int,
    tw: int,
    th: int,
    tile_rgba: bytes | bytearray,
    extrude: bool,
) -> None:
    for j in range(th):
        src = j * tw * 4
        dst = ((ty + j) * page_w + tx) * 4
        row = tile_rgba[src:src + tw * 4]
        page_pixels[dst:dst + tw * 4] = row
        if extrude:
            page_pixels[dst - 4:dst] = row[:4]
            page_pixels[dst + tw * 4:dst + (tw + 1) * 4] = row[-4:]
    if extrude:
        span_bytes = (tw + 2) * 4
        top_src = (ty * page_w + (tx - 1)) * 4
        top_dst = ((ty - 1) * page_w + (tx - 1)) * 4
        page_pixels[top_dst:top_dst + span_bytes] = page_pixels[top_src:top_src + span_bytes]
        bot_src = ((ty + th - 1) * page_w + (tx - 1)) * 4
        bot_dst = ((ty + th) * page_w + (tx - 1)) * 4
        page_pixels[bot_dst:bot_dst + span_bytes] = page_pixels[bot_src:bot_src + span_bytes]


@dataclass(frozen=True)
class SpriteMapBakeResult:
    nsm1_body: bytes
    nat2_bytes: bytes | None
    atlas_guid: int
    variant: int
    row_count: int
    physical_tile_count: int
    source_texture_guids: tuple[int, ...]


def bake_sprite_map(
    spec: dict,
    nrg1_by_guid: dict[int, bytes],
    *,
    variant: int = 0,
    check_size=None,
    path: str = "",
) -> SpriteMapBakeResult:
    """Compile a SpriteMap JSON specification into deterministic NSM1 body + NAT2 pages."""
    if not isinstance(spec, dict):
        raise CookError("sprite_map_invalid_spec", path=path)
    if not isinstance(nrg1_by_guid, dict):
        raise CookError("sprite_map_invalid_sources", path=path)

    allowed_top = {
        "schema", "atlasGuid", "variant", "maxSize", "maxPages", "premultiply", "extrude",
        "allowRotation", "scale", "sprites",
    }
    unknown = set(spec) - allowed_top
    if unknown:
        raise CookError("sprite_map_unknown_fields", path=path, fields=sorted(unknown))
    schema = spec.get("schema", 1)
    if isinstance(schema, bool) or not isinstance(schema, int) or schema != 1:
        raise CookError("sprite_map_unsupported_schema", path=path, schema=schema)

    declared_atlas_guid = 0
    if "atlasGuid" in spec and spec["atlasGuid"] is not None:
        declared_atlas_guid = parse_guid_u64(spec["atlasGuid"])

    map_variant = spec.get("variant", variant)
    if isinstance(map_variant, bool) or not isinstance(map_variant, int) or not 0 <= map_variant <= 0xFFFFFFFF:
        raise CookError("sprite_map_invalid_variant", path=path, variant=map_variant)

    max_size = spec.get("maxSize", 2048)
    max_pages = spec.get("maxPages", MAX_PAGES)
    premultiply = spec.get("premultiply", True)
    extrude = spec.get("extrude", True)
    allow_rotation = spec.get("allowRotation", True)
    default_scale = spec.get("scale", [1, 1])

    if (isinstance(max_size, bool) or not isinstance(max_size, int) or not 3 <= max_size <= MAX_DIMENSION
            or isinstance(max_pages, bool) or not isinstance(max_pages, int) or not 1 <= max_pages <= MAX_PAGES
            or not isinstance(premultiply, bool) or not isinstance(extrude, bool)
            or not isinstance(allow_rotation, bool)):
        raise CookError("sprite_map_invalid_params", path=path)

    if (not isinstance(default_scale, list) or len(default_scale) != 2):
        raise CookError("sprite_map_invalid_scale", path=path, scale=default_scale)
    def_m, def_n = _reduce_scale(default_scale[0], default_scale[1], path=path)

    sprites_in = spec.get("sprites")
    if not isinstance(sprites_in, list) or not 1 <= len(sprites_in) <= MAX_TILES:
        raise CookError("sprite_map_invalid_sprites", path=path, count=len(sprites_in) if isinstance(sprites_in, list) else -1)

    allowed_sprite = {
        "guid", "sourceTexture", "slice", "crop", "autoTrim", "pixelsPerUnit", "pivot",
        "pivotOrigin", "border", "scale", "contour", "forceRotate", "transparent",
    }

    parsed_rows = []
    seen_sprite_guids: set[int] = set()
    used_sources: set[int] = set()

    for idx, sp in enumerate(sprites_in):
        if not isinstance(sp, dict) or (set(sp) - allowed_sprite):
            raise CookError("sprite_invalid_entry", path=path, index=idx)
        sp_guid = parse_guid_u64(sp.get("guid"))
        if sp_guid in seen_sprite_guids:
            raise CookError("duplicate_sprite_guid", path=path, guid=format_guid(sp_guid))
        seen_sprite_guids.add(sp_guid)

        src_guid = parse_guid_u64(sp.get("sourceTexture"))
        if src_guid not in nrg1_by_guid:
            raise CookError("missing_source_texture", path=path, spriteGuid=format_guid(sp_guid),
                            sourceTexture=format_guid(src_guid))
        used_sources.add(src_guid)
        src_w, src_h, src_px = _decode_nrg1(nrg1_by_guid[src_guid], format_guid(src_guid))

        sl = sp.get("slice", [0, 0, src_w, src_h])
        if not isinstance(sl, list) or len(sl) != 4 or any(type(v) is not int for v in sl):
            raise CookError("invalid_slice", path=path, guid=format_guid(sp_guid))
        sx, sy, sw, sh = sl
        if sx < 0 or sy < 0 or sw <= 0 or sh <= 0 or sx + sw > src_w or sy + sh > src_h:
            raise CookError("slice_out_of_bounds", path=path, guid=format_guid(sp_guid), slice=sl, source=[src_w, src_h])

        ppu = _clean_f32(sp.get("pixelsPerUnit", 1.0), "pixelsPerUnit", guid=format_guid(sp_guid))
        if ppu <= 0.0 or not (_is_f32_finite(float(sw) / ppu) and _is_f32_finite(float(sh) / ppu)):
            raise CookError("invalid_pixels_per_unit", path=path, guid=format_guid(sp_guid), pixelsPerUnit=ppu)

        pv = sp.get("pivot", [0.5, 0.5])
        if not isinstance(pv, list) or len(pv) != 2:
            raise CookError("invalid_pivot", path=path, guid=format_guid(sp_guid))
        px = _clean_f32(pv[0], "pivot.x", guid=format_guid(sp_guid))
        py = _clean_f32(pv[1], "pivot.y", guid=format_guid(sp_guid))
        pv_origin = sp.get("pivotOrigin", "top_left")
        if not isinstance(pv_origin, str) or pv_origin not in ("top_left", "bottom_left"):
            raise CookError("invalid_pivot_origin", path=path, guid=format_guid(sp_guid), pivotOrigin=pv_origin)
        if not (0.0 <= px <= 1.0 and 0.0 <= py <= 1.0):
            raise CookError("pivot_out_of_range", path=path, guid=format_guid(sp_guid), pivot=[px, py])
        if pv_origin == "bottom_left":
            py = _clean_f32(1.0 - py, "pivot.y", guid=format_guid(sp_guid))
            if not (0.0 <= py <= 1.0):
                raise CookError("pivot_out_of_range", path=path, guid=format_guid(sp_guid), pivot=[px, py])

        border = sp.get("border", [0, 0, 0, 0])
        if not isinstance(border, list) or len(border) != 4 or any(type(v) is not int or v < 0 or v > 0xFFFF for v in border):
            raise CookError("invalid_border", path=path, guid=format_guid(sp_guid))
        bl, bt, br, bb = border
        if bl + br > sw or bt + bb > sh:
            raise CookError("border_exceeds_slice", path=path, guid=format_guid(sp_guid), border=border, slice=[sw, sh])

        sp_scale = sp.get("scale")
        if sp_scale is not None:
            if not isinstance(sp_scale, list) or len(sp_scale) != 2:
                raise CookError("invalid_scale", path=path, guid=format_guid(sp_guid))
            sm, sn = _reduce_scale(sp_scale[0], sp_scale[1], guid=format_guid(sp_guid))
        else:
            sm, sn = def_m, def_n

        force_rotate = sp.get("forceRotate", False)
        if not isinstance(force_rotate, bool):
            raise CookError("invalid_force_rotate", path=path, guid=format_guid(sp_guid))
        if force_rotate and not allow_rotation:
            raise CookError("rotation_disabled", path=path, guid=format_guid(sp_guid))

        explicit_transparent = sp.get("transparent", False)
        if not isinstance(explicit_transparent, bool):
            raise CookError("invalid_transparent", path=path, guid=format_guid(sp_guid))

        auto_trim = sp.get("autoTrim", True)
        if not isinstance(auto_trim, bool):
            raise CookError("invalid_auto_trim", path=path, guid=format_guid(sp_guid), autoTrim=auto_trim)

        if explicit_transparent:
            if force_rotate:
                raise CookError("invalid_transparent", path=path, guid=format_guid(sp_guid), reason="forceRotate")
            if "crop" in sp:
                cr = sp["crop"]
                if not isinstance(cr, list) or len(cr) != 4 or any(type(v) is not int for v in cr) or cr != [0, 0, 0, 0]:
                    raise CookError("invalid_crop", path=path, guid=format_guid(sp_guid))
            if "contour" in sp and sp["contour"] is not None:
                raise CookError("invalid_contour", path=path, guid=format_guid(sp_guid), reason="transparent sprite")
            cx = cy = cw = ch = 0
        elif "crop" in sp:
            cr = sp["crop"]
            if not isinstance(cr, list) or len(cr) != 4 or any(type(v) is not int for v in cr):
                raise CookError("invalid_crop", path=path, guid=format_guid(sp_guid))
            cx, cy, cw, ch = cr
            if (cx, cy, cw, ch) == (0, 0, 0, 0):
                pass
            elif cx < 0 or cy < 0 or cw <= 0 or ch <= 0 or cx + cw > sw or cy + ch > sh:
                raise CookError("crop_out_of_bounds", path=path, guid=format_guid(sp_guid), crop=cr, slice=[sw, sh])
        elif auto_trim:
            cx, cy, cw, ch = _auto_trim_slice(src_px, src_w, sx, sy, sw, sh)
        else:
            cx, cy, cw, ch = 0, 0, sw, sh

        is_transparent = (cw == 0 or ch == 0)
        contour_pts: list[tuple[float, float]] = []
        contour_idx: list[int] = []
        if not is_transparent and "contour" in sp and sp["contour"] is not None:
            contour_pts, contour_idx = triangulate_contour(
                sp["contour"], cx + cw, cy + ch, min_x=cx, min_y=cy, sprite_guid=format_guid(sp_guid)
            )

        scaled_w = scaled_h = 0
        scaled_rgba = bytearray()
        if not is_transparent:
            scaled_w = _checked_scaled_dim(cw, sm, sn, guid=format_guid(sp_guid))
            scaled_h = _checked_scaled_dim(ch, sm, sn, guid=format_guid(sp_guid))
            scaled_rgba = _extract_and_scale_rgba(
                src_px, src_w, sx + cx, sy + cy, cw, ch, scaled_w, scaled_h, premultiply
            )

        parsed_rows.append({
            "guid": sp_guid,
            "source_guid": src_guid,
            "slice": (sx, sy, sw, sh),
            "crop": (0, 0, 0, 0) if is_transparent else (cx, cy, cw, ch),
            "ppu": ppu,
            "pivot": (px, py),
            "border": (bl, bt, br, bb),
            "scale": (sm, sn),
            "transparent": is_transparent,
            "force_rotate": force_rotate,
            "scaled_w": scaled_w,
            "scaled_h": scaled_h,
            "scaled_rgba": scaled_rgba,
            "contour_pts": contour_pts,
            "contour_idx": contour_idx,
            "rotated": False,
        })

    # Pack non-empty sprites deterministically into NAT2 pages per sprite.md §2.3.2.
    non_empty = [r for r in parsed_rows if not r["transparent"]]
    nat2_bytes: bytes | None = None
    atlas_guid = 0
    nat2_sha256 = b"\x00" * 32

    if non_empty:
        if declared_atlas_guid == 0:
            raise CookError("missing_atlas_guid", path=path)
        atlas_guid = declared_atlas_guid
        if atlas_guid in seen_sprite_guids or atlas_guid in used_sources:
            raise CookError("atlas_guid_collision", path=path, atlasGuid=format_guid(atlas_guid))

        # Sort by longest side desc, shortest side desc, sprite GUID asc.
        pack_order = sorted(
            non_empty,
            key=lambda r: (-max(r["scaled_w"], r["scaled_h"]), -min(r["scaled_w"], r["scaled_h"]), r["guid"]),
        )

        pages: list[tuple[int, int, list[tuple[dict, int, int, int, int, bool]]]] = []
        x = y = shelf = page_w = 0
        packed_page: list[tuple[dict, int, int, int, int, bool]] = []

        def _candidates(row: dict) -> list[tuple[int, int, bool]]:
            w0, h0 = row["scaled_w"], row["scaled_h"]
            if row["force_rotate"]:
                return [(h0, w0, True)]
            if allow_rotation and w0 != h0:
                return [(w0, h0, False), (h0, w0, True)]
            return [(w0, h0, False)]

        def _pick_on_shelf(cands: list[tuple[int, int, bool]], cur_x: int, cur_y: int, cur_shelf: int):
            best = None
            for w, h, rot in cands:
                if cur_x + w + 2 <= max_size and cur_y + max(cur_shelf, h + 2) <= max_size:
                    inc = max(cur_shelf, h + 2) - cur_shelf
                    # Minimize shelf height increase; tie-break favors non-rotated (rot=False < True).
                    score = (inc, int(rot))
                    if best is None or score < best[0]:
                        best = (score, w, h, rot)
            return best

        for row in pack_order:
            cands = _candidates(row)
            if not any(w + 2 <= max_size and h + 2 <= max_size for w, h, _ in cands):
                raise CookError("oversized_tile", path=path, guid=format_guid(row["guid"]),
                                size=[row["scaled_w"], row["scaled_h"]], maxSize=max_size)

            choice = _pick_on_shelf(cands, x, y, shelf)
            if choice is None:
                # Start a new shelf on current page.
                x, y, shelf = 0, y + shelf, 0
                choice = _pick_on_shelf(cands, x, y, shelf)
            if choice is None:
                # Open a new page.
                if len(pages) + 1 >= max_pages:
                    raise CookError("atlas_full", path=path, guid=format_guid(row["guid"]),
                                    maxSize=max_size, maxPages=max_pages)
                pages.append((page_w, y + shelf, packed_page))
                x = y = shelf = page_w = 0
                packed_page = []
                choice = _pick_on_shelf(cands, x, y, shelf)
                if choice is None:
                    raise CookError("oversized_tile", path=path, guid=format_guid(row["guid"]),
                                    size=[row["scaled_w"], row["scaled_h"]], maxSize=max_size)

            _, pw, ph, rotated = choice
            row["rotated"] = rotated
            packed_page.append((row, x + 1, y + 1, pw, ph, rotated))
            x += pw + 2
            page_w = max(page_w, x)
            shelf = max(shelf, ph + 2)

        pages.append((page_w, y + shelf, packed_page))

        page_count = len(pages)
        tile_count = len(non_empty)
        tile_offset = 20 + page_count * 16
        pixel_offset = tile_offset + tile_count * 20
        total_bytes = pixel_offset + sum(w * h * 4 for w, h, _ in pages)
        if check_size is not None:
            check_size(total_bytes)
        if total_bytes > MAX_FILE_BYTES or total_bytes > 0xFFFFFFFF:
            raise CookError("atlas_too_large", path=path, bytes=total_bytes, limit=MAX_FILE_BYTES)

        nat2_buf = bytearray(total_bytes)
        nat2_flags = (NAT2_FLAG_PREMULTIPLY if premultiply else 0) | (NAT2_FLAG_EXTRUDE if extrude else 0)
        NAT2_HEADER_STRUCT.pack_into(nat2_buf, 0, NAT2_MAGIC, nat2_flags, page_count, tile_count, 0)

        all_tiles: list[tuple[int, int, int, int, int, int]] = []
        cur_px_off = pixel_offset
        for page_idx, (pw, ph, p_tiles) in enumerate(pages):
            p_bytes = pw * ph * 4
            NAT2_PAGE_STRUCT.pack_into(nat2_buf, 20 + page_idx * 16, pw, ph, cur_px_off, p_bytes, 0)
            page_view = memoryview(nat2_buf)[cur_px_off:cur_px_off + p_bytes]
            for row, tx, ty, tw, th, rotated in p_tiles:
                rgba = rotate_cw_rgba(row["scaled_rgba"], row["scaled_w"], row["scaled_h"]) if rotated else row["scaled_rgba"]
                _blit_prepared_tile(page_view, pw, tx, ty, tw, th, rgba, extrude)
                all_tiles.append((row["guid"], tx, ty, tw, th, page_idx))
            cur_px_off += p_bytes

        # Write NAT2 tiles strictly ascending by sprite GUID.
        all_tiles.sort(key=lambda t: t[0])
        t_pos = tile_offset
        for sp_guid, tx, ty, tw, th, page_idx in all_tiles:
            NAT2_TILE_STRUCT.pack_into(nat2_buf, t_pos, sp_guid, tx, ty, tw, th, page_idx, 0)
            t_pos += 20

        nat2_bytes = bytes(nat2_buf)
        nat2_sha256 = hashlib.sha256(nat2_bytes).digest()

    # Build NSM1 binary body (rows sorted strictly ascending by sprite GUID).
    parsed_rows.sort(key=lambda r: r["guid"])
    contour_blob = bytearray()
    row_blob = bytearray()
    for row in parsed_rows:
        sx, sy, sw, sh = row["slice"]
        cx, cy, cw, ch = row["crop"]
        bl, bt, br, bb = row["border"]
        sm, sn = row["scale"]
        flags = 0
        if row["transparent"]:
            flags |= NSM1_FLAG_TRANSPARENT
        elif row["rotated"]:
            flags |= NSM1_FLAG_ROTATED_CW

        if row["contour_pts"]:
            c_off = len(contour_blob)
            c_vc = len(row["contour_pts"])
            c_ic = len(row["contour_idx"])
            for vx, vy in row["contour_pts"]:
                contour_blob.extend(struct.pack("<ff", vx, vy))
            for tri_i in row["contour_idx"]:
                contour_blob.extend(struct.pack("<I", tri_i))
        else:
            c_off = c_vc = c_ic = 0

        row_blob.extend(NSM1_ROW_STRUCT.pack(
            row["guid"],
            row["source_guid"],
            sx, sy, sw, sh,
            cx, cy, cw, ch,
            row["ppu"],
            row["pivot"][0],
            row["pivot"][1],
            bl, bt, br, bb,
            flags,
            sm,
            sn,
            c_off,
            c_vc,
            c_ic,
            0,
        ))

    header = NSM1_HEADER_STRUCT.pack(
        NSM1_MAGIC,
        NSM1_VERSION,
        NSM1_ROW_STRIDE,
        map_variant,
        len(parsed_rows),
        atlas_guid,
        nat2_sha256,
        len(contour_blob),
        0,
    )
    nsm1_body = bytes(header + row_blob + contour_blob)
    return SpriteMapBakeResult(
        nsm1_body=nsm1_body,
        nat2_bytes=nat2_bytes,
        atlas_guid=atlas_guid,
        variant=map_variant,
        row_count=len(parsed_rows),
        physical_tile_count=len(non_empty),
        source_texture_guids=tuple(sorted(used_sources)),
    )


def validate_nat2(nat2_bytes: bytes) -> dict:
    """Strictly validate a NAT2 payload per sprite.md §2.1."""
    if not isinstance(nat2_bytes, (bytes, bytearray, memoryview)):
        raise CookError("nat2_invalid_buffer")
    if len(nat2_bytes) > MAX_FILE_BYTES:
        raise CookError("nat2_oversized", size=len(nat2_bytes), limit=MAX_FILE_BYTES)
    if len(nat2_bytes) < NAT2_HEADER_STRUCT.size:
        raise CookError("nat2_truncated_header", size=len(nat2_bytes))
    magic, flags, page_count, tile_count, reserved = NAT2_HEADER_STRUCT.unpack_from(nat2_bytes, 0)
    if magic != NAT2_MAGIC:
        raise CookError("nat2_bad_magic", magic=magic.hex())
    if flags & ~NAT2_VALID_FLAGS or reserved != 0:
        raise CookError("nat2_invalid_flags", flags=flags, reserved=reserved)
    if not 1 <= page_count <= MAX_PAGES:
        raise CookError("nat2_invalid_page_count", pageCount=page_count)
    if not 1 <= tile_count <= MAX_TILES:
        raise CookError("nat2_invalid_tile_count", tileCount=tile_count)

    tile_base = 20 + page_count * 16
    pixel_base = tile_base + tile_count * 20
    if pixel_base > len(nat2_bytes):
        raise CookError("nat2_truncated_tables", size=len(nat2_bytes), required=pixel_base)

    pages = []
    expected_px_off = pixel_base
    for p_i in range(page_count):
        pw, ph, p_off, p_bytes, p_res = NAT2_PAGE_STRUCT.unpack_from(nat2_bytes, 20 + p_i * 16)
        if not (3 <= pw <= MAX_DIMENSION and 3 <= ph <= MAX_DIMENSION) or p_res != 0:
            raise CookError("nat2_invalid_page", page=p_i, width=pw, height=ph, reserved=p_res)
        expected_bytes = pw * ph * 4
        if p_bytes != expected_bytes:
            raise CookError("nat2_page_bytes_mismatch", page=p_i, expected=expected_bytes, actual=p_bytes)
        if p_off != expected_px_off or p_off > len(nat2_bytes) or p_bytes > len(nat2_bytes) - p_off:
            raise CookError("nat2_page_offset_invalid", page=p_i, offset=p_off, expected=expected_px_off)
        expected_px_off = p_off + p_bytes
        pages.append({"width": pw, "height": ph, "pixel_offset": p_off, "pixel_bytes": p_bytes})

    if expected_px_off != len(nat2_bytes):
        raise CookError("nat2_trailing_bytes", consumed=expected_px_off, actual=len(nat2_bytes))

    tiles = []
    per_page_boxes: list[list[tuple[int, int, int, int]]] = [[] for _ in range(page_count)]
    prev_guid = 0
    for t_i in range(tile_count):
        t_guid, x, y, w, h, page_idx, t_res = NAT2_TILE_STRUCT.unpack_from(nat2_bytes, tile_base + t_i * 20)
        if t_guid == 0 or t_guid <= prev_guid or t_res != 0:
            raise CookError("nat2_invalid_tile_header", tile=t_i, guid=f"{t_guid:016x}", reserved=t_res)
        prev_guid = t_guid
        if page_idx >= page_count:
            raise CookError("nat2_tile_page_oob", tile=t_i, guid=f"{t_guid:016x}", page=page_idx, pageCount=page_count)
        pw, ph = pages[page_idx]["width"], pages[page_idx]["height"]
        if x < 1 or y < 1 or w == 0 or h == 0 or x + w + 1 > pw or y + h + 1 > ph:
            raise CookError("nat2_tile_bounds", tile=t_i, guid=f"{t_guid:016x}", rect=[x, y, w, h], pageSize=[pw, ph])
        # Verify 1px extruded borders do not overlap any prior tile on the same page.
        box = (x - 1, y - 1, x + w + 1, y + h + 1)
        for ox0, oy0, ox1, oy1 in per_page_boxes[page_idx]:
            if box[0] < ox1 and ox0 < box[2] and box[1] < oy1 and oy0 < box[3]:
                raise CookError("nat2_tile_overlap", tile=t_i, guid=f"{t_guid:016x}", page=page_idx)
        per_page_boxes[page_idx].append(box)
        tiles.append({"guid": t_guid, "x": x, "y": y, "w": w, "h": h, "page": page_idx})

    return {"flags": flags, "pages": pages, "tiles": tiles}


def decode_and_validate_nsm1(nsm1_body: bytes, nat2_bytes: bytes | None = None) -> dict:
    """Strictly decode and validate an NSM1 SpriteMap body (and cross-check NAT2 if provided)."""
    if not isinstance(nsm1_body, (bytes, bytearray, memoryview)):
        raise CookError("nsm1_invalid_buffer")
    if len(nsm1_body) > MAX_FILE_BYTES:
        raise CookError("nsm1_oversized", size=len(nsm1_body), limit=MAX_FILE_BYTES)
    if len(nsm1_body) < NSM1_HEADER_SIZE:
        raise CookError("nsm1_truncated_header", size=len(nsm1_body))
    (magic, version, row_stride, variant, row_count, atlas_guid,
     nat2_sha, contour_bytes, reserved) = NSM1_HEADER_STRUCT.unpack_from(nsm1_body, 0)
    if magic != NSM1_MAGIC:
        raise CookError("nsm1_bad_magic", magic=magic.hex())
    if version != NSM1_VERSION or row_stride != NSM1_ROW_STRIDE or reserved != 0:
        raise CookError("nsm1_invalid_header", version=version, rowStride=row_stride, reserved=reserved)
    if not 1 <= row_count <= MAX_TILES:
        raise CookError("nsm1_invalid_row_count", rowCount=row_count)

    contour_base = NSM1_HEADER_SIZE + row_count * NSM1_ROW_STRIDE
    if contour_base + contour_bytes != len(nsm1_body):
        raise CookError("nsm1_length_mismatch", expected=contour_base + contour_bytes, actual=len(nsm1_body))

    rows = []
    prev_guid = 0
    non_empty_rows = []
    contour_cursor = 0
    for i in range(row_count):
        off = NSM1_HEADER_SIZE + i * NSM1_ROW_STRIDE
        (sp_guid, src_guid, sx, sy, sw, sh, cx, cy, cw, ch,
         ppu, pv_x, pv_y, bl, bt, br, bb, flags, sm, sn,
         c_off, c_vc, c_ic, r_res) = NSM1_ROW_STRUCT.unpack_from(nsm1_body, off)
        if sp_guid == 0 or src_guid == 0 or sp_guid <= prev_guid or r_res != 0:
            raise CookError("nsm1_invalid_row_key", row=i, guid=f"{sp_guid:016x}")
        if atlas_guid != 0 and (sp_guid == atlas_guid or src_guid == atlas_guid):
            raise CookError("nsm1_atlas_guid_collision", row=i, atlasGuid=f"{atlas_guid:016x}")
        prev_guid = sp_guid
        if flags & ~NSM1_VALID_FLAGS:
            raise CookError("nsm1_unknown_flags", row=i, guid=f"{sp_guid:016x}", flags=flags)
        if (sw == 0 or sh == 0 or sx + sw > 0xFFFF or sy + sh > 0xFFFF
                or not (math.isfinite(ppu) and ppu > 0.0
                        and _is_f32_finite(float(sw) / ppu) and _is_f32_finite(float(sh) / ppu)
                        and math.isfinite(pv_x) and math.isfinite(pv_y)
                        and 0.0 <= pv_x <= 1.0 and 0.0 <= pv_y <= 1.0)):
            raise CookError("nsm1_invalid_geometry", row=i, guid=f"{sp_guid:016x}")
        if _is_neg_zero(ppu) or _is_neg_zero(pv_x) or _is_neg_zero(pv_y):
            raise CookError("nsm1_negative_zero", row=i, guid=f"{sp_guid:016x}")
        if bl + br > sw or bt + bb > sh:
            raise CookError("nsm1_border_oob", row=i, guid=f"{sp_guid:016x}")
        if sm == 0 or sn == 0 or math.gcd(sm, sn) != 1:
            raise CookError("nsm1_invalid_scale", row=i, guid=f"{sp_guid:016x}", scale=[sm, sn])

        is_transparent = bool(flags & NSM1_FLAG_TRANSPARENT)
        is_rotated = bool(flags & NSM1_FLAG_ROTATED_CW)
        if is_transparent:
            if is_rotated or (cx, cy, cw, ch) != (0, 0, 0, 0) or (c_off, c_vc, c_ic) != (0, 0, 0):
                raise CookError("nsm1_invalid_transparent_row", row=i, guid=f"{sp_guid:016x}")
        else:
            if cw == 0 or ch == 0 or cx + cw > sw or cy + ch > sh:
                raise CookError("nsm1_crop_oob", row=i, guid=f"{sp_guid:016x}")
            _checked_scaled_dim(cw, sm, sn, row=i, guid=f"{sp_guid:016x}")
            _checked_scaled_dim(ch, sm, sn, row=i, guid=f"{sp_guid:016x}")

        contour_pts = []
        contour_idx = []
        if c_vc or c_ic:
            if c_vc < 3 or c_vc > MAX_CONTOUR_VERTICES or c_ic < 3 or c_ic % 3 != 0:
                raise CookError("nsm1_invalid_contour_counts", row=i, guid=f"{sp_guid:016x}")
            need = c_vc * 8 + c_ic * 4
            if c_off != contour_cursor or c_off + need > contour_bytes:
                raise CookError("nsm1_contour_span_invalid", row=i, guid=f"{sp_guid:016x}")
            abs_c = contour_base + c_off
            for vi in range(c_vc):
                vx, vy = struct.unpack_from("<ff", nsm1_body, abs_c + vi * 8)
                if not (math.isfinite(vx) and math.isfinite(vy) and cx <= vx <= cx + cw and cy <= vy <= cy + ch):
                    raise CookError("nsm1_contour_vertex_oob", row=i, guid=f"{sp_guid:016x}")
                if _is_neg_zero(vx) or _is_neg_zero(vy):
                    raise CookError("nsm1_negative_zero", row=i, guid=f"{sp_guid:016x}")
                contour_pts.append((vx, vy))
            idx_base = abs_c + c_vc * 8
            double_area_sum = 0.0
            for ii in range(c_ic):
                (ti,) = struct.unpack_from("<I", nsm1_body, idx_base + ii * 4)
                if ti >= c_vc:
                    raise CookError("nsm1_contour_index_oob", row=i, guid=f"{sp_guid:016x}", index=ti, vertexCount=c_vc)
                contour_idx.append(ti)
            for t in range(0, c_ic, 3):
                p0 = contour_pts[contour_idx[t]]
                p1 = contour_pts[contour_idx[t + 1]]
                p2 = contour_pts[contour_idx[t + 2]]
                cross = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p1[1] - p0[1]) * (p2[0] - p0[0])
                double_area_sum += abs(cross)
            if not (double_area_sum > 1e-6):
                raise CookError("nsm1_contour_zero_area", row=i, guid=f"{sp_guid:016x}")
            contour_cursor += need
        elif c_off != 0:
            raise CookError("nsm1_nonzero_empty_contour_offset", row=i, guid=f"{sp_guid:016x}")

        entry = {
            "guid": sp_guid,
            "source_guid": src_guid,
            "slice": (sx, sy, sw, sh),
            "crop": (cx, cy, cw, ch),
            "pixels_per_unit": ppu,
            "pivot": (pv_x, pv_y),
            "border": (bl, bt, br, bb),
            "flags": flags,
            "rotated": is_rotated,
            "transparent": is_transparent,
            "scale": (sm, sn),
            "contour_vertices": contour_pts,
            "contour_indices": contour_idx,
        }
        rows.append(entry)
        if not is_transparent:
            non_empty_rows.append(entry)

    if contour_cursor != contour_bytes:
        raise CookError("nsm1_unconsumed_contours", consumed=contour_cursor, total=contour_bytes)

    if not non_empty_rows:
        if atlas_guid != 0 or nat2_sha != b"\x00" * 32 or nat2_bytes is not None:
            raise CookError("nsm1_transparent_map_has_atlas", atlasGuid=f"{atlas_guid:016x}")
        return {"variant": variant, "atlas_guid": 0, "nat2_sha256": nat2_sha, "rows": rows, "nat2": None}

    if atlas_guid == 0 or nat2_sha == b"\x00" * 32:
        raise CookError("nsm1_missing_atlas_binding")

    decoded_nat2 = None
    if nat2_bytes is not None:
        actual_sha = hashlib.sha256(nat2_bytes).digest()
        if actual_sha != nat2_sha:
            raise CookError("nsm1_nat2_sha_mismatch", expected=nat2_sha.hex(), actual=actual_sha.hex())
        decoded_nat2 = validate_nat2(nat2_bytes)
        tiles = decoded_nat2["tiles"]
        if len(tiles) != len(non_empty_rows):
            raise CookError("nsm1_nat2_count_mismatch", rows=len(non_empty_rows), tiles=len(tiles))
        for row, tile in zip(non_empty_rows, tiles):
            if row["guid"] != tile["guid"]:
                raise CookError("nsm1_nat2_guid_mismatch", rowGuid=f"{row['guid']:016x}", tileGuid=f"{tile['guid']:016x}")
            sm, sn = row["scale"]
            _, _, cw, ch = row["crop"]
            ew = _checked_scaled_dim(cw, sm, sn)
            eh = _checked_scaled_dim(ch, sm, sn)
            if row["rotated"]:
                ew, eh = eh, ew
            if (tile["w"], tile["h"]) != (ew, eh):
                raise CookError(
                    "nsm1_nat2_size_mismatch",
                    guid=f"{row['guid']:016x}",
                    expected=[ew, eh],
                    actual=[tile["w"], tile["h"]],
                )

    return {
        "variant": variant,
        "atlas_guid": atlas_guid,
        "nat2_sha256": nat2_sha,
        "rows": rows,
        "nat2": decoded_nat2,
    }


def sprite_map_asset(asset, assets, outputs, check_size=None) -> SpriteMapBakeResult:
    """Convenience entry cooking a SpriteMap Asset against cooked NRG1 Texture outputs."""
    spec = document(asset.data, asset.name)
    merged = dict(spec)
    merged.update(asset.params)
    nrg1_map: dict[int, bytes] = {}
    non_texture_guids: dict[int, str] = {}
    for dep_hex in asset.deps:
        if dep_hex not in assets:
            raise CookError("missing_source_texture", path=asset.name, sourceTexture=dep_hex)
        dep_asset = assets[dep_hex]
        dep_u64 = parse_guid_u64(dep_hex)
        if dep_asset.kind == "Texture":
            if dep_hex not in outputs:
                raise CookError("missing_source_texture", path=asset.name, sourceTexture=dep_hex)
            nrg1_map[dep_u64] = outputs[dep_hex]
        else:
            non_texture_guids[dep_u64] = dep_asset.kind
    sprites_raw = merged.get("sprites")
    if isinstance(sprites_raw, list):
        for sp in sprites_raw:
            if isinstance(sp, dict) and "sourceTexture" in sp:
                sg = parse_guid_u64(sp["sourceTexture"])
                if sg in non_texture_guids:
                    raise CookError("source_texture_kind_mismatch", path=asset.name,
                                    sourceTexture=format_guid(sg), actualKind=non_texture_guids[sg])
    res = bake_sprite_map(merged, nrg1_map, check_size=check_size, path=asset.name)
    if res.atlas_guid != 0 and res.atlas_guid == parse_guid_u64(asset.id):
        raise CookError("atlas_guid_collision", path=asset.name, atlasGuid=format_guid(res.atlas_guid))
    return res
