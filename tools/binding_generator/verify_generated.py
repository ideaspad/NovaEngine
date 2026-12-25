#!/usr/bin/env python3
"""Compile and statically verify generated binding outputs (GEN-03).

Checks:
  * engine_c_api.h compiles standalone as strict C99 (-std=c99 -pedantic);
  * das_bindings.hpp compiles standalone as C++20 with -fno-exceptions -fno-rtti;
  * a C++20 TU including both generated headers compiles cleanly;
  * zero ADR-0012 STL violations and zero forbidden/private includes;
  * negative control: injected forbidden container/private header is detected.
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPTS_DIR = REPO_ROOT / "scripts"
FOUNDATION_ERROR_HPP = REPO_ROOT / "engine" / "foundation" / "sequence" / "error.hpp"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

from check_docs import cpp_violations  # noqa: E402

ALLOWED_GENERATED_HEADERS = {"stdint.h", "stddef.h"}
INCLUDE_PATTERN = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
PRIVATE_HEADER_PATTERN = re.compile(r'(?:engine/|tools/|third_party/|foundation/|kernel/|platform/|scene/)')

EXPECTED_OPTIONAL_LAYOUTS = (
    ("NovaOptionalBool", "OptionalBool", "bool", 2, 1, 1),
    ("NovaOptionalI32", "OptionalI32", "int32_t", 8, 4, 4),
    ("NovaOptionalI64", "OptionalI64", "int64_t", 16, 8, 8),
    ("NovaOptionalU64", "OptionalU64", "uint64_t", 16, 8, 8),
    ("NovaOptionalF32", "OptionalF32", "float", 8, 4, 4),
    ("NovaOptionalF64", "OptionalF64", "double", 16, 8, 8),
    ("NovaOptionalEntityUuid", "OptionalEntityUuid", "EntityUuid", 24, 8, 8),
)


def _to_snake_upper(name):
    pieces = []
    for index, character in enumerate(name):
        if character.isupper():
            previous = name[index - 1] if index > 0 else ""
            following = name[index + 1] if index + 1 < len(name) else ""
            if index > 0 and (
                previous.islower()
                or previous.isdigit()
                or (previous.isupper() and following.islower())
            ):
                pieces.append("_")
            pieces.append(character.upper())
        else:
            pieces.append(character.upper())
    return "".join(pieces)


def parse_foundation_error_codes(error_hpp_path=None):
    """Parse canonical (name, value) pairs from engine/foundation/sequence/error.hpp."""
    path = Path(error_hpp_path) if error_hpp_path is not None else FOUNDATION_ERROR_HPP
    if not path.is_file():
        raise RuntimeError(f"missing foundation error header: {path}")
    text = path.read_text(encoding="utf-8")
    match = re.search(r"enum\s+class\s+ErrorCode\s*:\s*uint16_t\s*\{(.*?)\}\s*;", text, re.S)
    if match is None:
        raise RuntimeError(f"could not parse enum class ErrorCode from {path}")
    body = re.sub(r"/\*.*?\*/", "", match.group(1), flags=re.S)
    body = re.sub(r"//[^\n]*", "", body)
    entries = []
    next_val = 0
    for raw_item in body.split(","):
        item = raw_item.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = [part.strip() for part in item.split("=", 1)]
            val = int(re.sub(r"[uUlL]+$", "", expr), 0)
            next_val = val + 1
            entries.append((name, val))
        else:
            entries.append((item, next_val))
            next_val += 1
    if len(entries) != 29 or [val for _, val in entries] != list(range(29)):
        raise RuntimeError(f"unexpected foundation ErrorCode sequence in {path}: {entries}")
    return entries


def verify_error_code_definitions(filename, text, expected_error_codes=None):
    """Ensure generated headers define all 29 ErrorCode / NOVA_ERR_* values matching foundation."""
    expected = expected_error_codes if expected_error_codes is not None else parse_foundation_error_codes()
    errors = []
    if filename.endswith(".h"):
        match = re.search(r"typedef\s+enum\s+NovaErrorCode\s*\{(.*?)\}\s*NovaErrorCode\s*;", text, re.S)
        if match is None:
            errors.append(f"{filename}: missing typedef enum NovaErrorCode")
            return errors
        actual = [
            (m.group(1), int(m.group(2), 0))
            for m in re.finditer(r"\b(NOVA_ERR_[A-Z0-9_]+)\s*=\s*(\d+)", match.group(1))
        ]
        expected_c = [(f"NOVA_ERR_{_to_snake_upper(name)}", val) for name, val in expected]
        if actual != expected_c:
            errors.append(
                f"{filename}: NovaErrorCode entries diverge from foundation ErrorCode "
                f"(got {len(actual)}, expected {len(expected_c)})"
            )
        if not re.search(rf"#\s*define\s+NOVA_ERR_COUNT\s+{len(expected)}u\b", text):
            errors.append(f"{filename}: missing #define NOVA_ERR_COUNT {len(expected)}u")
    elif filename.endswith(".hpp"):
        match = re.search(r"enum\s+class\s+ErrorCode\s*:\s*uint16_t\s*\{(.*?)\}\s*;", text, re.S)
        if match is None:
            errors.append(f"{filename}: missing enum class ErrorCode : uint16_t")
            return errors
        actual = [
            (m.group(1), int(m.group(2), 0))
            for m in re.finditer(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(\d+)u?\b", match.group(1))
        ]
        if actual != list(expected):
            errors.append(
                f"{filename}: das_bindings::ErrorCode entries diverge from foundation ErrorCode "
                f"(got {len(actual)}, expected {len(expected)})"
            )
        if not re.search(rf"kErrorCodeCount\s*=\s*{len(expected)}u\b", text):
            errors.append(f"{filename}: missing kErrorCodeCount = {len(expected)}u")
        for name, val in expected:
            if not re.search(rf"\bkNovaErr{re.escape(name)}\s*=\s*{val}\b", text):
                errors.append(f"{filename}: missing kNovaErr{name} = {val}")
    return errors


def verify_uuid_and_optional_layout_assertions(filename, text):
    """Ensure generated headers define layout-asserted 128-bit EntityUuid and Optional types."""
    errors = []
    if filename.endswith(".h"):
        if not re.search(
            r"typedef\s+struct\s+NovaEntityUuid\s*\{\s*uint64_t\s+high\s*;\s*uint64_t\s+low\s*;\s*\}\s*NovaEntityUuid\s*;",
            text,
        ):
            errors.append(f"{filename}: missing 128-bit NovaEntityUuid struct definition")
        if not re.search(r"sizeof\s*\(\s*NovaEntityUuid\s*\)\s*==\s*16u", text):
            errors.append(f"{filename}: missing NovaEntityUuid sizeof == 16u assertion")
        if not re.search(r"offsetof\s*\(\s*NovaEntityUuid\s*,\s*high\s*\)\s*==\s*0u", text):
            errors.append(f"{filename}: missing NovaEntityUuid::high offset assertion")
        if not re.search(r"offsetof\s*\(\s*NovaEntityUuid\s*,\s*low\s*\)\s*==\s*8u", text):
            errors.append(f"{filename}: missing NovaEntityUuid::low offset assertion")
        for c_struct, _cpp_alias, _cpp_val, size, _align, val_off in EXPECTED_OPTIONAL_LAYOUTS:
            if f"typedef struct {c_struct}" not in text:
                errors.append(f"{filename}: missing {c_struct} definition")
            if not re.search(rf"sizeof\s*\(\s*{re.escape(c_struct)}\s*\)\s*==\s*{size}u", text):
                errors.append(f"{filename}: missing {c_struct} sizeof == {size}u assertion")
            if not re.search(rf"offsetof\s*\(\s*{re.escape(c_struct)}\s*,\s*hasValue\s*\)\s*==\s*0u", text):
                errors.append(f"{filename}: missing {c_struct}::hasValue offset assertion")
            if not re.search(rf"offsetof\s*\(\s*{re.escape(c_struct)}\s*,\s*value\s*\)\s*==\s*{val_off}u", text):
                errors.append(f"{filename}: missing {c_struct}::value offset assertion")
    elif filename.endswith(".hpp"):
        if "struct EntityUuid" not in text:
            errors.append(f"{filename}: missing struct EntityUuid definition")
        if not re.search(r"static_assert\s*\(\s*sizeof\s*\(\s*EntityUuid\s*\)\s*==\s*16u", text):
            errors.append(f"{filename}: missing static_assert(sizeof(EntityUuid) == 16u)")
        if not re.search(r"static_assert\s*\(\s*alignof\s*\(\s*EntityUuid\s*\)\s*==\s*8u", text):
            errors.append(f"{filename}: missing static_assert(alignof(EntityUuid) == 8u)")
        if not re.search(r"static_assert\s*\(\s*offsetof\s*\(\s*EntityUuid\s*,\s*high\s*\)\s*==\s*0u", text):
            errors.append(f"{filename}: missing static_assert(offsetof(EntityUuid, high) == 0u)")
        if not re.search(r"static_assert\s*\(\s*offsetof\s*\(\s*EntityUuid\s*,\s*low\s*\)\s*==\s*8u", text):
            errors.append(f"{filename}: missing static_assert(offsetof(EntityUuid, low) == 8u)")
        if not re.search(r"template\s*<\s*typename\s+T\s*>\s*struct\s+Optional\b", text, re.S):
            errors.append(f"{filename}: missing template <typename T> struct Optional")
        for _c_struct, cpp_alias, _cpp_val, size, align, val_off in EXPECTED_OPTIONAL_LAYOUTS:
            if not re.search(rf"static_assert\s*\(\s*sizeof\s*\(\s*{re.escape(cpp_alias)}\s*\)\s*==\s*{size}u", text):
                errors.append(f"{filename}: missing static_assert(sizeof({cpp_alias}) == {size}u)")
            if not re.search(rf"static_assert\s*\(\s*alignof\s*\(\s*{re.escape(cpp_alias)}\s*\)\s*==\s*{align}u", text):
                errors.append(f"{filename}: missing static_assert(alignof({cpp_alias}) == {align}u)")
            if not re.search(
                rf"static_assert\s*\(\s*offsetof\s*\(\s*{re.escape(cpp_alias)}\s*,\s*hasValue\s*\)\s*==\s*0u", text
            ):
                errors.append(f"{filename}: missing static_assert(offsetof({cpp_alias}, hasValue) == 0u)")
            if not re.search(
                rf"static_assert\s*\(\s*offsetof\s*\(\s*{re.escape(cpp_alias)}\s*,\s*value\s*\)\s*==\s*{val_off}u", text
            ):
                errors.append(f"{filename}: missing static_assert(offsetof({cpp_alias}, value) == {val_off}u)")
    return errors


def verify_string_view_layout_assertions(filename, text):
    """Ensure generated headers carry explicit StringView/NovaStringView cross-ABI layout assertions."""
    errors = []
    if filename.endswith(".h"):
        if "NovaStringView" in text:
            if not re.search(r"sizeof\s*\(\s*NovaStringView\s*\)\s*==\s*\(\s*sizeof\s*\(\s*const\s+char\s*\*\s*\)\s*==\s*4u\s*\?\s*12u\s*:\s*16u\s*\)", text):
                errors.append(f"{filename}: missing NovaStringView 12B/16B layout assertion")
    elif filename.endswith(".hpp"):
        if "struct StringView" in text:
            if not re.search(r"static_assert\s*\(\s*sizeof\s*\(\s*StringView\s*\)", text):
                errors.append(f"{filename}: missing static_assert(sizeof(StringView) ...)")
            if not re.search(r"static_assert\s*\(\s*alignof\s*\(\s*StringView\s*\)", text):
                errors.append(f"{filename}: missing static_assert(alignof(StringView) ...)")
    return errors


def scan_generated_source(filename, text):
    """Return list of violation strings (STL tokens or forbidden includes)."""
    violations = list(cpp_violations(filename, text))
    for match in INCLUDE_PATTERN.finditer(text):
        delimiter, target = match.group(1), match.group(2)
        if delimiter == '"':
            violations.append(f"{filename}: forbidden quoted/private include \"{target}\"")
            continue
        if target not in ALLOWED_GENERATED_HEADERS:
            violations.append(f"{filename}: forbidden system include <{target}>")
        if PRIVATE_HEADER_PATTERN.search(target):
            violations.append(f"{filename}: forbidden private header include <{target}>")
    return violations


def resolve_compiler(name):
    resolved = shutil.which(name)
    if resolved is None:
        raise RuntimeError(f"compiler not found on PATH: {name}")
    return resolved


def run_compiler(compiler, args, timeout=120):
    command = [compiler, *args]
    try:
        return subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=timeout)
    except OSError:
        if compiler.lower().endswith((".bat", ".cmd")):
            return subprocess.run(
                ["cmd", "/c", *command], capture_output=True, text=True, errors="replace", timeout=timeout
            )
        raise


def compile_probe(compiler, args, description):
    resolved = shutil.which(compiler)
    if resolved is None and Path(compiler).is_file():
        resolved = str(Path(compiler))
    if resolved is None:
        raise RuntimeError(f"compiler not available: {compiler}")
    result = run_compiler(resolved, args)
    if result.returncode != 0:
        raise RuntimeError(
            f"{description} failed with {compiler}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )


def verify_outputs(out_dir, c_compilers, cpp_compilers, work_dir):
    out_dir = Path(out_dir)
    required = ["engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"]
    for name in required:
        if not (out_dir / name).is_file():
            raise RuntimeError(f"missing generated output: {out_dir / name}")

    expected_error_codes = parse_foundation_error_codes()
    generated_sources = {
        name: (out_dir / name).read_text(encoding="utf-8") for name in ("engine_c_api.h", "das_bindings.hpp")
    }
    violations = []
    for name, text in generated_sources.items():
        violations.extend(scan_generated_source(name, text))
        violations.extend(verify_string_view_layout_assertions(name, text))
        violations.extend(verify_error_code_definitions(name, text, expected_error_codes))
        violations.extend(verify_uuid_and_optional_layout_assertions(name, text))
    if violations:
        raise RuntimeError("generated output has STL/include/layout violations:\n" + "\n".join(violations))

    work_dir = Path(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)
    c_probe_lines = [
        '#include "engine_c_api.h"',
        "typedef char probe_sv_size[(sizeof(NovaStringView) == (sizeof(void*) == 4u ? 12u : 16u)) ? 1 : -1];",
        "typedef char probe_sv_off[(offsetof(NovaStringView, length) == sizeof(void*)) ? 1 : -1];",
        f"typedef char probe_err_count[(NOVA_ERR_COUNT == {len(expected_error_codes)}u) ? 1 : -1];",
    ]
    for err_name, err_val in expected_error_codes:
        c_macro = f"NOVA_ERR_{_to_snake_upper(err_name)}"
        c_probe_lines.append(
            f"typedef char probe_err_{err_val}[({c_macro} == {err_val}) ? 1 : -1];"
        )
    c_probe_lines.extend(
        [
            "typedef char probe_uuid_size[(sizeof(NovaEntityUuid) == 16u) ? 1 : -1];",
            "typedef char probe_uuid_high_off[(offsetof(NovaEntityUuid, high) == 0u) ? 1 : -1];",
            "typedef char probe_uuid_low_off[(offsetof(NovaEntityUuid, low) == 8u) ? 1 : -1];",
        ]
    )
    for c_struct, _cpp_alias, _cpp_val, size, _align, val_off in EXPECTED_OPTIONAL_LAYOUTS:
        slug = _to_snake_upper(c_struct).lower()
        c_probe_lines.append(f"typedef char probe_{slug}_size[(sizeof({c_struct}) == {size}u) ? 1 : -1];")
        c_probe_lines.append(f"typedef char probe_{slug}_has[(offsetof({c_struct}, hasValue) == 0u) ? 1 : -1];")
        c_probe_lines.append(f"typedef char probe_{slug}_val[(offsetof({c_struct}, value) == {val_off}u) ? 1 : -1];")
    c_probe_lines.extend(
        [
            "int nova_probe_touch(void) {",
            "    NovaErrorCode err = NOVA_ERR_BUFFER_TOO_SMALL;",
            "    NovaEntityUuid id;",
            "    NovaOptionalEntityUuid hit;",
            "    NovaOptionalEntityUuid miss;",
            "    id.high = UINT64_C(1);",
            "    id.low = UINT64_C(0);",
            "    hit.hasValue = 1u;",
            "    hit.value = id;",
            "    miss.hasValue = 0u;",
            "    miss.value.high = UINT64_C(0);",
            "    miss.value.low = UINT64_C(0);",
            "    return (int)sizeof(NovaStringView) + (int)err + (int)hit.hasValue - (int)miss.hasValue;",
            "}",
            "",
        ]
    )
    c_probe = work_dir / "generated_c_probe.c"
    c_probe.write_text("\n".join(c_probe_lines), encoding="utf-8")

    cpp_probe_lines = [
        '#include "das_bindings.hpp"',
        "namespace gen = nova::generated::das_bindings;",
        "static_assert(sizeof(gen::StringView) == (sizeof(void*) == 4u ? 12u : 16u),",
        '              "probe StringView sizeof 12B wasm32 / 16B x64");',
        "static_assert(alignof(gen::StringView) == (sizeof(void*) == 4u ? 4u : 8u),",
        '              "probe StringView alignof 4B wasm32 / 8B x64");',
        f'static_assert(gen::kErrorCodeCount == {len(expected_error_codes)}u, "probe kErrorCodeCount");',
        'static_assert(sizeof(gen::ErrorCode) == 2u, "probe ErrorCode underlying width");',
    ]
    for err_name, err_val in expected_error_codes:
        cpp_probe_lines.append(
            f'static_assert(static_cast<uint16_t>(gen::ErrorCode::{err_name}) == {err_val}u, "ErrorCode::{err_name}");'
        )
        cpp_probe_lines.append(
            f'static_assert(gen::kNovaErr{err_name} == {err_val}, "kNovaErr{err_name}");'
        )
    cpp_probe_lines.extend(
        [
            'static_assert(sizeof(gen::EntityUuid) == 16u, "probe EntityUuid sizeof");',
            'static_assert(alignof(gen::EntityUuid) == 8u, "probe EntityUuid alignof");',
            'static_assert(offsetof(gen::EntityUuid, high) == 0u, "probe EntityUuid::high offset");',
            'static_assert(offsetof(gen::EntityUuid, low) == 8u, "probe EntityUuid::low offset");',
            'static_assert(!gen::EntityUuid{0u, 0u}.IsValid(), "zero EntityUuid invalid");',
            'static_assert(gen::EntityUuid{1u, 0u}.IsValid(), "high-only 128-bit EntityUuid valid");',
            'static_assert(gen::EntityUuid{1u, 7u} != gen::EntityUuid{2u, 7u}, "128-bit EntityUuid distinct high");',
        ]
    )
    for _c_struct, cpp_alias, cpp_val, size, align, val_off in EXPECTED_OPTIONAL_LAYOUTS:
        cpp_probe_lines.append(
            f'static_assert(sizeof(gen::{cpp_alias}) == {size}u, "probe Optional<{cpp_val}> sizeof");'
        )
        cpp_probe_lines.append(
            f'static_assert(alignof(gen::{cpp_alias}) == {align}u, "probe Optional<{cpp_val}> alignof");'
        )
        cpp_probe_lines.append(
            f'static_assert(offsetof(gen::{cpp_alias}, hasValue) == 0u, "probe Optional<{cpp_val}>::hasValue");'
        )
        cpp_probe_lines.append(
            f'static_assert(offsetof(gen::{cpp_alias}, value) == {val_off}u, "probe Optional<{cpp_val}>::value");'
        )
    cpp_probe_lines.extend(
        [
            'static_assert(!gen::OptionalU64::None().HasValue(), "OptionalU64::None empty");',
            'static_assert(gen::OptionalU64::None().IsEmpty(), "OptionalU64::None IsEmpty");',
            'static_assert(gen::OptionalU64::None().TryGet() == nullptr, "OptionalU64::None TryGet null");',
            'static_assert(gen::OptionalU64::Some(0u).HasValue(), "OptionalU64::Some(0) distinct from None");',
            'static_assert(gen::OptionalU64::Some(0u).ValueOr(99u) == 0u, "OptionalU64::Some(0) ValueOr");',
            'static_assert(!gen::OptionalEntityUuid::None().HasValue(), "OptionalEntityUuid::None empty");',
            'static_assert(gen::OptionalEntityUuid::Some(gen::EntityUuid{1u, 0u}).HasValue(), "OptionalEntityUuid hit");',
            'static_assert(gen::OptionalEntityUuid::Some(gen::EntityUuid{1u, 0u}).value == gen::EntityUuid{1u, 0u}, "OptionalEntityUuid 128-bit value");',
            "",
        ]
    )
    cpp_probe = work_dir / "generated_cpp_probe.cpp"
    cpp_probe.write_text("\n".join(cpp_probe_lines), encoding="utf-8")

    combined_probe_lines = [
        '#include "engine_c_api.h"',
        '#include "das_bindings.hpp"',
        "namespace gen = nova::generated::das_bindings;",
        "static_assert(sizeof(NovaStringView) == sizeof(gen::StringView),",
        '              "C/C++ StringView size parity");',
        "static_assert(alignof(NovaStringView) == alignof(gen::StringView),",
        '              "C/C++ StringView alignment parity");',
        "static_assert(offsetof(NovaStringView, length) == offsetof(gen::StringView, length),",
        '              "C/C++ StringView length offset parity");',
        "static_assert(offsetof(NovaStringView, reserved) == offsetof(gen::StringView, reserved),",
        '              "C/C++ StringView reserved offset parity");',
        "static_assert(sizeof(NovaEntityUuid) == sizeof(gen::EntityUuid),",
        '              "C/C++ EntityUuid size parity");',
        "static_assert(alignof(NovaEntityUuid) == alignof(gen::EntityUuid),",
        '              "C/C++ EntityUuid alignment parity");',
        "static_assert(offsetof(NovaEntityUuid, high) == offsetof(gen::EntityUuid, high),",
        '              "C/C++ EntityUuid high offset parity");',
        "static_assert(offsetof(NovaEntityUuid, low) == offsetof(gen::EntityUuid, low),",
        '              "C/C++ EntityUuid low offset parity");',
        'static_assert(NOVA_ERR_COUNT == gen::kErrorCodeCount, "C/C++ error code count parity");',
    ]
    for err_name, _err_val in expected_error_codes:
        c_macro = f"NOVA_ERR_{_to_snake_upper(err_name)}"
        combined_probe_lines.append(
            f"static_assert(static_cast<int32_t>({c_macro}) == static_cast<int32_t>(gen::ErrorCode::{err_name}) && "
            f'static_cast<int32_t>({c_macro}) == gen::kNovaErr{err_name}, "C/C++ ErrorCode parity {err_name}");'
        )
    for c_struct, cpp_alias, _cpp_val, _size, _align, _val_off in EXPECTED_OPTIONAL_LAYOUTS:
        combined_probe_lines.append(
            f'static_assert(sizeof({c_struct}) == sizeof(gen::{cpp_alias}), "C/C++ {c_struct} size parity");'
        )
        combined_probe_lines.append(
            f'static_assert(alignof({c_struct}) == alignof(gen::{cpp_alias}), "C/C++ {c_struct} align parity");'
        )
        combined_probe_lines.append(
            f"static_assert(offsetof({c_struct}, hasValue) == offsetof(gen::{cpp_alias}, hasValue), "
            f'"C/C++ {c_struct} hasValue offset parity");'
        )
        combined_probe_lines.append(
            f"static_assert(offsetof({c_struct}, value) == offsetof(gen::{cpp_alias}, value), "
            f'"C/C++ {c_struct} value offset parity");'
        )
    combined_probe_lines.append("")
    combined_probe = work_dir / "generated_combined_probe.cpp"
    combined_probe.write_text("\n".join(combined_probe_lines), encoding="utf-8")

    foundation_parity_lines = [
        '#include "engine_c_api.h"',
        '#include "das_bindings.hpp"',
        '#include "sequence/error.hpp"',
        "namespace gen = nova::generated::das_bindings;",
    ]
    for err_name, _err_val in expected_error_codes:
        c_macro = f"NOVA_ERR_{_to_snake_upper(err_name)}"
        foundation_parity_lines.append(
            f"static_assert(static_cast<int32_t>(nova::ErrorCode::{err_name}) == static_cast<int32_t>({c_macro}) && "
            f"static_cast<uint16_t>(nova::ErrorCode::{err_name}) == static_cast<uint16_t>(gen::ErrorCode::{err_name}) && "
            f'static_cast<int32_t>(nova::ErrorCode::{err_name}) == gen::kNovaErr{err_name}, '
            f'"foundation ErrorCode parity {err_name}");'
        )
    foundation_parity_lines.append("")
    foundation_parity_probe = work_dir / "generated_foundation_error_parity_probe.cpp"
    foundation_parity_probe.write_text("\n".join(foundation_parity_lines), encoding="utf-8")

    for compiler in c_compilers:
        output = work_dir / f"generated_c_probe_{Path(compiler).stem}.o"
        compile_probe(
            compiler,
            [
                "-std=c99",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-pedantic",
                "-I",
                str(out_dir),
                "-c",
                str(c_probe),
                "-o",
                str(output),
            ],
            "C99 generated header compile",
        )
        print(f"PASS generated C99 compile: {compiler}")
    for compiler in cpp_compilers:
        output_hpp = work_dir / f"generated_cpp_probe_{Path(compiler).stem}.o"
        compile_probe(
            compiler,
            [
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fno-exceptions",
                "-fno-rtti",
                "-I",
                str(out_dir),
                "-c",
                str(cpp_probe),
                "-o",
                str(output_hpp),
            ],
            "C++20 generated header compile",
        )
        output_combined = work_dir / f"generated_combined_probe_{Path(compiler).stem}.o"
        compile_probe(
            compiler,
            [
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fno-exceptions",
                "-fno-rtti",
                "-I",
                str(out_dir),
                "-c",
                str(combined_probe),
                "-o",
                str(output_combined),
            ],
            "C++20 combined generated header compile",
        )
        if Path(compiler).stem.lower().startswith("em"):
            output_err_parity = work_dir / f"generated_foundation_error_parity_probe_{Path(compiler).stem}.o"
            compile_probe(
                compiler,
                [
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-fno-exceptions",
                    "-fno-rtti",
                    "-I",
                    str(out_dir),
                    "-I",
                    str(REPO_ROOT / "engine" / "foundation"),
                    "-c",
                    str(foundation_parity_probe),
                    "-o",
                    str(output_err_parity),
                ],
                "C++20 foundation ErrorCode parity compile",
            )
        print(f"PASS generated C++20 compile: {compiler}")

    # Negative control: inject forbidden container / private header text.
    injected_cpp = generated_sources["das_bindings.hpp"] + "\n#include <vector>\nstatic int x = 0;\n"
    injected_cpp += "using Bad = std::vector<int>;\n"
    negative_cpp = work_dir / "injected_forbidden.hpp"
    negative_cpp.write_text(injected_cpp, encoding="utf-8")
    cpp_findings = scan_generated_source("injected_forbidden.hpp", injected_cpp)
    if not cpp_findings or not any("vector" in finding for finding in cpp_findings):
        raise RuntimeError("negative control failed: injected forbidden STL container was not detected")
    injected_private = generated_sources["engine_c_api.h"] + '\n#include "engine/kernel/core/kernel.hpp"\n'
    private_findings = scan_generated_source("injected_private.h", injected_private)
    if not private_findings or not any("kernel.hpp" in finding for finding in private_findings):
        raise RuntimeError("negative control failed: injected private header was not detected")
    stripped_sv = "\n".join(
        line for line in generated_sources["das_bindings.hpp"].splitlines() if "StringView" not in line or "struct StringView" in line
    )
    sv_findings = verify_string_view_layout_assertions("missing_sv_assert.hpp", stripped_sv)
    if len(sv_findings) < 2:
        raise RuntimeError("negative control failed: missing StringView layout assertions were not detected")
    mutated_err_h = generated_sources["engine_c_api.h"].replace(
        "NOVA_ERR_BUFFER_TOO_SMALL = 28", "NOVA_ERR_BUFFER_TOO_SMALL = 99"
    )
    err_h_findings = verify_error_code_definitions("mutated_err.h", mutated_err_h, expected_error_codes)
    if not err_h_findings:
        raise RuntimeError("negative control failed: mutated NOVA_ERR_* value was not detected")
    mutated_err_hpp = generated_sources["das_bindings.hpp"].replace("kNovaErrBufferTooSmall = 28", "kNovaErrBufferTooSmall = 99")
    err_hpp_findings = verify_error_code_definitions("mutated_err.hpp", mutated_err_hpp, expected_error_codes)
    if not err_hpp_findings:
        raise RuntimeError("negative control failed: mutated kNovaErr* constant was not detected")
    stripped_uuid_opt = "\n".join(
        line
        for line in generated_sources["das_bindings.hpp"].splitlines()
        if not ("static_assert" in line and ("EntityUuid" in line or "Optional" in line))
    )
    uuid_opt_findings = verify_uuid_and_optional_layout_assertions("missing_uuid_opt.hpp", stripped_uuid_opt)
    if len(uuid_opt_findings) < 4:
        raise RuntimeError("negative control failed: missing EntityUuid/Optional layout assertions were not detected")
    print(
        "PASS negative control: forbidden STL container, private header, missing layout assertions, "
        "and ErrorCode drift detected"
    )
    print("PASS generated verification complete")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", required=True, type=Path)
    parser.add_argument("--c-compilers", default="emcc", help="Comma-separated C99 compilers")
    parser.add_argument("--cpp-compilers", default="em++", help="Comma-separated C++20 compilers")
    parser.add_argument("--work-dir", type=Path, default=None)
    args = parser.parse_args(argv)
    c_compilers = [item.strip() for item in args.c_compilers.split(",") if item.strip()]
    cpp_compilers = [item.strip() for item in args.cpp_compilers.split(",") if item.strip()]
    try:
        if args.work_dir is not None:
            verify_outputs(args.out_dir, c_compilers, cpp_compilers, args.work_dir)
        else:
            with tempfile.TemporaryDirectory() as temporary:
                verify_outputs(args.out_dir, c_compilers, cpp_compilers, temporary)
        return 0
    except (RuntimeError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
