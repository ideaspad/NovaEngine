"""RFC-0014 §6.1. Only the device-library version of NVSH uses these tables."""
from __future__ import annotations

from hashlib import sha256
import struct

from .request import ShaderError

_HEADER = struct.Struct("<4sHHI4B10I32s")
_STAGE = struct.Struct("<32s32s32sBBH5I8s")
_LIBRARY = struct.Struct("<32s4I")
_BIND = struct.Struct("<5I")
_KINDS = ("buffer", "texture", "sampler")
_METAL_KIND_CLASS = {
    "buffer": "buffer",
    "storage_buffer_ro": "buffer",
    "storage_buffer_rw": "buffer",
    "texture": "texture",
    "storage_texture_ro": "texture",
    "storage_texture_rw": "texture",
    "sampler": "sampler",
}
_STAGES = ("vertex", "fragment", "compute")
_STAGE_CODE = {"vertex": 1, "fragment": 2, "compute": 4}
_STAGE_BY_CODE = {1: "vertex", 2: "fragment", 4: "compute"}
_ORIENTATIONS = ("Direct", "OffscreenFbo")
_LIMIT = 64 << 20


def _require(condition, message, code="shader_stage"):
    if not condition:
        raise ShaderError(code, f"NVSH v2: {message}")


def _lock(min_ios, msl_version):
    _require(all(type(v) is int and 0x10000 <= v <= 0xFFFFFFFF for v in (min_ios, msl_version)),
             "missing or invalid iPhoneOS/MSL lock", "shader_target")


def validate_device_library(data, min_ios, msl_version):
    """Check the linked MTLB target, independently of the NVSH metadata."""
    # The executable platform byte combines the 64-bit flag with platform
    # 2 (iOS). An iOS simulator library has 0x87 instead of 0x82.
    _require(len(data) >= 92 and data[:6] == b"MTLB\x01\x00" and data[10:12] == b"\x00\x82",
             "expected a 64-bit iPhoneOS executable library", "shader_target")
    major, minor, patch, size, start, length = struct.unpack_from("<HBBQQQ", data, 12)
    _require((major << 16 | minor << 8 | patch) == min_ios, "Metal deployment target mismatch", "shader_target")
    modules, module_bytes = struct.unpack_from("<QQ", data, 72)
    end = start + 4 + length
    _require(size == len(data) and 88 <= start and end <= modules and module_bytes and
             modules + module_bytes <= size, "invalid Metal library ranges")
    count, = struct.unpack_from("<I", data, start)
    cursor = start + 4
    _require(count, "empty Metal function list")
    for _ in range(count):
        _require(cursor + 4 <= end, "truncated Metal function")
        length, = struct.unpack_from("<I", data, cursor)
        stop = cursor + length
        _require(length >= 8 and stop <= end and data[stop - 4:stop] == b"ENDT", "invalid Metal function")
        cursor += 4
        found = False
        while cursor < stop - 4:
            _require(cursor + 6 <= stop - 4, "truncated Metal function tag")
            tag, n = struct.unpack_from("<4sH", data, cursor)
            cursor += 6
            _require(cursor + n <= stop - 4, "invalid Metal function tag size")
            if tag == b"VERS":
                # VERS contains AIR major/minor followed by MSL major/minor.
                _require(not found and n == 8 and struct.unpack_from("<HH", data, cursor + 4) ==
                         (msl_version >> 16, (msl_version >> 8) & 255) and not msl_version & 255,
                         "Metal language version mismatch", "shader_target")
                found = True
            cursor += n
        _require(found, "missing Metal language version")
        cursor = stop
    _require(cursor == end, "invalid Metal function count")


def metal_bindings(resources, stage):
    """Canonical Metal indices, independent for each stage and binding kind."""
    slots = {"buffer": 2 if stage == "vertex" else 0, "texture": 0, "sampler": 0}
    result = []
    for group, binding, kind, *_ in resources:
        metal_kind = _METAL_KIND_CLASS.get(kind)
        _require(metal_kind in slots and type(group) is int and type(binding) is int
                 and 0 <= group < 4 and 0 <= binding < 16, "invalid resource slot")
        _require(not result or result[-1][:2] < [group, binding], "unordered or duplicate resource")
        result.append([group, binding, 0, metal_kind, slots[metal_kind]])
        slots[metal_kind] += 1
    return result


