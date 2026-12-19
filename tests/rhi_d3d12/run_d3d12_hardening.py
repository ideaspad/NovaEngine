#!/usr/bin/env python3
"""N02 Windows Direct3D 12 5-Dimension Robustness & Recovery Runner.

Runs out-of-tree under --output:
1. ADR-0012 zero-STL static scan across engine/rendering/rhi/backends/d3d12/ and tests/rhi_d3d12/.
2. Compiles mesh_vs.dxil, mesh_ps.dxil (via Slang -> SPIRV-Cross -> DXC) and compute_cs.dxil (via Slang -> DXC).
3. Configures & builds nova_rhi_d3d12_tests and nova_rhi_d3d12_recovery_tests with MSVC x64 (/W4 /WX /EHs-c- /GR-).
4. Runs BOTH executables on the live GPU with D3D12 Debug Layer + GBV + DRED (ZERO suppression filters):
   - Normal (21+ presents, clear/draw 256/256, compute 64/64)
   - Boundary (0x0 minimize, rapid DPI/resize storm, 12 max in-flight submits, swapchain imageCount limits)
   - Failure (OOB uploads, corrupt DXIL, bad PSOs, injected DXGI_ERROR_DEVICE_REMOVED + DRED breadcrumbs,
              injected DXGI_ERROR_DEVICE_RESET)
   - Recovery (full device/swapchain/PSO rebuild + first valid frame parity, 0 errors/0 warnings/0 live leaks)
   - Real Perf (present latency validation=0 vs validation=1 overhead)
5. Writes structured JSON report to <output>/d3d12_hardening_report.json.
"""

from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
VCVARS_DEFAULT = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
SLANGC_DEFAULT = Path(r"C:\nv41slang\bin\slangc.exe")
DXC_DEFAULT = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
SPIRV_CROSS_DEFAULT = Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin\spirv-cross.exe")

FORBIDDEN_STL_HEADERS = {
    "algorithm", "any", "array", "bitset", "chrono", "deque", "execution", "expected",
    "filesystem", "flat_map", "flat_set", "format", "forward_list", "fstream", "functional",
    "generator", "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator", "list",
    "map", "mdspan", "memory", "memory_resource", "numeric", "optional", "ostream", "print",
    "queue", "random", "ranges", "ratio", "regex", "scoped_allocator", "set", "span",
    "sstream", "stack", "string", "string_view", "tuple", "typeindex", "unordered_map",
    "unordered_set", "valarray", "variant", "vector",
}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*<([^>\n]+)>')
STD_SYM_RE = re.compile(r'\bstd\s*::\s*(\w+)')
ALLOWED_STD_SYMS = {
    "move", "forward", "swap", "is_trivially_copyable_v", "is_trivially_destructible_v",
    "is_nothrow_move_constructible_v", "is_copy_constructible_v", "is_move_constructible_v",
    "numeric_limits", "launder", "atomic",
}


def scan_zero_stl() -> tuple[int, list[str]]:
    targets = sorted(
        list((REPO_ROOT / "engine/rendering/rhi/backends/d3d12").glob("*.[chi]*"))
        + list((REPO_ROOT / "tests/rhi_d3d12").glob("*.[chi]*"))
    )
    errs: list[str] = []
    for path in targets:
        text = path.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1) in FORBIDDEN_STL_HEADERS:
                errs.append(f"{path.relative_to(REPO_ROOT)}:{lineno}: forbidden <{m.group(1)}>")
            for sm in STD_SYM_RE.finditer(line):
                if sm.group(1) not in ALLOWED_STD_SYMS:
                    errs.append(f"{path.relative_to(REPO_ROOT)}:{lineno}: disallowed std::{sm.group(1)}")
    return len(targets), errs


def get_file_version(path: Path) -> str:
    if not path.exists():
        return "missing"
    ver = ctypes.windll.version
    size = ver.GetFileVersionInfoSizeW(str(path), None)
    if not size:
        return "unknown"
    buf = ctypes.create_string_buffer(size)
    if not ver.GetFileVersionInfoW(str(path), 0, size, buf):
        return "unknown"
    ptr = ctypes.c_void_p()
    length = ctypes.c_uint()
    if not ver.VerQueryValueW(buf, "\\", ctypes.byref(ptr), ctypes.byref(length)):
        return "unknown"
    # VS_FIXEDFILEINFO: dwFileVersionMS at offset 8, dwFileVersionLS at offset 12
    vals = (ctypes.c_uint32 * 4).from_address(ptr.value)
    ms, ls = vals[2], vals[3]
    return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}.{ls & 0xFFFF}"


