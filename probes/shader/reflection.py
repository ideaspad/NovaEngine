"""Verify SPIR-V against the host ABI. Obtain image/sampler pairs from SPIRV-Cross C API."""

from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import ctypes as ct
import json
import math
from pathlib import Path
import re
import stat
import struct
from typing import Any

_SHADER_DIR = str(Path(__file__).resolve().parent)
if _SHADER_DIR not in sys.path:
    sys.path.insert(0, _SHADER_DIR)

from fixtures import LAYOUT, STRIDE

REPO_ROOT = Path(__file__).resolve().parents[2]
MAX_REFLECTION_JSON_BYTES = 4 * 1024 * 1024
SPIRV_MAGIC = 0x07230203
REPARSE_LINK_TAGS = frozenset(
    (
        getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
        getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
    )
)
RESOURCE_KINDS = ("ubos", "separate_images", "separate_samplers")
FORBIDDEN_EXTRA_RESOURCE_KINDS = (
    "textures",
    "ssbos",
    "push_constants",
    "images",
    "subpass_inputs",
    "atomic_counters",
    "acceleration_structures",
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def _reject_duplicate_json_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Invalid non-finite JSON constant: {token!r}")


def _parse_strict_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"Invalid non-finite JSON float: {token!r}")
    return value


def loads_strict_json(text: str) -> dict[str, Any]:
    require(isinstance(text, str), "reflection JSON input must be a string")
    parsed = json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_parse_strict_float,
    )
    require(isinstance(parsed, dict), "reflection JSON root must be an object")
    return parsed


def _is_link_or_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None:
        try:
            if is_junction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _lexical_abs_path(raw: str | os.PathLike[str], label: str) -> Path:
    try:
        text = os.fspath(raw)
    except TypeError as exc:
        raise ValueError(f"Invalid {label} path: {raw!r}") from exc
    if not isinstance(text, str) or not text.strip() or "\x00" in text:
        raise ValueError(f"Invalid {label} path: {raw!r}")
    if text.startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in {label} path: {text!r}")
    candidate = Path(text).expanduser()
    if str(candidate).startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in {label} path: {text!r}")
    if candidate.drive and not candidate.root:
        raise ValueError(f"Drive-relative path not allowed in {label} path: {text!r}")
    if ".." in candidate.parts:
        raise ValueError(f"Path traversal not allowed in {label} path: {text!r}")
    non_anchor_parts = candidate.parts[1:] if candidate.anchor else candidate.parts
    if any(":" in part for part in non_anchor_parts):
        raise ValueError(f"Alternate data stream or colon not allowed in {label} path: {text!r}")
    return Path(os.path.normpath(os.path.abspath(str(candidate))))


def _assert_no_link_ancestors(lexical: Path, label: str) -> None:
    for ancestor in reversed((lexical, *lexical.parents)):
        if ancestor == ancestor.parent:
            continue
        if _is_link_or_reparse(ancestor):
            raise ValueError(
                f"Symlink or NTFS junction not allowed in {label} path: {ancestor}"
            )


def _assert_outside_repo(lexical: Path, resolved: Path, label: str) -> None:
    repo_lexical = Path(os.path.normpath(os.path.abspath(str(REPO_ROOT))))
    repo_resolved = REPO_ROOT.resolve()
    if (
        lexical.is_relative_to(repo_lexical)
        or resolved.is_relative_to(repo_resolved)
        or lexical.is_relative_to(repo_resolved)
        or resolved.is_relative_to(repo_lexical)
    ):
        raise ValueError(f"Refusing to write {label} inside repository root: {lexical}")
    if repo_lexical.is_relative_to(lexical) or repo_resolved.is_relative_to(resolved):
        raise ValueError(f"Refusing to write {label} into repository ancestor: {lexical}")


