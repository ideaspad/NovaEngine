"""RFC-0014 §6.1 iPhoneOS NVSH v2 reader for independent G12 validation."""
from __future__ import annotations

import hashlib
import struct
from typing import Any

from .prewarm_v2 import (
    NVSH_MAX_BUNDLE_BYTES,
    NVSH_MAX_BUNDLE_REMAPS,
    NVSH_MAX_BUNDLE_VARIANTS,
    RHI_BACKEND_METAL,
    ShaderPackageError,
    _compute_nvsh_bundle_sha256,
    _is_uint32,
)


def _matches_device_library(data: memoryview, ios: int, msl: int) -> bool:
    """Independently check the MTLB header and every function's language version."""
    if len(data) < 92 or data[:6] != b"MTLB\x01\x00" or data[10:12] != b"\x00\x82" or msl & 255:
        return False
    major, minor, patch, size, start, length = struct.unpack_from("<HBBQQQ", data, 12)
    modules, module_bytes = struct.unpack_from("<QQ", data, 72)
    end = start + 4 + length
    if (major << 16 | minor << 8 | patch) != ios or not (
            size == len(data) and 88 <= start and end <= modules < modules + module_bytes <= size):
        return False
    count, = struct.unpack_from("<I", data, start)
    pos = start + 4
    for _ in range(count):
        if pos + 4 > end:
            return False
        record_size, = struct.unpack_from("<I", data, pos)
        limit = pos + record_size - 4
        if record_size < 8 or limit + 4 > end or data[limit:limit + 4] != b"ENDT":
            return False
        pos += 4
        version = None
        while pos < limit:
            if pos + 6 > limit:
                return False
            tag, n = struct.unpack_from("<4sH", data, pos)
            pos += 6
            if pos + n > limit:
                return False
            if tag == b"VERS":
                if version is not None or n != 8:
                    return False
                version = struct.unpack_from("<HH", data, pos + 4)
            pos += n
        if version != (msl >> 16, (msl >> 8) & 255):
            return False
        pos = limit + 4
    return count > 0 and pos == end