def _digest(value):
    _require(isinstance(value, str) and len(value) == 64 and
             all(c in "0123456789abcdef" for c in value), "invalid digest")
    return bytes.fromhex(value)


def _checksum(data):
    h = sha256(data[:56])
    h.update(bytes(32))
    h.update(memoryview(data)[88:])
    return h.digest()


def serialize_nvsh_v2(stages, payloads_by_key, *, min_ios, msl_version):
    _lock(min_ios, msl_version)
    _require(1 <= len(stages) <= 4096, "invalid stage count")
    stages = sorted(stages, key=lambda st: st["variantKey"])
    libraries = {}
    bindings = bytearray()
    names = bytearray()
    records = []
    aliases = {}
    for st in stages:
        key = st["variantKey"]
        _require(st["nvshVersion"] == 2, "expected Metal stage", "shader_target")
        _require(not records or records[-1][0] < _digest(key), "duplicate stage")
        data = payloads_by_key.get(key)
        _require(isinstance(data, bytes) and 0 < len(data) <= _LIMIT, "missing or invalid device library")
        digest = _digest(st["payloadSha256"])
        if digest not in libraries:
            _require(sha256(data).digest() == digest, "library digest mismatch")
            validate_device_library(data, min_ios, msl_version)
            libraries[digest] = data
        else:
            _require(libraries[digest] == data, "library digest collision")
        stage, orientation = st["stage"], st["outputOrientation"]
        _require(stage in _STAGES and orientation in _ORIENTATIONS
                 and (stage == "vertex" or orientation == "Direct"), "invalid stage or orientation")
        name = st["entryPoint"]
        _require(isinstance(name, str) and name and "\0" not in name, "invalid entry point")
        try:
            name = name.encode("utf-8")
        except UnicodeEncodeError as exc:
            raise ShaderError("shader_stage", "invalid UTF-8 entry point") from exc
        mapping = st["reflection"]["metalBindings"]
        _require(mapping == metal_bindings(st["reflection"]["layout"]["resources"], stage),
                 "bindings do not match reflection")
        _require(len(bindings) // 20 + len(mapping) <= 16384 and len(names) + len(name) <= _LIMIT,
                 "mapping or name table too large")
        identity = (stage, st["layoutSha256"], st["reflectionSha256"], mapping)
        _require(aliases.setdefault((digest, name), identity) == identity, "conflicting library entry")
        records.append((_digest(key), _digest(st["layoutSha256"]), _digest(st["reflectionSha256"]),
                        _STAGE_CODE[stage], _ORIENTATIONS.index(orientation), digest,
                        len(names), len(name), len(bindings) // 20, len(mapping)))
        names.extend(name)
        for group, binding, element, kind, index in mapping:
            bindings.extend(_BIND.pack(group, binding, element, _KINDS.index(kind) + 1, index))

    library_index = {key: i for i, key in enumerate(sorted(libraries))}
    library_offset = 88 + len(records) * 128
    binding_offset = library_offset + len(libraries) * 48
    name_offset = binding_offset + len(bindings)
    payload_offset = (name_offset + len(names) + 7) & ~7
    _require(payload_offset + sum(map(len, libraries.values())) <= _LIMIT, "bundle too large")
    raw = bytearray(payload_offset)
    raw[binding_offset:name_offset] = bindings
    raw[name_offset:name_offset + len(names)] = names
    for i, row in enumerate(records):
        _STAGE.pack_into(raw, 88 + i * 128, *row[:5], 0, library_index[row[5]],
                         name_offset + row[6], *row[7:], bytes(8))
    for digest, i in library_index.items():
        data = libraries[digest]
        raw.extend(bytes(-len(raw) % 8))
        _require(len(raw) + len(data) <= _LIMIT, "bundle too large")
        _LIBRARY.pack_into(raw, library_offset + i * 48, digest, len(raw), len(data), min_ios, msl_version)
        raw.extend(data)
    _HEADER.pack_into(raw, 0, b"NVSH", 2, 0, 88, 5, 1, 1, 0, len(raw), len(stages), 88, len(libraries),
                      library_offset, len(bindings) // 20, binding_offset, name_offset, len(names),
                      payload_offset, bytes(32))
    raw[56:88] = _checksum(raw)
    return bytes(raw)


def parse_nvsh_v2(raw, *, min_ios, msl_version):
    _lock(min_ios, msl_version)
    _require(88 <= len(raw) <= _LIMIT, "invalid bundle size")
    head = _HEADER.unpack_from(raw)
    _require(head[:8] == (b"NVSH", 2, 0, 88, 5, 1, 1, 0), "expected iPhoneOS arm64 Metal", "shader_target")
    size, ns, so, nl, lo, nm, mo, names, name_size, payload, checksum = head[8:]
    _require(size == len(raw) and 1 <= nl <= ns <= 4096 and nm <= 16384, "invalid counts")
    _require(so == 88 and lo == so + ns * 128 and mo == lo + nl * 48 and names == mo + nm * 20
             and payload == (names + name_size + 7) & ~7 and payload < size, "invalid table ranges")
    _require(checksum == _checksum(raw), "checksum mismatch")
    libraries = []
    cursor = names + name_size
    for i in range(nl):
        digest, offset, length, ios, msl = _LIBRARY.unpack_from(raw, lo + i * 48)
        _require((ios, msl) == (min_ios, msl_version), "target version mismatch", "shader_target")
        _require(not libraries or libraries[-1] < digest, "unordered or duplicate library")
        _require(offset == (cursor + 7) & ~7 and length and offset + length <= size
                 and not any(raw[cursor:offset]), "invalid library range or padding")
        cursor = offset + length
        _require(sha256(memoryview(raw)[offset:cursor]).digest() == digest, "library digest mismatch")
        validate_device_library(memoryview(raw)[offset:cursor], min_ios, msl_version)
        libraries.append(digest)
    _require(cursor == size, "trailing content")
    result, aliases, used = {}, {}, set()
    cursor, first, prev = names, 0, b""
    for i in range(ns):
        key, layout, reflection, sid, direction, pad, lib, off, length, start, count, tail = _STAGE.unpack_from(raw, so + i * 128)
        _require(key > prev and sid in _STAGE_BY_CODE and direction in (0, 1) and not (sid != 1 and direction)
                 and pad == 0 and not any(tail), "invalid stage, order or reserved bytes")
        _require(lib < nl and start == first and start + count <= nm and off == cursor
                 and length and off + length <= names + name_size, "invalid stage ranges")
        try:
            name = raw[off:off + length].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderError("shader_stage", "invalid NVSH v2 entry name") from exc
        _require("\0" not in name, "embedded NUL")
        mapping = []
        for j in range(start, start + count):
            g, b, elem, kind, index = _BIND.unpack_from(raw, mo + j * 20)
            _require(1 <= kind <= 3, "invalid resource kind")
            mapping.append([g, b, elem, _KINDS[kind - 1], index])
        stage = _STAGE_BY_CODE[sid]
        _require(mapping == metal_bindings([(g, b, k) for g, b, _, k, _ in mapping], stage), "invalid resource mapping")
        identity = (sid, layout, reflection, mapping)
        _require(aliases.setdefault((lib, name), identity) == identity, "conflicting library entry")
        used.add(lib)
        result[key.hex()] = dict(stage=stage, entryPoint=name, outputOrientation=_ORIENTATIONS[direction],
                                 payloadSha256=libraries[lib].hex(), layoutSha256=layout.hex(),
                                 reflectionSha256=reflection.hex(), metalBindings=mapping)
        prev, cursor, first = key, off + length, start + count
    _require(len(used) == nl and cursor == names + name_size and first == nm, "unreferenced table data")
    return result
