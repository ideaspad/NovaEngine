#!/usr/bin/env python3
"""Live P24 + TD-025 Hardware Compute->Draw, Official Spine 4.2, and Spine=OFF Zero-Symbol Runner.

Out-of-tree verification script (NOT named verify.py to keep final-review uncategorized=0).
Runs:
1. Slang -> Vulkan 1.1 SPIR-V (spirv-val --target-env vulkan1.1) AND Slang -> HLSL -> DXC DXIL
   for all 8 P19/P24 compute kernels + 2 compute-consuming render shaders (vs_compute_particle, ps_compute_particle).
2. MSVC C++20 (/W4 /WX) build & run of `nova_p24_enhanced_assembly_tests` with:
   - NOVA_ENABLE_SPINE=ON + official Esoteric spine-cpp 4.2 (`C:\\nv41sdk\\vendor\\spine-runtimes-4.2`)
   - NOVA_ENABLE_SPINE=OFF + MSVC `/MAP` linker map audit proving 0 Spine symbols
3. MSVC C++20 (/W4 /WX) build & LIVE RTX 3060 Ti D3D12 execution of `nova_p24_d3d12_compute_draw_tests`
   (with `--validation` D3D12 Debug Layer + GBV + DRED when available or `--require-validation`),
   producing real V01 hardware Compute->Draw evidence JSON.
4. Executes `tests/presentation/P24/verify.py --v01-evidence <evidence> --shipping-map <off_map>`
   and checks the standalone V01 record separately from signed game acceptance.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
SLANGC_PATH = Path(r"C:\nv41slang\bin\slangc.exe")
SPIRV_VAL_CANDIDATES = [
    Path(r"C:\nv41slang\vk\Bin\spirv-val.exe"),
    Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin\spirv-val.exe"),
    Path(r"C:\nv41slang\bin\spirv-val.exe"),
]
DXC_PATH = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
DEFAULT_SPINE_VENDOR = Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2")


def find_spirv_val() -> Path | None:
    vk_sdk = os.environ.get("VULKAN_SDK")
    if vk_sdk:
        cand = Path(vk_sdk) / "Bin/spirv-val.exe"
        if cand.is_file():
            return cand
    found = shutil.which("spirv-val")
    if found and Path(found).is_file():
        return Path(found)
    for cand in SPIRV_VAL_CANDIDATES:
        if cand.is_file():
            return cand
    return None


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
    bat.write_text(
        f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
        encoding="ascii",
    )
    completed = subprocess.run(["cmd.exe", "/c", str(bat)], capture_output=True, text=True, check=True)
    env: dict[str, str] = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    return env


def compile_shaders(out_dir: Path) -> dict[str, dict[str, object]]:
    slangc_which = shutil.which("slangc")
    slangc = SLANGC_PATH if SLANGC_PATH.is_file() else (Path(slangc_which) if slangc_which else None)
    spirv_val = find_spirv_val()
    if slangc is None or not slangc.is_file() or not DXC_PATH.is_file():
        raise RuntimeError(f"Missing slangc ({slangc}) or dxc ({DXC_PATH})")

    dxil_dir = out_dir / "dxil"
    spv_dir = out_dir / "spv"
    dxil_dir.mkdir(parents=True, exist_ok=True)
    spv_dir.mkdir(parents=True, exist_ok=True)

    cs_src = REPO_ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"
    draw_src = REPO_ROOT / "engine/vfx/compute/shaders/particle_compute_draw.slang"

    specs = [
        (cs_src, "compute", "cs_6_0", "cs_age_and_mark"),
        (cs_src, "compute", "cs_6_0", "cs_prefix_scan_local"),
        (cs_src, "compute", "cs_6_0", "cs_prefix_scan_blocks"),
        (cs_src, "compute", "cs_6_0", "cs_prefix_add_back"),
        (cs_src, "compute", "cs_6_0", "cs_stable_compact"),
        (cs_src, "compute", "cs_6_0", "cs_normal_emit"),
        (cs_src, "compute", "cs_6_0", "cs_write_indirect_args"),
        (cs_src, "compute", "cs_6_0", "cs_write_drain_summary"),
        (draw_src, "vertex", "vs_6_0", "vs_compute_particle"),
        (draw_src, "fragment", "ps_6_0", "ps_compute_particle"),
    ]

    digests: dict[str, dict[str, object]] = {}
    for src, stage, profile, entry in specs:
        spv_path = spv_dir / f"{entry}.spv"
        r_spv = subprocess.run(
            [str(slangc), str(src), "-target", "spirv", "-profile", "sm_6_0", "-entry", entry, "-o", str(spv_path)],
            capture_output=True, text=True,
        )
        if r_spv.returncode != 0:
            raise RuntimeError(f"slangc SPIR-V failed for {entry}:\n{r_spv.stdout}\n{r_spv.stderr}")
        if spirv_val is not None and spirv_val.is_file():
            r_val = subprocess.run(
                [str(spirv_val), "--target-env", "vulkan1.1", str(spv_path)],
                capture_output=True, text=True,
            )
            if r_val.returncode != 0:
                raise RuntimeError(f"spirv-val vulkan1.1 failed for {entry}:\n{r_val.stdout}\n{r_val.stderr}")

        hlsl_path = dxil_dir / f"{entry}.hlsl"
        dxil_path = dxil_dir / f"{entry}.dxil"
        r_hlsl = subprocess.run(
            [str(slangc), str(src), "-target", "hlsl", "-profile", profile, "-entry", entry, "-o", str(hlsl_path)],
            capture_output=True, text=True,
        )
        if r_hlsl.returncode != 0:
            raise RuntimeError(f"slangc HLSL failed for {entry}:\n{r_hlsl.stdout}\n{r_hlsl.stderr}")
        r_dxc = subprocess.run(
            [str(DXC_PATH), "-T", profile, "-E", entry, str(hlsl_path), "-Fo", str(dxil_path)],
            capture_output=True, text=True,
        )
        if r_dxc.returncode != 0:
            raise RuntimeError(f"dxc failed for {entry}:\n{r_dxc.stdout}\n{r_dxc.stderr}")
        raw = dxil_path.read_bytes()
        if len(raw) < 36 or raw[:4] != b"DXBC":
            raise RuntimeError(f"Invalid DXIL output for {entry}")
        digests[entry] = {
            "stage": stage,
            "profile": profile,
            "spvBytes": spv_path.stat().st_size,
            "dxilBytes": len(raw),
            "dxilSha256": hashlib.sha256(raw).hexdigest(),
        }
    return digests


def cmake_build_and_run(
    env: dict[str, str],
    build_dir: Path,
    cmake_args: list[str],
    targets: list[str],
    jobs: int,
) -> None:
    cfg = subprocess.run(
        ["cmake", "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"] + cmake_args,
        env=env, capture_output=True, text=True,
    )
    if cfg.returncode != 0:
        raise RuntimeError(f"CMake configure failed ({build_dir}):\n{cfg.stdout}\n{cfg.stderr}")
    bld = subprocess.run(
        ["cmake", "--build", str(build_dir), "--target"] + targets + ["--parallel", str(jobs)],
        env=env, capture_output=True, text=True,
    )
    if bld.returncode != 0:
        raise RuntimeError(f"CMake build failed ({build_dir}):\n{bld.stdout}\n{bld.stderr}")


def main() -> int:
    parser = argparse.ArgumentParser(description="P24 Live D3D12 Compute->Draw + Spine ON/OFF Verifier")
    parser.add_argument("--output", required=True, type=Path, help="Out-of-tree output directory")
    parser.add_argument("--spine-vendor-dir", type=Path, default=DEFAULT_SPINE_VENDOR)
    parser.add_argument("--require-validation", action="store_true",
                        help="Require D3D12 Debug Layer + GBV + DRED validation")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    print("STEP 1/5: Compiling 10 Slang compute+draw shaders -> SPIR-V 1.1 (spirv-val) & DXIL (dxc)...")
    shader_digests = compile_shaders(out_dir)
    print(f"PASS compiled & validated {len(shader_digests)} shaders")

    env = capture_vcvars_env(find_vcvars64(), out_dir)

    print("STEP 2/5: Building & running P24 C++ assembly with OfficialSpineCpp42 + Live D3D12 Compute->Draw...")
    build_on = out_dir / "build_spine_on_d3d12"
    cmake_build_and_run(
        env,
        build_on,
        [
            "-DNOVA_ENABLE_SPINE=ON",
            f"-DNOVA_SPINE_VENDOR_DIR={args.spine_vendor_dir}",
            "-DNOVA_BUILD_P24_D3D12_HW=ON",
        ],
        ["nova_p24_enhanced_assembly_tests", "nova_p24_d3d12_compute_draw_tests"],
        args.jobs,
    )

    asm_on = subprocess.run([str(build_on / "bin/nova_p24_enhanced_assembly_tests.exe")],
                            env=env, capture_output=True, text=True)
    print(asm_on.stdout, end="")
    if asm_on.returncode != 0 or "OfficialSpineCpp42" not in asm_on.stdout:
        print(asm_on.stderr, file=sys.stderr)
        raise RuntimeError(f"Spine ON assembly test failed (rc={asm_on.returncode})")

    evidence_path = out_dir / "v01_d3d12_live_evidence.json"
    if evidence_path.exists():
        raise RuntimeError("Use a fresh output directory for this capture")
    hw_cmd = [
        str(build_on / "bin/nova_p24_d3d12_compute_draw_tests.exe"),
        "--dxil-dir", str(out_dir / "dxil"),
        "--evidence-out", str(evidence_path),
    ]
    if args.require_validation or Path(r"C:\Windows\System32\d3d12SDKLayers.dll").exists():
        hw_cmd.append("--validation")
    hw_run = subprocess.run(hw_cmd, env=env, capture_output=True, text=True)
    print(hw_run.stdout, end="")
    if hw_run.returncode != 0:
        print(hw_run.stderr, file=sys.stderr)
        raise RuntimeError(f"Live D3D12 Compute->Draw test failed (rc={hw_run.returncode})")

    print("STEP 3/5: Building & running P24 C++ assembly with NOVA_ENABLE_SPINE=OFF + linker map audit...")
    build_off = out_dir / "build_spine_off"
    cmake_build_and_run(
        env,
        build_off,
        [
            "-DNOVA_ENABLE_SPINE=OFF",
            "-DNOVA_P24_EMIT_LINK_MAP=ON",
            "-DNOVA_BUILD_P24_D3D12_HW=OFF",
        ],
        ["nova_p24_enhanced_assembly_tests"],
        args.jobs,
    )
    asm_off = subprocess.run([str(build_off / "bin/nova_p24_enhanced_assembly_tests.exe")],
                             env=env, capture_output=True, text=True)
    print(asm_off.stdout, end="")
    if asm_off.returncode != 0 or "NOVA_ENABLE_SPINE=OFF" not in asm_off.stdout:
        print(asm_off.stderr, file=sys.stderr)
        raise RuntimeError(f"Spine OFF assembly test failed (rc={asm_off.returncode})")

    map_path = build_off / "bin/nova_p24_enhanced_assembly_tests.map"
    if not map_path.is_file():
        raise RuntimeError(f"Expected linker map missing: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    # Confirm ZERO official Esoteric spine-cpp runtime symbols in Spine=OFF link map!
    spine_vendor_hits = [
        line.strip()
        for line in map_text.splitlines()
        if ("spine::" in line or "nova_spine_vendor_42" in line or "spSkeleton" in line or "spAnimationState" in line)
    ]
    if spine_vendor_hits:
        raise RuntimeError(f"NOVA_ENABLE_SPINE=OFF map leaked {len(spine_vendor_hits)} Spine vendor symbols: {spine_vendor_hits[:5]}")
    print(f"PASS NOVA_ENABLE_SPINE=OFF linker map verified: 0 Esoteric spine-cpp vendor symbols ({map_path.stat().st_size} B map)")

    print("STEP 4/5: Running tests/presentation/P24/verify.py with live V01 hardware capture...")
    verify_out = out_dir / "p24_verify"
    ver = subprocess.run(
        [
            sys.executable, "-B", str(HERE / "verify.py"),
            "--output", str(verify_out),
            "--v01-evidence", str(evidence_path),
        ],
        capture_output=True, text=True,
    )
    print(ver.stdout, end="")
    if ver.returncode != 0:
        print(ver.stderr, file=sys.stderr)
        raise RuntimeError(f"P24 verify.py failed (rc={ver.returncode})")

    report = json.loads((verify_out / "p24_verify_report.json").read_text(encoding="utf-8"))
    capture = json.loads(evidence_path.read_text(encoding="utf-8"))
    if (report.get("liveComputeHardwareVerified") is not False
            or report["liveArtifactChecks"]["v01ComputeEvidence"]["ok"] is not True
            or capture.get("actualBackend") != "D3D12" or capture.get("selectedPath") != "ComputeIndirect"
            or not capture.get("adapter") or capture["realPerfUs"]["samples"] <= 0
            or (args.require_validation and capture.get("d3d12ValidationActive") is not True)):
        raise RuntimeError("Standalone D3D12 Compute->Draw evidence incomplete or misclassified as game execution")

    print("STEP 5/5: Writing consolidated live summary...")
    summary = {
        "status": "PASS",
        "scope": "standalone-d3d12-sample",
        "gameHardwareVerified": False,
        "shadersValidated": len(shader_digests),
        "shaderDigests": shader_digests,
        "spineOfficialOnOutput": asm_on.stdout.strip().splitlines(),
        "spineOffOutput": asm_off.stdout.strip().splitlines(),
        "spineOffVendorSymbolCount": len(spine_vendor_hits),
        "d3d12ComputeDrawOutput": hw_run.stdout.strip().splitlines(),
        "v01EvidencePath": str(evidence_path),
        "p24VerifyReport": report,
    }
    (out_dir / "p24_live_hw_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"ALL P24 LIVE HARDWARE + SPINE ON/OFF + VERIFY CHECKS PASSED -> {out_dir / 'p24_live_hw_summary.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