def load_reflection_json(path: str | os.PathLike[str]) -> dict[str, Any]:
    lexical = _lexical_abs_path(path, "reflection JSON")
    _assert_no_link_ancestors(lexical, "reflection JSON")
    try:
        st = os.lstat(lexical)
    except OSError as exc:
        raise ValueError(f"Reflection JSON missing or unreadable: {lexical}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"Reflection JSON path is not a regular file: {lexical}")
    if st.st_size <= 0 or st.st_size > MAX_REFLECTION_JSON_BYTES:
        raise ValueError(
            f"Reflection JSON size out of bounds ({st.st_size} bytes): {lexical}"
        )
    raw = lexical.read_bytes()
    if len(raw) > MAX_REFLECTION_JSON_BYTES or b"\x00" in raw or raw.startswith(b"\xef\xbb\xbf"):
        raise ValueError(f"Invalid reflection JSON bytes: {lexical}")
    try:
        return loads_strict_json(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"Malformed reflection JSON {lexical}: {exc}") from exc


def _is_non_negative_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def _is_nonempty_str(value: Any) -> bool:
    return isinstance(value, str) and bool(value.strip())


def check_fields(actual, expected):
    require(isinstance(actual, dict), "actual fields must be a dict")
    require(isinstance(expected, dict), "expected fields must be a dict")
    for name, value in expected.items():
        has_key = name in actual
        actual_val = actual.get(name)
        same_kind = isinstance(actual_val, bool) == isinstance(value, bool)
        require(has_key and same_kind and actual_val == value,
                f"{name}: expected {value}, got {actual_val}")


def resources(*modules):
    slots = {}
    for mod_idx, module in enumerate(modules):
        require(isinstance(module, dict), f"module[{mod_idx}] must be a dict")
        for kind in RESOURCE_KINDS:
            if kind not in module:
                continue
            entries = module[kind]
            require(isinstance(entries, list), f"{kind} must be a list")
            for item_idx, item in enumerate(entries):
                require(isinstance(item, dict), f"{kind}[{item_idx}] must be a dict")
                slot_set = item.get("set")
                binding = item.get("binding")
                res_name = item.get("name")
                require(_is_non_negative_int(slot_set), f"{kind}[{item_idx}].set must be non-negative int")
                require(_is_non_negative_int(binding), f"{kind}[{item_idx}].binding must be non-negative int")
                require(_is_nonempty_str(res_name), f"{kind}[{item_idx}].name must be non-empty str")
                key = (slot_set, binding)
                if key in slots:
                    raise ValueError(f"set={key[0]} binding={key[1]} conflict: "
                                     f"{slots[key][1]} and {res_name}")
                slots[key] = (kind, res_name)
    return dict(sorted(slots.items()))


def interface(stage, key):
    require(isinstance(stage, dict), "stage reflection must be a dict")
    require(key in stage, f"missing stage interface {key!r}")
    variables = stage[key]
    require(isinstance(variables, list), f"stage interface {key!r} must be a list")
    entries = []
    seen_locations = set()
    for idx, var in enumerate(variables):
        require(isinstance(var, dict), f"{key}[{idx}] must be a dict")
        location = var.get("location")
        var_type = var.get("type")
        require(_is_non_negative_int(location), f"{key}[{idx}].location must be non-negative int")
        require(_is_nonempty_str(var_type), f"{key}[{idx}].type must be non-empty str")
        require(location not in seen_locations, f"duplicate {key} location: {location}")
        seen_locations.add(location)
        entries.append((location, var_type))
    return sorted(entries)


def verify(vert, frag, slang):
    require(isinstance(vert, dict), "vertex reflection must be a dict")
    require(isinstance(frag, dict), "fragment reflection must be a dict")
    require(isinstance(slang, bool), "slang flag must be a bool")

    for stage_label, stage in (("vert", vert), ("frag", frag)):
        for extra_kind in FORBIDDEN_EXTRA_RESOURCE_KINDS:
            if extra_kind in stage:
                extra_val = stage[extra_kind]
                require(isinstance(extra_val, list) and len(extra_val) == 0,
                        f"unexpected {stage_label}.{extra_kind} resources")

    name = "Frame_std140" if slang else "Frame"
    slots = resources(vert, frag)
    require(slots == {(0, 0): ("ubos", name), (0, 1): ("separate_images", "atlas"),
                      (0, 2): ("separate_samplers", "pointFilter"),
                      (0, 3): ("separate_samplers", "linearFilter")}, f"binding drift {slots}")
    require(interface(vert, "inputs") == [(i, f"vec{n}") for i, (_, n) in enumerate(LAYOUT)],
            "vertex attribute locations/types")
    require(interface(vert, "outputs") == interface(frag, "inputs") == [(0, "vec3"), (1, "vec4")],
            "stage interface")
    require(interface(frag, "outputs") == [(0, "vec4")], "fragment output")

    vert_ubos = vert.get("ubos")
    require(isinstance(vert_ubos, list) and len(vert_ubos) == 1, "expected single vertex UBO")
    block = vert_ubos[0]
    require(isinstance(block, dict), "vertex UBO entry must be a dict")

    types = vert.get("types")
    require(isinstance(types, dict), "vertex reflection missing types map")
    block_type_key = block.get("type")
    require(isinstance(block_type_key, str) and block_type_key in types, "missing vertex UBO type")
    block_type = types[block_type_key]
    require(isinstance(block_type, dict), "vertex UBO type must be a dict")
    members = block_type.get("members")
    require(isinstance(members, list) and len(members) >= 2, "expected at least two UBO members")
    for idx, member in enumerate(members):
        require(isinstance(member, dict), f"UBO member[{idx}] must be a dict")

    matrix, tint = members[0], members[-1]
    # Slang wraps the std140 array in a one-member struct.
    array = tint
    tint_type = tint.get("type")
    if isinstance(tint_type, str) and tint_type in types:
        wrapper = types[tint_type]
        require(isinstance(wrapper, dict), "wrapped tint type must be a dict")
        wrapper_members = wrapper.get("members")
        require(isinstance(wrapper_members, list) and len(wrapper_members) == 1
                and isinstance(wrapper_members[0], dict), "invalid wrapped tint array type")
        array = wrapper_members[0]
        arr_offset = array.get("offset")
        require(not isinstance(arr_offset, bool) and arr_offset == 0, "tint.data.offset")

    tint_offset = tint.get("offset")
    array_stride = array.get("array_stride")
    if _is_non_negative_int(tint_offset) and _is_non_negative_int(array_stride):
        tint_next_offset = tint_offset + array_stride
    else:
        tint_next_offset = None

    row_major = matrix.get("row_major", False)
    fields = {
        "M.name": matrix.get("name"),
        "M.type": matrix.get("type"),
        "M.offset": matrix.get("offset"),
        "M.stride": matrix.get("matrix_stride"),
        "M.rowMajor": row_major,
        "tint.name": tint.get("name"),
        "tint.offset": tint_offset,
        "tint.type": array.get("type"),
        "tint.length": array.get("array"),
        "tint.stride": array_stride,
        "tint[1].offset": tint_next_offset,
        "bytes": block.get("block_size"),
    }
    check_fields(fields, {"M.name": "M", "M.type": "mat4", "M.offset": 0, "M.stride": 16,
                          "M.rowMajor": slang, "tint.name": "tint", "tint.offset": 64,
                          "tint.type": "vec4", "tint.length": [2], "tint.stride": 16,
                          "tint[1].offset": 80, "bytes": 96})
    require(len(members) == 2, "extra UBO members")
    return dict(vertexStride=STRIDE, attributes=LAYOUT, block=name, point=0, fields=fields,
                slots=[(s, b, *slots[s, b]) for s, b in sorted(slots)])


class Pair(ct.Structure):
    _fields_ = [(n, ct.c_uint) for n in ("combined", "image", "sampler")]


def _configure_spvc_bindings(lib) -> None:
    lib.spvc_context_create.argtypes = [ct.POINTER(ct.c_void_p)]
    lib.spvc_context_create.restype = ct.c_int
    lib.spvc_context_destroy.argtypes = [ct.c_void_p]
    lib.spvc_context_destroy.restype = None
    lib.spvc_context_get_last_error_string.argtypes = [ct.c_void_p]
    lib.spvc_context_get_last_error_string.restype = ct.c_char_p
    lib.spvc_context_parse_spirv.argtypes = [
        ct.c_void_p, ct.POINTER(ct.c_uint), ct.c_size_t, ct.POINTER(ct.c_void_p)
    ]
    lib.spvc_context_parse_spirv.restype = ct.c_int
    lib.spvc_context_create_compiler.argtypes = [
        ct.c_void_p, ct.c_int, ct.c_void_p, ct.c_int, ct.POINTER(ct.c_void_p)
    ]
    lib.spvc_context_create_compiler.restype = ct.c_int
    lib.spvc_compiler_create_compiler_options.argtypes = [
        ct.c_void_p, ct.POINTER(ct.c_void_p)
    ]
    lib.spvc_compiler_create_compiler_options.restype = ct.c_int
    lib.spvc_compiler_options_set_uint.argtypes = [ct.c_void_p, ct.c_uint, ct.c_uint]
    lib.spvc_compiler_options_set_uint.restype = ct.c_int
    lib.spvc_compiler_options_set_bool.argtypes = [ct.c_void_p, ct.c_uint, ct.c_ubyte]
    lib.spvc_compiler_options_set_bool.restype = ct.c_int
    lib.spvc_compiler_install_compiler_options.argtypes = [ct.c_void_p, ct.c_void_p]
    lib.spvc_compiler_install_compiler_options.restype = ct.c_int
    lib.spvc_compiler_build_combined_image_samplers.argtypes = [ct.c_void_p]
    lib.spvc_compiler_build_combined_image_samplers.restype = ct.c_int
    lib.spvc_compiler_get_combined_image_samplers.argtypes = [
        ct.c_void_p, ct.POINTER(ct.POINTER(Pair)), ct.POINTER(ct.c_size_t)
    ]
    lib.spvc_compiler_get_combined_image_samplers.restype = ct.c_int
    lib.spvc_compiler_get_decoration.argtypes = [ct.c_void_p, ct.c_uint, ct.c_uint]
    lib.spvc_compiler_get_decoration.restype = ct.c_uint
    lib.spvc_compiler_set_name.argtypes = [ct.c_void_p, ct.c_uint, ct.c_char_p]
    lib.spvc_compiler_set_name.restype = None
    lib.spvc_compiler_compile.argtypes = [ct.c_void_p, ct.POINTER(ct.c_char_p)]
    lib.spvc_compiler_compile.restype = ct.c_int


def _validate_dll_path(dll: str | os.PathLike[str]) -> Path:
    lexical = _lexical_abs_path(dll, "SPIRV-Cross DLL")
    _assert_no_link_ancestors(lexical, "SPIRV-Cross DLL")
    try:
        st = os.lstat(lexical)
    except OSError as exc:
        raise ValueError(f"SPIRV-Cross DLL missing or unreadable: {lexical}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"SPIRV-Cross DLL path is not a regular file: {lexical}")
    return lexical.resolve(strict=True)


def _validate_save_path(save: str | os.PathLike[str]) -> tuple[Path, Path]:
    lexical = _lexical_abs_path(save, "remapped shader output")
    _assert_no_link_ancestors(lexical, "remapped shader output")
    parent = lexical.parent
    try:
        parent_st = os.lstat(parent)
    except OSError as exc:
        raise ValueError(f"Output parent directory missing or unreadable: {parent}") from exc
    if not stat.S_ISDIR(parent_st.st_mode):
        raise ValueError(f"Output parent path is not a directory: {parent}")
    try:
        target_st = os.lstat(lexical)
    except FileNotFoundError:
        target_st = None
    if target_st is not None and not stat.S_ISREG(target_st.st_mode):
        raise ValueError(f"Output path exists and is not a regular file: {lexical}")
    resolved_parent = parent.resolve(strict=True)
    resolved_target = lexical.resolve(strict=False)
    _assert_outside_repo(lexical, resolved_target, "remapped shader output")
    if not resolved_target.is_relative_to(resolved_parent):
        raise ValueError(f"Output path escapes parent directory: {lexical}")
    return lexical, resolved_parent


def remap(dll, binary, cli, save):
    """Compare library output to CLI modulo sampler names. Never infer pairing by concatenation."""
    dll_path = _validate_dll_path(dll)
    save_lexical, _ = _validate_save_path(save)
    require(isinstance(binary, (bytes, bytearray)) and len(binary) >= 20 and len(binary) % 4 == 0,
            "SPIR-V binary must be a non-empty 4-byte aligned buffer (>= 20 bytes)")
    require(struct.unpack_from("<I", binary, 0)[0] == SPIRV_MAGIC, "invalid SPIR-V magic word")
    require(isinstance(cli, str) and bool(cli.strip()), "CLI GLSL source must be a non-empty string")

    lib = ct.CDLL(str(dll_path))
    _configure_spvc_bindings(lib)
    ctx, ir, compiler, options = (ct.c_void_p() for _ in range(4))

    def check(result):
        if result:
            err = lib.spvc_context_get_last_error_string(ctx) if ctx else b"spvc_context_create"
            msg = err.decode("utf-8", "replace") if isinstance(err, bytes) else str(err)
            raise ValueError(msg)

    check(lib.spvc_context_create(ct.byref(ctx)))
    try:
        words = (ct.c_uint * (len(binary) // 4)).from_buffer_copy(binary)
        check(lib.spvc_context_parse_spirv(ctx, words, ct.c_size_t(len(words)), ct.byref(ir)))
        check(lib.spvc_context_create_compiler(ctx, 1, ir, 1, ct.byref(compiler)))  # GLSL, take ownership
        check(lib.spvc_compiler_create_compiler_options(compiler, ct.byref(options)))
        check(lib.spvc_compiler_options_set_uint(options, 0x2000008, 300))
        check(lib.spvc_compiler_options_set_bool(options, 0x2000009, 1))
        check(lib.spvc_compiler_install_compiler_options(compiler, options))
        check(lib.spvc_compiler_build_combined_image_samplers(compiler))
        pairs, count = ct.POINTER(Pair)(), ct.c_size_t()
        check(lib.spvc_compiler_get_combined_image_samplers(compiler, ct.byref(pairs), ct.byref(count)))
        require(count.value == 2, "expected two combined samplers")
        records = []
        for i in range(count.value):
            p = pairs[i]
            # SpvDecorationDescriptorSet = 34, SpvDecorationBinding = 33.
            def slot(resource):
                return [lib.spvc_compiler_get_decoration(compiler, resource, d) for d in (34, 33)]
            label = f"pairId{p.combined}"
            lib.spvc_compiler_set_name(compiler, p.combined, label.encode("ascii"))
            records.append(dict(ids=[p.image, p.sampler, p.combined], image=slot(p.image),
                                sampler=slot(p.sampler), label=label))
        source = ct.c_char_p()
        check(lib.spvc_compiler_compile(compiler, ct.byref(source)))
        require(source.value is not None, "spvc_compiler_compile returned null source")
        library = source.value.decode("utf-8").replace("\r\n", "\n")
        save_lexical.write_bytes(library.encode("utf-8"))
        names = r"uniform highp sampler2D (\w+);"
        lhs, rhs = re.findall(names, library), re.findall(names, cli)
        require(len(lhs) == len(rhs) == 2 and len(set(rhs)) == 2, "combined declarations")
        for item in records:
            require(item["label"] in lhs, f"missing combined sampler declaration: {item['label']}")
            item["uniform"] = rhs[lhs.index(item["label"])]
            item["unit"] = item["sampler"][1] - 2
            library = library.replace(item["label"], item["uniform"])
        require(library.split() == cli.split(), "CLI/library fragment mismatch")
        records.sort(key=lambda item: (item["unit"], item["label"]))
        require([(r["image"], r["sampler"]) for r in records] == [([0, 1], [0, 2]), ([0, 1], [0, 3])],
                "combined slots")
        return records
    finally:
        if ctx:
            lib.spvc_context_destroy(ctx)
