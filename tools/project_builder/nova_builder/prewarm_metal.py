"""RFC-0014 §6.1 iPhoneOS NVSH v2 reader for independent G12 validation."""
from __future__ import annotations

import hashlib
import shutil
import struct
import subprocess
import sys
from typing import Any, Callable

from .prewarm_v2 import (
    NVSH_MAX_BUNDLE_BYTES,
    NVSH_MAX_BUNDLE_REMAPS,
    NVSH_MAX_BUNDLE_VARIANTS,
    RHI_BACKEND_METAL,
    ShaderPackageError,
    _compute_nvsh_bundle_sha256,
    _is_uint32,
)


MIN_IOS_BASELINE = 15 << 16  # ADR-0031: iOS / iPadOS 15.0 (0x000F0000)
MIN_MSL_BASELINE = (2 << 16) | (4 << 8)  # ADR-0031: MSL 2.4 (0x00020400)
_METAL_STAGE_NAMES = {1: "vertex", 2: "fragment", 4: "compute"}
_MTLB_STAGE_TYPE = {1: 0, 2: 1, 4: 2}
_METAL_SLOT_LIMITS = (0, 31, 8, 16)
MAX_METAL_BINDINGS_PER_STAGE = 64


def probe_apple_metal_sdk(
    *,
    platform_name: str | None = None,
    which_fn: Callable[[str], str | None] | None = None,
    run_fn: Callable[..., Any] | None = None,
) -> dict[str, Any]:
    """Honestly probe whether Apple Xcode iPhoneOS Metal tools (xcrun + metal + metallib) exist."""
    plat = sys.platform if platform_name is None else platform_name
    if plat != "darwin":
        return {
            "available": False,
            "platform": plat,
            "reason": f"Apple Metal SDK requires macOS (darwin), current host is {plat}",
            "tools": {},
        }
    finder = shutil.which if which_fn is None else which_fn
    xcrun = finder("xcrun")
    if not xcrun:
        return {
            "available": False,
            "platform": plat,
            "reason": "xcrun not found in PATH (Apple Xcode Command Line Tools / SDK unavailable)",
            "tools": {},
        }
    runner = subprocess.run if run_fn is None else run_fn
    found: dict[str, str] = {"xcrun": xcrun}
    for tool in ("metal", "metallib"):
        try:
            proc = runner(
                [xcrun, "--sdk", "iphoneos", "--find", tool],
                capture_output=True,
                text=True,
                timeout=10,
                check=False,
            )
        except (OSError, subprocess.SubprocessError) as exc:
            return {
                "available": False,
                "platform": plat,
                "reason": f"Failed to probe Apple iphoneos SDK tool '{tool}' via xcrun: {exc}",
                "tools": found,
            }
        resolved = (proc.stdout or "").strip()
        if proc.returncode != 0 or not resolved:
            detail = (proc.stderr or "").strip() or f"exit {proc.returncode}"
            return {
                "available": False,
                "platform": plat,
                "reason": f"Apple iphoneos SDK tool '{tool}' unavailable ({detail})",
                "tools": found,
            }
        found[tool] = resolved
    return {
        "available": True,
        "platform": plat,
        "reason": "ok",
        "tools": found,
    }


def _inspect_device_library(data: memoryview, ios: int, msl: int) -> dict[str, int] | None:
    """Independently check the MTLB header, function language versions, and required NAME/TYPE tags."""
    if (ios < MIN_IOS_BASELINE or msl < MIN_MSL_BASELINE or (msl & 255)
            or ((msl >> 8) & 255) > 99):
        return None
    if len(data) < 92 or data[:6] != b"MTLB\x01\x00" or data[10:12] != b"\x00\x82":
        return None
    major, minor, patch, size, start, length = struct.unpack_from("<HBBQQQ", data, 12)
    modules, module_bytes = struct.unpack_from("<QQ", data, 72)
    end = start + 4 + length
    if (major << 16 | minor << 8 | patch) != ios or not (
            size == len(data) and 88 <= start and end <= modules < modules + module_bytes <= size):
        return None
    count, = struct.unpack_from("<I", data, start)
    if count == 0 or count > length // 8:
        return None
    pos = start + 4
    functions: dict[str, int] = {}
    for _ in range(count):
        if pos + 4 > end:
            return None
        record_size, = struct.unpack_from("<I", data, pos)
        limit = pos + record_size - 4
        if record_size < 8 or limit + 4 > end or data[limit:limit + 4] != b"ENDT":
            return None
        pos += 4
        version = None
        func_name: str | None = None
        func_type: int | None = None
        while pos < limit:
            if pos + 6 > limit:
                return None
            tag, n = struct.unpack_from("<4sH", data, pos)
            pos += 6
            if pos + n > limit:
                return None
            if tag == b"VERS":
                if version is not None or n != 8:
                    return None
                air_major, _air_minor, msl_major, msl_minor = struct.unpack_from("<4H", data, pos)
                if air_major == 0:
                    return None
                version = (msl_major, msl_minor)
            elif tag == b"NAME":
                raw_name = bytes(data[pos:pos + n])
                if func_name is not None or n < 2 or raw_name[-1] != 0 or b"\x00" in raw_name[:-1]:
                    return None
                try:
                    func_name = raw_name[:-1].decode("utf-8")
                except UnicodeDecodeError:
                    return None
                if func_name in functions:
                    return None
            elif tag == b"TYPE":
                if func_type is not None or n != 1:
                    return None
                ft = data[pos]
                if ft not in (0, 1, 2):
                    return None
                func_type = ft
            pos += n
        if version != (msl >> 16, (msl >> 8) & 255):
            return None
        if func_name is None or func_type is None:
            return None
        functions[func_name] = func_type
        pos = limit + 4
    return functions if (count > 0 and pos == end) else None


