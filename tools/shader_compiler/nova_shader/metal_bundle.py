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
_WRITABLE_STORAGE_KINDS = frozenset({"storage_buffer_rw", "storage_texture_rw"})
METAL_STAGE_LIMITS = {"buffer": 31, "texture": 8, "sampler": 16}
MIN_IOS_BASELINE = 15 << 16  # ADR-0031: iOS / iPadOS 15.0 (0x000F0000)
MIN_MSL_BASELINE = (2 << 16) | (4 << 8)  # ADR-0031: MSL 2.4 (0x00020400)
_STAGES = ("vertex", "fragment", "compute")
_STAGE_CODE = {"vertex": 1, "fragment": 2, "compute": 4}
_STAGE_BY_CODE = {1: "vertex", 2: "fragment", 4: "compute"}
_MTLB_STAGE_TYPE = {"vertex": 0, "fragment": 1, "compute": 2}
_ORIENTATIONS = ("Direct", "OffscreenFbo")
_LIMIT = 64 << 20


def _require(condition, message, code="shader_stage"):
    if not condition:
        raise ShaderError(code, f"NVSH v2: {message}")


def _lock(min_ios, msl_version):
    _require(type(min_ios) is int and MIN_IOS_BASELINE <= min_ios <= 0xFFFFFFFF,
             "iPhoneOS deployment target must be >= 15.0 (ADR-0031)", "shader_target")
    _require(type(msl_version) is int and MIN_MSL_BASELINE <= msl_version <= 0xFFFFFFFF
             and (msl_version & 0xFF) == 0 and ((msl_version >> 8) & 0xFF) <= 99,
             "MSL target version must be >= 2.4 with zero patch (ADR-0031)", "shader_target")


