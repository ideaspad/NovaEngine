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
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

from check_docs import cpp_violations  # noqa: E402

ALLOWED_GENERATED_HEADERS = {"stdint.h", "stddef.h"}
INCLUDE_PATTERN = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
PRIVATE_HEADER_PATTERN = re.compile(r'(?:engine/|tools/|third_party/|foundation/|kernel/|platform/|scene/)')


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

    generated_sources = {
        name: (out_dir / name).read_text(encoding="utf-8") for name in ("engine_c_api.h", "das_bindings.hpp")
    }
    violations = []
    for name, text in generated_sources.items():
        violations.extend(scan_generated_source(name, text))
        violations.extend(verify_string_view_layout_assertions(name, text))
    if violations:
        raise RuntimeError("generated output has STL/include/layout violations:\n" + "\n".join(violations))

    work_dir = Path(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)
    c_probe = work_dir / "generated_c_probe.c"
    c_probe.write_text(
        '#include "engine_c_api.h"\n'
        "typedef char probe_sv_size[(sizeof(NovaStringView) == (sizeof(void*) == 4u ? 12u : 16u)) ? 1 : -1];\n"
        "typedef char probe_sv_off[(offsetof(NovaStringView, length) == sizeof(void*)) ? 1 : -1];\n"
        "int nova_probe_touch(void) { return (int)sizeof(NovaStringView); }\n",
        encoding="utf-8",
    )
    cpp_probe = work_dir / "generated_cpp_probe.cpp"
    cpp_probe.write_text(
        '#include "das_bindings.hpp"\n'
        "static_assert(sizeof(nova::generated::das_bindings::StringView) == (sizeof(void*) == 4u ? 12u : 16u),\n"
        '              "probe StringView sizeof 12B wasm32 / 16B x64");\n'
        "static_assert(alignof(nova::generated::das_bindings::StringView) == (sizeof(void*) == 4u ? 4u : 8u),\n"
        '              "probe StringView alignof 4B wasm32 / 8B x64");\n',
        encoding="utf-8",
    )
    combined_probe = work_dir / "generated_combined_probe.cpp"
    combined_probe.write_text(
        '#include "engine_c_api.h"\n'
        '#include "das_bindings.hpp"\n'
        "static_assert(sizeof(NovaStringView) == sizeof(nova::generated::das_bindings::StringView),\n"
        '              "C/C++ StringView size parity");\n'
        "static_assert(alignof(NovaStringView) == alignof(nova::generated::das_bindings::StringView),\n"
        '              "C/C++ StringView alignment parity");\n'
        "static_assert(offsetof(NovaStringView, length) == offsetof(nova::generated::das_bindings::StringView, length),\n"
        '              "C/C++ StringView length offset parity");\n'
        "static_assert(offsetof(NovaStringView, reserved) == offsetof(nova::generated::das_bindings::StringView, reserved),\n"
        '              "C/C++ StringView reserved offset parity");\n',
        encoding="utf-8",
    )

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
    print("PASS negative control: forbidden STL container, private header, and missing StringView layout assertions detected")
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