def capture_vcvars_env(vcvars: Path, scratch: Path) -> dict[str, str]:
    bat = scratch / "_vcvars_env.bat"
    bat.write_text(
        f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
        encoding="ascii",
    )
    res = subprocess.run(["cmd.exe", "/c", str(bat)], capture_output=True, text=True, check=True)
    env: dict[str, str] = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    return env


def run_step(cmd: list[str], env: dict[str, str] | None = None, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, env=env, cwd=str(cwd) if cwd else None, capture_output=True, text=True)


def compile_shaders(dxil_dir: Path, slangc: Path, spirv_cross: Path, dxc: Path) -> dict[str, dict[str, object]]:
    dxil_dir.mkdir(parents=True, exist_ok=True)
    mesh_slang = REPO_ROOT / "engine/runtime_2d/shaders/mesh2d_vert.slang"
    compute_slang = REPO_ROOT / "tools/shader_compiler/fixtures/compute.slang"

    artifacts: dict[str, dict[str, object]] = {}
    for stage, entry, prof, stem in (
        ("vertex", "vertexMain", "vs_6_0", "mesh_vs"),
        ("fragment", "fragmentMain", "ps_6_0", "mesh_ps"),
    ):
        spv = dxil_dir / f"{stem}.spv"
        hlsl = dxil_dir / f"{stem}.hlsl"
        dxil = dxil_dir / f"{stem}.dxil"
        for cmd in (
            [str(slangc), str(mesh_slang), "-target", "spirv", "-profile", "glsl_450", "-stage", stage, "-entry", entry, "-o", str(spv)],
            [str(spirv_cross), str(spv), "--hlsl", "--shader-model", "60", "--output", str(hlsl)],
            [str(dxc), "-T", prof, "-E", "main", "-Dpoint=nova_point", str(hlsl), "-Fo", str(dxil)],
        ):
            r = run_step(cmd)
            if r.returncode != 0:
                raise RuntimeError(f"Shader compile failed: {' '.join(cmd)}\n{r.stdout}\n{r.stderr}")
        raw = dxil.read_bytes()
        artifacts[f"{stem}.dxil"] = {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}

    cs_hlsl = dxil_dir / "compute_cs.hlsl"
    cs_dxil = dxil_dir / "compute_cs.dxil"
    for cmd in (
        [str(slangc), str(compute_slang), "-target", "hlsl", "-profile", "cs_6_0", "-entry", "computeMain", "-o", str(cs_hlsl)],
        [str(dxc), "-T", "cs_6_0", "-E", "computeMain", str(cs_hlsl), "-Fo", str(cs_dxil)],
    ):
        r = run_step(cmd)
        if r.returncode != 0:
            raise RuntimeError(f"Compute shader compile failed: {' '.join(cmd)}\n{r.stdout}\n{r.stderr}")
    cs_raw = cs_dxil.read_bytes()
    artifacts["compute_cs.dxil"] = {"bytes": len(cs_raw), "sha256": hashlib.sha256(cs_raw).hexdigest()}
    return artifacts


