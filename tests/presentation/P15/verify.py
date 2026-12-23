#!/usr/bin/env python3
"""P15 standalone verification script (V07, V14, ADR-0012 zero-STL boundary)."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
GEOM_DIR = REPO_ROOT / "engine/rendering/renderer_2d/geometry"
TEST_DIR = Path(__file__).resolve().parent

FORBIDDEN_STL_HEADER_RE = re.compile(
    r"^\s*#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|forward_list|array|memory|functional|algorithm|numeric|iterator|optional|"
    r"variant|any|span|tuple|iostream|fstream|sstream|regex|queue|stack)\s*>",
    re.M,
)
FORBIDDEN_STL_USAGE_RE = re.compile(
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|array|unique_ptr|shared_ptr|weak_ptr|function|sort|stable_sort|optional|variant|span)\b"
)
FORBIDDEN_DEP_INCLUDE_RE = re.compile(
    r"^\s*#\s*include\s*[\"<].*(engine/vfx|engine/ui|engine/bridges/spine|engine/extension/spine|"
    r"rmlui|spine|vulkan|d3d12|Metal|GLES|gl3\.h|windows\.h)",
    re.I | re.M,
)


def scan_sources() -> list[str]:
    errors: list[str] = []
    for root in (GEOM_DIR, TEST_DIR):
        for path in sorted(root.rglob("*")):
            if path.suffix.lower() not in {".hpp", ".h", ".cpp", ".c"}:
                continue
            text = path.read_text(encoding="utf-8")
            rel = path.relative_to(REPO_ROOT).as_posix()
            for m in FORBIDDEN_STL_HEADER_RE.finditer(text):
                errors.append(f"ADR-0012 forbidden STL header in {rel}: {m.group(0).strip()}")
            for m in FORBIDDEN_STL_USAGE_RE.finditer(text):
                errors.append(f"ADR-0012 forbidden STL usage in {rel}: {m.group(0)}")
            for m in FORBIDDEN_DEP_INCLUDE_RE.finditer(text):
                errors.append(f"Forbidden dependency include in {rel}: {m.group(0).strip()}")
    return errors


def run_cmd(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> int:
    actual = ["cmd", "/c", *cmd] if os.name == "nt" and cmd and cmd[0].lower().endswith((".bat", ".cmd")) else cmd
    print(f"RUN: {' '.join(actual)}")
    proc = subprocess.run(actual, cwd=str(cwd) if cwd else None, env=env)
    return proc.returncode


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="Out-of-tree build & log directory")
    parser.add_argument("--mode", choices=["msvc", "wasm"], default="msvc")
    args = parser.parse_args(argv)

    out_dir = args.output.resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        print("FAIL: --output must be outside the repository", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)

    scan_errors = scan_sources()
    if scan_errors:
        for err in scan_errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1
    print("PASS: ADR-0012 zero-STL & dependency boundary scan clean")

    build_dir = out_dir / f"build-{args.mode}"
    cmake = shutil.which("cmake") or "cmake"
    if args.mode == "wasm":
        emcmake = shutil.which("emcmake") or "emcmake"
        node = shutil.which("node") or "node"
        if run_cmd([emcmake, cmake, "-S", str(TEST_DIR), "-B", str(build_dir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]) != 0:
            return 1
        if run_cmd([cmake, "--build", str(build_dir), "-j", "4"]) != 0:
            return 1
        if run_cmd([node, str(build_dir / "bin/nova_p15_purity_probe.js")]) != 0:
            return 1
        if run_cmd([node, str(build_dir / "bin/nova_p15_geometry_tests.js")]) != 0:
            return 1
    else:
        compiler = shutil.which("cl.exe")
        if not compiler:
            print("FAIL: --mode msvc requires the MSVC developer environment", file=sys.stderr)
            return 1
        # A combined SDK shell may also put Emscripten's clang on PATH.
        compiler = Path(compiler).as_posix()
        if run_cmd([cmake, "-S", str(TEST_DIR), "-B", str(build_dir), "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_C_COMPILER={compiler}",
                    f"-DCMAKE_CXX_COMPILER={compiler}"]) != 0:
            return 1
        if run_cmd([cmake, "--build", str(build_dir), "-j", "4"]) != 0:
            return 1
        if run_cmd([str(build_dir / "bin/nova_p15_purity_probe.exe")]) != 0:
            return 1
        if run_cmd([str(build_dir / "bin/nova_p15_geometry_tests.exe")]) != 0:
            return 1

    print(f"PASS: P15 verification ({args.mode}) complete")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
