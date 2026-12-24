#!/usr/bin/env python3
"""Multi-Backend Real GPU Pixel Parity Verification Suite (Windows D3D12 + Desktop Chrome WebGL2 vs CPU Ref).

Closes P25_audit_report.md §5 open pixel parity items on host-available hardware backends:
  - V02: Dual custom materials (48B+4B inline params, 2 mask textures, 1/3/1 batch check)
  - V05: Sprite flipX / logical pivot / 90 deg CW half-res rotated atlas (NSM1/NAT2 + ExtractSpriteGeometry)
  - V06: Nested SortingGroups + semi-transparent interleaving + tie-break + sortAtRoot (SortingDomain2D)
  - V08: Nested stencil / hardware scissor rect / soft-edge mask + stencil exhaustion boundary (MaskSweepResolver2D)
  - V13: 257x129 odd RT 4-corner alignment + isolated premul group alpha 0.375 vs buggy 0.4375 + zero-alpha
  - V14: 5-pt concave polygon (3 tris, area=12) + mirror + half-size 128x64 RT + bow-tie reject (Painter2D)

Verifies all 5 dimensions:
  1. Normal: Real D3D12 (RTX 3060 Ti + Debug Layer/GBV/DRED) & Chrome WebGL2 hardware readbacks vs CPU ref + cross-backend diff
  2. Boundary: 257x129 odd RT, 0.375 vs 0.4375 alpha discrimination, stencil exhaustion boundary, V14 half-size 128x64 RT
  3. Failure: Wrong alpha 0.4375, broken flipX, broken stencil mask MUST fail pixel diff check; missing tolerance fails closed
  4. Recovery: After full D3D12 device recreate & Chrome WebGL2 context recreate, re-rendered frames match golden ref with 0 diff pixels
  5. Real perf: Real GPU render & readback timings (ms) recorded per scene on both backends

Honest blocked scope (explicitly recorded in report):
  - iOS Metal pixel capture: BLOCKED (Windows host; no macOS/Xcode/iPhone)
  - Android Vulkan 1.2/1.3 pixel capture: BLOCKED (no physical Vulkan 1.2/1.3 Android device attached)
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import zlib

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-gpu-pixel-parity"
DXC_PATH = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
TOLERANCE_SPEC = REPO_ROOT / "tests/presentation/contracts/specs/tolerances_and_acceptance.json"

SHADER_TIMEOUT_S = 60
TOOL_TIMEOUT_S = 60
BUILD_TIMEOUT_S = 300
D3D12_RUN_TIMEOUT_S = 120
CHROME_TIMEOUT_S = 90.0
MAX_HTTP_BODY_BYTES = 64 * 1024 * 1024

SAFE_RGBA_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*\.rgba$")
SOFTWARE_RENDERER_RE = re.compile(r"(swiftshader|llvmpipe|softpipe|basic render driver|warp)", re.IGNORECASE)

EXPECTED_SCENES: tuple[tuple[str, str, str, int, int], ...] = (
    ("V02_dual_materials", "normal", "V02_dual_materials", 256, 128),
    ("V05_sprite_flip_pivot_rotated", "normal", "V05_sprite_flip_pivot_rotated", 256, 160),
    ("V06_sorting_groups_interleave", "normal", "V06_sorting_groups_interleave", 256, 128),
    ("V08_nested_stencil_rect_soft_mask", "normal", "V08_nested_stencil_rect_soft_mask", 256, 128),
    ("V13_rt_257x129_premul_alpha", "normal", "V13_rt_257x129_premul_alpha", 257, 129),
    ("V14_concave_polygon", "normal", "V14_concave_polygon", 256, 128),
    ("V14_concave_polygon_half", "boundary", "V14_concave_polygon_half", 128, 64),
    ("NEG_V13_wrong_alpha_04375", "negative", "V13_rt_257x129_premul_alpha", 257, 129),
    ("NEG_V05_broken_flipx", "negative", "V05_sprite_flip_pivot_rotated", 256, 160),
    ("NEG_V08_broken_mask", "negative", "V08_nested_stencil_rect_soft_mask", 256, 128),
    ("REC_V13_after_device_recreate", "recovery", "V13_rt_257x129_premul_alpha", 257, 129),
    ("REC_V08_after_device_recreate", "recovery", "V08_nested_stencil_rect_soft_mask", 256, 128),
)

CPP_FILES = [
    HERE / "parity_scenes.hpp",
    HERE / "parity_d3d12_main.cpp",
    HERE / "parity_webgl2_main.cpp",
]

SHADER_SPECS = [
    ("parity_mesh2d.slang", "meshVs", "vs_6_0", "vertex", "kMeshVs"),
    ("parity_mesh2d.slang", "meshFs", "ps_6_0", "fragment", "kMeshFs"),
    ("parity_material2d.slang", "matVs", "vs_6_0", "vertex", "kMatVs"),
    ("parity_material2d.slang", "matFs", "ps_6_0", "fragment", "kMatFs"),
]


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def _reject_json_constant(token: str) -> None:
    raise ValueError(f"Non-standard JSON constant rejected: {token}")


def strict_json_loads(text: str, context: str) -> dict:
    try:
        obj = json.loads(text, parse_constant=_reject_json_constant)
    except (json.JSONDecodeError, ValueError) as exc:
        raise RuntimeError(f"Invalid JSON in {context}: {exc}") from exc
    require(isinstance(obj, dict), f"JSON root must be an object in {context}")
    return obj


def is_exact_int(val: object) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def is_finite_number(val: object) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool) and math.isfinite(float(val))


def safe_raw_file(raw_dir: Path, filename: object, *, must_exist: bool = True) -> Path:
    require(isinstance(filename, str) and bool(SAFE_RGBA_NAME_RE.fullmatch(filename)),
            f"Unsafe or malformed RGBA filename: {filename!r}")
    root = raw_dir.resolve()
    candidate = (root / filename).resolve()
    require(candidate.parent == root, f"Path escape rejected: {filename!r}")
    if must_exist:
        require(candidate.is_file(), f"Missing RGBA readback artifact: {candidate}")
    return candidate


def run_cmd(
    cmd: list[str],
    *,
    timeout: int,
    label: str,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    run_env = (env if env is not None else os.environ).copy()
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        return subprocess.run(cmd, env=run_env, capture_output=True, text=True, timeout=timeout, shell=False)
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(f"{label} timed out after {timeout}s: {' '.join(cmd)}") from exc


def write_png_rgba8(path: Path, width: int, height: int, rgba: bytes) -> None:
    """Minimal deterministic stdlib RGBA8 PNG writer (zero external dependency)."""
    require(width > 0 and height > 0, f"Invalid PNG dimensions for {path.name}: {width}x{height}")
    require(len(rgba) == width * height * 4, f"PNG size mismatch for {path.name}: {len(rgba)} != {width * height * 4}")
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        raw.extend(rgba[y * stride : (y + 1) * stride])

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    path.write_bytes(png)


def load_check_docs_module():
    spec = importlib.util.spec_from_file_location("nova_check_docs", REPO_ROOT / "scripts/check_docs.py")
    require(spec is not None and spec.loader is not None, "Cannot load scripts/check_docs.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def check_zero_stl() -> dict:
    mod = load_check_docs_module()
    violations: list[str] = []
    for p in CPP_FILES:
        rel = p.relative_to(REPO_ROOT).as_posix()
        violations.extend(mod.cpp_violations(rel, p.read_text(encoding="utf-8-sig")))
    require(len(violations) == 0, f"ADR-0012 STL violations:\n" + "\n".join(violations))
    return {"checkedFiles": len(CPP_FILES), "stlViolations": 0}


def find_slang_tools() -> tuple[Path, Path, Path, Path]:
    slangc = Path(os.environ.get("NOVA_SLANGC") or os.environ.get("SLANGC") or r"C:\nv41slang\bin\slangc.exe")
    spirv_val = Path(os.environ.get("NOVA_SPIRV_VAL") or r"C:\nv41slang\vk\Bin\spirv-val.exe")
    spirv_cross = Path(os.environ.get("NOVA_SPIRV_CROSS") or r"C:\nv41slang\vk\Bin\spirv-cross.exe")
    dxc_env = os.environ.get("NOVA_DXC", "").strip()
    if dxc_env:
        dxc = Path(dxc_env)
    elif DXC_PATH.exists():
        dxc = DXC_PATH
    else:
        found_dxc = shutil.which("dxc")
        dxc = Path(found_dxc) if found_dxc else DXC_PATH
    for tool in (slangc, spirv_val, spirv_cross, dxc):
        require(tool.exists(), f"Missing required shader tool: {tool}")
    return slangc, spirv_val, spirv_cross, dxc


def sanitize_glsl_es300(glsl: str, stage: str) -> str:
    text = glsl.replace("\r\n", "\n").strip() + "\n"
    if stage == "vertex":
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*,\s*std140\s*\)", "layout(std140)", text)
        text = re.sub(r"layout\s*\(\s*std140\s*,\s*binding\s*=\s*\d+\s*\)", "layout(std140)", text)
    if stage == "fragment":
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*\)\s*", "", text)
    return text


def compile_shaders(out_dir: Path) -> tuple[Path, dict]:
    slangc, spirv_val, spirv_cross, dxc = find_slang_tools()
    shader_tmp = out_dir / "shaders_compiled"
    gen_dir = out_dir / "generated"
    shader_tmp.mkdir(parents=True, exist_ok=True)
    gen_dir.mkdir(parents=True, exist_ok=True)

    header_lines = [
        "#pragma once",
        "// Auto-generated out-of-tree by tests/presentation/gpu_pixel_parity/run_pixel_parity.py",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "namespace nova::parity::shaders {",
        "",
    ]
    digests: dict[str, dict] = {}

    for src_name, entry, hlsl_prof, stage, sym in SHADER_SPECS:
        src_path = HERE / "shaders" / src_name
        hlsl_path = shader_tmp / f"{entry}.hlsl"
        dxil_path = shader_tmp / f"{entry}.dxil"
        spv_path = shader_tmp / f"{entry}.spv"
        glsl_path = shader_tmp / f"{entry}.glsl"

        # 1) Slang -> HLSL -> DXC DXIL (D3D12)
        r1 = run_cmd(
            [str(slangc), str(src_path), "-DNOVA_SHADER_HLSL=1", "-target", "hlsl", "-profile", hlsl_prof, "-entry", entry, "-o", str(hlsl_path)],
            timeout=SHADER_TIMEOUT_S,
            label=f"slangc HLSL ({entry})",
        )
        require(r1.returncode == 0, f"slangc HLSL failed for {entry}:\n{r1.stdout}\n{r1.stderr}")
        r2 = run_cmd(
            [str(dxc), "-T", hlsl_prof, "-E", entry, str(hlsl_path), "-Fo", str(dxil_path)],
            timeout=SHADER_TIMEOUT_S,
            label=f"dxc DXIL ({entry})",
        )
        require(r2.returncode == 0, f"dxc DXIL failed for {entry}:\n{r2.stdout}\n{r2.stderr}")
        dxil_bytes = dxil_path.read_bytes()
        require(len(dxil_bytes) >= 36 and dxil_bytes[:4] == b"DXBC", f"Invalid DXIL blob for {entry}")

        # 2) Slang -> SPIR-V 1.3 -> spirv-val -> spirv-cross GLSL ES 3.00 (WebGL2)
        r3 = run_cmd(
            [str(slangc), str(src_path), "-target", "spirv", "-profile", "spirv_1_3", "-entry", entry, "-stage", stage, "-o", str(spv_path)],
            timeout=SHADER_TIMEOUT_S,
            label=f"slangc SPIR-V ({entry})",
        )
        require(r3.returncode == 0, f"slangc SPIR-V failed for {entry}:\n{r3.stdout}\n{r3.stderr}")
        r4 = run_cmd(
            [str(spirv_val), "--target-env", "vulkan1.3", str(spv_path)],
            timeout=SHADER_TIMEOUT_S,
            label=f"spirv-val ({entry})",
        )
        require(r4.returncode == 0, f"spirv-val failed for {entry}:\n{r4.stdout}\n{r4.stderr}")
        rn = "out" if stage == "vertex" else "in"
        cross_cmd = [
            str(spirv_cross), str(spv_path), "--es", "--version", "300", "--remove-unused-variables",
            "--rename-interface-variable", rn, "0", "novaV0",
            "--rename-interface-variable", rn, "1", "novaV1",
            "--output", str(glsl_path),
        ]
        if sym in ("kMatVs", "kMatFs"):
            cross_cmd.extend(["--rename-interface-variable", rn, "2", "novaV2"])
        r5 = run_cmd(cross_cmd, timeout=SHADER_TIMEOUT_S, label=f"spirv-cross ({entry})")
        require(r5.returncode == 0, f"spirv-cross failed for {entry}:\n{r5.stdout}\n{r5.stderr}")
        glsl_text = sanitize_glsl_es300(glsl_path.read_text(encoding="utf-8"), stage)

        header_lines.append(f"inline constexpr uint8_t {sym}Dxil[] = {{")
        for i in range(0, len(dxil_bytes), 16):
            header_lines.append("    " + ", ".join(f"0x{b:02x}u" for b in dxil_bytes[i : i + 16]) + ",")
        header_lines.append("};")
        header_lines.append(f"inline constexpr size_t {sym}DxilSize = sizeof({sym}Dxil);")
        header_lines.append(f'inline constexpr const char* {sym}Glsl = R"NOVA_GLSL({glsl_text})NOVA_GLSL";')
        header_lines.append("")

        digests[entry] = {
            "source": src_name,
            "dxilBytes": len(dxil_bytes),
            "dxilSha256": hashlib.sha256(dxil_bytes).hexdigest(),
            "glslBytes": len(glsl_text.encode("utf-8")),
            "glslSha256": hashlib.sha256(glsl_text.encode("utf-8")).hexdigest(),
        }

    header_lines.append("} // namespace nova::parity::shaders")
    (gen_dir / "parity_shaders_generated.hpp").write_text("\n".join(header_lines) + "\n", encoding="utf-8")
    return gen_dir, digests


def find_vcvars64() -> Path:
    cand = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
    if cand.exists():
        return cand
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    require(vswhere.exists(), f"vcvars64.bat and vswhere.exe not found ({vswhere})")
    res = run_cmd(
        [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
        timeout=TOOL_TIMEOUT_S,
        label="vswhere",
    )
    require(res.returncode == 0, f"vswhere failed:\n{res.stdout}\n{res.stderr}")
    for line in res.stdout.splitlines():
        c = Path(line.strip()) / "VC/Auxiliary/Build/vcvars64.bat"
        if c.exists():
            return c
    raise RuntimeError("vcvars64.bat not found")


def capture_vcvars_env(vcvars: Path, scratch: Path) -> dict[str, str]:
    bat = scratch / "_vcvars_env.bat"
    bat.write_text(f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n', encoding="ascii")
    completed = run_cmd(["cmd.exe", "/c", str(bat)], timeout=TOOL_TIMEOUT_S, label="vcvars64.bat")
    require(completed.returncode == 0, f"vcvars64.bat failed:\n{completed.stdout}\n{completed.stderr}")
    env: dict[str, str] = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run_d3d12_backend(out_dir: Path, gen_dir: Path, jobs: int, require_validation: bool) -> dict:
    build_dir = out_dir / "build_d3d12"
    raw_dir = out_dir / "d3d12_raw"
    raw_dir.mkdir(parents=True, exist_ok=True)
    env = capture_vcvars_env(find_vcvars64(), out_dir)

    cfg = run_cmd(
        [
            "cmake", "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            f"-DNOVA_PARITY_GENERATED_DIR={gen_dir.as_posix()}",
        ],
        env=env,
        timeout=BUILD_TIMEOUT_S,
        label="D3D12 CMake configure",
    )
    require(cfg.returncode == 0, f"D3D12 CMake configure failed:\n{cfg.stdout}\n{cfg.stderr}")

    bld = run_cmd(
        ["cmake", "--build", str(build_dir), "--target", "nova_gpu_pixel_parity_d3d12", "--parallel", str(jobs)],
        env=env,
        timeout=BUILD_TIMEOUT_S,
        label="D3D12 build",
    )
    require(bld.returncode == 0, f"D3D12 build failed:\n{bld.stdout}\n{bld.stderr}")

    exe = build_dir / "bin/nova_gpu_pixel_parity_d3d12.exe"
    require(exe.is_file(), f"D3D12 parity binary missing: {exe}")
    cmd = [str(exe), "--out-dir", str(raw_dir)]
    if require_validation:
        cmd.append("--require-validation")
    run = run_cmd(cmd, env=env, timeout=D3D12_RUN_TIMEOUT_S, label="D3D12 parity run")
    if run.stdout:
        print(run.stdout, end="")
    if run.stderr:
        print(run.stderr, file=sys.stderr, end="")
    require(run.returncode == 0, f"D3D12 parity run failed (exit={run.returncode})")

    manifest_path = raw_dir / "manifest.json"
    require(manifest_path.is_file(), f"D3D12 manifest missing: {manifest_path}")
    manifest = strict_json_loads(manifest_path.read_text(encoding="utf-8"), str(manifest_path))
    validate_d3d12_manifest(manifest, require_validation)
    manifest["rawDir"] = str(raw_dir)
    manifest["stdout"] = run.stdout.splitlines()
    return manifest


def build_wasm_env(out_dir: Path) -> tuple[dict[str, str], str]:
    toolchain_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or r"C:\nv41sdk")
    em_seed = Path(os.environ.get("NOVA_EM_CACHE_SEED") or (toolchain_root / "emsdk/install/emscripten/cache"))
    em_cache = out_dir / "em_cache"
    if not (em_cache.exists() and any(em_cache.iterdir())):
        if em_seed.is_dir():
            shutil.copytree(em_seed, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    emsdk = toolchain_root / "emsdk"
    em_dir = emsdk / "install/emscripten"
    em_bin = emsdk / "install/bin"
    env["EM_CONFIG"] = env.get("EM_CONFIG") or str(emsdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["EMSDK_PYTHON"] = env.get("EMSDK_PYTHON") or sys.executable
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    for k in ("EM_FROZEN_CACHE", "EMSDK", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "EMSDK_NODE", "EMSCRIPTEN"):
        env.pop(k, None)
    env["PATH"] = os.pathsep.join([str(em_dir), str(em_bin), str(toolchain_root), r"C:\Program Files\nodejs", env.get("PATH", "")])

    emcmake = None
    for cand in ("emcmake.bat", "emcmake.cmd", "emcmake"):
        found = shutil.which(cand, path=env["PATH"])
        if found:
            emcmake = found
            break
    require(emcmake is not None, f"emcmake not found in PATH (toolchain={toolchain_root})")
    return env, emcmake


def find_chrome() -> str:
    env_chrome = os.environ.get("NOVA_CHROME", "").strip()
    if env_chrome and Path(env_chrome).exists():
        return env_chrome
    for cand in (
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
    ):
        if cand.exists():
            return str(cand)
    found = shutil.which("chrome")
    require(found is not None, "Chrome executable not found (set NOVA_CHROME)")
    return found


def validate_scene_entries(scenes: object, backend: str) -> None:
    require(isinstance(scenes, list), f"{backend} manifest scenes must be a list")
    require(
        len(scenes) == len(EXPECTED_SCENES),
        f"{backend} manifest scene count mismatch: got {len(scenes)}, expected {len(EXPECTED_SCENES)}",
    )
    seen: set[str] = set()
    by_name: dict[str, dict] = {}
    for entry in scenes:
        require(isinstance(entry, dict), f"{backend} scene entry must be an object")
        name = entry.get("name")
        require(isinstance(name, str) and bool(name), f"{backend} scene missing valid name")
        require(name not in seen, f"{backend} duplicate scene name: {name}")
        seen.add(name)
        by_name[name] = entry

    for exp_name, exp_cat, exp_ref, exp_w, exp_h in EXPECTED_SCENES:
        require(exp_name in by_name, f"{backend} manifest missing required scene: {exp_name}")
        s = by_name[exp_name]
        require(s.get("category") == exp_cat, f"{backend} scene {exp_name} category mismatch: {s.get('category')!r}")
        require(s.get("refSceneName") == exp_ref, f"{backend} scene {exp_name} refSceneName mismatch: {s.get('refSceneName')!r}")
        require(is_exact_int(s.get("width")) and s["width"] == exp_w, f"{backend} scene {exp_name} width mismatch: {s.get('width')!r}")
        require(is_exact_int(s.get("height")) and s["height"] == exp_h, f"{backend} scene {exp_name} height mismatch: {s.get('height')!r}")
        require(isinstance(s.get("gpuOk"), bool) and s["gpuOk"] is True, f"{backend} scene {exp_name} gpuOk must be true")
        require(isinstance(s.get("contractChecksOk"), bool), f"{backend} scene {exp_name} contractChecksOk must be bool")
        require(is_finite_number(s.get("renderMs")) and float(s["renderMs"]) >= 0.0, f"{backend} scene {exp_name} invalid renderMs")
        require(is_finite_number(s.get("readbackMs")) and float(s["readbackMs"]) >= 0.0, f"{backend} scene {exp_name} invalid readbackMs")
        require(isinstance(s.get("details"), str), f"{backend} scene {exp_name} details must be str")
        require(isinstance(s.get("gpuHash"), str) and s["gpuHash"].startswith("0x"), f"{backend} scene {exp_name} invalid gpuHash")
        require(isinstance(s.get("refHash"), str) and s["refHash"].startswith("0x"), f"{backend} scene {exp_name} invalid refHash")


def validate_d3d12_manifest(manifest: dict, require_validation: bool) -> None:
    require(manifest.get("backend") == "d3d12", f"Unexpected D3D12 backend tag: {manifest.get('backend')!r}")
    require(isinstance(manifest.get("adapter"), str) and bool(manifest["adapter"].strip()), "D3D12 adapter name missing")
    require(manifest.get("primaryOk") is True, f"D3D12 primaryOk is not true: {manifest.get('primaryOk')!r}")
    require(manifest.get("recoveryOk") is True, f"D3D12 recoveryOk is not true: {manifest.get('recoveryOk')!r}")
    require(is_exact_int(manifest.get("d3d12Errors")) and manifest["d3d12Errors"] == 0,
            f"D3D12 errors must be 0: {manifest.get('d3d12Errors')!r}")
    require(is_exact_int(manifest.get("d3d12Warnings")) and manifest["d3d12Warnings"] == 0,
            f"D3D12 warnings must be 0: {manifest.get('d3d12Warnings')!r}")
    require(is_exact_int(manifest.get("d3d12LiveAllocationsAfterDestroy")) and manifest["d3d12LiveAllocationsAfterDestroy"] == 0,
            f"D3D12 live allocations must be 0: {manifest.get('d3d12LiveAllocationsAfterDestroy')!r}")
    require(is_exact_int(manifest.get("d3d12LiveLeaks")) and manifest["d3d12LiveLeaks"] == 0,
            f"D3D12 COM liveLeaks must be 0: {manifest.get('d3d12LiveLeaks')!r}")
    require(is_exact_int(manifest.get("d3d12RemovedReasonPhase1")) and manifest["d3d12RemovedReasonPhase1"] == 0,
            f"D3D12 phase1 removedReason must be 0: {manifest.get('d3d12RemovedReasonPhase1')!r}")
    require(is_exact_int(manifest.get("d3d12RemovedReasonPhase2")) and manifest["d3d12RemovedReasonPhase2"] == 0,
            f"D3D12 phase2 removedReason must be 0: {manifest.get('d3d12RemovedReasonPhase2')!r}")
    require(manifest.get("deviceLostPhase1") is False and manifest.get("deviceLostPhase2") is False,
            "D3D12 deviceLost must be false in both phases")
    require(is_exact_int(manifest.get("rhiLiveResourcesAfterDestroy")) and manifest["rhiLiveResourcesAfterDestroy"] == 0,
            f"D3D12 RHI live resources must be 0: {manifest.get('rhiLiveResourcesAfterDestroy')!r}")
    require(is_exact_int(manifest.get("rhiPendingDeferredAfterDestroy")) and manifest["rhiPendingDeferredAfterDestroy"] == 0,
            f"D3D12 RHI pending deferred must be 0: {manifest.get('rhiPendingDeferredAfterDestroy')!r}")
    if require_validation:
        require(manifest.get("validationActive") is True, "D3D12 validation required but validationActive != true")
        require(manifest.get("d3d12LiveAuditComplete") is True, "D3D12 validation required but d3d12LiveAuditComplete != true")
    validate_scene_entries(manifest.get("scenes"), "d3d12")


def validate_webgl2_manifest(manifest: dict) -> None:
    require(manifest.get("backend") == "webgl2", f"Unexpected WebGL2 backend tag: {manifest.get('backend')!r}")
    require(isinstance(manifest.get("renderer"), str) and bool(manifest["renderer"].strip()), "WebGL2 renderer string missing")
    require(is_exact_int(manifest.get("rc")) and manifest["rc"] == 0, f"WebGL2 rc must be 0: {manifest.get('rc')!r}")
    require(is_exact_int(manifest.get("hostLeaks")) and manifest["hostLeaks"] == 0,
            f"WebGL2 hostLeaks must be 0: {manifest.get('hostLeaks')!r}")
    require(manifest.get("primaryOk") is True, f"WebGL2 primaryOk is not true: {manifest.get('primaryOk')!r}")
    require(manifest.get("recoveryOk") is True, f"WebGL2 recoveryOk is not true: {manifest.get('recoveryOk')!r}")
    for key in (
        "glErrPhase1",
        "glErrPhase2",
        "glErrorCountPhase1",
        "glErrorCountPhase2",
        "rhiLiveResourcesPhase1",
        "rhiLiveResourcesPhase2",
        "rhiPendingDeferredPhase1",
        "rhiPendingDeferredPhase2",
        "liveProgramsPhase1",
        "liveProgramsPhase2",
        "inFlightBatchesPhase1",
        "inFlightBatchesPhase2",
    ):
        require(is_exact_int(manifest.get(key)) and manifest[key] == 0, f"WebGL2 {key} must be 0: {manifest.get(key)!r}")
    for key in ("syncFaultedPhase1", "syncFaultedPhase2", "contextLostPhase1", "contextLostPhase2"):
        require(manifest.get(key) is False, f"WebGL2 {key} must be false: {manifest.get(key)!r}")
    require(
        manifest.get("webglLoseContextExtensionTested") is True and manifest.get("webglLoseContextRestored") is True,
        f"WebGL2 WEBGL_lose_context probe must test and restore: tested={manifest.get('webglLoseContextExtensionTested')!r} "
        f"restored={manifest.get('webglLoseContextRestored')!r}",
    )
    validate_scene_entries(manifest.get("scenes"), "webgl2")


def validate_tolerances(tol_json: dict) -> dict:
    rules = tol_json.get("comparisonRules")
    require(isinstance(rules, dict), "Tolerance spec missing comparisonRules")
    tolerances = rules.get("imageTolerancesRGBA8")
    require(isinstance(tolerances, dict), "Tolerance spec missing imageTolerancesRGBA8")
    require(
        tolerances.get("comparisonColorspace") == "linear_premul_rgba8_top_left",
        f"Unexpected tolerance colorspace: {tolerances.get('comparisonColorspace')!r}",
    )
    require(
        tolerances.get("missingToleranceMustNotPass") is True,
        "Tolerance spec missingToleranceMustNotPass must be true",
    )
    for req_key in ("transparentBackgroundRegion", "interiorRegion", "translucentAndBlendRegion", "rasterEdgeAndAaRegion"):
        region = tolerances.get(req_key)
        require(isinstance(region, dict), f"Missing tolerance region: {req_key}")
        max_ch = region.get("maxChannelDiff")
        max_frac = region.get("maxOutlierPixelFraction")
        require(is_exact_int(max_ch) and 0 <= max_ch <= 255, f"Invalid maxChannelDiff in {req_key}: {max_ch!r}")
        require(is_finite_number(max_frac) and 0.0 <= float(max_frac) <= 1.0,
                f"Invalid maxOutlierPixelFraction in {req_key}: {max_frac!r}")
    return tolerances


def run_webgl2_chrome_backend(out_dir: Path, gen_dir: Path, jobs: int) -> dict:
    wasm_env, emcmake = build_wasm_env(out_dir)
    build_dir = out_dir / "build_webgl2"
    raw_dir = out_dir / "webgl2_raw"
    site_dir = out_dir / "webgl2_site"
    raw_dir.mkdir(parents=True, exist_ok=True)
    site_dir.mkdir(parents=True, exist_ok=True)

    em_prefix = ["cmd", "/c", emcmake] if emcmake.lower().endswith((".bat", ".cmd")) else [emcmake]
    cfg = run_cmd(
        [
            *em_prefix, "cmake", "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DNOVA_PARITY_GENERATED_DIR={gen_dir.as_posix()}",
        ],
        env=wasm_env,
        timeout=BUILD_TIMEOUT_S,
        label="WebGL2 CMake configure",
    )
    require(cfg.returncode == 0, f"WebGL2 CMake configure failed:\n{cfg.stdout}\n{cfg.stderr}")

    bld = run_cmd(
        ["cmake", "--build", str(build_dir), "--target", "nova_gpu_pixel_parity_webgl2", "--parallel", str(jobs)],
        env=wasm_env,
        timeout=BUILD_TIMEOUT_S,
        label="WebGL2 build",
    )
    require(bld.returncode == 0, f"WebGL2 build failed:\n{bld.stdout}\n{bld.stderr}")

    bin_dir = build_dir / "bin"
    shutil.copy2(bin_dir / "nova_gpu_pixel_parity_webgl2.js", site_dir / "nova_gpu_pixel_parity_webgl2.js")
    shutil.copy2(bin_dir / "nova_gpu_pixel_parity_webgl2.wasm", site_dir / "nova_gpu_pixel_parity_webgl2.wasm")

    html = """<!doctype html>