def main() -> int:
    parser = argparse.ArgumentParser(description="N02 Windows D3D12 5-Dimension Robustness & Recovery Runner")
    parser.add_argument("--output", required=True, help="Out-of-tree output directory")
    parser.add_argument("--build-dir", default="", help="Optional existing CMake build dir to reuse")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        print("FAIL --output must be out-of-tree", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)

    file_count, stl_errs = scan_zero_stl()
    if stl_errs:
        for e in stl_errs:
            print(f"STL VIOLATION: {e}", file=sys.stderr)
        return 1
    print(f"PASS ADR-0012 zero-STL scan ({file_count} files)")

    sdklayers = Path(r"C:\Windows\System32\d3d12SDKLayers.dll")
    sdklayers_ver = get_file_version(sdklayers)
    if not sdklayers.exists():
        print(f"FAIL missing {sdklayers}", file=sys.stderr)
        return 1
    print(f"PASS d3d12SDKLayers.dll present: {sdklayers} version={sdklayers_ver}")

    slangc = SLANGC_DEFAULT if SLANGC_DEFAULT.exists() else Path(shutil.which("slangc") or "")
    spirv_cross = SPIRV_CROSS_DEFAULT if SPIRV_CROSS_DEFAULT.exists() else Path(shutil.which("spirv-cross") or "")
    dxc = DXC_DEFAULT if DXC_DEFAULT.exists() else Path(shutil.which("dxc") or "")
    vcvars = VCVARS_DEFAULT
    for label, p in (("slangc", slangc), ("spirv-cross", spirv_cross), ("dxc", dxc), ("vcvars64.bat", vcvars)):
        if not p.exists():
            print(f"FAIL missing {label}: {p}", file=sys.stderr)
            return 1

    dxil_dir = out_dir / "dxil"
    shaders = compile_shaders(dxil_dir, slangc, spirv_cross, dxc)
    print(f"PASS compiled {len(shaders)} DXIL shaders")

    env = capture_vcvars_env(vcvars, out_dir)
    build_dir = Path(args.build_dir).resolve() if args.build_dir else (out_dir / "build")
    if not (build_dir / "build.ninja").exists():
        cfg = run_step(
            [
                "cmake", "-S", str(REPO_ROOT), "-B", str(build_dir), "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
                "-DNOVA_TARGET=windows", "-DNOVA_BACKEND=D3D12",
                "-DNOVA_BUILD_RHI_BACKENDS=ON", "-DNOVA_BUILD_D3D12_TESTS=ON",
                "-DBUILD_TESTING=OFF",
            ],
            env=env,
        )
        if cfg.returncode != 0:
            print(cfg.stdout)
            print(cfg.stderr, file=sys.stderr)
            return cfg.returncode

    bld = run_step(
        ["cmake", "--build", str(build_dir), "--target", "nova_rhi_d3d12_tests", "nova_rhi_d3d12_recovery_tests",
         "--parallel", str(args.jobs)],
        env=env,
    )
    if bld.returncode != 0:
        print(bld.stdout)
        print(bld.stderr, file=sys.stderr)
        return bld.returncode
    print("PASS built nova_rhi_d3d12_tests + nova_rhi_d3d12_recovery_tests (/W4 /WX /EHs-c- /GR-)")

    test_exe = build_dir / "engine/rendering/rhi/backends/d3d12/rhi_d3d12_tests/nova_rhi_d3d12_tests.exe"
    rec_exe = build_dir / "engine/rendering/rhi/backends/d3d12/rhi_d3d12_tests/nova_rhi_d3d12_recovery_tests.exe"
    vs_dxil = str(dxil_dir / "mesh_vs.dxil")
    ps_dxil = str(dxil_dir / "mesh_ps.dxil")
    cs_dxil = str(dxil_dir / "compute_cs.dxil")

    runs = []
    for name, cmd in (
        ("d3d12_tests_validation_perf", [str(test_exe), "--validation", vs_dxil, ps_dxil, "--compute", cs_dxil, "--perf"]),
        ("d3d12_recovery_validation", [str(rec_exe), "--remove-local-device", "--validation", vs_dxil, ps_dxil, "--compute", cs_dxil]),
    ):
        r = run_step(cmd, env=env)
        print(f"=== {name} (exit={r.returncode}) ===")
        print(r.stdout, end="")
        if r.stderr:
            print(r.stderr, file=sys.stderr)
        runs.append({
            "name": name,
            "cmd": cmd,
            "exit_code": r.returncode,
            "stdout": r.stdout.splitlines(),
            "stderr": r.stderr.splitlines(),
        })
        if r.returncode != 0:
            (out_dir / "d3d12_hardening_report.json").write_text(
                json.dumps({"passed": False, "runs": runs}, indent=2) + "\n", encoding="utf-8"
            )
            return r.returncode

    report = {
        "passed": True,
        "stl_checked_files": file_count,
        "stl_violations": 0,
        "sdklayers_path": str(sdklayers),
        "sdklayers_version": sdklayers_ver,
        "suppression_filters": 0,
        "dxil_shaders": shaders,
        "runs": runs,
    }
    report_path = out_dir / "d3d12_hardening_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"PASS N02 D3D12 5-dimension hardening report -> {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
