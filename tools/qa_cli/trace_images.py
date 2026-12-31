"""Validate a trace v2 image reply and export its original top-left RGBA8 pixels."""

from dataclasses import InitVar, KW_ONLY, dataclass, field
import hashlib
import json
from pathlib import Path
import re
import struct
import tempfile
from types import MappingProxyType
import zlib


_TICKET = ("mount", "frame", "submission", "target", "targetGeneration", "device", "epoch", "value")
_HASHES = ("buildId", "contentRevision", "delivery", "sourceMap")
_MAX_REPLY = 65536
PART_PIXELS = 4096
PLATFORMS = ("windows", "web", "android", "ios")
_MAX_PIXELS = (256 << 20) // 4  # The entire C++ history, including metadata, is bounded to 256 MiB.


def _match(row, expected, key):
    value = row.get(key)
    if value is None or type(value) is not type(expected.get(key)) or value != expected[key]:
        raise ValueError(f"image identity mismatch: {key}")
    return value


def _positive_u64(value):
    return (isinstance(value, str) and re.fullmatch(r"[1-9][0-9]{0,19}", value)
            and int(value) < 1 << 64)


def readback_rgba(response: dict, expected: dict, *, first=None, count=None) -> bytes:
    """Match the submitted frame plus run, id, generation and the image request's session and seq.

    The active mount may have changed since submission. Presentation and completion of
    the requested readback are independent, and the original ticket may have been pending.
    """
    if not isinstance(response, dict) or not isinstance(expected, dict):
        raise ValueError("expected a trace reply and a submitted frame")
    if (type(response.get("protocol")) is not int or response["protocol"] != 2
            or response.get("role") not in ("read", "control")
            or response.get("result") != "ok" or response.get("reason") != "none"):
        raise ValueError("image request did not succeed")
    frames = response.get("frames")
    if (not isinstance(frames, list) or len(frames) != 1 or not isinstance(frames[0], dict)
            or response.get("truncated") is not False or response.get("records") != []
            or type(response.get("next")) is not int or response["next"] != 0):
        raise ValueError("expected one complete image result")
    frame = frames[0]
    if expected.get("readback") not in ("ready", "pending"):
        raise ValueError("original submission has no usable readback ticket")
    if frame.get("readback") != "ready" or type(frame.get("presented")) is not bool:
        raise ValueError("missing completed readback")
    run = _match(response, expected, "run")
    if not isinstance(run, str) or not re.fullmatch(r"[0-9a-f]{16}", run) or run == "0" * 16:
        raise ValueError("invalid run")
    for key in ("session", "seq", *_TICKET):
        row = response if key in ("session", "seq") else frame
        if not _positive_u64(_match(row, expected, key)):
            raise ValueError(f"invalid image identifier: {key}")
    for key in ("id", "generation", "width", "height", "records"):
        row = response if key in ("id", "generation") else frame
        value = _match(row, expected, key)
        minimum = 0 if key == "records" else 1
        if type(value) is not int or not minimum <= value < 1 << 32:
            raise ValueError(f"invalid image field: {key}")
    for key in _HASHES:
        value = _match(frame, expected, key)
        if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{64}", value):
            raise ValueError(f"invalid image digest: {key}")
    if _match(frame, expected, "platform") not in PLATFORMS:
        raise ValueError("unknown image platform")
    if "presented" in expected:
        _match(frame, expected, "presented")

    rgba = response.get("rgba")
    pixels = frame["width"] * frame["height"]
    if first is None and count is None:
        if "first" in response or "count" in response:
            raise ValueError("unexpected partial readback")
        length = pixels * 8
    else:
        if (type(first) is not int or type(count) is not int or not 0 <= first < pixels <= _MAX_PIXELS
                or not 1 <= count <= min(PART_PIXELS, pixels - first)):
            raise ValueError("invalid image range")
        _match(response, {"first": first}, "first")
        _match(response, {"count": count}, "count")
        length = count * 8
    if not isinstance(rgba, str) or length >= _MAX_REPLY or len(rgba) != length:
        raise ValueError("missing or wrong-length RGBA8 readback")
    if not re.fullmatch(r"[0-9a-f]+", rgba):
        raise ValueError("invalid RGBA8 encoding")
    if len(json.dumps(response, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode()) > _MAX_REPLY:
        raise ValueError("oversized image reply")
    return bytes.fromhex(rgba)


@dataclass(frozen=True, slots=True)
class ScreenshotView:
    """Freeze one verified image's identity and display transform for historical queries.

    A target edge at u maps to x + u * numerator / denominator, likewise for y.
    Pass **view.region(x, y, width, height) with op="region" and a live session.
    """

    response: InitVar[dict | list[dict]]
    expected: InitVar[dict]
    _: KW_ONLY
    x: int = 0
    y: int = 0
    numerator: int = 1
    denominator: int = 1
    run: str = field(init=False)
    id: int = field(init=False)
    generation: int = field(init=False)
    _frame_json: str = field(init=False, repr=False)

    def __post_init__(self, response, expected):
        if (any(type(v) is not int for v in (self.x, self.y, self.numerator, self.denominator))
                or self.numerator <= 0 or self.denominator <= 0):
            raise ValueError("expected integer display offsets and a positive scale ratio")
        if isinstance(response, list):
            for _ in _checked_parts(response, expected):
                pass
            response = response[0]
        else:
            readback_rgba(response, expected)
        frame = response["frames"][0].copy()
        for key in ("run", "id", "generation"):
            if key in frame:
                _match(frame, response, key)
            frame[key] = response[key]
            object.__setattr__(self, key, response[key])
        # Keep even nested protocol extensions independent of caller-owned dictionaries.
        object.__setattr__(self, "_frame_json", json.dumps(frame, allow_nan=False, sort_keys=True))

    @property
    def frame(self):
        return MappingProxyType(json.loads(self._frame_json))

    def _interval(self, start, length, limit):
        # Floor the first edge and ceil the exclusive end without floating-point rounding.
        first = max(0, start * self.denominator // self.numerator)
        end = min(limit, ((start + length) * self.denominator + self.numerator - 1) // self.numerator)
        if first >= end:
            raise ValueError("display rectangle does not overlap the screenshot")
        return first, end - first

    def region(self, x: int, y: int, width: int, height: int) -> dict:
        """Return just the source pixel cells with positive-area overlap, clipped to this image."""
        if any(type(v) is not int for v in (x, y, width, height)) or width <= 0 or height <= 0:
            raise ValueError("expected an integer display rectangle with positive area")
        frame = json.loads(self._frame_json)
        left, w = self._interval(x - self.x, width, frame["width"])
        top, h = self._interval(y - self.y, height, frame["height"])
        return dict(frame=frame, x=left, y=top, width=w, height=h)


def _chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def save_readback(response: dict, expected: dict, output: Path) -> dict:
    """Write one new PNG after validation. The caller archives the original reply."""
    pixels = readback_rgba(response, expected)
    width, height = expected["width"], expected["height"]
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    stride = width * 4
    rows = b"".join(b"\0" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    png = (b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", header)
           + _chunk(b"IDAT", zlib.compress(rows)) + _chunk(b"IEND", b""))
    with Path(output).open("xb") as stream:
        stream.write(png)
    return {"width": width, "height": height, "format": "RGBA8", "origin": "top-left",
            "rgbaSha256": hashlib.sha256(pixels).hexdigest(), "pngSha256": hashlib.sha256(png).hexdigest()}


def image_parts(frame):
    """Yield contiguous pixel ranges in top-left RGBA8 order, even across row boundaries."""
    width, height = frame.get("width"), frame.get("height")
    if (type(width) is not int or type(height) is not int or width < 1 or height < 1
            or width * height > _MAX_PIXELS):
        raise ValueError("invalid or oversized image")
    total = width * height
    for first in range(0, total, PART_PIXELS):
        yield first, min(PART_PIXELS, total - first)


def _checked_parts(responses, expected):
    if not isinstance(expected, dict) or not _positive_u64(expected.get("seq")):
        raise ValueError("missing image sequence")
    expected = expected.copy()
    replies = iter(responses)
    seq = int(expected["seq"])
    for index, (first, count) in enumerate(image_parts(expected)):
        reply = next(replies, None)
        expected["seq"] = str(seq + index)
        pixels = readback_rgba(reply, expected, first=first, count=count)
        if index == 0:
            role = reply["role"]
            expected["presented"] = reply["frames"][0]["presented"]
        elif role != reply["role"]:
            raise ValueError("image session role changed")
        yield first, count, pixels
    if any(True for _ in replies):
        raise ValueError("trailing image parts")


def readback_parts(responses, expected: dict) -> bytes:
    """Decode the complete original RGBA8 buffer, starting at expected['seq']."""
    return b"".join(pixels for _, _, pixels in _checked_parts(responses, expected))


def save_parts(responses, expected: dict, output: Path) -> dict:
    """Verify a complete sequence from expected['seq'] before creating the destination PNG."""
    if not isinstance(expected, dict):
        raise ValueError("missing image identity")
    expected = expected.copy()
    raw_hash, png_hash = hashlib.sha256(), hashlib.sha256()
    codec = zlib.compressobj()
    # Spool only compressed bytes. A large screenshot must not need all of its JSON replies in memory.
    with tempfile.TemporaryFile() as data:
        for first, count, pixels in _checked_parts(responses, expected):
            raw_hash.update(pixels)
            width = expected["width"]
            offset = 0
            while offset < count:
                column = (first + offset) % width
                end = min(count, offset + width - column)
                if not column:
                    data.write(codec.compress(b"\0"))
                data.write(codec.compress(pixels[offset * 4:end * 4]))
                offset = end
        data.write(codec.flush())
        width, height = expected["width"], expected["height"]
        header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
        with Path(output).open("xb") as stream:
            def write(blob):
                stream.write(blob)
                png_hash.update(blob)

            write(b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", header) + struct.pack(">I4s", data.tell(), b"IDAT"))
            data.seek(0)
            crc = zlib.crc32(b"IDAT")
            while block := data.read(65536):
                crc = zlib.crc32(block, crc)
                write(block)
            write(struct.pack(">I", crc) + _chunk(b"IEND", b""))
    return {"width": width, "height": height, "format": "RGBA8", "origin": "top-left",
            "rgbaSha256": raw_hash.hexdigest(), "pngSha256": png_hash.hexdigest()}