def validate_device_library(data, min_ios, msl_version):
    """Check the linked MTLB target, independently of the NVSH metadata.

    Every function must identify both its entry point and its stage.
    """
    _lock(min_ios, msl_version)
    _require(isinstance(data, (bytes, bytearray, memoryview)), "expected bytes for Metal library", "shader_artifact")
    # The executable platform byte combines the 64-bit flag with platform
    # 2 (iOS). An iOS simulator library has 0x87 instead of 0x82.
    _require(92 <= len(data) <= _LIMIT and bytes(data[:6]) == b"MTLB\x01\x00" and bytes(data[10:12]) == b"\x00\x82",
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
    functions = {}
    for _ in range(count):
        _require(cursor + 4 <= end, "truncated Metal function")
        rec_length, = struct.unpack_from("<I", data, cursor)
        stop = cursor + rec_length
        _require(rec_length >= 8 and stop <= end and bytes(data[stop - 4:stop]) == b"ENDT", "invalid Metal function")
        cursor += 4
        found_vers = False
        func_name = None
        func_type = None
        while cursor < stop - 4:
            _require(cursor + 6 <= stop - 4, "truncated Metal function tag")
            tag, n = struct.unpack_from("<4sH", data, cursor)
            cursor += 6
            _require(cursor + n <= stop - 4, "invalid Metal function tag size")
            if tag == b"VERS":
                # VERS contains AIR major/minor followed by MSL major/minor.
                _require(not found_vers and n == 8, "invalid Metal version tag", "shader_target")
                air_major, _air_minor, msl_major, msl_minor = struct.unpack_from("<4H", data, cursor)
                _require(air_major > 0 and (msl_major, msl_minor) == (msl_version >> 16, (msl_version >> 8) & 255),
                         "Metal language version mismatch", "shader_target")
                found_vers = True
            elif tag == b"NAME":
                raw_name = bytes(data[cursor:cursor + n])
                _require(func_name is None and n >= 2 and raw_name[-1] == 0 and b"\x00" not in raw_name[:-1],
                         "invalid Metal function NAME tag")
                try:
                    func_name = raw_name[:-1].decode("utf-8")
                except UnicodeDecodeError as exc:
                    raise ShaderError("shader_stage", "NVSH v2: invalid UTF-8 Metal function NAME") from exc
                _require(func_name not in functions, "duplicate Metal function NAME in library")
            elif tag == b"TYPE":
                _require(func_type is None and n == 1, "invalid Metal function TYPE tag")
                ft = data[cursor]
                _require(ft in (0, 1, 2), "unsupported Metal function TYPE")
                func_type = ft
            cursor += n
        _require(found_vers, "missing Metal language version")
        _require(func_name is not None and func_type is not None, "missing Metal function NAME or TYPE")
        functions[func_name] = func_type
        cursor = stop
    _require(cursor == end, "invalid Metal function count")
    return functions


def metal_bindings(resources, stage):
    """Canonical Metal indices, independent for each stage and binding kind."""
    _require(stage in _STAGES, "invalid Metal shader stage")
    slots = {"buffer": 2 if stage == "vertex" else 0, "texture": 0, "sampler": 0}
    result = []
    for group, binding, kind, *_ in resources:
        metal_kind = _METAL_KIND_CLASS.get(kind)
        _require(metal_kind in slots and type(group) is int and type(binding) is int
                 and 0 <= group < 4 and 0 <= binding < 16, "invalid resource slot")
        if kind in _WRITABLE_STORAGE_KINDS:
            _require(stage == "compute", "writable storage resource requires compute stage")
        _require(not result or result[-1][:2] < [group, binding], "unordered or duplicate resource")
        index = slots[metal_kind]
        _require(index < METAL_STAGE_LIMITS[metal_kind], f"Metal {metal_kind} index exceeds stage limit")
        result.append([group, binding, 0, metal_kind, index])
        slots[metal_kind] += 1
    return result


def _digest(value):
    _require(isinstance(value, str) and len(value) == 64 and
             all(c in "0123456789abcdef" for c in value) and value != "0" * 64, "invalid digest")
    return bytes.fromhex(value)


def _checksum(data):
    h = sha256(data[:56])
    h.update(bytes(32))
    h.update(memoryview(data)[88:])
    return h.digest()


def serialize_nvsh_v2(stages, payloads_by_key, *, min_ios, msl_version):
    _lock(min_ios, msl_version)
    _require(isinstance(stages, (list, tuple)) and isinstance(payloads_by_key, dict), "invalid stages or payload map")
    _require(1 <= len(stages) <= 4096, "invalid stage count")
    for st in stages:
        _require(isinstance(st, dict), "invalid stage record")
        _digest(st.get("variantKey"))
    stages = sorted(stages, key=lambda st: st["variantKey"])
    libraries = {}
    library_functions = {}
    bindings = bytearray()
    names = bytearray()
    records = []
    aliases = {}
    for st in stages:
        key = st["variantKey"]
        _require(type(st.get("nvshVersion")) is int and st.get("nvshVersion") == 2,
                 "expected Metal stage", "shader_target")
        _require(not records or records[-1][0] < _digest(key), "duplicate stage")
        data = payloads_by_key.get(key)
        _require(isinstance(data, bytes) and 0 < len(data) <= _LIMIT, "missing or invalid device library")
        digest = _digest(st.get("payloadSha256"))
        if digest not in libraries:
            _require(sha256(data).digest() == digest, "library digest mismatch")
            library_functions[digest] = validate_device_library(data, min_ios, msl_version)
            libraries[digest] = data
        else:
            _require(libraries[digest] == data, "library digest collision")
        stage, orientation = st.get("stage"), st.get("outputOrientation")
        _require(stage in _STAGES and orientation in _ORIENTATIONS
                 and (stage == "vertex" or orientation == "Direct"), "invalid stage or orientation")
        name_str = st.get("entryPoint")
        _require(isinstance(name_str, str) and name_str and "\0" not in name_str, "invalid entry point")
        lib_funcs = library_functions[digest]
        _require(name_str in lib_funcs, "entry point missing from Metal library")
        _require(lib_funcs[name_str] == _MTLB_STAGE_TYPE[stage], "Metal library function type disagrees with stage")
        try:
            name = name_str.encode("utf-8")
        except UnicodeEncodeError as exc:
            raise ShaderError("shader_stage", "invalid UTF-8 entry point") from exc
        _require(len(name) <= 127, "entry point exceeds 127 UTF-8 bytes")
        refl = st.get("reflection")
        _require(isinstance(refl, dict) and isinstance(refl.get("layout"), dict)
                 and isinstance(refl["layout"].get("resources"), list)
                 and isinstance(refl.get("metalBindings"), list), "invalid stage reflection")
        mapping = refl["metalBindings"]
        _require(mapping == metal_bindings(refl["layout"]["resources"], stage),
                 "bindings do not match reflection")
        _require(len(bindings) // 20 + len(mapping) <= 16384 and len(names) + len(name) <= _LIMIT,
                 "mapping or name table too large")
        layout_sha_hex = st.get("layoutSha256")
        refl_sha_hex = st.get("reflectionSha256")
        layout_digest = _digest(layout_sha_hex)
        refl_digest = _digest(refl_sha_hex)
        identity = (stage, layout_sha_hex, refl_sha_hex, mapping)
        _require(aliases.setdefault((digest, name), identity) == identity, "conflicting library entry")
        records.append((_digest(key), layout_digest, refl_digest,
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
    _require(isinstance(raw, (bytes, bytearray, memoryview)), "expected bytes for NVSH v2 bundle", "shader_artifact")
    _require(88 <= len(raw) <= _LIMIT, "invalid bundle size")
    raw = bytes(raw)
    head = _HEADER.unpack_from(raw)
    _require(head[:8] == (b"NVSH", 2, 0, 88, 5, 1, 1, 0), "expected iPhoneOS arm64 Metal", "shader_target")
    size, ns, so, nl, lo, nm, mo, names, name_size, payload, checksum = head[8:]
    _require(size == len(raw) and 1 <= nl <= ns <= 4096 and nm <= 16384, "invalid counts")
    _require(so == 88 and lo == so + ns * 128 and mo == lo + nl * 48 and names == mo + nm * 20
             and payload == ((names + name_size + 7) & ~7) and payload < size, "invalid table ranges")
    _require(checksum == _checksum(raw), "checksum mismatch")
    libraries = []
    library_functions = []
    cursor = names + name_size
    prev_lib = bytes(32)
    for i in range(nl):
        digest, offset, length, ios, msl = _LIBRARY.unpack_from(raw, lo + i * 48)
        _require((ios, msl) == (min_ios, msl_version), "target version mismatch", "shader_target")
        _require(digest > prev_lib, "unordered, duplicate or zero library digest")
        prev_lib = digest
        _require(offset == ((cursor + 7) & ~7) and length and offset + length <= size
                 and not any(raw[cursor:offset]), "invalid library range or padding")
        cursor = offset + length
        _require(sha256(memoryview(raw)[offset:cursor]).digest() == digest, "library digest mismatch")
        funcs = validate_device_library(memoryview(raw)[offset:cursor], min_ios, msl_version)
        libraries.append(digest)
        library_functions.append(funcs)
    _require(cursor == size, "trailing content")
    result, aliases, used = {}, {}, set()
    cursor, first, prev = names, 0, bytes(32)
    for i in range(ns):
        key, layout, reflection, sid, direction, pad, lib, off, length, start, count, tail = _STAGE.unpack_from(raw, so + i * 128)
        _require(key > prev and any(layout) and any(reflection) and sid in _STAGE_BY_CODE and direction in (0, 1)
                 and not (sid != 1 and direction) and pad == 0 and not any(tail),
                 "invalid stage, digest, order or reserved bytes")
        _require(lib < nl and start == first and start + count <= nm and off == cursor
                 and 0 < length <= 127 and off + length <= names + name_size, "invalid stage ranges")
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
        lib_funcs = library_functions[lib]
        _require(name in lib_funcs, "entry point missing from Metal library")
        _require(lib_funcs[name] == _MTLB_STAGE_TYPE[stage], "Metal library function type disagrees with stage")
        identity = (sid, layout, reflection, mapping)
        _require(aliases.setdefault((lib, name), identity) == identity, "conflicting library entry")
        used.add(lib)
        result[key.hex()] = dict(stage=stage, entryPoint=name, outputOrientation=_ORIENTATIONS[direction],
                                 payloadSha256=libraries[lib].hex(), layoutSha256=layout.hex(),
                                 reflectionSha256=reflection.hex(), metalBindings=mapping)
        prev, cursor, first = key, off + length, start + count
    _require(len(used) == nl and cursor == names + name_size and first == nm, "unreferenced table data")
    return result
