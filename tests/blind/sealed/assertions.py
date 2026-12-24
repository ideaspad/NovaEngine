"""Independent oracle for the two relay stages. Never included in the author packet."""
import sys

sys.dont_write_bytecode = True

import json
import math
import os
from pathlib import Path
import stat
import struct
import zlib

CANARY = "HIDDEN_RELAY_ORACLE_5938"
HASHES = ("0xea410109a319a36a", "0x49edeac6d6d6772f")

_PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
_EXPECTED_IHDR = struct.pack(">IIBBBBB", 32, 16, 8, 6, 0, 0, 0)
_EXPECTED_RAW_BYTES = 16 * 129
_MAX_PNG_BYTES = 65536
_MAX_OUTPUT_CHARS = 4 * 1024 * 1024
_MAX_JSON_CHARS = 256 * 1024
_HEX_CHARS = frozenset("0123456789abcdefABCDEF")
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))


def require(condition):
    if not condition:
        raise ValueError("malformed capture")


def _is_reparse_or_link(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if not isinstance(key, str) or "\x00" in key or key in obj:
            raise ValueError("malformed capture")
        obj[key] = value
    return obj


def _reject_json_constant(token):
    raise ValueError(f"malformed capture: non-standard JSON constant {token!r}")


def _strict_json_float(token):
    value = float(token)
    if not math.isfinite(value):
        raise ValueError("malformed capture")
    return value


def _parse_json_object(text):
    require(isinstance(text, str) and len(text) <= _MAX_JSON_CHARS)
    require("\x00" not in text and not text.startswith("\ufeff"))
    try:
        parsed = json.loads(
            text,
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except (ValueError, RecursionError) as exc:
        raise ValueError("malformed capture") from exc
    require(isinstance(parsed, dict))
    return parsed


def _is_exact_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _is_exact_int_list(value, expected) -> bool:
    return (
        isinstance(value, list)
        and len(value) == len(expected)
        and all(_is_exact_int(a) and a == b for a, b in zip(value, expected))
    )


def _safe_write_stage_png(folder: Path, tick: int, png: bytes) -> None:
    require(isinstance(folder, (str, Path)))
    base = Path(folder)
    require(not _is_reparse_or_link(base))
    try:
        st_dir = os.lstat(base)
    except OSError as exc:
        raise ValueError("malformed capture") from exc
    require(stat.S_ISDIR(st_dir.st_mode))
    target = base / f"stage{tick}.png"
    require(not _is_reparse_or_link(target))
    try:
        st_target = os.lstat(target)
    except FileNotFoundError:
        st_target = None
    except OSError as exc:
        raise ValueError("malformed capture") from exc
    if st_target is not None:
        require(stat.S_ISREG(st_target.st_mode))
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(target, flags, 0o644)
    try:
        view = memoryview(png)
        written = 0
        while written < len(view):
            written += os.write(fd, view[written:])
    finally:
        os.close(fd)


def decode(png):
    require(isinstance(png, (bytes, bytearray)))
    data = bytes(png)
    require(len(data) >= 8 and len(data) <= _MAX_PNG_BYTES)
    require(data[:8] == _PNG_SIGNATURE)
    offset = 8
    blocks = []
    for expected in (b"IHDR", b"IDAT", b"IEND"):
        require(offset + 12 <= len(data))
        try:
            size, tag = struct.unpack_from(">I4s", data, offset)
        except struct.error as exc:
            raise ValueError("malformed capture") from exc
        require(size <= len(data) - offset - 12)
        payload = data[offset + 8:offset + 8 + size]
        crc_offset = offset + 8 + size
        offset = crc_offset + 4
        try:
            expected_crc = struct.unpack_from(">I", data, crc_offset)[0]
        except struct.error as exc:
            raise ValueError("malformed capture") from exc
        require(tag == expected and (zlib.crc32(tag + payload) & 0xFFFFFFFF) == expected_crc)
        blocks.append(payload)
    require(offset == len(data) and not blocks[2])
    require(blocks[0] == _EXPECTED_IHDR)
    try:
        decomp = zlib.decompressobj()
        raw = decomp.decompress(blocks[1], _EXPECTED_RAW_BYTES + 1)
        tail = decomp.flush(1)
    except zlib.error as exc:
        raise ValueError("malformed capture") from exc
    require(
        decomp.eof
        and not decomp.unconsumed_tail
        and not decomp.unused_data
        and not tail
        and len(raw) == _EXPECTED_RAW_BYTES
        and not any(raw[::129])
    )
    return b"".join(raw[i + 1:i + 129] for i in range(0, len(raw), 129))


def pixel_oracle(score):
    require(_is_exact_int(score))

    def color(x, y):
        if 1 <= x <= score and 1 <= y < 5:
            return bytes((240, 180, 40, 255))
        if 2 <= x < 10 and 8 <= y < 14:
            return bytes((20, 160, 220, 255))
        return bytes((8, 12, 20, 255))

    return b"".join(color(x, y) for y in range(16) for x in range(32))


def evaluate(output, folder):
    require(isinstance(output, str) and "\x00" not in output and len(output) <= _MAX_OUTPUT_CHARS)
    lines = output.splitlines()
    snapshots = [_parse_json_object(line[5:]) for line in lines if line.startswith("SNAP ")]
    images = [line.split() for line in lines if line.startswith("PNG ")]
    require(len(snapshots) == len(images) == 2)
    checks = {}
    for tick, (snap, capture_parts, score) in enumerate(zip(snapshots, images, (3, 8)), 1):
        require(len(capture_parts) == 6 and capture_parts[0] == "PNG")
        task, frame, bound, epoch, hex_bytes = capture_parts[1:]
        require(
            len(hex_bytes) >= 16
            and len(hex_bytes) <= _MAX_PNG_BYTES * 2
            and len(hex_bytes) % 2 == 0
            and all(ch in _HEX_CHARS for ch in hex_bytes)
        )
        png = bytes.fromhex(hex_bytes)

        entities = snap.get("entities")
        require(isinstance(entities, list) and len(entities) == 1 and isinstance(entities[0], dict))
        player = entities[0]
        dom = snap.get("uiDom")
        require(isinstance(dom, dict))
        elements = dom.get("elements")
        require(
            isinstance(elements, list)
            and len(elements) == 2
            and isinstance(elements[0], dict)
            and isinstance(elements[1], dict)
        )
        label, button = elements
        input_obj = snap.get("input")
        stats_obj = snap.get("stats")
        require(isinstance(input_obj, dict) and isinstance(stats_obj, dict))

        _safe_write_stage_png(folder, tick, png)

        observed = player.get("observed")
        observed_ok = (
            isinstance(observed, dict)
            and set(observed.keys()) == {"score"}
            and _is_exact_int(observed.get("score"))
            and observed["score"] == score
        )
        expected_last_hit = None if tick == 1 else "hit"
        input_ok = (
            set(input_obj.keys()) == {"accepted", "consumed", "lastSequence", "lastHit"}
            and input_obj.get("accepted") == str(tick)
            and input_obj.get("consumed") == str(tick)
            and input_obj.get("lastSequence") == str(3 * tick)
            and input_obj.get("lastHit") == expected_last_hit
            and (input_obj.get("lastHit") is None if tick == 1 else isinstance(input_obj.get("lastHit"), str))
        )
        stats_ok = all(key in stats_obj and stats_obj[key] is None for key in ("drawCalls", "cpuFrameMs", "scriptHeapBytes"))

        checks[f"state{tick}"] = (
            snap.get("sessionId") == "91"
            and snap.get("worldKey") == "0x0000000000010001"
            and snap.get("tick") == str(tick)
            and snap.get("seed") == "123"
            and snap.get("stateHash") == HASHES[tick - 1]
            and observed_ok
            and _is_exact_int_list(player.get("position2d"), [8, 6])
            and _is_exact_int_list(player.get("aabb2d"), [6, 4, 10, 8])
            and input_ok
            and stats_ok
        )
        overflow_elements = dom.get("overflowElements")
        checks[f"layout{tick}"] = (
            dom.get("metricsRevision") == "3"
            and dom.get("layoutRevision") == str(tick * 2 + 1)
            and _is_exact_int_list(dom.get("viewport"), [32, 16])
            and isinstance(overflow_elements, list)
            and len(overflow_elements) == 0
            and label.get("id") == "score"
            and label.get("visible") is True
            and label.get("text") == str(score)
            and button.get("id") == "hit"
            and button.get("visible") is True
            and button.get("clickable") is True
            and _is_exact_int_list(button.get("rect"), [2, 8, 8, 6])
        )
        checks[f"pixels{tick}"] = (
            (task, frame, bound, epoch) == (str(tick * 6), str(tick), snap.get("tick"), "5")
            and decode(png) == pixel_oracle(score)
        )
    return checks
