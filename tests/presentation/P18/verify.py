#!/usr/bin/env python3
"""Reproducible P18 GPU Compute infrastructure verification script.

1. Scans all P18 C++ sources/headers for ADR-0012 zero-STL container compliance.
2. Builds nova_p18_compute_tests and nova_p18_purity_probe out-of-tree using
   CMake + Ninja (MSVC x64 via vcvars64.bat or Emscripten when --wasm is passed).
3. Runs both executables and writes a structured summary.json in --output.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P18_SOURCE_FILES = [
    REPO_ROOT / "engine/rendering/rhi/compute/compute_types.hpp",
    REPO_ROOT / "engine/rendering/rhi/compute/compute_reflection.hpp",
    REPO_ROOT / "engine/rendering/rhi/compute/compute_reflection.cpp",
    REPO_ROOT / "engine/rendering/rhi/compute/compute_protocol.hpp",
    REPO_ROOT / "engine/rendering/rhi/compute/compute_protocol.cpp",
    REPO_ROOT / "engine/rendering/core/compute_dispatch.hpp",
    REPO_ROOT / "engine/rendering/core/compute_dispatch.cpp",
    REPO_ROOT / "tests/presentation/P18/test_p18_compute.cpp",
    REPO_ROOT / "tests/presentation/P18/purity_probe.cpp",
]

FORBIDDEN_STL_HEADERS = {
    "algorithm", "any", "array", "bitset", "deque", "execution", "expected", "filesystem",
    "flat_map", "flat_set", "format", "forward_list", "fstream", "functional", "generator",
    "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator", "list", "map", "mdspan",
    "memory", "memory_resource", "numeric", "optional", "ostream", "print", "queue",
    "random", "ranges", "ratio", "regex", "scoped_allocator", "set", "span", "sstream",
    "stack", "string", "string_view", "tuple", "typeindex", "unordered_map",
    "unordered_set", "valarray", "variant", "vector",
}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*<([^>\n]+)>')
STD_SYM_RE = re.compile(r'\bstd\s*::\s*(\w+)')
ALLOWED_STD_SYMS = {
    "move", "forward", "swap", "is_trivially_copyable_v", "is_trivially_destructible_v",
    "is_standard_layout_v", "is_same_v", "underlying_type_t",
    "is_nothrow_move_constructible_v", "is_copy_constructible_v", "is_move_constructible_v",
    "numeric_limits", "launder", "atomic",
}


def check_stl_compliance() -> list[str]:
    errors: list[str] = []
    for path in P18_SOURCE_FILES:
        if not path.exists():
            errors.append(f"missing expected file: {path}")
            continue
        text = path.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), start=1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1) in FORBIDDEN_STL_HEADERS:
                errors.append(f"{path.relative_to(REPO_ROOT)}:{lineno}: forbidden STL header <{m.group(1)}>")
            for sm in STD_SYM_RE.finditer(line):
                sym = sm.group(1)
                if sym not in ALLOWED_STD_SYMS:
                    errors.append(f"{path.relative_to(REPO_ROOT)}:{lineno}: disallowed std::{sym}")
    return errors


def find_vcvars64() -> Path | None:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    for c in candidates:
        if c.exists():
            return c
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.exists():
        res = subprocess.run(
            [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
            capture_output=True,
            text=True,
            check=False,
        )
        for line in res.stdout.splitlines():
            cand = Path(line.strip()) / "VC/Auxiliary/Build/vcvars64.bat"
            if cand.exists():
                return cand
    return None


def capture_vcvars_env(vcvars: Path, scratch_dir: Path) -> dict[str, str]:
    bat = scratch_dir / "_vcvars_env.bat"
    bat.write_text(f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
                   encoding="ascii")
    completed = subprocess.run(["cmd.exe", "/c", str(bat)], capture_output=True, text=True, check=True)
    env = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    return env


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P18 GPU Compute infrastructure")
    parser.add_argument("--output", required=True, help="Out-of-tree build and report directory")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--no-clean", action="store_true", help="Reuse existing build dir for fast iteration")
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    build_dir = out_dir / "build"
    out_dir.mkdir(parents=True, exist_ok=True)

    stl_errors = check_stl_compliance()
    if stl_errors:
        for err in stl_errors:
            print(f"STL VIOLATION: {err}", file=sys.stderr)
        return 1
    print(f"PASS zero-STL scan ({len(P18_SOURCE_FILES)} files)")

    vcvars = find_vcvars64()
    if vcvars is None:
        print("FAIL could not locate vcvars64.bat for MSVC x64 build", file=sys.stderr)
        return 1

    env = capture_vcvars_env(vcvars, out_dir)
    src_dir = REPO_ROOT / "tests/presentation/P18"

    if build_dir.exists() and not args.no_clean:
        shutil.rmtree(build_dir)

    if not (build_dir / "build.ninja").exists():
        configure = subprocess.run(
            [
                "cmake",
                "-S",
                str(src_dir),
                "-B",
                str(build_dir),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_C_COMPILER=cl",
                "-DCMAKE_CXX_COMPILER=cl",
            ],
            env=env,
            capture_output=True,
            text=True,
        )
        if configure.returncode != 0:
            print(configure.stdout)
            print(configure.stderr, file=sys.stderr)
            return configure.returncode

    build = subprocess.run(
        ["cmake", "--build", str(build_dir), "--parallel", str(args.jobs)],
        env=env,
        capture_output=True,
        text=True,
    )
    if build.returncode != 0:
        print(build.stdout)
        print(build.stderr, file=sys.stderr)
        return build.returncode

    purity_bin = build_dir / "bin/nova_p18_purity_probe.exe"
    test_bin = build_dir / "bin/nova_p18_compute_tests.exe"

    # Standalone single-header compilation checks (CPP_STYLE §2.2)
    header_probe_dir = out_dir / "header_probes"
    header_probe_dir.mkdir(parents=True, exist_ok=True)
    public_headers = [
        "compute/compute_types.hpp",
        "compute/compute_reflection.hpp",
        "compute/compute_protocol.hpp",
        "core/compute_dispatch.hpp",
    ]
    cl_exe = shutil.which("cl.exe", path=env.get("Path") or env.get("PATH") or "")
    if not cl_exe:
        print("FAIL could not locate cl.exe in vcvars environment", file=sys.stderr)
        return 1
    for idx, hdr in enumerate(public_headers):
        tu = header_probe_dir / f"hdr_{idx}.cpp"
        obj = header_probe_dir / f"hdr_{idx}.obj"
        tu.write_text(f'#include "{hdr}"\nint nova_p18_hdr_{idx}() {{ return 0; }}\n', encoding="utf-8")
        res = subprocess.run(
            [
                cl_exe,
                "/nologo",
                "/TP",
                "/c",
                "/std:c++20",
                "/W4",
                "/WX",
                "/permissive-",
                "/utf-8",
                "/GR-",
                "/EHs-c-",
                f"/I{REPO_ROOT / 'engine/foundation'}",
                f"/I{REPO_ROOT / 'engine/rendering'}",
                f"/I{REPO_ROOT / 'engine/rendering/rhi'}",
                f"/Fo{obj}",
                str(tu),
            ],
            env=env,
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            print(f"FAIL standalone header compile: {hdr}", file=sys.stderr)
            print(res.stdout)
            print(res.stderr, file=sys.stderr)
            return res.returncode
    print(f"PASS standalone header compiles ({len(public_headers)}/{len(public_headers)})")

    purity_run = subprocess.run([str(purity_bin)], env=env, capture_output=True, text=True)
    print(purity_run.stdout, end="")
    if purity_run.returncode != 0:
        print(purity_run.stderr, file=sys.stderr)
        return purity_run.returncode

    test_run = subprocess.run([str(test_bin)], env=env, capture_output=True, text=True)
    print(test_run.stdout, end="")
    if test_run.returncode != 0:
        print(test_run.stderr, file=sys.stderr)
        return test_run.returncode

    summary = {
        "package": "P18",
        "stl_checked_files": len(P18_SOURCE_FILES),
        "stl_violations": 0,
        "standalone_headers_checked": len(public_headers),
        "compiler": "msvc-x64",
        "execution_scope": "host_protocol_and_reference_kernel_only_not_native_gpu_hardware",
        "purity_exit": purity_run.returncode,
        "tests_exit": test_run.returncode,
        "tests_output": test_run.stdout.splitlines(),
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