<html>
<head><meta charset="utf-8"><title>Nova GPU Pixel Parity WebGL2</title></head>
<body>
<canvas id="parity-canvas-1" width="256" height="256"></canvas>
<canvas id="parity-canvas-2" width="256" height="256"></canvas>
<canvas id="parity-loss-probe" width="64" height="64"></canvas>
<pre id="status">PENDING</pre>
<script src="nova_gpu_pixel_parity_webgl2.js"></script>
<script>
(async () => {
  try {
    // 1) Verify real WEBGL_lose_context extension event lifecycle + query unmasked GPU renderer on probe canvas
    let loseContextTested = false;
    let loseContextRestored = false;
    let unmaskedVendor = '';
    let unmaskedRenderer = '';
    const probeCanvas = document.getElementById('parity-loss-probe');
    const probeGl = probeCanvas.getContext('webgl2');
    if (probeGl) {
      const dbg = probeGl.getExtension('WEBGL_debug_renderer_info');
      if (dbg) {
        unmaskedVendor = String(probeGl.getParameter(dbg.UNMASKED_VENDOR_WEBGL) || '');
        unmaskedRenderer = String(probeGl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) || '');
      }
      const ext = probeGl.getExtension('WEBGL_lose_context');
      if (ext) {
        loseContextTested = true;
        await new Promise((resolve) => {
          let done = false;
          const finish = () => { if (!done) { done = true; resolve(); } };
          probeCanvas.addEventListener('webglcontextlost', (e) => {
            e.preventDefault();
            setTimeout(() => ext.restoreContext(), 10);
          });
          probeCanvas.addEventListener('webglcontextrestored', () => {
            loseContextRestored = !probeGl.isContextLost();
            finish();
          });
          setTimeout(finish, 2000);
          ext.loseContext();
        });
      }
    }

    // 2) Run full C++ WebGL2Device primary + context-recreate recovery parity suite
    const mod = await createNovaParityWebGL2();
    const rc = mod._nova_parity_run_all();
    const reportPtr = mod._nova_parity_get_report_json();
    const reportText = mod.UTF8ToString(reportPtr);
    const reportObj = JSON.parse(reportText);
    const count = mod._nova_parity_get_scene_count();
    if (!Array.isArray(reportObj.scenes) || reportObj.scenes.length !== count) {
      throw new Error('Scene count mismatch between report JSON and WASM exports');
    }

    for (let i = 0; i < count; i++) {
      const name = mod.UTF8ToString(mod._nova_parity_get_scene_name(i));
      const w = mod._nova_parity_get_scene_width(i);
      const h = mod._nova_parity_get_scene_height(i);
      if (w <= 0 || h <= 0) {
        throw new Error('Invalid scene dimensions for ' + name);
      }
      const byteLen = w * h * 4;
      const gpuPtr = mod._nova_parity_get_gpu_ptr(i);
      const refPtr = mod._nova_parity_get_ref_ptr(i);
      if (gpuPtr === 0 || refPtr === 0) {
        throw new Error('Null pixel buffer pointer for ' + name);
      }
      const gpuBytes = new Uint8Array(mod.HEAPU8.buffer, gpuPtr, byteLen).slice();
      const refBytes = new Uint8Array(mod.HEAPU8.buffer, refPtr, byteLen).slice();
      const gpuFile = name + '_webgl2.rgba';
      const refFile = name + '_ref.rgba';
      const upGpu = await fetch('/__upload/' + encodeURIComponent(gpuFile), { method: 'POST', body: gpuBytes });
      if (!upGpu.ok) throw new Error('Upload failed for ' + gpuFile + ' status=' + upGpu.status);
      const upRef = await fetch('/__upload/' + encodeURIComponent(refFile), { method: 'POST', body: refBytes });
      if (!upRef.ok) throw new Error('Upload failed for ' + refFile + ' status=' + upRef.status);
      reportObj.scenes[i].gpuFile = gpuFile;
      reportObj.scenes[i].refFile = refFile;
    }

    const leaks = mod._nova_parity_shutdown();
    reportObj.rc = rc;
    reportObj.hostLeaks = leaks;
    reportObj.unmaskedVendor = unmaskedVendor;
    reportObj.unmaskedRenderer = unmaskedRenderer;
    reportObj.webglLoseContextExtensionTested = loseContextTested;
    reportObj.webglLoseContextRestored = loseContextRestored;

    const doneResp = await fetch('/__done', { method: 'POST', body: JSON.stringify(reportObj) });
    if (!doneResp.ok) throw new Error('Done callback failed status=' + doneResp.status);
    document.getElementById('status').textContent = 'DONE rc=' + rc + ' leaks=' + leaks;
  } catch (err) {
    try {
      await fetch('/__done', { method: 'POST', body: JSON.stringify({ error: String(err) }) });
    } catch (_) {}
    document.getElementById('status').textContent = 'ERR:' + String(err);
  }
})();
</script>
</body>
</html>
"""
    (site_dir / "index.html").write_text(html, encoding="utf-8")

    result_box: dict[str, dict | str | None] = {"manifest": None, "serverError": None}
    done_ev = threading.Event()
    raw_dir_resolved = raw_dir.resolve()

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(site_dir), **kwargs)

        def log_message(self, format, *args):
            return

        def do_POST(self):
            try:
                raw_len = self.headers.get("Content-Length", "")
                length = int(raw_len)
                if length < 0 or length > MAX_HTTP_BODY_BYTES:
                    self.send_response(413)
                    self.end_headers()
                    return
            except ValueError:
                self.send_response(400)
                self.end_headers()
                return

            body = self.rfile.read(length)
            if len(body) != length:
                self.send_response(400)
                self.end_headers()
                return

            if self.path.startswith("/__upload/"):
                rel = self.path[len("/__upload/") :]
                if "/" in rel or "\\" in rel or not SAFE_RGBA_NAME_RE.fullmatch(rel):
                    self.send_response(400)
                    self.end_headers()
                    return
                target = (raw_dir_resolved / rel).resolve()
                if target.parent != raw_dir_resolved:
                    self.send_response(403)
                    self.end_headers()
                    return
                target.write_bytes(body)
                self.send_response(200)
                self.end_headers()
            elif self.path == "/__done":
                try:
                    result_box["manifest"] = strict_json_loads(body.decode("utf-8"), "chrome /__done payload")
                    self.send_response(200)
                    self.end_headers()
                except Exception as exc:
                    result_box["serverError"] = f"Invalid /__done payload: {exc}"
                    self.send_response(400)
                    self.end_headers()
                finally:
                    done_ev.set()
            else:
                self.send_response(404)
                self.end_headers()

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    profile_dir = out_dir / "chrome_profile"
    if profile_dir.exists():
        shutil.rmtree(profile_dir, ignore_errors=True)
    profile_dir.mkdir(parents=True, exist_ok=True)
    chrome_log = out_dir / "chrome_webgl2.log"

    chrome_bin = find_chrome()
    proc: subprocess.Popen[bytes] | None = None
    try:
        cmd = [
            chrome_bin,
            "--headless=new",
            "--no-sandbox",
            "--disable-gpu-sandbox",
            "--use-gl=angle",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            f"--user-data-dir={profile_dir}",
            f"http://127.0.0.1:{port}/index.html",
        ]
        with chrome_log.open("wb") as log_f:
            proc = subprocess.Popen(cmd, stdout=log_f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, shell=False)
            got = done_ev.wait(timeout=CHROME_TIMEOUT_S)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)
        log_tail = chrome_log.read_text(encoding="utf-8", errors="replace")[-1200:] if chrome_log.exists() else ""
        require(result_box["serverError"] is None, f"Chrome WebGL2 server error: {result_box['serverError']}")
        require(got and isinstance(result_box["manifest"], dict), f"Chrome WebGL2 timed out after {CHROME_TIMEOUT_S}s:\n{log_tail}")
        manifest = result_box["manifest"]
        require("error" not in manifest, f"Chrome WebGL2 JS exception: {manifest.get('error')}")
        validate_webgl2_manifest(manifest)
        manifest["rawDir"] = str(raw_dir)
        manifest["chromePath"] = chrome_bin
        (raw_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(
            f'WEBGL2_PARITY renderer="{manifest.get("renderer")}" '
            f'unmaskedRenderer="{manifest.get("unmaskedRenderer", "")}" '
            f'glErr={manifest.get("glErrPhase1")}/{manifest.get("glErrPhase2")} '
            f'glErrCount={manifest.get("glErrorCountPhase1")}/{manifest.get("glErrorCountPhase2")} '
            f'rhiLive={manifest.get("rhiLiveResourcesPhase1")}/{manifest.get("rhiLiveResourcesPhase2")} '
            f'liveProg={manifest.get("liveProgramsPhase1")}/{manifest.get("liveProgramsPhase2")} '
            f'hostLeaks={manifest.get("hostLeaks")} loseContextRestored={manifest.get("webglLoseContextRestored")} '
            f'primary={manifest.get("primaryOk")} recovery={manifest.get("recoveryOk")}'
        )
        return manifest
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                pass
        server.shutdown()
        server.server_close()


def compare_images(
    actual: bytes,
    ref: bytes,
    width: int,
    height: int,
    tolerances: dict | None,
    diff_png_path: Path | None = None,
) -> dict:
    """Compare RGBA8 top-left images using frozen P00 per-region tolerances."""
    if tolerances is None or not isinstance(tolerances, dict):
        raise ValueError("Missing image tolerances (missingToleranceMustNotPass=true)")
    for req_key in ("transparentBackgroundRegion", "interiorRegion", "translucentAndBlendRegion", "rasterEdgeAndAaRegion"):
        region = tolerances.get(req_key)
        if not isinstance(region, dict):
            raise ValueError(f"Missing required tolerance region: {req_key}")
        max_ch = region.get("maxChannelDiff")
        max_frac = region.get("maxOutlierPixelFraction")
        if not is_exact_int(max_ch) or max_ch < 0 or max_ch > 255:
            raise ValueError(f"Invalid maxChannelDiff for {req_key}: {max_ch!r}")
        if not is_finite_number(max_frac) or float(max_frac) < 0.0 or float(max_frac) > 1.0:
            raise ValueError(f"Invalid maxOutlierPixelFraction for {req_key}: {max_frac!r}")

    require(width > 0 and height > 0, f"Invalid image dimensions: {width}x{height}")
    n_px = width * height
    require(len(actual) == n_px * 4 and len(ref) == n_px * 4, "Image buffer size mismatch")

    tol_bg = tolerances["transparentBackgroundRegion"]
    tol_int = tolerances["interiorRegion"]
    tol_blend = tolerances["translucentAndBlendRegion"]
    tol_edge = tolerances["rasterEdgeAndAaRegion"]

    region_counts = {"bg": 0, "interior": 0, "blend": 0, "edge": 0}
    region_outliers = {"bg": 0, "interior": 0, "blend": 0, "edge": 0}
    region_max_diff = {"bg": 0, "interior": 0, "blend": 0, "edge": 0}

    total_diff_pixels = 0
    overall_max_diff = 0
    total_abs_channel_sum = 0
    first_mismatch: dict | None = None
    diff_vis = bytearray(n_px * 4) if diff_png_path is not None else None

    for y in range(height):
        for x in range(width):
            o = (y * width + x) * 4
            ar, ag, ab, aa = actual[o], actual[o + 1], actual[o + 2], actual[o + 3]
            rr, rg, rb, ra = ref[o], ref[o + 1], ref[o + 2], ref[o + 3]

            # Edge detection: any immediate 4-neighbor differs in ref
            is_edge = False
            for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
                if 0 <= nx < width and 0 <= ny < height:
                    no = (ny * width + nx) * 4
                    if (
                        ref[no] != rr
                        or ref[no + 1] != rg
                        or ref[no + 2] != rb
                        or ref[no + 3] != ra
                    ):
                        is_edge = True
                        break

            if is_edge:
                region = "edge"
                max_allowed = tol_edge["maxChannelDiff"]
            elif ra == 0 and rr == 0 and rg == 0 and rb == 0:
                region = "bg"
                max_allowed = tol_bg["maxChannelDiff"]
            elif 0 < ra < 255:
                region = "blend"
                max_allowed = tol_blend["maxChannelDiff"]
            else:
                region = "interior"
                max_allowed = tol_int["maxChannelDiff"]

            dr = abs(ar - rr)
            dg = abs(ag - rg)
            db = abs(ab - rb)
            da = abs(aa - ra)
            dmax = max(dr, dg, db, da)
            total_abs_channel_sum += dr + dg + db + da

            region_counts[region] += 1
            if dmax > region_max_diff[region]:
                region_max_diff[region] = dmax
            if dmax > overall_max_diff:
                overall_max_diff = dmax
            if dmax > 0:
                total_diff_pixels += 1
            if dmax > max_allowed:
                region_outliers[region] += 1
                if first_mismatch is None:
                    first_mismatch = {
                        "x": x,
                        "y": y,
                        "region": region,
                        "actualRgba": [ar, ag, ab, aa],
                        "refRgba": [rr, rg, rb, ra],
                        "channelDiffs": [dr, dg, db, da],
                        "maxChannelDiff": dmax,
                        "allowedMaxChannelDiff": max_allowed,
                    }

            if diff_vis is not None:
                if dmax == 0:
                    diff_vis[o : o + 4] = bytes((0, 0, 0, 255))
                else:
                    amp = min(255, dmax * 16)
                    diff_vis[o] = amp
                    diff_vis[o + 1] = min(255, da * 16)
                    diff_vis[o + 2] = 64 if dmax <= max_allowed else 255
                    diff_vis[o + 3] = 255

    if diff_png_path is not None and diff_vis is not None:
        write_png_rgba8(diff_png_path, width, height, bytes(diff_vis))

    region_rules = {
        "bg": tol_bg,
        "interior": tol_int,
        "blend": tol_blend,
        "edge": tol_edge,
    }
    region_summary: dict[str, dict] = {}
    passed = True
    for rname, rule in region_rules.items():
        cnt = region_counts[rname]
        out_cnt = region_outliers[rname]
        frac = (out_cnt / cnt) if cnt > 0 else 0.0
        r_pass = frac <= rule["maxOutlierPixelFraction"]
        if not r_pass:
            passed = False
        region_summary[rname] = {
            "pixels": cnt,
            "outliers": out_cnt,
            "outlierFraction": round(frac, 6),
            "maxAllowedOutlierFraction": rule["maxOutlierPixelFraction"],
            "maxChannelDiff": region_max_diff[rname],
            "maxAllowedChannelDiff": rule["maxChannelDiff"],
            "passed": r_pass,
        }

    return {
        "passed": passed,
        "width": width,
        "height": height,
        "totalPixels": n_px,
        "diffPixelCount": total_diff_pixels,
        "overallMaxChannelDiff": overall_max_diff,
        "meanAbsChannelDiff": round(total_abs_channel_sum / (n_px * 4), 6),
        "regions": region_summary,
        "firstMismatch": first_mismatch,
        "diffPng": str(diff_png_path) if diff_png_path else "",
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Multi-backend real GPU pixel parity suite (D3D12 + Chrome WebGL2)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Out-of-tree artifact root")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--no-require-d3d12-validation", action="store_true")
    args = parser.parse_args()

    require(args.jobs >= 1, f"--jobs must be >= 1, got {args.jobs}")
    out_dir = args.output.resolve()
    require(not out_dir.is_relative_to(REPO_ROOT), f"--output must be out-of-repo: {out_dir}")
    require(not REPO_ROOT.is_relative_to(out_dir), f"--output must not enclose repo root: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    png_dir = out_dir / "png"
    diff_dir = out_dir / "diff"
    png_dir.mkdir(parents=True, exist_ok=True)
    diff_dir.mkdir(parents=True, exist_ok=True)

    print("[1/5] Running ADR-0012 zero-STL audit...")
    stl_audit = check_zero_stl()
    print(f"PASS zero-STL ({stl_audit['checkedFiles']} files, 0 violations)")

    print("[2/5] Compiling shared Slang shaders to DXIL (vs_6_0/ps_6_0) + GLSL ES 3.00...")
    gen_dir, shader_digests = compile_shaders(out_dir)
    print(f"PASS compiled {len(shader_digests)} shader entries (DXIL + SPIR-V 1.3 + GLSL ES 3.00)")

    print("[3/5] Building & running LIVE Windows D3D12 hardware pixel parity (Debug Layer + GBV + DRED)...")
    d3d_manifest = run_d3d12_backend(out_dir, gen_dir, args.jobs, not args.no_require_d3d12_validation)

    print("[4/5] Building & running LIVE Desktop Chrome WebGL2 hardware pixel parity...")
    gl_manifest = run_webgl2_chrome_backend(out_dir, gen_dir, args.jobs)

    print("[5/5] Performing per-channel pixel diffs, negative control checks, recovery 0-diff checks & PNG archival...")
    tol_json = strict_json_loads(TOLERANCE_SPEC.read_text(encoding="utf-8"), str(TOLERANCE_SPEC))
    tolerances = validate_tolerances(tol_json)

    # Fail-closed check: missing or partial tolerance MUST raise ValueError (never silently pass!)
    missing_tol_rejected = True
    for bad_tol in (
        None,
        {},
        {k: v for k, v in tolerances.items() if k != "transparentBackgroundRegion"},
        {k: v for k, v in tolerances.items() if k != "rasterEdgeAndAaRegion"},
    ):
        try:
            compare_images(bytes(16), bytes(16), 2, 2, bad_tol)
            missing_tol_rejected = False
        except ValueError:
            pass
    require(missing_tol_rejected, "Missing/partial tolerance failed to fail-closed!")

    d3d_by_name = {s["name"]: s for s in d3d_manifest["scenes"]}
    gl_by_name = {s["name"]: s for s in gl_manifest["scenes"]}
    d3d_raw = Path(d3d_manifest["rawDir"]).resolve()
    gl_raw = Path(gl_manifest["rawDir"]).resolve()

    # Keep pre-loss golden GPU bytes for 0-diff recovery assertions!
    d3d_golden_bytes: dict[str, bytes] = {}
    gl_golden_bytes: dict[str, bytes] = {}

    scene_reports: list[dict] = []
    all_passed = True

    for exp_name, exp_cat, exp_ref, exp_w, exp_h in EXPECTED_SCENES:
        d3d_scene = d3d_by_name[exp_name]
        gl_scene = gl_by_name[exp_name]
        name = exp_name
        cat = exp_cat
        ref_scene = exp_ref
        w, h = exp_w, exp_h
        expected_bytes = w * h * 4

        d3d_bytes = safe_raw_file(d3d_raw, d3d_scene.get("gpuFile")).read_bytes()
        gl_bytes = safe_raw_file(gl_raw, gl_scene.get("gpuFile")).read_bytes()
        d3d_ref_bytes = safe_raw_file(d3d_raw, d3d_scene.get("refFile")).read_bytes()
        gl_ref_bytes = safe_raw_file(gl_raw, gl_scene.get("refFile")).read_bytes()
        require(len(d3d_bytes) == expected_bytes, f"D3D12 GPU byte length mismatch on {name}")
        require(len(gl_bytes) == expected_bytes, f"WebGL2 GPU byte length mismatch on {name}")
        require(len(d3d_ref_bytes) == expected_bytes, f"D3D12 ref byte length mismatch on {name}")
        require(len(gl_ref_bytes) == expected_bytes, f"WebGL2 ref byte length mismatch on {name}")
        require(d3d_ref_bytes == gl_ref_bytes, f"CPU reference mismatch between D3D12 and WebGL2 builds on {name}!")

        if cat in ("normal", "boundary"):
            d3d_golden_bytes[name] = d3d_bytes
            gl_golden_bytes[name] = gl_bytes

        # Archive PNGs
        ref_png = png_dir / f"{name}_cpu_ref.png"
        d3d_png = png_dir / f"{name}_d3d12.png"
        gl_png = png_dir / f"{name}_webgl2.png"
        write_png_rgba8(ref_png, w, h, d3d_ref_bytes)
        write_png_rgba8(d3d_png, w, h, d3d_bytes)
        write_png_rgba8(gl_png, w, h, gl_bytes)

        d3d_vs_ref = compare_images(d3d_bytes, d3d_ref_bytes, w, h, tolerances, diff_dir / f"{name}_d3d12_vs_ref_diff.png")
        gl_vs_ref = compare_images(gl_bytes, gl_ref_bytes, w, h, tolerances, diff_dir / f"{name}_webgl2_vs_ref_diff.png")
        d3d_vs_gl = compare_images(d3d_bytes, gl_bytes, w, h, tolerances, diff_dir / f"{name}_d3d12_vs_webgl2_diff.png")

        rec_d3d_zero = None
        rec_gl_zero = None
        if cat == "recovery":
            require(ref_scene in d3d_golden_bytes and ref_scene in gl_golden_bytes,
                    f"Missing pre-loss golden baseline for recovery scene {name} -> {ref_scene}")
            d3d_pre = d3d_golden_bytes[ref_scene]
            gl_pre = gl_golden_bytes[ref_scene]
            require(len(d3d_bytes) == len(d3d_pre) and len(gl_bytes) == len(gl_pre),
                    f"Recovery buffer length mismatch on {name}")
            d3d_diff_px = sum(1 for i in range(0, len(d3d_bytes), 4) if d3d_bytes[i : i + 4] != d3d_pre[i : i + 4])
            gl_diff_px = sum(1 for i in range(0, len(gl_bytes), 4) if gl_bytes[i : i + 4] != gl_pre[i : i + 4])
            rec_d3d_zero = {"diffPixelsVsPreLoss": d3d_diff_px, "exactZeroPixelDiff": d3d_diff_px == 0}
            rec_gl_zero = {"diffPixelsVsPreLoss": gl_diff_px, "exactZeroPixelDiff": gl_diff_px == 0}

        if cat == "negative":
            # Negative control MUST FAIL diff against golden CPU reference on BOTH backends and record firstMismatch!
            scene_ok = (
                (not d3d_vs_ref["passed"])
                and (not gl_vs_ref["passed"])
                and (d3d_vs_ref["firstMismatch"] is not None)
                and (gl_vs_ref["firstMismatch"] is not None)
                and d3d_scene["contractChecksOk"]
                and gl_scene["contractChecksOk"]
                and d3d_scene["gpuOk"]
                and gl_scene["gpuOk"]
            )
            verdict = "PASS_NEGATIVE_CAUGHT" if scene_ok else "FAIL_NEGATIVE_MISSED"
        elif cat == "recovery":
            scene_ok = (
                d3d_vs_ref["passed"]
                and gl_vs_ref["passed"]
                and d3d_vs_gl["passed"]
                and rec_d3d_zero is not None
                and rec_gl_zero is not None
                and rec_d3d_zero["exactZeroPixelDiff"]
                and rec_gl_zero["exactZeroPixelDiff"]
                and d3d_scene["contractChecksOk"]
                and gl_scene["contractChecksOk"]
                and d3d_scene["gpuOk"]
                and gl_scene["gpuOk"]
            )
            verdict = "PASS_RECOVERY_ZERO_DIFF" if scene_ok else "FAIL_RECOVERY"
        else:
            scene_ok = (
                d3d_vs_ref["passed"]
                and gl_vs_ref["passed"]
                and d3d_vs_gl["passed"]
                and d3d_scene["contractChecksOk"]
                and gl_scene["contractChecksOk"]
                and d3d_scene["gpuOk"]
                and gl_scene["gpuOk"]
            )
            verdict = "PASS" if scene_ok else "FAIL"

        if not scene_ok:
            all_passed = False

        rec_str = ""
        if rec_d3d_zero is not None:
            rec_str = f" recDiff(d3d={rec_d3d_zero['diffPixelsVsPreLoss']},gl={rec_gl_zero['diffPixelsVsPreLoss']})"
        print(
            f"  [{verdict}] {name} ({w}x{h}, {cat}) | "
            f"D3D12 vs ref: maxCh={d3d_vs_ref['overallMaxChannelDiff']} diffPx={d3d_vs_ref['diffPixelCount']} ({d3d_scene['renderMs']:.2f}+{d3d_scene['readbackMs']:.2f}ms) | "
            f"WebGL2 vs ref: maxCh={gl_vs_ref['overallMaxChannelDiff']} diffPx={gl_vs_ref['diffPixelCount']} ({gl_scene['renderMs']:.2f}+{gl_scene['readbackMs']:.2f}ms) | "
            f"D3D12 vs WebGL2: maxCh={d3d_vs_gl['overallMaxChannelDiff']} diffPx={d3d_vs_gl['diffPixelCount']}{rec_str}"
        )

        scene_reports.append(
            {
                "name": name,
                "category": cat,
                "refSceneName": ref_scene,
                "width": w,
                "height": h,
                "verdict": verdict,
                "passed": scene_ok,
                "d3d12ContractOk": d3d_scene["contractChecksOk"],
                "webgl2ContractOk": gl_scene["contractChecksOk"],
                "d3d12Details": d3d_scene["details"],
                "webgl2Details": gl_scene["details"],
                "d3d12PerfMs": {"renderMs": d3d_scene["renderMs"], "readbackMs": d3d_scene["readbackMs"]},
                "webgl2PerfMs": {"renderMs": gl_scene["renderMs"], "readbackMs": gl_scene["readbackMs"]},
                "d3d12VsCpuRef": d3d_vs_ref,
                "webgl2VsCpuRef": gl_vs_ref,
                "d3d12VsWebgl2": d3d_vs_gl,
                "recoveryD3D12": rec_d3d_zero,
                "recoveryWebGL2": rec_gl_zero,
                "artifacts": {
                    "cpuRefPng": str(ref_png),
                    "d3d12Png": str(d3d_png),
                    "webgl2Png": str(gl_png),
                    "d3d12VsRefDiffPng": str(diff_dir / f"{name}_d3d12_vs_ref_diff.png"),
                    "webgl2VsRefDiffPng": str(diff_dir / f"{name}_webgl2_vs_ref_diff.png"),
                    "d3d12VsWebgl2DiffPng": str(diff_dir / f"{name}_d3d12_vs_webgl2_diff.png"),
                },
            }
        )

    d3d_is_sw = bool(SOFTWARE_RENDERER_RE.search(d3d_manifest["adapter"]))
    gl_renderer = gl_manifest.get("renderer", "")
    gl_unmasked_renderer = gl_manifest.get("unmaskedRenderer", "")
    gl_is_sw = bool(SOFTWARE_RENDERER_RE.search(gl_renderer) or SOFTWARE_RENDERER_RE.search(gl_unmasked_renderer))

    final_report = {
        "suite": "gpu_pixel_parity",
        "overallPassed": all_passed,
        "expectedSceneCount": len(EXPECTED_SCENES),
        "actualSceneCount": len(scene_reports),
        "stlAudit": stl_audit,
        "missingToleranceFailClosed": missing_tol_rejected,
        "toleranceSpec": str(TOLERANCE_SPEC.relative_to(REPO_ROOT).as_posix()),
        "tolerances": tolerances,
        "shaders": shader_digests,
        "backends": {
            "d3d12": {
                "adapter": d3d_manifest["adapter"],
                "isSoftwareRenderer": d3d_is_sw,
                "bindingTier": d3d_manifest["bindingTier"],
                "validationActive": d3d_manifest["validationActive"],
                "liveAuditComplete": d3d_manifest["d3d12LiveAuditComplete"],
                "errors": d3d_manifest["d3d12Errors"],
                "warnings": d3d_manifest["d3d12Warnings"],
                "liveAllocationsAfterDestroy": d3d_manifest["d3d12LiveAllocationsAfterDestroy"],
                "liveLeaks": d3d_manifest["d3d12LiveLeaks"],
                "rhiLiveResourcesAfterDestroy": d3d_manifest["rhiLiveResourcesAfterDestroy"],
                "rhiPendingDeferredAfterDestroy": d3d_manifest["rhiPendingDeferredAfterDestroy"],
            },
            "chromeWebGL2": {
                "vendor": gl_manifest.get("vendor", ""),
                "renderer": gl_renderer,
                "unmaskedVendor": gl_manifest.get("unmaskedVendor", ""),
                "unmaskedRenderer": gl_unmasked_renderer,
                "isSoftwareRenderer": gl_is_sw,
                "version": gl_manifest.get("version", ""),
                "chromePath": gl_manifest.get("chromePath", ""),
                "glErrPhase1": gl_manifest.get("glErrPhase1", -1),
                "glErrPhase2": gl_manifest.get("glErrPhase2", -1),
                "glErrorCountPhase1": gl_manifest.get("glErrorCountPhase1", -1),
                "glErrorCountPhase2": gl_manifest.get("glErrorCountPhase2", -1),
                "rhiLiveResourcesPhase1": gl_manifest.get("rhiLiveResourcesPhase1", -1),
                "rhiLiveResourcesPhase2": gl_manifest.get("rhiLiveResourcesPhase2", -1),
                "rhiPendingDeferredPhase1": gl_manifest.get("rhiPendingDeferredPhase1", -1),
                "rhiPendingDeferredPhase2": gl_manifest.get("rhiPendingDeferredPhase2", -1),
                "liveProgramsPhase1": gl_manifest.get("liveProgramsPhase1", -1),
                "liveProgramsPhase2": gl_manifest.get("liveProgramsPhase2", -1),
                "hostLeaks": gl_manifest.get("hostLeaks", -1),
                "webglLoseContextExtensionTested": gl_manifest.get("webglLoseContextExtensionTested", False),
                "webglLoseContextRestored": gl_manifest.get("webglLoseContextRestored", False),
            },
        },
        "blockedBackends": [
            {
                "platform": "iOS / macOS",
                "backend": "Metal",
                "status": "BLOCKED_ON_HOST",
                "reason": "Windows host lacks macOS/Xcode/Metal toolchain and physical iPhone device.",
            },
            {
                "platform": "Android",
                "backend": "Vulkan 1.2 / 1.3",
                "status": "BLOCKED_ON_HOST",
                "reason": "No physical Vulkan 1.2/1.3 Android device attached on this host.",
            },
        ],
        "dimensionsSummary": {
            "normal": [s["name"] for s in scene_reports if s["category"] == "normal"],
            "boundary": ["V13_rt_257x129_premul_alpha(257x129+0.375vs0.4375)", "V08_stencil_exhaustion", "V14_concave_polygon_half(128x64)"],
            "failure": [s["name"] for s in scene_reports if s["category"] == "negative"] + ["missingToleranceFailClosed"],
            "recovery": [s["name"] for s in scene_reports if s["category"] == "recovery"],
            "realPerf": {
                "d3d12TotalRenderMs": round(sum(s["d3d12PerfMs"]["renderMs"] for s in scene_reports), 4),
                "d3d12TotalReadbackMs": round(sum(s["d3d12PerfMs"]["readbackMs"] for s in scene_reports), 4),
                "webgl2TotalRenderMs": round(sum(s["webgl2PerfMs"]["renderMs"] for s in scene_reports), 4),
                "webgl2TotalReadbackMs": round(sum(s["webgl2PerfMs"]["readbackMs"] for s in scene_reports), 4),
            },
        },
        "scenes": scene_reports,
    }

    report_path = out_dir / "pixel_parity_report.json"
    report_path.write_text(json.dumps(final_report, indent=2) + "\n", encoding="utf-8")
    print(f"\nOVERALL={'PASS' if all_passed else 'FAIL'} | Report: {report_path}")
    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