def _matches_device_library(data: memoryview, ios: int, msl: int) -> bool:
    """Independently check the MTLB header and every function's language version."""
    return _inspect_device_library(data, ios, msl) is not None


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

    require(type(target) is str and type(backend_type) is str and (target, backend_type) == ("ios", "Metal"),
            "target", "shader_target")
    require(_is_uint32(expected_min_ios) and expected_min_ios >= MIN_IOS_BASELINE
            and _is_uint32(expected_msl) and expected_msl >= MIN_MSL_BASELINE
            and (expected_msl & 0xFF) == 0 and ((expected_msl >> 8) & 0xFF) <= 99,
            "iOS/MSL target lock", "shader_target")
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise ShaderPackageError("shader_artifact", "Invalid NVSH v2 raw buffer type", field="raw", **ctx)
    raw = bytes(memoryview(raw).cast("B"))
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
    library_functions: list[dict[str, int]] = []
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
        funcs = _inspect_device_library(memoryview(raw)[off:cursor], minimum, msl)
        require(funcs is not None, f"libraries[{i}].deviceTarget", "shader_target")
        libraries.append(dict(payloadSha256=digest.hex(), minIOS=minimum, mslVersion=msl, payloadSize=length))
        library_functions.append(funcs)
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
        require(not reserved and not tail and stage in _METAL_STAGE_NAMES and orientation in (0, 1)
                and not (stage != 1 and orientation), f"{field}.stage/orientation")
        require(lib < libs and start == next_map and start + count <= maps and count <= MAX_METAL_BINDINGS_PER_STAGE,
                f"{field}.indices")
        used.add(lib)
        next_map += count
        require(off == next_name and 0 < length <= 127 and off + length <= names + name_size,
                f"{field}.entryPoint range")
        next_name += length
        try:
            name = raw[off:next_name].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderPackageError("shader_stage", "Invalid Metal entry UTF-8", field=field, **ctx) from exc
        require("\0" not in name, f"{field}.entryPoint")
        lib_funcs = library_functions[lib]
        require(name in lib_funcs, f"{field}.entryPoint missing from MTLB")
        require(lib_funcs[name] == _MTLB_STAGE_TYPE[stage], f"{field}.stage disagrees with MTLB TYPE")
        bindings = []
        slots = [0, 2 if stage == 1 else 0, 0, 0]
        previous_point = (-1, -1)
        for j in range(start, next_map):
            group, binding, element, kind, index = struct.unpack_from("<5I", raw, map_base + 20 * j)
            require(group < 4 and binding < 16 and element == 0 and (group, binding) > previous_point
                    and 1 <= kind <= 3 and index == slots[kind] and index < _METAL_SLOT_LIMITS[kind],
                    f"mappings[{j}]")
            slots[kind] += 1
            previous_point = group, binding
            bindings.append([group, binding, 0, ("buffer", "texture", "sampler")[kind - 1], index])
        signature = (stage, layout, reflection, bindings)
        require(functions.setdefault((lib, name), signature) == signature, f"{field}.entryPoint conflict")
        records[key.hex()] = dict(
            variantKey=key.hex(), stage=_METAL_STAGE_NAMES[stage],
            outputOrientation="OffscreenFbo" if orientation else "Direct",
            entryPoint=name, payloadSha256=libraries[lib]["payloadSha256"],
            layoutSha256=layout.hex(), reflectionSha256=reflection.hex(), metalBindings=bindings,
        )
    require(len(used) == libs and next_name == names + name_size and next_map == maps, "unreferenced data")
    return dict(version=2, bundleBackend=RHI_BACKEND_METAL, bundleSha256=raw[56:88].hex(),
                entries=list(records.values()), entriesByKey=records, libraries=libraries)
