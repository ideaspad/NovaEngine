#!/usr/bin/env python3
"""Standalone out-of-tree build & verification runner for P22 (Quality tiers, hysteresis & diagnostic counters).

Builds and executes both DEVELOPMENT and SHIPPING profiles plus standalone header purity probes
and an ADR-0012 zero-STL source check in an isolated out-of-tree directory (default: %TEMP%/nova-swarm-p22).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P22_TEST_DIR = Path(__file__).resolve().parent

P22_OWN_CPP_FILES = [
    REPO_ROOT / "engine/diagnostics/presentation_telemetry.hpp",
    REPO_ROOT / "engine/diagnostics/presentation_telemetry.cpp",
    REPO_ROOT / "engine/runtime_2d/presentation/quality/quality_types.hpp",
    REPO_ROOT / "engine/runtime_2d/presentation/quality/quality_quota.hpp",
    REPO_ROOT / "engine/runtime_2d/presentation/quality/quality_quota.cpp",
    REPO_ROOT / "engine/runtime_2d/presentation/quality/quality_controller.hpp",
    REPO_ROOT / "engine/runtime_2d/presentation/quality/quality_controller.cpp",
    P22_TEST_DIR / "test_p22_quality.cpp",
    P22_TEST_DIR / "probe_telemetry_header.cpp",
    P22_TEST_DIR / "probe_types_header.cpp",
    P22_TEST_DIR / "probe_quota_header.cpp",
    P22_TEST_DIR / "probe_controller_header.cpp",
]

FORBIDDEN_STL_INCLUDE_RE = re.compile(
    r"^\s*#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|forward_list|queue|stack|array|memory|functional|algorithm|numeric|"
    r"optional|variant|any|tuple|iostream|sstream|fstream|iomanip|regex|chrono|thread|"
    r"mutex|condition_variable|future|span|ranges|format)\s*>",
    re.MULTILINE,
)

FORBIDDEN_STD_CONTAINER_RE = re.compile(
    r"\bstd::(vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|"
    r"queue|stack|array|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|pair|"
    r"tuple|sort|find|copy|fill|min|max|clamp|span)\b"
)


def check_adr0012_zero_stl() -> list[str]:
    violations: list[str] = []
    for path in P22_OWN_CPP_FILES:
        text = path.read_text(encoding="utf-8")
        for m in FORBIDDEN_STL_INCLUDE_RE.finditer(text):
            violations.append(f"{path.relative_to(REPO_ROOT)}: forbidden STL header {m.group(0).strip()}")
        for m in FORBIDDEN_STD_CONTAINER_RE.finditer(text):
            violations.append(f"{path.relative_to(REPO_ROOT)}: forbidden STL symbol {m.group(0)}")
    return violations


def find_vcvars64() -> Path | None:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    for c in candidates:
        if c.is_file():
            return c
    return None


def load_msvc_env() -> dict[str, str]:
    env = os.environ.copy()
    if shutil.which("cl", path=env.get("PATH", "")):
        return env
    vcvars = find_vcvars64()
    if vcvars is None:
        return env
    cmd = f'call "{vcvars}" >nul && set'
    proc = subprocess.run(cmd, shell=True, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"vcvars64.bat failed ({proc.returncode}): {proc.stderr}")
    merged = env.copy()
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            # Normalize PATH/Path in the vcvars output on Windows.
            if k:
                merged[k.upper()] = v
    return merged


def run_profile(output_root: Path, profile_mode: str, env: dict[str, str], compiler: str) -> dict[str, object]:
    build_dir = output_root / f"build_{profile_mode.lower()}"
    build_dir.mkdir(parents=True, exist_ok=True)

    cmake_cmd = [
        "cmake",
        "-S",
        str(P22_TEST_DIR),
        "-B",
        str(build_dir),
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DNOVA_DIAG_PROFILE_MODE={profile_mode}",
        f"-DCMAKE_CXX_COMPILER={Path(compiler).as_posix()}",
    ]
    cfg = subprocess.run(cmake_cmd, env=env, capture_output=True, text=True, check=False)
    if cfg.returncode != 0:
        raise RuntimeError(f"CMake configure ({profile_mode}) failed:\n{cfg.stdout}\n{cfg.stderr}")

    build_cmd = ["cmake", "--build", str(build_dir), "--parallel", "4"]
    bld = subprocess.run(build_cmd, env=env, capture_output=True, text=True, check=False)
    if bld.returncode != 0:
        raise RuntimeError(f"CMake build ({profile_mode}) failed:\n{bld.stdout}\n{bld.stderr}")

    exe = build_dir / "bin" / ("nova_p22_quality_tests.exe" if os.name == "nt" else "nova_p22_quality_tests")
    run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, check=False)
    if run.returncode != 0:
        raise RuntimeError(f"P22 test run ({profile_mode}) failed ({run.returncode}):\n{run.stdout}\n{run.stderr}")

    return {
        "profile": profile_mode,
        "compiler": compiler,
        "buildDir": str(build_dir),
        "executable": str(exe),
        "exitCode": run.returncode,
        "stdout": run.stdout.strip(),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and verify P22 presentation quality suite out-of-tree.")
    parser.add_argument(
        "--output",
        default=str(Path(tempfile.gettempdir()) / "nova-swarm-p22"),
        help="Out-of-tree build and report directory.",
    )
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        parser.error("--output must be outside the repository")
    out_dir.mkdir(parents=True, exist_ok=True)

    stl_violations = check_adr0012_zero_stl()
    if stl_violations:
        for v in stl_violations:
            print(f"ADR-0012 VIOLATION: {v}", file=sys.stderr)
        return 1

    env = load_msvc_env()
    # Select the compiler we actually preflighted. CMake's Ninja generator
    # can otherwise pick a cross compiler from a co-installed WASM SDK.
    compiler = shutil.which("cl", path=env.get("PATH", "")) or shutil.which("clang++", path=env.get("PATH", ""))
    if not compiler:
        print("ERROR: No C++ compiler found (cl / clang++).", file=sys.stderr)
        return 1

    dev_result = run_profile(out_dir, "DEVELOPMENT", env, compiler)
    ship_result = run_profile(out_dir, "SHIPPING", env, compiler)

    report = {
        "suite": "P22_presentation_quality",
        "adr0012Violations": stl_violations,
        "profiles": [dev_result, ship_result],
        "status": "PASS",
    }
    report_path = out_dir / "summary.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    print(dev_result["stdout"])
    print(ship_result["stdout"])
    print(f"ADR-0012 zero-STL check: PASS ({len(P22_OWN_CPP_FILES)} files audited)")
    print(f"Summary written to: {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
