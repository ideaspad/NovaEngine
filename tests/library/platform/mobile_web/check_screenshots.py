"""Pure-Python 3.11+ PNG decoder and mobile Web screenshot pixel verifier (LBSHIP-05).

Decodes PNG files using only the Python standard library (zlib + struct, no
Pillow/pngjs) and enforces the NovaEngine SPEC-010 composited pixel rules from
tests/library/platform/web/verify.cjs:
  - Strict SHA-256 pinning and symlink/reparse rejection before decoding
  - Portrait / landscape viewport and optional fixed-aspect DOM canvas validation
  - 9-point center red/green swatch verification (dx, dy in {-0.4, 0, 0.4})
  - 16-point dark background border verification (remaining 5x5 grid points at +/-0.6)
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import re
import stat
import struct
import sys
import zlib

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_mobile as vm

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
MAX_PNG_DIMENSION = 16384
MAX_PNG_PIXELS = 64_000_000
MAX_TOLERANCE = 16

GRID_OFFSETS = (-0.6, -0.4, 0.0, 0.4, 0.6)
VALID_COLORS = ("red", "green")
VALID_ORIENTATIONS = ("portrait", "landscape")
VALID_ALPHAS = (128, 255)
VALID_TARGETS = ("android-chrome", "ios-safari")
VALID_PACKAGES = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_VALID_BIT_DEPTHS: dict[int, tuple[int, ...]] = {
    0: (1, 2, 4, 8, 16),  # Grayscale
    2: (8, 16),           # Truecolor RGB
    3: (1, 2, 4, 8),      # Indexed-color
    4: (8, 16),           # Grayscale + Alpha
    6: (8, 16),           # Truecolor + Alpha (RGBA)
}
_CHANNELS_PER_COLOR_TYPE: dict[int, int] = {
    0: 1,
    2: 3,
    3: 1,
    4: 2,
    6: 4,
}
_ADAM7_PASSES: tuple[tuple[int, int, int, int], ...] = (
    (0, 0, 8, 8),
    (4, 0, 8, 8),
    (0, 4, 4, 8),
    (2, 0, 4, 4),
    (0, 2, 2, 4),
    (1, 0, 2, 2),
    (0, 1, 1, 2),
)


class ScreenshotError(ValueError):
    """Raised when PNG decoding, SHA-256 pinning, or pixel verification fails."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise ScreenshotError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_number(value: object) -> bool:
    return ((type(value) is int and abs(value) <= sys.float_info.max)
            or (type(value) is float and math.isfinite(value)))


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _js_round(value: float) -> int:
    return int(math.floor(value + 0.5))


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _check_plain(path: Path) -> None:
    try:
        st = path.lstat()
    except OSError as exc:
        raise ScreenshotError(f"cannot stat path {path}: {exc}") from exc
    if stat.S_ISLNK(st.st_mode) or (
        getattr(st, "st_file_attributes", 0)
        & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise ScreenshotError(f"linked or reparse entry rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise ScreenshotError(f"unsupported file type: {path}")


def load_pinned_bytes(path: Path, expected_sha256: str) -> bytes:
    """Read a regular non-symlink file and verify its exact SHA-256 digest."""
    _require(_is_digest(expected_sha256), f"invalid sha256 pin for {path}: {expected_sha256!r}")
    _check_plain(path)
    _require(path.is_file(), f"missing regular file: {path}")
    raw = path.read_bytes()
    actual = sha256_bytes(raw)
    _require(
        actual == expected_sha256,
        f"digest mismatch for {path}: expected {expected_sha256}, got {actual}",
    )
    return raw


def _load_pinned_json(path: Path, expected_sha256: str) -> dict:
    raw = load_pinned_bytes(path, expected_sha256)

    def unique_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for key, value in pairs:
            if key in obj:
                raise ScreenshotError(f"duplicate JSON key {key!r} in {path}")
            obj[key] = value
        return obj

    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ScreenshotError(f"invalid JSON in {path}: {exc}") from exc
    _require(isinstance(parsed, dict), f"expected JSON object in {path}")
    return parsed


@dataclass(frozen=True)
class PngImage:
    """Decoded RGBA8 PNG image."""

    width: int
    height: int
    bit_depth: int
    color_type: int
    interlace: int
    rgba: bytes

    def pixel(self, x: int, y: int) -> tuple[int, int, int, int]:
        if not (_is_int(x) and _is_int(y) and 0 <= x < self.width and 0 <= y < self.height):
            raise ScreenshotError(f"pixel coordinate out of bounds: ({x}, {y}) for {self.width}x{self.height}")
        off = 4 * (y * self.width + x)
        return (self.rgba[off], self.rgba[off + 1], self.rgba[off + 2], self.rgba[off + 3])


@dataclass(frozen=True)
class CanvasRect:
    """Canvas bounding rectangle in PNG image pixel coordinates."""

    left: float
    top: float
    width: float
    height: float

    def to_dict(self) -> dict[str, float]:
        return {
            "left": self.left,
            "top": self.top,
            "width": self.width,
            "height": self.height,
        }


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter_scanline(ftype: int, raw_line: memoryview, prior: bytearray, bpp: int) -> bytearray:
    length = len(raw_line)
    if ftype == 0:
        return bytearray(raw_line)
    recon = bytearray(length)
    if ftype == 1:
        for i in range(length):
            a = recon[i - bpp] if i >= bpp else 0
            recon[i] = (raw_line[i] + a) & 0xFF
        return recon
    if ftype == 2:
        for i in range(length):
            recon[i] = (raw_line[i] + prior[i]) & 0xFF
        return recon
    if ftype == 3:
        for i in range(length):
            a = recon[i - bpp] if i >= bpp else 0
            b = prior[i]
            recon[i] = (raw_line[i] + ((a + b) >> 1)) & 0xFF
        return recon
    if ftype == 4:
        for i in range(length):
            a = recon[i - bpp] if i >= bpp else 0
            b = prior[i]
            c = prior[i - bpp] if i >= bpp else 0
            recon[i] = (raw_line[i] + _paeth_predictor(a, b, c)) & 0xFF
        return recon
    raise ScreenshotError(f"unsupported PNG scanline filter type: {ftype}")


def _decode_row_to_rgba(
    recon: bytearray,
    width: int,
    bit_depth: int,
    color_type: int,
    palette: bytes | None,
    trns: bytes | None,
) -> bytearray:
    out = bytearray(width * 4)

    if color_type == 6:
        if bit_depth == 8:
            out[:] = recon
            return out
        # 16-bit RGBA -> high byte of each big-endian channel
        out[0::4] = recon[0::8]
        out[1::4] = recon[2::8]
        out[2::4] = recon[4::8]
        out[3::4] = recon[6::8]
        return out

    if color_type == 2:
        if bit_depth == 8:
            if trns is None:
                out[0::4] = recon[0::3]
                out[1::4] = recon[1::3]
                out[2::4] = recon[2::3]
                out[3::4] = b"\xff" * width
                return out
            tr, tg, tb = struct.unpack(">HHH", trns)
            for x in range(width):
                r = recon[3 * x]
                g = recon[3 * x + 1]
                b = recon[3 * x + 2]
                a = 0 if (r == tr and g == tg and b == tb) else 255
                o = 4 * x
                out[o] = r
                out[o + 1] = g
                out[o + 2] = b
                out[o + 3] = a
            return out
        # 16-bit RGB
        trns_rgb = struct.unpack(">HHH", trns) if trns is not None else None
        for x in range(width):
            s = 6 * x
            r16, g16, b16 = struct.unpack_from(">HHH", recon, s)
            a = 0 if (trns_rgb is not None and (r16, g16, b16) == trns_rgb) else 255
            o = 4 * x
            out[o] = r16 >> 8
            out[o + 1] = g16 >> 8
            out[o + 2] = b16 >> 8
            out[o + 3] = a
        return out

    if color_type == 4:
        if bit_depth == 8:
            out[0::4] = recon[0::2]
            out[1::4] = recon[0::2]
            out[2::4] = recon[0::2]
            out[3::4] = recon[1::2]
            return out
        # 16-bit Grayscale + Alpha
        out[0::4] = recon[0::4]
        out[1::4] = recon[0::4]
        out[2::4] = recon[0::4]
        out[3::4] = recon[2::4]
        return out

    if color_type == 0:
        trns_gray = struct.unpack(">H", trns)[0] if trns is not None else None
        if bit_depth == 8:
            for x in range(width):
                g = recon[x]
                a = 0 if (trns_gray is not None and g == trns_gray) else 255
                o = 4 * x
                out[o] = g
                out[o + 1] = g
                out[o + 2] = g
                out[o + 3] = a
            return out
        if bit_depth == 16:
            for x in range(width):
                g16 = struct.unpack_from(">H", recon, 2 * x)[0]
                g8 = g16 >> 8
                a = 0 if (trns_gray is not None and g16 == trns_gray) else 255
                o = 4 * x
                out[o] = g8
                out[o + 1] = g8
                out[o + 2] = g8
                out[o + 3] = a
            return out
        # 1, 2, 4-bit grayscale
        max_sample = (1 << bit_depth) - 1
        samples_per_byte = 8 // bit_depth
        for x in range(width):
            byte_val = recon[x // samples_per_byte]
            shift = 8 - bit_depth * ((x % samples_per_byte) + 1)
            sample = (byte_val >> shift) & max_sample
            g8 = (sample * 255) // max_sample
            a = 0 if (trns_gray is not None and sample == trns_gray) else 255
            o = 4 * x
            out[o] = g8
            out[o + 1] = g8
            out[o + 2] = g8
            out[o + 3] = a
        return out

    if color_type == 3:
        assert palette is not None
        palette_entries = len(palette) // 3
        samples_per_byte = 8 // bit_depth
        mask = (1 << bit_depth) - 1
        for x in range(width):
            if bit_depth == 8:
                idx = recon[x]
            else:
                byte_val = recon[x // samples_per_byte]
                shift = 8 - bit_depth * ((x % samples_per_byte) + 1)
                idx = (byte_val >> shift) & mask
            _require(idx < palette_entries, f"palette index {idx} out of range (entries={palette_entries})")
            p = 3 * idx
            a = trns[idx] if (trns is not None and idx < len(trns)) else 255
            o = 4 * x
            out[o] = palette[p]
            out[o + 1] = palette[p + 1]
            out[o + 2] = palette[p + 2]
            out[o + 3] = a
        return out

    raise ScreenshotError(f"unsupported PNG color type: {color_type}")


def decode_png(data: bytes) -> PngImage:
    """Decode a PNG byte stream into RGBA8 using only Python stdlib (zlib + struct)."""
    _require(isinstance(data, (bytes, bytearray, memoryview)), "PNG data must be bytes")
    raw_bytes = bytes(data)
    _require(len(raw_bytes) >= 8 and raw_bytes[:8] == PNG_SIGNATURE, "invalid PNG signature")

    offset = 8
    total_len = len(raw_bytes)
    ihdr: tuple[int, int, int, int, int, int, int] | None = None
    palette: bytes | None = None
    trns: bytes | None = None
    idat_chunks: list[bytes] = []
    idat_started = False
    idat_ended = False
    iend_seen = False

    while offset < total_len:
        _require(offset + 12 <= total_len, "truncated PNG chunk header")
        length = struct.unpack_from(">I", raw_bytes, offset)[0]
        _require(length <= 0x7FFFFFFF, f"invalid PNG chunk length: {length}")
        chunk_type = raw_bytes[offset + 4 : offset + 8]
        _require(
            all((65 <= b <= 90) or (97 <= b <= 122) for b in chunk_type),
            f"invalid PNG chunk type: {chunk_type!r}",
        )
        data_start = offset + 8
        data_end = data_start + length
        _require(data_end + 4 <= total_len, f"truncated PNG chunk {chunk_type!r}")
        expected_crc = struct.unpack_from(">I", raw_bytes, data_end)[0]
        actual_crc = zlib.crc32(raw_bytes[offset + 4 : data_end]) & 0xFFFFFFFF
        _require(
            actual_crc == expected_crc,
            f"PNG CRC mismatch in chunk {chunk_type.decode('ascii')}: "
            f"expected 0x{expected_crc:08x}, got 0x{actual_crc:08x}",
        )
        chunk_data = raw_bytes[data_start:data_end]
        offset = data_end + 4

        if ihdr is None:
            _require(chunk_type == b"IHDR", f"first PNG chunk must be IHDR, got {chunk_type!r}")
            _require(length == 13, f"IHDR chunk must be 13 bytes, got {length}")
            width, height, bit_depth, color_type, compression, filter_method, interlace = struct.unpack(
                ">IIBBBBB", chunk_data
            )
            _require(1 <= width <= MAX_PNG_DIMENSION and 1 <= height <= MAX_PNG_DIMENSION,
                     f"invalid PNG dimensions: {width}x{height}")
            _require(width * height <= MAX_PNG_PIXELS,
                     f"PNG pixel count exceeds safety limit: {width}x{height}")
            _require(color_type in _VALID_BIT_DEPTHS, f"unsupported PNG color type: {color_type}")
            _require(
                bit_depth in _VALID_BIT_DEPTHS[color_type],
                f"invalid PNG bit depth {bit_depth} for color type {color_type}",
            )
            _require(compression == 0, f"unsupported PNG compression method: {compression}")
            _require(filter_method == 0, f"unsupported PNG filter method: {filter_method}")
            _require(interlace in (0, 1), f"unsupported PNG interlace method: {interlace}")
            ihdr = (width, height, bit_depth, color_type, compression, filter_method, interlace)
            continue

        _require(chunk_type != b"IHDR", "duplicate IHDR chunk")
        _require(not iend_seen, f"unexpected chunk {chunk_type!r} after IEND")

        if chunk_type == b"IDAT":
            _require(not idat_ended, "non-contiguous IDAT chunks rejected")
            idat_started = True
            idat_chunks.append(chunk_data)
            continue

        if idat_started:
            idat_ended = True

        if chunk_type == b"PLTE":
            _require(not idat_started, "PLTE chunk must precede IDAT")
            _require(palette is None, "duplicate PLTE chunk")
            _require(ihdr[3] not in (0, 4), f"PLTE chunk forbidden for color type {ihdr[3]}")
            _require(length > 0 and length % 3 == 0 and length <= 768, f"invalid PLTE length: {length}")
            palette = chunk_data
        elif chunk_type == b"tRNS":
            _require(not idat_started, "tRNS chunk must precede IDAT")
            _require(trns is None, "duplicate tRNS chunk")
            ctype = ihdr[3]
            _require(ctype in (0, 2, 3), f"tRNS chunk forbidden for color type {ctype}")
            if ctype == 0:
                _require(length == 2, f"tRNS length for grayscale must be 2, got {length}")
            elif ctype == 2:
                _require(length == 6, f"tRNS length for RGB must be 6, got {length}")
            else:
                _require(palette is not None, "tRNS must appear after PLTE for indexed PNG")
                _require(1 <= length <= len(palette) // 3, f"invalid tRNS length {length} for palette")
            trns = chunk_data
        elif chunk_type == b"IEND":
            _require(length == 0, f"IEND chunk must be empty, got {length} bytes")
            iend_seen = True
            _require(offset == total_len, f"trailing {total_len - offset} bytes after IEND")

    _require(ihdr is not None, "missing IHDR chunk")
    _require(iend_seen, "missing IEND chunk")
    _require(len(idat_chunks) > 0, "missing IDAT chunk")

    width, height, bit_depth, color_type, _, _, interlace = ihdr
    if color_type == 3:
        _require(palette is not None, "indexed-color PNG missing required PLTE chunk")

    channels = _CHANNELS_PER_COLOR_TYPE[color_type]
    bits_per_pixel = channels * bit_depth
    bpp = max(1, (bits_per_pixel + 7) // 8)

    def row_bytes(w: int) -> int:
        return (w * bits_per_pixel + 7) // 8

    if interlace == 0:
        expected_size = height * (1 + row_bytes(width))
    else:
        expected_size = 0
        for x0, y0, dx, dy in _ADAM7_PASSES:
            pw = (width - x0 + dx - 1) // dx if width > x0 else 0
            ph = (height - y0 + dy - 1) // dy if height > y0 else 0
            if pw > 0 and ph > 0:
                expected_size += ph * (1 + row_bytes(pw))

    idat_blob = b"".join(idat_chunks)
    decomp = zlib.decompressobj()
    try:
        inflated = decomp.decompress(idat_blob, expected_size + 1)
        if len(inflated) <= expected_size:
            inflated += decomp.flush()
    except zlib.error as exc:
        raise ScreenshotError(f"failed to decompress PNG IDAT stream: {exc}") from exc

    _require(len(inflated) == expected_size,
             f"decompressed PNG byte count mismatch: expected {expected_size}, got {len(inflated)}")
    _require(decomp.eof, "incomplete zlib stream in PNG IDAT")
    _require(decomp.unused_data == b"", "trailing data after zlib stream in PNG IDAT")

    view = memoryview(inflated)
    rgba = bytearray(width * height * 4)

    if interlace == 0:
        rlen = row_bytes(width)
        prior = bytearray(rlen)
        pos = 0
        for y in range(height):
            ftype = view[pos]
            pos += 1
            recon = _unfilter_scanline(ftype, view[pos : pos + rlen], prior, bpp)
            pos += rlen
            prior = recon
            row_rgba = _decode_row_to_rgba(recon, width, bit_depth, color_type, palette, trns)
            row_off = y * width * 4
            rgba[row_off : row_off + width * 4] = row_rgba
    else:
        pos = 0
        for x0, y0, dx, dy in _ADAM7_PASSES:
            pw = (width - x0 + dx - 1) // dx if width > x0 else 0
            ph = (height - y0 + dy - 1) // dy if height > y0 else 0
            if pw == 0 or ph == 0:
                continue
            rlen = row_bytes(pw)
            prior = bytearray(rlen)
            for py in range(ph):
                ftype = view[pos]
                pos += 1
                recon = _unfilter_scanline(ftype, view[pos : pos + rlen], prior, bpp)
                pos += rlen
                prior = recon
                row_rgba = _decode_row_to_rgba(recon, pw, bit_depth, color_type, palette, trns)
                dst_y = y0 + py * dy
                row_base = dst_y * width * 4
                for px in range(pw):
                    dst_x = x0 + px * dx
                    src_off = 4 * px
                    dst_off = row_base + 4 * dst_x
                    rgba[dst_off : dst_off + 4] = row_rgba[src_off : src_off + 4]

    return PngImage(
        width=width,
        height=height,
        bit_depth=bit_depth,
        color_type=color_type,
        interlace=interlace,
        rgba=bytes(rgba),
    )


def _png_chunk(chunk_type: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + chunk_type + payload + struct.pack(">I", crc)


def _filter_scanline(ftype: int, row: bytes, prior: bytes, bpp: int) -> bytes:
    length = len(row)
    if ftype == 0:
        return b"\x00" + row
    out = bytearray(1 + length)
    out[0] = ftype
    if ftype == 1:
        for i in range(length):
            a = row[i - bpp] if i >= bpp else 0
            out[1 + i] = (row[i] - a) & 0xFF
        return bytes(out)
    if ftype == 2:
        for i in range(length):
            out[1 + i] = (row[i] - prior[i]) & 0xFF
        return bytes(out)
    if ftype == 3:
        for i in range(length):
            a = row[i - bpp] if i >= bpp else 0
            b = prior[i]
            out[1 + i] = (row[i] - ((a + b) >> 1)) & 0xFF
        return bytes(out)
    if ftype == 4:
        for i in range(length):
            a = row[i - bpp] if i >= bpp else 0
            b = prior[i]
            c = prior[i - bpp] if i >= bpp else 0
            out[1 + i] = (row[i] - _paeth_predictor(a, b, c)) & 0xFF
        return bytes(out)
    raise ScreenshotError(f"unsupported filter type for PNG encoding: {ftype}")


def encode_png_rgba(
    width: int,
    height: int,
    rgba: bytes,
    *,
    filter_type: int = 0,
    color_type: int = 6,
) -> bytes:
    """Encode an RGBA8 (or RGB8 when color_type=2) image into PNG bytes using stdlib only."""
    _require(_is_int(width) and width > 0 and _is_int(height) and height > 0, "invalid dimensions")
    _require(len(rgba) == width * height * 4, "rgba buffer size mismatch")
    _require(color_type in (2, 6), f"encode_png_rgba supports color_type 2 or 6, got {color_type}")
    _require(filter_type in (0, 1, 2, 3, 4), f"invalid filter_type: {filter_type}")

    bpp = 4 if color_type == 6 else 3
    row_len = width * bpp
    raw_rows = bytearray()
    prior = bytes(row_len)
    for y in range(height):
        src_start = y * width * 4
        if color_type == 6:
            row = rgba[src_start : src_start + width * 4]
        else:
            row_buf = bytearray(row_len)
            src = rgba[src_start : src_start + width * 4]
            row_buf[0::3] = src[0::4]
            row_buf[1::3] = src[1::4]
            row_buf[2::3] = src[2::4]
            row = bytes(row_buf)
        raw_rows.extend(_filter_scanline(filter_type, row, prior, bpp))
        prior = row

    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    compressed = zlib.compress(bytes(raw_rows), level=6)
    return (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", compressed)
        + _png_chunk(b"IEND", b"")
    )


def expected_swatch_rgba(color: str, alpha: int = 255) -> tuple[int, int, int, int]:
    """Return expected RGBA8 pixel for red (outfit 0) or green (outfit 1) swatch."""
    _require(_is_str(color) and color in VALID_COLORS, f"expected color 'red' or 'green', got {color!r}")
    _require(_is_int(alpha) and alpha in VALID_ALPHAS, f"alpha must be 255 or 128, got {alpha!r}")
    if color == "red":
        return (alpha, 0, 0, 255)
    return (0, alpha, 0, 255)


def sample_grid_points(rect: CanvasRect) -> tuple[list[tuple[int, int]], list[tuple[int, int]]]:
    """Compute the 9 interior swatch points and 16 dark border points per verify.cjs."""
    side = min(rect.width, rect.height) / 2.0
    center_points: list[tuple[int, int]] = []
    border_points: list[tuple[int, int]] = []
    for dx in GRID_OFFSETS:
        for dy in GRID_OFFSETS:
            x = math.floor(rect.left + rect.width / 2.0 + dx * side)
            y = math.floor(rect.top + rect.height / 2.0 + dy * side)
            if max(abs(dx), abs(dy)) < 0.5:
                center_points.append((x, y))
            else:
                border_points.append((x, y))
    return center_points, border_points


def _parse_rect(rect: dict | CanvasRect | None, image: PngImage) -> CanvasRect:
    if rect is None:
        return CanvasRect(0.0, 0.0, float(image.width), float(image.height))
    if isinstance(rect, CanvasRect):
        parsed = rect
    elif isinstance(rect, dict):
        for key in ("left", "top", "width", "height"):
            _require(key in rect and _is_number(rect[key]), f"rect.{key} must be a finite number")
        parsed = CanvasRect(
            float(rect["left"]),
            float(rect["top"]),
            float(rect["width"]),
            float(rect["height"]),
        )
    else:
        raise ScreenshotError(f"invalid rect specification: {rect!r}")

    _require(
        parsed.width >= 10.0 and parsed.height >= 10.0,
        f"canvas rect too small for 25-point verification: {parsed.width}x{parsed.height}",
    )
    _require(
        parsed.left >= 0.0
        and parsed.top >= 0.0
        and parsed.left + parsed.width <= image.width
        and parsed.top + parsed.height <= image.height,
        f"canvas rect not visible inside {image.width}x{image.height} screenshot: {parsed.to_dict()}",
    )
    return parsed


def _rgba_matches(actual: tuple[int, int, int, int], expected: tuple[int, int, int, int], tolerance: int) -> bool:
    if actual[3] != expected[3]:
        return False
    return (
        abs(actual[0] - expected[0]) <= tolerance
        and abs(actual[1] - expected[1]) <= tolerance
        and abs(actual[2] - expected[2]) <= tolerance
    )


def _chrome_extent(shot: dict) -> tuple[int, int]:
    """Recover the visible device pixels from a CDP-verified layout pair."""
    g = shot["geometry"]
    before = shot.get("layoutBefore")
    _require(isinstance(before, dict) and
             json.dumps(before, sort_keys=True) == json.dumps(shot.get("layoutAfter"), sort_keys=True),
             "Chrome layout changed across screenshot")
    visual = g.get("visualViewport")
    _require(isinstance(visual, dict) and g.get("background") == "rgb(16, 19, 25)",
             "missing visual viewport or wrong application background")

    def number(obj, key):
        _require(isinstance(obj, dict) and _is_number(obj.get(key)), f"invalid measured {key}")
        return obj[key]

    _require(number(g, "scrollX") == number(g, "scrollY") == 0 and number(visual, "scale") == 1 and
             all(number(visual, k) == 0 for k in ("offsetLeft", "offsetTop", "pageLeft", "pageTop")),
             "scrolled or zoomed screenshot")
    for key in ("layoutViewport", "visualViewport", "cssLayoutViewport", "cssVisualViewport"):
        v = before.get(key)
        _require(number(v, "pageX") == number(v, "pageY") == 0, "unexpected layout offset")
        if key in ("visualViewport", "cssVisualViewport"):
            _require(number(v, "offsetX") == number(v, "offsetY") == 0 and number(v, "scale") == 1 and
                     ("zoom" not in v or number(v, "zoom") == 1), "unexpected visual viewport transform")

    dimensions = []
    for axis in ("Width", "Height"):
        key = "client" + axis
        size = number(visual, axis.lower())
        outer = g.get("outer" + axis)
        _require(_is_int(outer) and 0 < outer <= g["screen" + axis] + 1 and
                 0 < size <= outer + 1 and abs(size - g["inner" + axis]) <= 1,
                 f"visual {axis} outside screen or window")
        _require(abs(number(g, "body" + axis) - size) <= 1 / 64 and
                 abs(number(before["cssVisualViewport"], key) - size) <= 1 / 64 and
                 number(before["cssLayoutViewport"], key) == g["inner" + axis],
                 f"CSS {axis} disagrees with visual viewport")
        pixels = _js_round(size * g["dpr"])
        _require(number(before["visualViewport"], key) == number(before["layoutViewport"], key) == pixels,
                 f"physical {axis} disagrees with CSS and DPR")
        dimensions.append(pixels)
    return dimensions[0], dimensions[1]


def _check_compositor_edges(image: PngImage, rect: CanvasRect, visible_height: int) -> None:
    """Check the four actual canvas edges and the full extra surface below the page."""
    # Round each edge separately. The difference of rounded edges need not
    # equal the rounded backing width or height.
    left, top, right, bottom = map(_js_round, (
        rect.left, rect.top, rect.left + rect.width, rect.top + rect.height,
    ))
    _require(0 <= left < right <= image.width and 0 < top < bottom < visible_height,
             "canvas leaves visible layout")
    # Pinned b3 CSS: black canvas, optional inset focus outline, dark body.
    page = (16, 19, 25, 255)
    edge = image.pixel(left, top)
    _require(edge in ((0, 0, 0, 255), (157, 180, 232, 255)), "unexpected canvas edge")
    for x in range(left, right):
        _require(image.pixel(x, top) == image.pixel(x, bottom - 1) == edge and
                 image.pixel(x, top - 1) == image.pixel(x, bottom) == page,
                 f"vertical canvas bounds mismatch at x={x}")
    for y in range(top, bottom):
        _require(image.pixel(left, y) == image.pixel(right - 1, y) == edge and
                 (left == 0 or image.pixel(left - 1, y) == page) and
                 (right == image.width or image.pixel(right, y) == page),
                 f"horizontal canvas bounds mismatch at y={y}")
    row = bytes(page) * image.width
    for y in range(visible_height, image.height):
        _require(image.rgba[y * len(row):(y + 1) * len(row)] == row,
                 f"non-background pixels below visual viewport at y={y}")


def _viewport_canvas(
    geometry: dict, image: PngImage, orientation: str, captured: dict | None = None,
) -> CanvasRect:
    """Map the frozen site's CSS geometry to the unscaled, uncropped viewport PNG."""
    _require(isinstance(geometry, dict), "geometry must be an object")
    try:
        measured = vm.verify_rotation_sample(geometry)
    except vm.MobileWebError as exc:
        raise ScreenshotError(f"invalid screenshot geometry: {exc}") from exc
    _require(measured == orientation, "screenshot geometry orientation mismatch")
    dpr = geometry["dpr"]
    if "visualViewport" in geometry:
        _require(captured is not None, "Chrome surface requires pinned CDP commands and responses")
        vw, vh = _chrome_extent(captured)
        # Android Chrome may return a full compositor surface taller than
        # the page. Only a raw, unscaled capture can establish its extent.
        _require(image.width == vw and vh <= image.height <=
                 math.ceil(min(geometry["outerHeight"], geometry["screenHeight"]) * dpr + dpr / 2),
                 "compositor surface outside measured viewport or screen")
    else:
        for css, pixels in (("innerWidth", image.width), ("innerHeight", image.height)):
            _require(abs(geometry[css] * dpr - pixels) <= (dpr + 1) / 2,
                     f"screenshot dimensions disagree with {css} and dpr")
    for axis, limit in (("x", "innerWidth"), ("y", "innerHeight")):
        _require(_is_number(geometry.get(axis)) and 0 <= geometry[axis] <= geometry[limit],
                 f"invalid canvas {axis} offset")
    x, y = geometry["x"] * dpr, geometry["y"] * dpr
    w, h = geometry["cssWidth"] * dpr, geometry["cssHeight"] * dpr
    _require(abs(x + w / 2 - image.width / 2) <= 1, "canvas not horizontally centered in viewport")
    # A fractional edge at the viewport boundary can round onto the last
    # physical pixel. Reject actual clipping before sampling the interior.
    _require(_js_round(x + w) <= image.width and _js_round(y + h) <= image.height,
             "canvas clipped in viewport screenshot")
    rect = _parse_rect(CanvasRect(x, y, min(w, image.width - x), min(h, image.height - y)), image)
    if "visualViewport" in geometry:
        _check_compositor_edges(image, rect, vh)
    return rect


def verify_screenshot(
    path: Path,
    expected_sha256: str,
    *,
    expected_color: str,
    orientation: str,
    rect: dict | CanvasRect | None = None,
    viewport: dict | None = None,
    canvas_size: tuple[int, int] | None = None,
    geometry: dict | None = None,
    alpha: int = 255,
    tolerance: int = 0,
    _captured: dict | None = None,
) -> dict:
    """Verify one pinned mobile Web screenshot against orientation and 25-point pixel rules."""
    _require(_is_str(expected_color) and expected_color in VALID_COLORS,
             f"expected_color must be 'red' or 'green', got {expected_color!r}")
    _require(_is_str(orientation) and orientation in VALID_ORIENTATIONS,
             f"orientation must be 'portrait' or 'landscape', got {orientation!r}")
    _require(_is_int(alpha) and alpha in VALID_ALPHAS, f"alpha must be 255 or 128, got {alpha!r}")
    _require(_is_int(tolerance) and 0 <= tolerance <= MAX_TOLERANCE,
             f"tolerance must be an int in 0..{MAX_TOLERANCE}, got {tolerance!r}")

    raw = load_pinned_bytes(path, expected_sha256)
    image = decode_png(raw)

    if viewport is not None:
        _require(isinstance(viewport, dict), "viewport must be an object")
        vw, vh = viewport.get("width"), viewport.get("height")
        _require(_is_int(vw) and vw > 0 and _is_int(vh) and vh > 0, "viewport requires positive int width/height")
        _require(
            image.width == vw and image.height == vh,
            f"screenshot dimensions {image.width}x{image.height} do not match viewport {vw}x{vh}",
        )

    if geometry is None:
        parsed_rect = _parse_rect(rect, image)
    else:
        parsed_rect = _viewport_canvas(geometry, image, orientation, _captured)
        if rect is not None:
            _require(_parse_rect(rect, image) == parsed_rect, "rect conflicts with measured canvas")

    if canvas_size is not None:
        _require(
            isinstance(canvas_size, (tuple, list))
            and len(canvas_size) == 2
            and _is_int(canvas_size[0])
            and _is_int(canvas_size[1])
            and canvas_size[0] > 0
            and canvas_size[1] > 0,
            f"invalid canvas_size: {canvas_size!r}",
        )
        _require(
            _js_round(parsed_rect.width) == canvas_size[0] and _js_round(parsed_rect.height) == canvas_size[1],
            f"canvas rect size {parsed_rect.width}x{parsed_rect.height} does not match canvas_size {canvas_size[0]}x{canvas_size[1]}",
        )

    portrait = orientation == "portrait"
    _require(image.height > image.width if portrait else image.width > image.height,
             f"{orientation} orientation conflicts with image {image.width}x{image.height}")
    # Without independent viewport measurements retain the original checks.
    # The b3 site instead presents a centered 16:9 canvas in both orientations.
    if geometry is None:
        _require(parsed_rect.height > parsed_rect.width if portrait else parsed_rect.width > parsed_rect.height,
                 f"{orientation} orientation conflicts with canvas {parsed_rect.width}x{parsed_rect.height}")

    center_points, border_points = sample_grid_points(parsed_rect)
    _require(len(center_points) == 9 and len(border_points) == 16, "internal 25-point grid invariant violated")
    all_points = center_points + border_points
    _require(len(set(all_points)) == 25, "25-point sample grid collapsed onto duplicate pixels")

    swatch_rgba = expected_swatch_rgba(expected_color, alpha)
    border_rgba = (0, 0, 0, 255)

    center_samples: list[dict] = []
    for x, y in center_points:
        actual = image.pixel(x, y)
        _require(
            _rgba_matches(actual, swatch_rgba, tolerance),
            f"center swatch pixel mismatch at ({x}, {y}): expected {swatch_rgba} (+/-{tolerance}), got {actual}",
        )
        center_samples.append({"x": x, "y": y, "rgba": list(actual)})

    border_samples: list[dict] = []
    for x, y in border_points:
        actual = image.pixel(x, y)
        _require(
            _rgba_matches(actual, border_rgba, tolerance),
            f"dark background border pixel mismatch at ({x}, {y}): expected {border_rgba} (+/-{tolerance}), got {actual}",
        )
        border_samples.append({"x": x, "y": y, "rgba": list(actual)})

    return {
        "schema": "nova.platform.mobile_web.screenshot_verdict.v1",
        "status": "PASSED",
        "sha256": expected_sha256,
        "width": image.width,
        "height": image.height,
        "bitDepth": image.bit_depth,
        "colorType": image.color_type,
        "interlace": image.interlace,
        "orientation": orientation,
        **({"geometry": geometry} if geometry is not None else {}),
        "aspectRatio": round(image.width / image.height, 6),
        "expectedColor": expected_color,
        "alpha": alpha,
        "tolerance": tolerance,
        "rect": parsed_rect.to_dict(),
        "centerPointsChecked": len(center_samples),
        "borderPointsChecked": len(border_samples),
        "centerSamples": center_samples,
        "borderSamples": border_samples,
    }


def _resolve_safe_shot_path(base_dir: Path, raw_file: str) -> Path:
    _require(_is_str(raw_file) and raw_file.strip() != "", "shot.file must be a non-empty relative path")
    _require(
        not raw_file.startswith("/")
        and "\\" not in raw_file
        and ":" not in raw_file
        and "\x00" not in raw_file,
        f"shot.file must use POSIX relative paths without drive letters: {raw_file!r}",
    )
    candidate = Path(raw_file)
    _require(
        not candidate.is_absolute() and candidate.drive == "",
        f"shot.file must not be absolute or drive-qualified: {raw_file!r}",
    )
    parts = raw_file.split("/")
    _require(all(p not in ("", ".", "..") for p in parts), f"unsafe shot.file path: {raw_file!r}")
    cur = base_dir
    for part in parts[:-1]:
        cur = cur / part
        _check_plain(cur)
        _require(cur.is_dir(), f"expected directory component in shot path: {cur}")
    target = cur / parts[-1]
    _check_plain(target)
    _require(
        target.resolve().is_relative_to(base_dir.resolve()),
        f"shot.file escaped base_dir: {raw_file!r}",
    )
    return target


def _check_shared_measurements(a: dict, b: dict, fields: tuple[str, ...], source: str) -> None:
    """Compare recorded measurements only, preserving older, smaller samples."""
    for key in fields:
        if key not in a or key not in b:
            continue
        left, right = a[key], b[key]
        if key in ("type", "background"):
            same = _is_str(left) and left == right
        elif key in ("angle", "screenWidth", "screenHeight", "innerWidth", "innerHeight"):
            same = _is_int(left) and _is_int(right) and left == right
        else:
            same = (_is_number(left) and _is_number(right) and
                    math.isclose(left, right, rel_tol=0, abs_tol=1e-6))
        _require(same, f"screenshot {key} disagrees with {source}")


def _bind_rotation(geometry: dict, samples: list[dict]) -> None:
    for sample in samples:
        # Controls can move and change the viewport between measurements.
        if abs(sample["nowMs"] - geometry["nowMs"]) > vm.NOW_MS_EPSILON:
            continue
        _check_shared_measurements(geometry, sample, (
            "type", "angle", "screenWidth", "screenHeight", "innerWidth", "innerHeight",
            "outerWidth", "outerHeight", "width", "height", "dpr", "x", "y", "cssWidth",
            "cssHeight", "bodyWidth", "bodyHeight", "scrollX", "scrollY", "background",
        ), "rotation sample")
        if "visualViewport" in geometry and "visualViewport" in sample:
            a, b = geometry["visualViewport"], sample["visualViewport"]
            _require(isinstance(a, dict) and isinstance(b, dict), "invalid visual viewport")
            _check_shared_measurements(a, b, (
                "width", "height", "scale", "offsetLeft", "offsetTop", "pageLeft", "pageTop",
            ), "rotation visual viewport")


def _bind_presentations(manifest: dict, session: dict, results: list[dict]) -> None:
    """Cross-check PNG capture windows against the separately pinned session.

    The dedicated session verifier owns device, HTTP, and interaction checks.
    This check binds each image to one unchanged presentation in that stream.
    """
    _require(session.get("schema") == "nova.platform.mobile_web.session.v1", "unexpected session schema")
    for key in ("browserTarget", "packageKey", "matrixPin", "receiptPin", "buildId"):
        _require(key in manifest and manifest[key] == session.get(key), f"session {key} mismatch")
    events = session.get("events")
    _require(isinstance(events, list) and events, "missing session events")
    prior_time = -1
    for event in events:
        _require(isinstance(event, dict) and _is_str(event.get("event")) and
                 _is_number(event.get("nowMs")) and event["nowMs"] >= 0 and
                 event["nowMs"] >= prior_time - 0.001, "invalid session event timeline")
        prior_time = event["nowMs"]
    observation = session.get("observation")
    rotations = observation.get("rotation", []) if isinstance(observation, dict) else []
    _require(isinstance(rotations, list) and
             all(isinstance(s, dict) and _is_number(s.get("nowMs")) for s in rotations),
             "invalid session rotation measurements")
    previous_end = -1
    cursor, surface = 0, None
    for shot, result in zip(manifest["shots"], results, strict=True):
        index = shot.get("presentIndex")
        _require(_is_int(index) and 0 <= index < len(events), "invalid screenshot presentIndex")
        present = events[index]
        _require(present["event"] == "present", "screenshot must reference a present event")
        for key in ("frame", "device", "targetGeneration"):
            _require(_is_int(shot.get(key)) and _is_int(present.get(key)) and shot[key] == present[key] > 0,
                     f"screenshot disagrees with present {key}")
        _require(_is_digest(shot.get("revision")) and shot["revision"] == present.get("revision"),
                 "screenshot revision mismatch")
        geometry, end = shot.get("geometry"), shot.get("afterMs")
        _require(isinstance(geometry, dict) and _is_number(end) and
                 previous_end < present["nowMs"] <= geometry["nowMs"] <= end <= prior_time,
                 "screenshot capture outside presentation interval")
        _require(all(_is_int(present.get(k)) and geometry[k] == present[k] for k in ("width", "height")),
                 "screenshot dimensions disagree with present")
        # Follow the actual event stream. There may be intermediate resizes
        # or legacy traces with only present events.
        while cursor < index:
            if events[cursor]["event"] in ("startup", "resize"):
                surface = events[cursor]
            cursor += 1
        for measured in (geometry, shot.get("afterGeometry")):
            if not isinstance(measured, dict) or not _is_number(measured.get("nowMs")):
                continue
            if surface is not None:
                _check_shared_measurements(measured, surface, ("width", "height", "dpr"), "active surface")
            _bind_rotation(measured, rotations)
        rgba = [present.get(k) for k in ("r", "g", "b", "a")]
        _require(all(_is_int(v) for v in rgba) and
                 tuple(rgba) == expected_swatch_rgba(result["expectedColor"], result["alpha"]),
                 "screenshot disagrees with presented pixel")
        for i in range(index + 1, len(events)):
            event = events[i]
            if event["nowMs"] > end:
                break
            # Only passive telemetry and acknowledgments can intervene.
            # Input and focus changes can invalidate the claimed stage even
            # when the next present has not yet arrived.
            _require(event["event"] in ("sample", "receipt"),
                     "presentation changed during screenshot capture")
        previous_end = end
        for key in ("presentIndex", "frame", "device", "targetGeneration", "revision", "afterMs"):
            result[key] = shot[key]


def verify_screenshot_manifest(
    manifest_path: Path,
    manifest_pin: str,
    *,
    base_dir: Path | None = None,
    session_path: Path | None = None,
    session_pin: str | None = None,
    commands_path: Path | None = None,
    commands_pin: str | None = None,
    cdp_path: Path | None = None,
    cdp_pin: str | None = None,
) -> dict:
    """Verify a pinned mobile screenshot manifest covering portrait/landscape and red/green states."""
    manifest = _load_pinned_json(manifest_path, manifest_pin)
    _require(
        manifest.get("schema") == "nova.platform.mobile_web.screenshots.v1",
        f"unexpected screenshot manifest schema: {manifest.get('schema')!r}",
    )
    if "browserTarget" in manifest:
        _require(manifest["browserTarget"] in VALID_TARGETS,
                 f"unsupported browserTarget: {manifest['browserTarget']!r}")
    if "packageKey" in manifest:
        _require(manifest["packageKey"] in VALID_PACKAGES,
                 f"unsupported packageKey: {manifest['packageKey']!r}")
    for digest_field in ("matrixPin", "receiptPin", "buildId"):
        if digest_field in manifest:
            _require(_is_digest(manifest[digest_field]), f"invalid {digest_field} in screenshot manifest")

    req_both_orientations = manifest.get("requireBothOrientations", True)
    req_both_colors = manifest.get("requireBothColors", True)
    _require(_is_bool(req_both_orientations), "requireBothOrientations must be boolean")
    _require(_is_bool(req_both_colors), "requireBothColors must be boolean")

    shots = manifest.get("shots")
    _require(isinstance(shots, list) and len(shots) > 0, "screenshot manifest requires non-empty shots list")

    capture = None
    if any(arg is not None for arg in (commands_path, commands_pin, cdp_path, cdp_pin)):
        _require(commands_path is not None and cdp_path is not None and
                 _is_digest(commands_pin) and _is_digest(cdp_pin),
                 "supply commands, cdp, and both independent pins")
        import cdp_capture
        try:
            capture = cdp_capture.verify_screenshot_capture(
                commands_path, commands_pin, cdp_path, cdp_pin, manifest,
            )
        except (OSError, vm.MobileWebError) as exc:
            raise ScreenshotError(f"CDP screenshot evidence mismatch: {exc}") from exc

    raw_root = base_dir if base_dir is not None else manifest_path.parent
    _check_plain(raw_root)
    _require(raw_root.is_dir(), f"base_dir is not a directory: {raw_root}")
    root = raw_root.resolve()
    _check_plain(root)

    seen_names: set[str] = set()
    seen_sha_by_state: dict[str, tuple[str, str]] = {}
    orientations_seen: set[str] = set()
    colors_seen: set[str] = set()
    results: list[dict] = []
    measured = any(isinstance(entry, dict) and "geometry" in entry for entry in shots)
    previous = None

    for idx, entry in enumerate(shots):
        _require(isinstance(entry, dict), f"shots[{idx}] must be an object")
        name = entry.get("name")
        _require(_is_str(name) and name.strip() != "", f"shots[{idx}] missing name")
        _require(name not in seen_names, f"duplicate screenshot name: {name!r}")
        seen_names.add(name)

        shot_path = _resolve_safe_shot_path(root, entry.get("file"))
        shot_pin = entry.get("sha256")
        expected_color = entry.get("expectedColor")
        orientation = entry.get("orientation")
        geometry = entry.get("geometry")
        if measured:
            _require(isinstance(geometry, dict), f"shots[{idx}] must include measured geometry")
        alpha = entry.get("alpha", 255)
        tolerance = entry.get("tolerance", 0)
        rect = entry.get("rect")
        viewport = entry.get("viewport")
        canvas_size_raw = entry.get("canvasSize")
        canvas_size: tuple[int, int] | None = None
        if canvas_size_raw is not None:
            _require(isinstance(canvas_size_raw, dict), f"shots[{idx}].canvasSize must be an object")
            canvas_size = (canvas_size_raw.get("width"), canvas_size_raw.get("height"))

        verdict = verify_screenshot(
            shot_path,
            shot_pin,
            expected_color=expected_color,
            orientation=orientation,
            rect=rect,
            viewport=viewport,
            canvas_size=canvas_size,
            geometry=geometry,
            alpha=alpha,
            tolerance=tolerance,
            _captured=entry if capture is not None else None,
        )
        if measured and "visualViewport" in geometry:
            visible = entry["layoutBefore"]["visualViewport"]
            verdict["visiblePixels"] = [visible["clientWidth"], visible["clientHeight"]]
            verdict["extraBackgroundRows"] = verdict["height"] - visible["clientHeight"]
        if measured:
            if previous is not None:
                _require(geometry["nowMs"] > previous["nowMs"], "screenshots must follow capture order")
                _require(geometry["dpr"] == previous["dpr"], "screenshot dpr changed during capture")
                changed = geometry["type"].split("-")[0] != previous["type"].split("-")[0]
                _require(((geometry["angle"] - previous["angle"]) % 180 == 90) == changed,
                         "screen orientation and angle transitions disagree")
            previous = geometry
        state_key = (orientation, expected_color)
        if shot_pin in seen_sha_by_state and seen_sha_by_state[shot_pin] != state_key:
            raise ScreenshotError(
                f"reused screenshot sha256 {shot_pin} across conflicting states "
                f"{seen_sha_by_state[shot_pin]} and {state_key}"
            )
        seen_sha_by_state[shot_pin] = state_key
        orientations_seen.add(orientation)
        colors_seen.add(expected_color)
        results.append({"name": name, "file": entry["file"], **verdict})

    if req_both_orientations:
        _require(
            orientations_seen == set(VALID_ORIENTATIONS),
            f"mobile screenshot set must cover both portrait and landscape orientations, got {sorted(orientations_seen)}",
        )
    if req_both_colors:
        _require(
            colors_seen == set(VALID_COLORS),
            f"mobile screenshot set must cover both red and green swatches, got {sorted(colors_seen)}",
        )

    out: dict[str, object] = {
        "schema": "nova.platform.mobile_web.screenshots_verdict.v1",
        "status": "PASSED",
        "manifestPin": manifest_pin,
        "verifiedCount": len(results),
        "orientations": sorted(orientations_seen),
        "colors": sorted(colors_seen),
        "shots": results,
    }
    for key in ("browserTarget", "packageKey", "matrixPin", "receiptPin", "buildId"):
        if key in manifest:
            out[key] = manifest[key]
    if session_path is not None or session_pin is not None:
        _require(session_path is not None and _is_digest(session_pin), "supply both session and session pin")
        _bind_presentations(manifest, _load_pinned_json(session_path, session_pin), results)
        out["sessionPin"] = session_pin
    if capture is not None:
        out["capture"] = capture
    return out


def _parse_csv_floats(value: str, count: int, label: str) -> tuple[float, ...]:
    parts = [p.strip() for p in value.split(",")]
    _require(len(parts) == count, f"--{label} expects {count} comma-separated numbers")
    vals: list[float] = []
    for p in parts:
        try:
            v = float(p)
        except ValueError as exc:
            raise ScreenshotError(f"invalid number in --{label}: {p!r}") from exc
        _require(math.isfinite(v), f"non-finite value in --{label}: {p!r}")
        vals.append(v)
    return tuple(vals)


def _parse_csv_ints(value: str, count: int, label: str) -> tuple[int, ...]:
    parts = [p.strip() for p in value.split(",")]
    _require(len(parts) == count, f"--{label} expects {count} comma-separated integers")
    vals: list[int] = []
    for p in parts:
        try:
            v = int(p)
        except ValueError as exc:
            raise ScreenshotError(f"invalid integer in --{label}: {p!r}") from exc
        vals.append(v)
    return tuple(vals)


def _write_output(path: Path, payload: dict) -> None:
    _require(not os.path.lexists(path), f"refusing to overwrite existing output: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_img = sub.add_parser("verify-image", help="Verify one pinned PNG screenshot")
    p_img.add_argument("--image", type=Path, required=True)
    p_img.add_argument("--sha256", required=True)
    p_img.add_argument("--color", choices=VALID_COLORS, required=True)
    p_img.add_argument("--orientation", choices=VALID_ORIENTATIONS, required=True)
    p_img.add_argument("--rect", help="Canvas rect in PNG pixels: left,top,width,height")
    p_img.add_argument("--viewport", help="Expected screenshot dimensions: width,height")
    p_img.add_argument("--canvas-size", help="Expected canvas integer size: width,height")
    p_img.add_argument("--alpha", type=int, default=255)
    p_img.add_argument("--tolerance", type=int, default=0)
    p_img.add_argument("--out", type=Path)

    p_man = sub.add_parser("verify-manifest", help="Verify a pinned mobile screenshot manifest JSON")
    p_man.add_argument("--manifest", type=Path, required=True)
    p_man.add_argument("--manifest-pin", required=True)
    p_man.add_argument("--base-dir", type=Path)
    p_man.add_argument("--session", type=Path, help="Bind captures to a separately verified session JSON")
    p_man.add_argument("--session-pin", help="Independent SHA-256 of --session")
    p_man.add_argument("--commands", type=Path, help="Original outgoing Chrome command NDJSON")
    p_man.add_argument("--commands-pin", help="Independent SHA-256 of --commands")
    p_man.add_argument("--cdp", type=Path, help="Original incoming Chrome response NDJSON")
    p_man.add_argument("--cdp-pin", help="Independent SHA-256 of --cdp")
    p_man.add_argument("--out", type=Path)

    args = parser.parse_args(argv)
    try:
        if args.command == "verify-image":
            rect = None
            if args.rect is not None:
                left, top, width, height = _parse_csv_floats(args.rect, 4, "rect")
                rect = CanvasRect(left, top, width, height)
            viewport = None
            if args.viewport is not None:
                vw, vh = _parse_csv_ints(args.viewport, 2, "viewport")
                viewport = {"width": vw, "height": vh}
            canvas_size = None
            if args.canvas_size is not None:
                cw, ch = _parse_csv_ints(args.canvas_size, 2, "canvas-size")
                canvas_size = (cw, ch)
            result = verify_screenshot(
                args.image,
                args.sha256,
                expected_color=args.color,
                orientation=args.orientation,
                rect=rect,
                viewport=viewport,
                canvas_size=canvas_size,
                alpha=args.alpha,
                tolerance=args.tolerance,
            )
        else:
            result = verify_screenshot_manifest(
                args.manifest,
                args.manifest_pin,
                base_dir=args.base_dir,
                session_path=args.session,
                session_pin=args.session_pin,
                commands_path=args.commands,
                commands_pin=args.commands_pin,
                cdp_path=args.cdp,
                cdp_pin=args.cdp_pin,
            )
        if args.out is not None:
            _write_output(args.out, result)
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0
    except ScreenshotError as exc:
        print(f"screenshot verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