def verify_nvsh_v2_bytes(
    raw: bytes,
    *,
    expected_min_ios: int | None = None,
    expected_msl: int | None = None,
    path: str = "",
    target: str = "ios",
    backend_type: str = "Metal",
    build_id: str = "",
) -> dict[str, Any]:
    """Read canonical Metal records. Library functions are checked by the native toolchain/device."""
    ctx = dict(path=path, target=target, backend_type=backend_type, build_id=build_id)

    def require(ok: bool, label: str, code: str = "shader_stage") -> None:
        if not ok:
            raise ShaderPackageError(code, f"Invalid NVSH v2 {label}", field=label, **ctx)

    require((target, backend_type) == ("ios", "Metal"), "target", "shader_target")
    require(_is_uint32(expected_min_ios) and expected_min_ios >= 0x10000
            and _is_uint32(expected_msl) and expected_msl >= 0x10000, "iOS/MSL target lock", "shader_target")
    require(88 <= len(raw) <= NVSH_MAX_BUNDLE_BYTES, "size", "shader_artifact")
    require(raw[:8] == b"NVSH\x02\0\0\0", "magic/version", "shader_target")
    require(struct.unpack_from("<I4B", raw, 8) == (88, RHI_BACKEND_METAL, 1, 1, 0),
            "header/backend/platform/ABI", "shader_target")
    (size, stages, stage_base, libs, lib_base, maps, map_base, names, name_size, payload) = struct.unpack_from(
        "<10I", raw, 16)
    require(size == len(raw) and 1 <= libs <= stages <= NVSH_MAX_BUNDLE_VARIANTS
            and maps <= NVSH_MAX_BUNDLE_REMAPS, "table counts")
    require(stage_base == 88 and lib_base == stage_base + 128 * stages
            and map_base == lib_base + 48 * libs and names == map_base + 20 * maps
            and payload == ((names + name_size + 7) & ~7) and payload < size, "table offsets")
    require(not any(raw[names + name_size:payload]), "name padding")
    require(raw[56:88] == _compute_nvsh_bundle_sha256(raw), "bundle checksum", "shader_artifact")

    libraries = []
    cursor = payload
    previous_digest = bytes(32)
    for i in range(libs):
        digest, off, length, minimum, msl = struct.unpack_from("<32s4I", raw, lib_base + i * 48)
        require(digest > previous_digest, f"libraries[{i}].payloadSha256 order")
        previous_digest = digest
        require(off == ((cursor + 7) & ~7) and length > 0 and off + length <= size
                and not any(raw[cursor:off]), f"libraries[{i}].range")
        if (minimum, msl) != (expected_min_ios, expected_msl):
            raise ShaderPackageError("shader_target", "Metal library versions disagree with the target lock",
                                     field=f"libraries[{i}].versions", expected=[expected_min_ios, expected_msl],
                                     actual=[minimum, msl], **ctx)
        cursor = off + length
        require(hashlib.sha256(memoryview(raw)[off:cursor]).digest() == digest,
                f"libraries[{i}].payloadSha256", "shader_artifact")
        require(_matches_device_library(memoryview(raw)[off:cursor], minimum, msl),
                f"libraries[{i}].deviceTarget", "shader_target")
        libraries.append(dict(payloadSha256=digest.hex(), minIOS=minimum, mslVersion=msl, payloadSize=length))
    require(cursor == size, "trailing bytes")

    records = {}
    functions = {}
    used = set()
    next_map = 0
    next_name = names
    previous_key = bytes(32)
    for i in range(stages):
        pos = stage_base + i * 128
        field = f"stages[{i}]"
        key, layout, reflection, stage, orientation, reserved, lib, off, length, start, count, tail = (
            struct.unpack_from("<32s32s32sBBH5IQ", raw, pos))
        require(key > previous_key and any(layout) and any(reflection), f"{field}.key/digests")
        previous_key = key
        require(not reserved and not tail and stage in (1, 2) and orientation in (0, 1)
                and not (stage == 2 and orientation), f"{field}.stage/orientation")
        require(lib < libs and start == next_map and start + count <= maps, f"{field}.indices")
        used.add(lib)
        next_map += count
        require(off == next_name and length > 0 and off + length <= names + name_size,
                f"{field}.entryPoint range")
        next_name += length
        try:
            name = raw[off:next_name].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderPackageError("shader_stage", "Invalid Metal entry UTF-8", field=field, **ctx) from exc
        require("\0" not in name, f"{field}.entryPoint")
        bindings = []
        slots = [0, 2 if stage == 1 else 0, 0, 0]
        previous_point = (-1, -1)
        for j in range(start, next_map):
            group, binding, element, kind, index = struct.unpack_from("<5I", raw, map_base + 20 * j)
            require(group < 4 and binding < 16 and element == 0 and (group, binding) > previous_point
                    and 1 <= kind <= 3 and index == slots[kind], f"mappings[{j}]")
            slots[kind] += 1
            previous_point = group, binding
            bindings.append([group, binding, 0, ("buffer", "texture", "sampler")[kind - 1], index])
        signature = (stage, layout, reflection, bindings)
        require(functions.setdefault((lib, name), signature) == signature, f"{field}.entryPoint conflict")
        records[key.hex()] = dict(
            variantKey=key.hex(), stage="vertex" if stage == 1 else "fragment",
            outputOrientation="OffscreenFbo" if orientation else "Direct",
            entryPoint=name, payloadSha256=libraries[lib]["payloadSha256"],
            layoutSha256=layout.hex(), reflectionSha256=reflection.hex(), metalBindings=bindings,
        )
    require(len(used) == libs and next_name == names + name_size and next_map == maps, "unreferenced data")
    return dict(version=2, bundleBackend=RHI_BACKEND_METAL, bundleSha256=raw[56:88].hex(),
                entries=list(records.values()), entriesByKey=records, libraries=libraries)
