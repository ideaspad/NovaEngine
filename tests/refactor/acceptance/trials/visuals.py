"""Frame-bound observations for the public trial backend. No paths, file I/O or replay."""

import hashlib
import struct
import time
import zlib


_PNG = b"\x89PNG\r\n\x1a\n"
_LIMIT = 2 * 1024 * 1024
_DEPTHS = {0: (1, 2, 4, 8, 16), 2: (8, 16), 3: (1, 2, 4, 8), 4: (8, 16), 6: (8, 16)}
_CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
_ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
          (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def definitions(arm, case):
    frame = {"type": "string", "minLength": 1, "maxLength": 256}
    pixel = {"type": "integer", "minimum": 0, "maximum": 2147483647}
    actions = {"capture": {"help": "获取当前会话画面，读回失败时保留失败状态", "params": {}}}
    if arm == "plus":
        actions["frame"] = {"help": "按帧标识查询原帧及版本", "params": {"frame": frame}}
        actions["pick"] = {"help": "按原帧和像素坐标查询，区分输入命中和实际绘制",
                           "params": {"frame": frame.copy(), "x": pixel, "y": pixel.copy()}}
    grants = case.get("capabilities")
    if arm not in ("base", "plus") or type(grants) is not list or case.get("backend") is None:
        return {}
    return {key: spec for key, spec in actions.items() if key in grants}


def _unfilter(method, row, previous, step):
    if not method:
        return row
    result = bytearray(row)
    for i, value in enumerate(row):
        left = result[i - step] if i >= step else 0
        up = previous[i] if previous else 0
        if method == 1:
            predictor = left
        elif method == 2:
            predictor = up
        elif method == 3:
            predictor = (left + up) // 2
        else:
            corner = previous[i - step] if previous and i >= step else 0
            p = left + up - corner
            a, b, c = abs(p - left), abs(p - up), abs(p - corner)
            predictor = left if a <= b and a <= c else up if b <= c else corner
        result[i] = (value + predictor) & 255
    return result


def _scanlines(raw, width, height, bits, interlaced, deadline, digest):
    """Bind every sample in pass order, independent of deflate settings and IDAT splits."""
    decoder = zlib.decompressobj()
    step = (bits + 7) // 8
    for x, y, dx, dy in (_ADAM7 if interlaced else ((0, 0, 1, 1),)):
        if x >= width or y >= height:
            continue
        columns = (width - x + dx - 1) // dx
        stride = 1 + (columns * bits + 7) // 8
        remaining = stride * ((height - y + dy - 1) // dy)
        pending = previous = b""
        while remaining:
            if time.monotonic_ns() >= deadline:
                raise TimeoutError
            part = decoder.decompress(raw, min(65536, remaining))
            raw = decoder.unconsumed_tail
            if not part or any(value > 4 for value in part[remaining % stride::stride]):
                return False
            remaining -= len(part)
            if stride > _LIMIT:
                # A single very wide row need not be allocated. Its lossless
                # filtered representation binds all samples and the filter itself.
                digest.update(part)
                continue
            block = pending + part
            end = len(block) - len(block) % stride
            for offset in range(0, end, stride):
                previous = _unfilter(block[offset], block[offset + 1:offset + stride], previous, step)
                digest.update(previous)
            pending = block[end:]
    return not decoder.decompress(raw, 1) and decoder.eof and not decoder.unused_data


def _png_identity(image, deadline):
    """Check PNG framing, palette, checksums, scanline lengths and filters without rendering."""
    offset = len(_PNG)
    header = None
    digest = hashlib.sha256()
    palette = 0
    transparent = started = closed = False
    pixels = bytearray()
    while offset + 12 <= len(image):
        if time.monotonic_ns() >= deadline:
            raise TimeoutError
        size, kind = struct.unpack_from(">I4s", image, offset)
        end = offset + 8 + size
        if end + 4 > len(image) or not kind.isalpha() or not kind[2:3].isupper():
            return None
        if zlib.crc32(image[offset + 4:end]) != struct.unpack_from(">I", image, end)[0]:
            return None
        chunk = image[offset + 8:end]
        offset = end + 4
        if kind in (b"IHDR", b"PLTE", b"tRNS"):
            digest.update(struct.pack(">I4s", size, kind))
            digest.update(chunk)
        if header is None:
            if kind != b"IHDR" or size != 13:
                return None
            header = struct.unpack(">IIBBBBB", chunk)
            width, height, depth, color, compression, filters, interlaced = header
            if (not 0 < width < 2**31 or not 0 < height < 2**31 or depth not in _DEPTHS.get(color, ())
                    or compression or filters or interlaced > 1):
                return None
        elif kind == b"PLTE":
            if (palette or started or transparent or color in (0, 4) or not 0 < size <= 768 or size % 3
                    or color == 3 and size // 3 > 2**depth):
                return None
            palette = size // 3
        elif kind == b"tRNS":
            if (transparent or started or color not in (0, 2, 3) or color == 3 and not 0 < size <= palette
                    or color == 0 and size != 2 or color == 2 and size != 6):
                return None
            transparent = True
        elif kind in (b"acTL", b"fcTL", b"fdAT"):
            return None  # A receipt identifies exactly one static frame.
        elif kind == b"IDAT":
            if closed or color == 3 and not palette:
                return None
            started = True
            pixels.extend(chunk)
        elif kind == b"IEND":
            if size or offset != len(image) or not pixels:
                return None
            if _scanlines(pixels, width, height, depth * _CHANNELS[color], interlaced, deadline, digest):
                return width, height, digest.hexdigest()
            return None
        elif kind[:1].isupper():
            return None
        elif started:
            closed = True
    return None


def _failure(code, reply=None):
    result = {"ok": False, "code": code, "data": {}}
    if reply is not None and "counts" in reply:
        result["counts"] = reply["counts"]
    return result


def _identifier(value):
    return type(value) is str and 0 < len(value) <= 256 and bool(value.strip())


def execute(action, args, case, state):
    """Tools validates the common receipt. The controller owns session and freshness checks."""
    backend = case.get("backend")
    if backend is None:
        return _failure("unavailable")
    catalog = definitions(state.get("arm"), case)
    if type(action) is not str or action not in catalog:
        return _failure("denied")
    if (type(args) is not dict or args.keys() != catalog[action]["params"].keys()
            or action != "capture" and not _identifier(args["frame"])
            or action == "pick" and any(type(args[k]) is not int or not 0 <= args[k] < 2**31
                                        for k in ("x", "y"))):
        return _failure("invalid_arguments")
    deadline = state.get("deadline_ns")
    if type(deadline) is not int or time.monotonic_ns() >= deadline:
        return _failure("timeout")
    known = state.setdefault("visuals", {})
    requested = args.get("frame")
    if action == "pick":
        identity = known.get(requested, {}).get("image")
        if identity and (args["x"] >= identity[0] or args["y"] >= identity[1]):
            return _failure("out_of_bounds")

    # Never replay a capture or answer from local pixels. Even known frames can expire.
    reply = backend.invoke(action, args.copy(), deadline)
    if time.monotonic_ns() >= deadline:
        return _failure("timeout", reply)
    if reply["ok"] is not True:
        return {k: v for k, v in reply.items() if k != "image"}

    data = reply["data"]
    frame, version = data.get("frame"), data.get("version")
    if not _identifier(frame) or not (type(version) is int and version >= 0 or
                                      type(version) is str and version.strip()):
        return _failure("unbound", reply)
    binding = known.get(frame, {}).copy()
    if (requested is not None and frame != requested) or binding.setdefault("version", version) != version:
        return _failure("stale", reply)

    if action == "capture" or "image" in reply:
        image = reply.get("image")
        if type(image) is not bytes or not image.startswith(_PNG):
            return _failure("invalid_image", reply)
        if len(image) > _LIMIT:
            # LOOP archives the original oversized receipt and withholds it from the model.
            return {**reply, "ok": False, "code": "image_limit"}
        try:
            identity = _png_identity(image, deadline)
        except zlib.error:
            return _failure("invalid_image", reply)
        except TimeoutError:
            return _failure("timeout", reply)
        if not identity:
            return _failure("invalid_image", reply)
        if binding.setdefault("image", identity) != identity:
            return _failure("stale", reply)
        if action == "pick" and (args["x"] >= identity[0] or args["y"] >= identity[1]):
            return _failure("out_of_bounds", reply)
    if time.monotonic_ns() >= deadline:
        return _failure("timeout", reply)
    known[frame] = binding
    return reply
