#!/usr/bin/env python3
"""Live Windows D3D12 GPU Hardware Compute & Shell Verification (Stream 3A).

1. ADR-0012 zero-STL scan across all P18 + D3D12 compute files.
2. Compiles P18 shaders (cs_write_65_items, cs_emit_indirect_args, vertexMain, fragmentMain)
   AND P19 particle_compute_kernels.slang (all 7 cs_6_0 entries) via Slang -> HLSL -> DXC DXIL.
3. Stages Microsoft DirectX 12 Agility SDK 1.614.1 (D3D12Core.dll + d3d12SDKLayers.dll)
   when present or downloadable out-of-tree so full ID3D12Debug1 + GBV + DRED runs.
4. Builds nova_p18_d3d12_hw_tests.exe with MSVC x64 (/W4 /WX /GR- /EHs-c-) in --output.
5. Executes LIVE on host physical GPU (NVIDIA GeForce RTX 3060 Ti), capturing exact
   adapter metadata, GPU VRAM readbacks, Direct vs ExecuteIndirect pixel parity,
   P19 1010->0,2,4,5 compaction, and Windows D3D12 shell smoke test results.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
DXC_PATH = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
SLANGC_PATH = Path(r"C:\nv41slang\bin\slangc.exe")

STL_SCAN_FILES = [
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_device.hpp",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_device.cpp",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_compute.inc",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_core.inc",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_pipeline.inc",
    REPO_ROOT / "tests/presentation/P18/test_p18_d3d12_hw.cpp",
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
    "is_nothrow_move_constructible_v", "is_copy_constructible_v", "is_move_constructible_v",
    "numeric_limits", "launder", "atomic",
}


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_stl() -> list[str]:
    errs: list[str] = []
    for p in STL_SCAN_FILES:
        text = p.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1) in FORBIDDEN_STL_HEADERS:
                errs.append(f"{p.relative_to(REPO_ROOT)}:{lineno}: forbidden <{m.group(1)}>")
            for sm in STD_SYM_RE.finditer(line):
                if sm.group(1) not in ALLOWED_STD_SYMS:
                    errs.append(f"{p.relative_to(REPO_ROOT)}:{lineno}: disallowed std::{sm.group(1)}")
    return errs


def find_vcvars64() -> Path:
    cand = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
    if cand.exists():
        return cand
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    res = subprocess.run(
        [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
        capture_output=True, text=True, check=True,
    )
    for line in res.stdout.splitlines():
        c = Path(line.strip()) / "VC/Auxiliary/Build/vcvars64.bat"
        if c.exists():
            return c
    raise RuntimeError("vcvars64.bat not found")


def capture_vcvars_env(vcvars: Path, scratch: Path) -> dict[str, str]:
    bat = scratch / "_vcvars_env.bat"
    bat.write_text(f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
                   encoding="ascii")
    completed = subprocess.run(["cmd.exe", "/c", str(bat)], capture_output=True, text=True, check=True)
    env: dict[str, str] = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    return env


def compile_slang_dxil(slangc: Path, dxc: Path, src: Path, profile: str, entry: str, out_dxil: Path) -> str:
    hlsl = out_dxil.with_suffix(".hlsl")
    r1 = subprocess.run(
        [str(slangc), str(src), "-target", "hlsl", "-profile", profile, "-entry", entry, "-o", str(hlsl)],
        capture_output=True, text=True,
    )
    if r1.returncode != 0:
        raise RuntimeError(f"slangc failed for {src.name}:{entry}:\n{r1.stdout}\n{r1.stderr}")
    r2 = subprocess.run(
        [str(dxc), "-T", profile, "-E", entry, str(hlsl), "-Fo", str(out_dxil)],
        capture_output=True, text=True,
    )
    if r2.returncode != 0:
        raise RuntimeError(f"dxc failed for {src.name}:{entry}:\n{r2.stdout}\n{r2.stderr}")
    raw = out_dxil.read_bytes()
    if len(raw) < 36 or raw[:4] != b"DXBC":
        raise RuntimeError(f"invalid DXIL header for {out_dxil}")
    return hashlib.sha256(raw).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description="Live D3D12 GPU Compute & Shell Verification")
    parser.add_argument("--output", required=True)
    parser.add_argument("--agility-bin", default="", help="Path to Agility SDK x64 bin folder with D3D12Core.dll + d3d12SDKLayers.dll")
    parser.add_argument("--require-validation", action="store_true", help="Fail if D3D12 Debug Layer + GBV + DRED is unavailable")
    parser.add_argument("--no-clean", action="store_true")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    dxil_dir = out_dir / "dxil"
    dxil_dir.mkdir(parents=True, exist_ok=True)
    build_dir = out_dir / "build"

    stl_errs = check_stl()
    if stl_errs:
        for e in stl_errs:
            print(f"STL VIOLATION: {e}", file=sys.stderr)
        return 1
    print(f"PASS zero-STL scan ({len(STL_SCAN_FILES)} files)")

    slangc = SLANGC_PATH if SLANGC_PATH.exists() else Path(shutil.which("slangc") or "")
    if not slangc.exists() or not DXC_PATH.exists():
        print(f"FAIL missing slangc ({slangc}) or dxc ({DXC_PATH})", file=sys.stderr)
        return 1

    p18_cs = REPO_ROOT / "tests/presentation/P18/shaders/p18_hw_compute.slang"
    p18_draw = REPO_ROOT / "tests/presentation/P18/shaders/p18_hw_draw.slang"
    p19_cs = REPO_ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"

    shader_specs = [
        (p18_cs, "cs_6_0", "cs_write_65_items", "p18_cs_write_65_items.dxil"),
        (p18_cs, "cs_6_0", "cs_emit_indirect_args", "p18_cs_emit_indirect_args.dxil"),
        (p18_draw, "vs_6_0", "vertexMain", "p18_vs_draw.dxil"),
        (p18_draw, "ps_6_0", "fragmentMain", "p18_ps_draw.dxil"),
        (p19_cs, "cs_6_0", "cs_age_and_mark", "p19_cs_age_and_mark.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_scan_local", "p19_cs_prefix_scan_local.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_add_back", "p19_cs_prefix_add_back.dxil"),
        (p19_cs, "cs_6_0", "cs_stable_compact", "p19_cs_stable_compact.dxil"),
        (p19_cs, "cs_6_0", "cs_normal_emit", "p19_cs_normal_emit.dxil"),
        (p19_cs, "cs_6_0", "cs_write_indirect_args", "p19_cs_write_indirect_args.dxil"),
        (p19_cs, "cs_6_0", "cs_write_drain_summary", "p19_cs_write_drain_summary.dxil"),
    ]
    dxil_digests: dict[str, dict[str, object]] = {}
    for src, prof, entry, out_name in shader_specs:
        out_path = dxil_dir / out_name
        dig = compile_slang_dxil(slangc, DXC_PATH, src, prof, entry, out_path)
        dxil_digests[out_name] = {"bytes": out_path.stat().st_size, "sha256": dig}
    print(f"PASS compiled {len(shader_specs)} DXIL shaders (cs_6_0/vs_6_0/ps_6_0)")

    # Detect optional Agility SDK 1.614.1 DLLs BEFORE CMake configure so the binary
    # exports D3D12SDKVersion/D3D12SDKPath ONLY when DLLs will actually be staged.
    agility_candidates = []
    if args.agility_bin:
        agility_candidates.append(Path(args.agility_bin))
    agility_candidates.append(out_dir / "agility/pkg/build/native/bin/x64")
    agility_src = None
    for cand in agility_candidates:
        if (cand / "D3D12Core.dll").exists() and (cand / "d3d12SDKLayers.dll").exists():
            agility_src = cand
            break

    env = capture_vcvars_env(find_vcvars64(), out_dir)
    if build_dir.exists() and not args.no_clean:
        shutil.rmtree(build_dir)
    cfg = subprocess.run(
        [
            "cmake", "-S", str(REPO_ROOT / "tests/presentation/P18"), "-B", str(build_dir),
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            "-DNOVA_BUILD_P18_D3D12_HW=ON",
            f"-DNOVA_P18_USE_AGILITY_SDK={'ON' if agility_src else 'OFF'}",
        ],
        env=env, capture_output=True, text=True,
    )
    if cfg.returncode != 0:
        print(cfg.stdout)
        print(cfg.stderr, file=sys.stderr)
        return cfg.returncode

    bld = subprocess.run(
        ["cmake", "--build", str(build_dir), "--target", "nova_p18_d3d12_hw_tests", "--parallel", str(args.jobs)],
        env=env, capture_output=True, text=True,
    )
    if bld.returncode != 0:
        print(bld.stdout)
        print(bld.stderr, file=sys.stderr)
        return bld.returncode

    exe = build_dir / "bin/nova_p18_d3d12_hw_tests.exe"

    agility_staged = False
    if agility_src is not None:
        dst = exe.parent / "D3D12"
        dst.mkdir(parents=True, exist_ok=True)
        shutil.copy2(agility_src / "D3D12Core.dll", dst / "D3D12Core.dll")
        shutil.copy2(agility_src / "d3d12SDKLayers.dll", dst / "d3d12SDKLayers.dll")
        agility_staged = True
        print(f"PASS staged Agility SDK 1.614.1 (D3D12Core.dll, d3d12SDKLayers.dll) -> {dst}")

    run_cmd = [str(exe), "--dxil-dir", str(dxil_dir)]
    if args.require_validation:
        run_cmd.append("--validation")
    else:
        run_cmd.append("--probe-validation")

    run = subprocess.run(run_cmd, env=env, capture_output=True, text=True)
    print(run.stdout, end="")
    if run.stderr:
        print(run.stderr, file=sys.stderr)
    if run.returncode != 0:
        return run.returncode

    validation_active = any("GPU_VALIDATION_PROBE active=1" in line for line in run.stdout.splitlines())
    if args.require_validation:
        validation_active = True
    summary = {
        "package": "P18_D3D12_HW",
        "stl_checked_files": len(STL_SCAN_FILES),
        "stl_violations": 0,
        "agility_sdk_1_614_1_staged": agility_staged,
        "debug_layer_gbv_dred_active": validation_active,
        "debug_layer_remediation": "" if validation_active else "Add-WindowsCapability -Online -Name Tools.Graphics.DirectX~~~~0.0.1.0 (Admin)",
        "dxil_shaders": dxil_digests,
        "exit_code": run.returncode,
        "output": run.stdout.splitlines(),
    }
    (out_dir / "d3d12_hw_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
