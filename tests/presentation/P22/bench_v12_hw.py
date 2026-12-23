#!/usr/bin/env python3
"""NovaEngine V12 Real Hardware Performance & Quality-Hysteresis Benchmark Harness.

Executes paired A/B/C, 1/32/128 actors, 64x128 vs 8x1024 particles, 2x fill-rate scaling,
V12 9-window hysteresis (only windows 2 & 9 switch), missing GPU timer -> Unavailable (never 0),
invalid-config rejection, and downgrade/recovery logic-digest invariance on real host GPU hardware:
  1. Native Windows D3D12 (tests/presentation/P22/bench_v12_driver.cpp, strict ADR-0012 zero STL)
  2. Live Headless Chrome WebGL2 (ANGLE GPU + EXT_disjoint_timer_query_webgl2 probe)

All builds, CSV raw frame samples, and JSON/Markdown reports are written strictly out-of-tree
(default: F:/NovaChecks/swarm-70e1620/v12-bench).
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import threading
import time

REPO_ROOT = Path(__file__).resolve().parents[3]
P22_DIR = Path(__file__).resolve().parent
DRIVER_CPP = P22_DIR / "bench_v12_driver.cpp"
DEFAULT_OUTPUT = Path("F:/NovaChecks/swarm-70e1620/v12-bench")

FORBIDDEN_STL_INCLUDE_RE = re.compile(
    r"^\s*#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|forward_list|queue|stack|array|memory|functional|algorithm|numeric|"
    r"optional|variant|any|tuple|iostream|sstream|fstream|iomanip|regex|chrono|thread|"
    r"mutex|condition_variable|future|span|ranges|format)\s*>",
    re.MULTILINE,
)

FORBIDDEN_STD_SYMBOL_RE = re.compile(
    r"\bstd::(vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|"
    r"queue|stack|array|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|pair|"
    r"tuple|sort|find|copy|fill|min|max|clamp|span)\b"
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def check_adr0012_zero_stl() -> list[str]:
    violations: list[str] = []
    text = DRIVER_CPP.read_text(encoding="utf-8")
    rel = DRIVER_CPP.relative_to(REPO_ROOT).as_posix()
    for m in FORBIDDEN_STL_INCLUDE_RE.finditer(text):
        violations.append(f"{rel}: forbidden STL header {m.group(0).strip()}")
    for m in FORBIDDEN_STD_SYMBOL_RE.finditer(text):
        violations.append(f"{rel}: forbidden STL symbol {m.group(0)}")

    spec = importlib.util.spec_from_file_location("nova_check_docs", REPO_ROOT / "scripts/check_docs.py")
    if spec is not None and spec.loader is not None:
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        for v in mod.cpp_violations(rel, text):
            if v not in violations:
                violations.append(v)
    return violations


def query_nvidia_smi() -> dict[str, object]:
    exe = shutil.which("nvidia-smi")
    if not exe:
        return {"available": False, "reason": "nvidia-smi not found"}
    cmd = [
        exe,
        "--query-gpu=name,driver_version,temperature.gpu,utilization.gpu,memory.used,memory.total,clocks.gr,clocks.mem",
        "--format=csv,noheader,nounits",
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0 or not proc.stdout.strip():
        return {"available": False, "reason": proc.stderr.strip() or f"exit={proc.returncode}"}
    line = proc.stdout.strip().splitlines()[0]
    parts = [p.strip() for p in line.split(",")]
    if len(parts) < 8:
        return {"available": True, "raw": line}
    return {
        "available": True,
        "gpuName": parts[0],
        "driverVersion": parts[1],
        "temperatureC": parts[2],
        "utilizationPct": parts[3],
        "memoryUsedMiB": parts[4],
        "memoryTotalMiB": parts[5],
        "graphicsClockMHz": parts[6],
        "memoryClockMHz": parts[7],
        "capturedUtc": datetime.now(timezone.utc).isoformat(),
    }


def find_vcvars64() -> Path:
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
    raise RuntimeError("vcvars64.bat not found")


def load_msvc_env(scratch_dir: Path) -> dict[str, str]:
    env = os.environ.copy()
    if shutil.which("cl", path=env.get("PATH", "")):
        return env
    vcvars = find_vcvars64()
    bat = scratch_dir / "_vcvars64_env.bat"
    bat.write_text(
        f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
        encoding="ascii",
    )
    proc = subprocess.run(["cmd.exe", "/c", str(bat)], capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"vcvars64.bat failed ({proc.returncode}): {proc.stderr}")
    merged = env.copy()
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            merged[k] = v
    return merged


def find_chrome() -> str | None:
    env_chrome = os.environ.get("NOVA_CHROME", "").strip()
    if env_chrome and Path(env_chrome).exists():
        return env_chrome
    for cand in (
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"),
    ):
        if cand.exists():
            return str(cand)
    return shutil.which("chrome") or shutil.which("msedge")


def build_d3d12_driver(out_dir: Path, env: dict[str, str], jobs: int) -> Path:
    src_wrap = out_dir / "cmake_driver_src"
    build_dir = out_dir / "build_d3d12_driver"
    src_wrap.mkdir(parents=True, exist_ok=True)
    build_dir.mkdir(parents=True, exist_ok=True)

    repo_cmake = REPO_ROOT.as_posix()
    driver_cmake = DRIVER_CPP.as_posix()
    cmake_txt = f"""cmake_minimum_required(VERSION 3.22)
project(NovaPresentationV12HwBench LANGUAGES CXX)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_DIAG_PROFILE_MODE "DEVELOPMENT" CACHE STRING "" FORCE)

include("{repo_cmake}/cmake/NovaFoundation.cmake")
add_subdirectory("{repo_cmake}/engine/diagnostics" "${{CMAKE_BINARY_DIR}}/nova_diagnostics")
include("{repo_cmake}/engine/runtime_2d/presentation/quality/CMakeLists.txt")

add_executable(nova_p22_v12_bench
    "{driver_cmake}"
)
target_link_libraries(nova_p22_v12_bench PRIVATE
    nova_presentation_quality
    d3d12
    dxgi
    d3dcompiler
)
nova_apply_own_target_options(nova_p22_v12_bench)
set_target_properties(nova_p22_v12_bench PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin"
)
"""
    cmake_file = src_wrap / "CMakeLists.txt"
    if not cmake_file.exists() or cmake_file.read_text(encoding="utf-8") != cmake_txt:
        cmake_file.write_text(cmake_txt, encoding="utf-8")

    if not (build_dir / "build.ninja").exists():
        cfg = subprocess.run(
            [
                "cmake",
                "-S",
                str(src_wrap),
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
            check=False,
        )
        if cfg.returncode != 0:
            raise RuntimeError(f"CMake configure failed:\n{cfg.stdout}\n{cfg.stderr}")

    bld = subprocess.run(
        ["cmake", "--build", str(build_dir), "--target", "nova_p22_v12_bench", "--parallel", str(jobs)],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    if bld.returncode != 0:
        raise RuntimeError(f"CMake build failed:\n{bld.stdout}\n{bld.stderr}")

    exe = build_dir / "bin" / "nova_p22_v12_bench.exe"
    require(exe.is_file(), f"Missing built driver executable: {exe}")
    return exe


def run_d3d12_failure_probes(exe: Path, out_dir: Path, env: dict[str, str]) -> dict[str, object]:
    # Probe 1: Invalid config --rounds 0 must be rejected with exit code 2.
    bad1 = subprocess.run(
        [str(exe), "--rounds", "0", "--output-json", str(out_dir / "_invalid1.json")],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    require(
        bad1.returncode == 2 and "INVALID_CONFIG" in bad1.stderr,
        f"Expected invalid --rounds=0 exit 2, got {bad1.returncode}: {bad1.stderr}",
    )

    # Probe 2: Invalid config --target-size 0 must be rejected with exit code 2.
    bad2 = subprocess.run(
        [str(exe), "--target-size", "0", "--output-json", str(out_dir / "_invalid2.json")],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    require(
        bad2.returncode == 2 and "INVALID_CONFIG" in bad2.stderr,
        f"Expected invalid --target-size=0 exit 2, got {bad2.returncode}: {bad2.stderr}",
    )

    # Probe 3: Simulated missing GPU timer -> every workload MUST report status="Unavailable", p50Ms=null (NEVER 0!).
    miss_json = out_dir / "d3d12_missing_timer_probe.json"
    miss = subprocess.run(
        [
            str(exe),
            "--rounds",
            "1",
            "--warmup-frames",
            "5",
            "--sample-frames",
            "15",
            "--simulate-missing-gpu-timer",
            "--output-json",
            str(miss_json),
        ],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    require(miss.returncode == 0, f"Missing-GPU-timer probe failed ({miss.returncode}):\n{miss.stdout}\n{miss.stderr}")
    miss_data = json.loads(miss_json.read_text(encoding="utf-8"))
    require(miss_data["timestampSupported"] is False, "Expected timestampSupported=false in missing timer probe")
    for w in miss_data["workloads"]:
        g = w["aggregate"]["gpuExecuteMs"]
        require(
            g["status"] == "Unavailable" and g["p50Ms"] is None and g["validCount"] == 0 and g["unavailableCount"] == 15,
            f"Workload {w['id']} did not mark missing GPU timer Unavailable: {g}",
        )
        c = w["aggregate"]["cpuPrepareMs"]
        require(c["status"] == "Available" and c["validCount"] == 15, f"Workload {w['id']} CPU timing broken: {c}")

    return {
        "invalidRoundsZeroRejected": True,
        "invalidRoundsZeroExitCode": bad1.returncode,
        "invalidRoundsZeroStderr": bad1.stderr.strip(),
        "invalidTargetSizeZeroRejected": True,
        "invalidTargetSizeZeroExitCode": bad2.returncode,
        "invalidTargetSizeZeroStderr": bad2.stderr.strip(),
        "missingGpuTimerProbePath": str(miss_json),
        "missingGpuTimerAllWorkloadsUnavailableNeverZero": True,
        "missingGpuTimerWorkloadsChecked": len(miss_data["workloads"]),
    }


WEBGL2_BENCH_HTML = r"""<!DOCTYPE html>
<html>
<head><meta charset="utf-8"><title>NovaEngine V12 WebGL2 Paired Hardware Benchmark</title></head>
<body>
<canvas id="c" width="1024" height="1024"></canvas>
<pre id="status">running...</pre>
<script>
(async function() {
  const cfg = __BENCH_CFG__;
  const MAX_PARTICLES = 8192;
  const PARTS_PER_ACTOR = 16;

  function computeDist(vals, unavailCount, unavailReason) {
    if (!vals.length) {
      return {
        status: "Unavailable",
        reason: unavailReason || "UnsupportedBackend",
        validCount: 0,
        unavailableCount: unavailCount,
        minMs: null, p50Ms: null, p95Ms: null, p99Ms: null, maxMs: null, meanMs: null
      };
    }
    const sorted = vals.slice().sort((a, b) => a - b);
    const pick = (pct) => {
      if (sorted.length === 1) return sorted[0];
      const rank = Math.ceil((pct / 100.0) * sorted.length);
      const idx = Math.max(0, Math.min(sorted.length - 1, rank - 1));
      return sorted[idx];
    };
    let sum = 0;
    for (let i = 0; i < sorted.length; ++i) sum += sorted[i];
    return {
      status: "Available",
      validCount: sorted.length,
      unavailableCount: unavailCount,
      minMs: sorted[0],
      p50Ms: pick(50),
      p95Ms: pick(95),
      p99Ms: pick(99),
      maxMs: sorted[sorted.length - 1],
      meanMs: sum / sorted.length
    };
  }

  function makeRng(seed) {
    let s = seed >>> 0;
    return function() {
      s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
      return s;
    };
  }

  function compileShader(gl, type, src) {
    const sh = gl.createShader(type);
    gl.shaderSource(sh, src);
    gl.compileShader(sh);
    if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
      throw new Error("Shader compile failed: " + gl.getShaderInfoLog(sh));
    }
    return sh;
  }

  function linkProgram(gl, vsSrc, fsSrc) {
    const p = gl.createProgram();
    gl.attachShader(p, compileShader(gl, gl.VERTEX_SHADER, vsSrc));
    gl.attachShader(p, compileShader(gl, gl.FRAGMENT_SHADER, fsSrc));
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) {
      throw new Error("Program link failed: " + gl.getProgramInfoLog(p));
    }
    return p;
  }

  const VS_CPU = `#version 300 es
precision highp float;
layout(location=0) in vec4 aRect;
layout(location=1) in vec4 aUv;
layout(location=2) in vec4 aColorFlags;
uniform vec4 uFrame;
out vec2 vUv;
out vec4 vCol;
out float vFlash;
const vec2 kCorner[6] = vec2[6](
  vec2(0.0,0.0), vec2(1.0,0.0), vec2(0.0,1.0),
  vec2(0.0,1.0), vec2(1.0,0.0), vec2(1.0,1.0)
);
void main() {
  vec2 c = kCorner[gl_VertexID % 6];
  vec2 px = aRect.xy + c * aRect.zw;
  // The evaluated ExpA instance uses the otherwise unused UV slots for angle and fade.
  bool evaluated = aUv.w < 0.0;
  if (evaluated) {
    float s = sin(aUv.x), cs = cos(aUv.x);
    vec2 local = (c - 0.5) * aRect.z;
    vec2 rot = vec2(local.x * cs - local.y * s, local.x * s + local.y * cs);
    px = clamp(aRect.xy + rot, vec2(0.0), vec2(1.0 / uFrame.x, 1.0 / uFrame.y));
  }
  vec2 ndc = vec2(px.x * uFrame.x * 2.0 - 1.0, 1.0 - px.y * uFrame.y * 2.0);
  gl_Position = vec4(ndc, 0.0, 1.0);
  vUv = evaluated ? c : mix(aUv.xy, aUv.zw, c);
  vCol = vec4(aColorFlags.xyz, evaluated ? 0.63 * (0.35 + 0.65 * aUv.y) : 0.63);
  vFlash = aColorFlags.w;
}`;

  const VS_ANALYTIC = `#version 300 es
precision highp float;
layout(location=0) in vec4 aP0V0;
layout(location=1) in vec4 aAccSizeBirth;
layout(location=2) in vec4 aLifeRot;
layout(location=3) in vec4 aColorFlags;
uniform vec4 uFrame;
out vec2 vUv;
out vec4 vCol;
out float vFlash;
const vec2 kCorner[6] = vec2[6](
  vec2(0.0,0.0), vec2(1.0,0.0), vec2(0.0,1.0),
  vec2(0.0,1.0), vec2(1.0,0.0), vec2(1.0,1.0)
);
void main() {
  float age = max(0.0, uFrame.z - aAccSizeBirth.w);
  float life = max(0.001, aLifeRot.x);
  float u = fract(age / life);
  float t = u * life;
  // Quantize independent displacement terms before addition. This keeps
  // CPU and WebGL output deterministic on devices that fuse multiply-add.
  const float grid = 1048576.0;
  vec2 linear = trunc(aP0V0.zw * t * grid) / grid;
  vec2 gravity = trunc(0.5 * aAccSizeBirth.xy * (t * t) * grid) / grid;
  vec2 pos = aP0V0.xy + linear + gravity;
  float side = aAccSizeBirth.z;
  float ang = aLifeRot.y + trunc(aLifeRot.z * t * grid) / grid;
  float s = sin(ang), cs = cos(ang);
  vec2 c = kCorner[gl_VertexID % 6];
  vec2 local = (c - 0.5) * side;
  vec2 rot = vec2(local.x * cs - local.y * s, local.x * s + local.y * cs);
  vec2 world = clamp(pos + rot, vec2(0.0), vec2(1.0 / uFrame.x, 1.0 / uFrame.y));
  vec2 ndc = vec2(world.x * uFrame.x * 2.0 - 1.0, 1.0 - world.y * uFrame.y * 2.0);
  gl_Position = vec4(ndc, 0.0, 1.0);
  vUv = c;
  float fade = 1.0 - abs(2.0 * u - 1.0);
  vCol = vec4(aColorFlags.xyz, 0.63 * (0.35 + 0.65 * fade));
  vFlash = aColorFlags.w;
}`;

  const FS_STD = `#version 300 es
precision highp float;
uniform vec4 uFrame;
in vec2 vUv;
in vec4 vCol;
in float vFlash;
out vec4 oColor;
void main() {
  vec2 d = vUv * 2.0 - 1.0;
  float r2 = dot(d, d);
  float acc = 0.0;
  int iters = max(1, int(uFrame.w));
  for (int k = 0; k < 16; ++k) {
    if (k >= iters) break;
    float fk = float(k) * 0.27 + uFrame.z;
    acc += sin(d.x * 6.28318 + fk) * cos(d.y * 6.28318 - fk * 0.7);
  }
  float pat = 0.75 + 0.25 * (acc / float(iters));
  float soft = clamp(1.0 - r2 * 0.65, 0.0, 1.0);
  vec3 rgb = vCol.rgb * pat;
  if (vFlash > 0.5) rgb = mix(rgb, vec3(1.0), 0.55);
  oColor = vec4(rgb, vCol.a * soft);
}`;

  const FS_SIMPLE = `#version 300 es
precision highp float;
in vec2 vUv;
in vec4 vCol;
in float vFlash;
out vec4 oColor;
void main() {
  oColor = vec4(vCol.rgb, vCol.a * 0.5);
}`;

  async function postJson(path, payload) {
    await fetch(path, {
      method: "POST",
      headers: {"Content-Type": "application/json"},
      body: JSON.stringify(payload)
    });
  }

  try {
    const canvas = document.getElementById("c");
    canvas.width = cfg.targetSize;
    canvas.height = cfg.targetSize;
    const gl = canvas.getContext("webgl2", {antialias: false, alpha: false, preserveDrawingBuffer: false});
    if (!gl) throw new Error("WebGL2 context creation failed");

    const dbgExt = gl.getExtension("WEBGL_debug_renderer_info");
    const unmaskedVendor = dbgExt ? gl.getParameter(dbgExt.UNMASKED_VENDOR_WEBGL) : gl.getParameter(gl.VENDOR);
    const unmaskedRenderer = dbgExt ? gl.getParameter(dbgExt.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER);
    const timerExt = gl.getExtension("EXT_disjoint_timer_query_webgl2");

    // Offscreen 1024x1024 RGBA8 FBO
    const rtTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, rtTex);
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, cfg.targetSize, cfg.targetSize);
    const fbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, fbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, rtTex, 0);
    if (gl.checkFramebufferStatus(gl.FRAMEBUFFER) !== gl.FRAMEBUFFER_COMPLETE) {
      throw new Error("FBO incomplete");
    }

    const progCpu = linkProgram(gl, VS_CPU, FS_STD);
    const progSimple = linkProgram(gl, VS_CPU, FS_SIMPLE);
    const progAna = linkProgram(gl, VS_ANALYTIC, FS_STD);

    // 48 bytes per instance (12 floats)
    const instData = new Float32Array(MAX_PARTICLES * 12);
    const instBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, instBuf);
    gl.bufferData(gl.ARRAY_BUFFER, instData.byteLength, gl.DYNAMIC_DRAW);

    // WebGL2 drawArraysInstanced has no base instance. Cache the three
    // attribute offsets for every split before timing any frame.
    const cpuVaos = new Map();
    function cacheCpuRange(first) {
      if (cpuVaos.has(first)) return;
      const vao = gl.createVertexArray();
      if (!vao) throw new Error("Could not create CPU instance VAO");
      gl.bindVertexArray(vao);
      for (let loc = 0; loc < 3; ++loc) {
        gl.enableVertexAttribArray(loc);
        gl.vertexAttribPointer(loc, 4, gl.FLOAT, false, 48, first * 48 + loc * 16);
        gl.vertexAttribDivisor(loc, 1);
      }
      cpuVaos.set(first, vao);
    }
    cacheCpuRange(0);
    const vaoCpu = cpuVaos.get(0);

    // 64 bytes per birth (16 floats)
    const birthData = new Float32Array(MAX_PARTICLES * 16);
    const birthBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, birthBuf);
    gl.bufferData(gl.ARRAY_BUFFER, birthData.byteLength, gl.DYNAMIC_DRAW);

    const vaoAna = gl.createVertexArray();
    gl.bindVertexArray(vaoAna);
    gl.bindBuffer(gl.ARRAY_BUFFER, birthBuf);
    for (let loc = 0; loc < 4; ++loc) {
      gl.enableVertexAttribArray(loc);
      gl.vertexAttribPointer(loc, 4, gl.FLOAT, false, 64, loc * 16);
      gl.vertexAttribDivisor(loc, 1);
    }
    gl.bindVertexArray(null);

    gl.enable(gl.BLEND);
    gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
    gl.viewport(0, 0, cfg.targetSize, cfg.targetSize);

    const posX = new Float32Array(MAX_PARTICLES);
    const posY = new Float32Array(MAX_PARTICLES);
    const velX = new Float32Array(MAX_PARTICLES);
    const velY = new Float32Array(MAX_PARTICLES);
    const colR = new Float32Array(MAX_PARTICLES);
    const colG = new Float32Array(MAX_PARTICLES);
    const colB = new Float32Array(MAX_PARTICLES);

    // Same 20 fractional bits as the WebGL vertex calculation.
    function term(x) { return Math.trunc(Math.fround(x) * 1048576) / 1048576; }

    function seedParticles(sidePx) {
      const rng = makeRng(0x56313201);
      const maxX = Math.max(1.0, cfg.targetSize - sidePx);
      const maxY = Math.max(1.0, cfg.targetSize - sidePx);
      for (let i = 0; i < MAX_PARTICLES; ++i) {
        posX[i] = ((rng() & 0xFFFF) / 65535.0) * maxX;
        posY[i] = ((rng() & 0xFFFF) / 65535.0) * maxY;
        velX[i] = (((rng() & 0xFF) / 255.0) - 0.5) * 24.0;
        velY[i] = (((rng() & 0xFF) / 255.0) - 0.5) * 24.0;
        colR[i] = (128 + (rng() & 127)) / 255.0;
        colG[i] = (96 + (rng() & 127)) / 255.0;
        colB[i] = (140 + (rng() & 115)) / 255.0;

        const bo = i * 16;
        birthData[bo + 0] = posX[i] + sidePx * 0.5;
        birthData[bo + 1] = posY[i] + sidePx * 0.5;
        birthData[bo + 2] = velX[i];
        birthData[bo + 3] = velY[i];
        birthData[bo + 4] = 0.0;
        birthData[bo + 5] = 9.8;
        birthData[bo + 6] = sidePx;
        birthData[bo + 7] = 0.0;
        birthData[bo + 8] = 2.0;
        birthData[bo + 9] = (i & 63) * 0.1;
        birthData[bo + 10] = 0.75;
        birthData[bo + 11] = 0.0;
        birthData[bo + 12] = colR[i];
        birthData[bo + 13] = colG[i];
        birthData[bo + 14] = colB[i];
        birthData[bo + 15] = (i & 1);
      }
    }

    const specs = [
      {id:"expA_cpu_rep0", experiment:"ExpA", variant:"cpu_rep0", kind:"expA_cpu", active:8192, groups:1, perGroup:8192, rep:0, side:16, simple:false, iters:12},
      {id:"expA_analytic_rep0", experiment:"ExpA", variant:"analytic_rep0", kind:"expA_ana", active:8192, groups:1, perGroup:8192, rep:0, side:16, simple:false, iters:12},
      {id:"expA_cpu_rep128", experiment:"ExpA", variant:"cpu_rep128", kind:"expA_cpu", active:8192, groups:1, perGroup:8192, rep:128, side:16, simple:false, iters:12},
      {id:"expA_analytic_rep128", experiment:"ExpA", variant:"analytic_rep128", kind:"expA_ana", active:8192, groups:1, perGroup:8192, rep:128, side:16, simple:false, iters:12},
      {id:"expA_cpu_rep8192", experiment:"ExpA", variant:"cpu_rep8192", kind:"expA_cpu", active:8192, groups:1, perGroup:8192, rep:8192, side:16, simple:false, iters:12},
      {id:"expA_analytic_rep8192", experiment:"ExpA", variant:"analytic_rep8192", kind:"expA_ana", active:8192, groups:1, perGroup:8192, rep:8192, side:16, simple:false, iters:12},
      {id:"expB_64x128", experiment:"ExpB", variant:"64x128", kind:"expB", active:8192, groups:64, perGroup:128, rep:0, side:16, simple:false, iters:12},
      {id:"expB_8x1024", experiment:"ExpB", variant:"8x1024", kind:"expB", active:8192, groups:8, perGroup:1024, rep:0, side:16, simple:false, iters:12},
      {id:"expC_quad_8x8", experiment:"ExpC", variant:"quad_8x8_0.5x", kind:"expC", active:8192, groups:1, perGroup:8192, rep:0, side:8, simple:false, iters:16},
      {id:"expC_quad_16x16", experiment:"ExpC", variant:"quad_16x16_2.0x", kind:"expC", active:8192, groups:1, perGroup:8192, rep:0, side:16, simple:false, iters:16},
      {id:"expC_quad_32x32", experiment:"ExpC", variant:"quad_32x32_8.0x", kind:"expC", active:8192, groups:1, perGroup:8192, rep:0, side:32, simple:false, iters:16},
      {id:"expC_quad_32x32_simple_ps", experiment:"ExpC", variant:"quad_32x32_simple_ps", kind:"expC", active:8192, groups:1, perGroup:8192, rep:0, side:32, simple:true, iters:1},
      {id:"actors_1", experiment:"Actors", variant:"1_actor", kind:"actors", active:1, groups:1, perGroup:16, rep:0, side:32, simple:false, iters:12},
      {id:"actors_32", experiment:"Actors", variant:"32_actors", kind:"actors", active:32, groups:32, perGroup:16, rep:0, side:32, simple:false, iters:12},
      {id:"actors_128", experiment:"Actors", variant:"128_actors", kind:"actors", active:128, groups:128, perGroup:16, rep:0, side:32, simple:false, iters:12},
    ];

    const results = specs.map((s) => ({
      id: s.id,
      experiment: s.experiment,
      variant: s.variant,
      simBackend: s.kind === "expA_ana" ? "VertexAnalytic" : "Cpu",
      activeEntities: s.active,
      groupCount: s.groups,
      slotsPerGroup: s.perGroup,
      replacementsPerFrame: s.rep,
      quadSidePx: s.side,
      targetWidth: cfg.targetSize,
      targetHeight: cfg.targetSize,
      uploadBytesPerFrame: 0,
      rhiSubmittedDrawCalls: 0,
      batchBreakCount: 0,
      overdrawRatio: 0,
      rounds: [],
      _aggCpu: [],
      _aggWait: [],
      _aggGpu: [],
      _aggGpuUnavail: 0,
      _aggGpuUnavailReason: "UnsupportedBackend",
      _aggTotal: [],
    }));

    gl.bindBuffer(gl.ARRAY_BUFFER, instBuf);
    for (const spec of specs) {
      if (spec.kind !== "expB" && spec.kind !== "actors") continue;
      for (let g = 0; g < spec.groups; ++g) cacheCpuRange(g * spec.perGroup);
    }
    gl.bindVertexArray(vaoCpu);

    const csvRows = [];

    function yieldEventLoop() {
      return new Promise((resolve) => setTimeout(resolve, 1));
    }

    let firstExpB = null, firstExpA = null, coverageInputs = null;
    async function runOneWorkloadRound(spec, resObj, roundIdx, maskTimer, warmupFrames, sampleFrames, probe = false) {
      // Match the largest ExpC quad's birth centers at all four settings.
      seedParticles(spec.kind === "expC" ? 32 : spec.side);
      const useTimer = (!maskTimer) && (timerExt !== null);
      if (spec.kind === "expA_ana") {
        gl.bindBuffer(gl.ARRAY_BUFFER, birthBuf);
        gl.bufferSubData(gl.ARRAY_BUFFER, 0, birthData);
      }

      const totalFrames = warmupFrames + sampleFrames;
      const rCpu = [], rWait = [], rGpu = [], rTotal = [];
      let rGpuUnavail = 0;
      let rGpuUnavailReason = maskTimer ? "CapabilityMasked" : (timerExt ? "NoSamples" : "UnsupportedBackend");
      const pendingQueries = [];
      const sampleRecords = [];

      function drainQueries(forceExpire) {
        const disjoint = useTimer ? Boolean(gl.getParameter(timerExt.GPU_DISJOINT_EXT)) : false;
        let i = 0;
        while (i < pendingQueries.length) {
          const item = pendingQueries[i];
          const avail = gl.getQueryParameter(item.query, gl.QUERY_RESULT_AVAILABLE);
          if (avail || forceExpire) {
            if (avail && !disjoint) {
              const ns = gl.getQueryParameter(item.query, gl.QUERY_RESULT);
              if (typeof ns === "number" && isFinite(ns) && ns >= 0) {
                item.rec.gpuMs = ns / 1e6;
                item.rec.gpuStatus = "Available";
              }
            } else if (disjoint) {
              item.rec.gpuStatus = "Unavailable(GpuDisjoint)";
              rGpuUnavailReason = "GpuDisjoint";
            } else {
              item.rec.gpuStatus = "Unavailable(NoSamples)";
              rGpuUnavailReason = "NoSamples";
            }
            gl.deleteQuery(item.query);
            pendingQueries.splice(i, 1);
          } else {
            ++i;
          }
        }
      }

      const targetArea = cfg.targetSize * cfg.targetSize;
      let warmupStart = performance.now();
      let warmupEnd = warmupStart;
      let sampleStart = 0;
      let sampleEnd = 0;

      for (let f = 0; f < totalFrames; ++f) {
        if (f === warmupFrames) {
          warmupEnd = performance.now();
          sampleStart = warmupEnd;
        }
        const isSample = (f >= warmupFrames);
        const frameStart = performance.now();
        const dt = 1.0 / 60.0;
        const simTime = f * dt;
        const bound = cfg.targetSize - spec.side;

        let uploadBytes = 0;
        let draws = 0;
        let breaks = 0;
        let clippedArea = 0;
        let outCount = 0;

        // Both ExpA paths advance the same birth records, including horizontal reflection.
        const rep = spec.rep;
        const startSlot = (f * rep) % MAX_PARTICLES;
        if (rep > MAX_PARTICLES - startSlot) throw new Error("Non-contiguous replacement range");
        for (let r = 0; r < rep; ++r) {
          const b = (startSlot + r) * 16;
          birthData[b] = cfg.targetSize - birthData[b];
          birthData[b+2] = -birthData[b+2];
          birthData[b+7] = simTime;
        }
        if (spec.kind === "expA_cpu") {
          const fp = Math.fround;
          for (let i = 0; i < MAX_PARTICLES; ++i) {
            const b = i * 16, o = i * 12;
            const life = birthData[b+8];
            const age = Math.max(0, fp(fp(simTime) - birthData[b+7]));
            const cycles = fp(age / life);
            const u = fp(cycles - Math.floor(cycles));
            const t = fp(u * life), t2 = fp(t * t);
            instData[o] = fp(birthData[b] + term(birthData[b+2] * t)) + term(0.5 * birthData[b+4] * t2);
            instData[o+1] = fp(birthData[b+1] + term(birthData[b+3] * t)) + term(0.5 * birthData[b+5] * t2);
            instData[o+2] = instData[o+3] = birthData[b+6];
            instData[o+4] = birthData[b+9] + term(birthData[b+10] * t);
            instData[o+5] = 1 - Math.abs(fp(2 * u - 1));
            instData[o+6] = 0;
            instData[o+7] = -1;
            instData[o+8] = birthData[b+12];
            instData[o+9] = birthData[b+13];
            instData[o+10] = birthData[b+14];
            instData[o+11] = birthData[b+15];
          }
          outCount = MAX_PARTICLES;
          clippedArea = MAX_PARTICLES * spec.side * spec.side;
          uploadBytes = outCount * 48;
          draws = 1;
        } else if (spec.kind === "expB" || spec.kind === "expC") {
          for (let g = 0; g < spec.groups; ++g) {
            if (g > 0) ++breaks;
            const base = g * spec.perGroup;
            for (let s = 0; s < spec.perGroup; ++s) {
              const i = base + s;
              if (spec.kind !== "expC") {
                let nx = posX[i] + velX[i] * dt;
                let ny = posY[i] + velY[i] * dt;
                if (nx < 0 || nx > bound) { velX[i] = -velX[i]; nx = Math.max(0, Math.min(bound, nx)); }
                if (ny < 0 || ny > bound) { velY[i] = -velY[i]; ny = Math.max(0, Math.min(bound, ny)); }
                posX[i] = nx; posY[i] = ny;
              }
              const px = spec.kind === "expC" ? birthData[16*i] - spec.side * 0.5 : posX[i];
              const py = spec.kind === "expC" ? birthData[16*i+1] - spec.side * 0.5 : posY[i];
              clippedArea += spec.side * spec.side;
              const o = outCount * 12;
              instData[o+0] = px; instData[o+1] = py; instData[o+2] = spec.side; instData[o+3] = spec.side;
              instData[o+4] = 0; instData[o+5] = 0; instData[o+6] = 1; instData[o+7] = 1;
              instData[o+8] = colR[i]; instData[o+9] = colG[i]; instData[o+10] = colB[i];
              // Keep the 64x128 reference pattern independent of draw boundaries.
              instData[o+11] = spec.kind === "expB" ? ((i >>> 7) & 1) : (g & 1);
              ++outCount;
            }
          }
          uploadBytes = outCount * 48;
          draws = spec.groups;
        } else if (spec.kind === "expA_ana") {
          clippedArea = MAX_PARTICLES * spec.side * spec.side;
          uploadBytes = rep * 64 + 256;
          draws = 1;
          breaks = 0;
          outCount = MAX_PARTICLES;
        } else if (spec.kind === "actors") {
          let prevState = -1;
          for (let a = 0; a < spec.active; ++a) {
            const offscreen = (spec.active > 1) && ((a & 1) === 1);
            const phase = simTime * 2.5 + a * 0.37;
            if (offscreen) continue;
            const bx = 32 + ((a * 59) % 860) + Math.sin(phase) * 12;
            const by = 32 + ((a * 83) % 860) + Math.cos(phase * 1.3) * 8;
            const flash = (a + f) & 1;
            const layer = a % 4;
            const stateKey = (flash << 4) | layer;
            if (prevState === -1) {
              prevState = stateKey;
              draws = 1;
            } else if (stateKey !== prevState) {
              ++breaks;
              ++draws;
              prevState = stateKey;
            }
            for (let p = 0; p < PARTS_PER_ACTOR; ++p) {
              const px = bx + (p % 4) * (spec.side * 0.5);
              const py = by + Math.floor(p / 4) * (spec.side * 0.5);
              const x0 = Math.max(0, Math.min(cfg.targetSize, px));
              const y0 = Math.max(0, Math.min(cfg.targetSize, py));
              const x1 = Math.max(0, Math.min(cfg.targetSize, px + spec.side));
              const y1 = Math.max(0, Math.min(cfg.targetSize, py + spec.side));
              clippedArea += Math.max(0, x1 - x0) * Math.max(0, y1 - y0);
              const o = outCount * 12;
              instData[o+0] = px; instData[o+1] = py; instData[o+2] = spec.side; instData[o+3] = spec.side;
              instData[o+4] = 0; instData[o+5] = 0; instData[o+6] = 1; instData[o+7] = 1;
              instData[o+8] = 0.4; instData[o+9] = 0.6; instData[o+10] = 0.95; instData[o+11] = flash;
              ++outCount;
            }
          }
          uploadBytes = outCount * 48;
        }

        // Issue GPU commands (only wrap timed sample frames in WebGL2 timer queries).
        let q = null;
        if (useTimer && isSample) {
          q = gl.createQuery();
          gl.beginQuery(timerExt.TIME_ELAPSED_EXT, q);
        }

        gl.bindFramebuffer(gl.FRAMEBUFFER, fbo);
        gl.clearColor(0.02, 0.03, 0.05, 1.0);
        gl.clear(gl.COLOR_BUFFER_BIT);

        if (spec.kind === "expA_ana") {
          if (spec.rep > 0) {
            const count = rep;
            gl.bindBuffer(gl.ARRAY_BUFFER, birthBuf);
            gl.bufferSubData(gl.ARRAY_BUFFER, startSlot * 64, birthData.subarray(startSlot * 16, (startSlot + count) * 16));
          }
          gl.useProgram(progAna);
          gl.uniform4f(gl.getUniformLocation(progAna, "uFrame"), 1.0 / cfg.targetSize, 1.0 / cfg.targetSize, simTime, spec.iters);
          gl.bindVertexArray(vaoAna);
          gl.drawArraysInstanced(gl.TRIANGLES, 0, 6, MAX_PARTICLES);
        } else {
          if (outCount > 0) {
            gl.bindBuffer(gl.ARRAY_BUFFER, instBuf);
            gl.bufferSubData(gl.ARRAY_BUFFER, 0, instData.subarray(0, outCount * 12));
          }
          const prog = spec.simple ? progSimple : progCpu;
          gl.useProgram(prog);
          gl.uniform4f(gl.getUniformLocation(prog, "uFrame"), 1.0 / cfg.targetSize, 1.0 / cfg.targetSize, simTime, spec.iters);
          gl.bindVertexArray(vaoCpu);
          if (spec.kind === "expB") {
            for (let g = 0; g < spec.groups; ++g) {
              gl.bindVertexArray(cpuVaos.get(g * spec.perGroup));
              gl.drawArraysInstanced(gl.TRIANGLES, 0, 6, spec.perGroup);
            }
          } else if (spec.kind === "actors") {
            const perDraw = Math.max(1, Math.floor(outCount / Math.max(1, draws)));
            let rem = outCount;
            while (rem > 0) {
              const cnt = Math.min(rem, perDraw);
              gl.bindVertexArray(cpuVaos.get(outCount - rem));
              gl.drawArraysInstanced(gl.TRIANGLES, 0, 6, cnt);
              rem -= cnt;
            }
          } else if (outCount > 0) {
            gl.drawArraysInstanced(gl.TRIANGLES, 0, 6, outCount);
          }
        }

        if (useTimer && q) {
          gl.endQuery(timerExt.TIME_ELAPSED_EXT);
        }
        const cpuEnd = performance.now();
        gl.flush();
        const waitEnd = performance.now();

        if (probe) {
          if (spec.kind === "expA_cpu" || spec.kind === "expA_ana") {
            if (f < warmupFrames) continue;
            const pixels = new Uint8Array(cfg.targetSize * cfg.targetSize * 4);
            gl.readPixels(0, 0, cfg.targetSize, cfg.targetSize, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
            if (gl.getError() !== gl.NO_ERROR || !pixels.some((v, i) => v !== pixels[i % 4]))
              throw new Error(spec.id + " invalid simulation readback");
            if (spec.kind === "expA_cpu") firstExpA = pixels;
            else {
              for (let i = 0; i < pixels.length; ++i)
                if (firstExpA[i] !== pixels[i]) throw new Error(spec.id + " mismatch at byte " + i);
              firstExpA = null;
            }
            return {id: spec.id, draws, instances: outCount, step: f, replacements: rep};
          }
          if (spec.kind === "expC") {
            for (let o = 0; o < instData.length; o += 12) {
              instData[o] += instData[o+2] * 0.5;
              instData[o+1] += instData[o+3] * 0.5;
              instData[o+2] = instData[o+3] = 0;
            }
            if (!coverageInputs) coverageInputs = instData.slice();
            for (let i = 0; i < instData.length; ++i)
              if (instData[i] !== coverageInputs[i]) throw new Error(spec.id + " changed coverage input at " + i);
            if (spec.simple) coverageInputs = null;
            return {id: spec.id, draws, instances: outCount, side: spec.side};
          }
          // The same uploaded stream in one draw is an independent reference
          // for the split ranges. This runs outside all timed rounds.
          const actual = new Uint8Array(cfg.targetSize * cfg.targetSize * 4);
          const reference = new Uint8Array(actual.length);
          gl.readPixels(0, 0, cfg.targetSize, cfg.targetSize, gl.RGBA, gl.UNSIGNED_BYTE, actual);
          gl.clear(gl.COLOR_BUFFER_BIT);
          gl.bindVertexArray(vaoCpu);
          gl.drawArraysInstanced(gl.TRIANGLES, 0, 6, outCount);
          gl.readPixels(0, 0, cfg.targetSize, cfg.targetSize, gl.RGBA, gl.UNSIGNED_BYTE, reference);
          let different = 0, varied = false;
          for (let i = 0; i < actual.length; ++i) {
            if (actual[i] !== reference[i]) ++different;
            if (actual[i] !== actual[i % 4]) varied = true;
          }
          if (!varied || different || gl.getError() !== gl.NO_ERROR)
            throw new Error(spec.id + " split draw mismatch bytes=" + different);
          if (spec.kind === "expB") {
            if (firstExpB === null) {
              firstExpB = reference;
            } else {
              for (let i = 0; i < reference.length; ++i)
                if (firstExpB[i] !== reference[i]) throw new Error("ExpB reference mismatch at byte " + i);
              firstExpB = null;
            }
          }
          return {id: spec.id, draws, instances: outCount, differentBytes: different};
        }

        if (isSample) {
          const rec = {
            frameIdx: sampleRecords.length + 1,
            cpuPrepareMs: cpuEnd - frameStart,
            cpuQueueWaitMs: waitEnd - cpuEnd,
            frameTotalMs: waitEnd - frameStart,
            gpuMs: null,
            gpuStatus: "Unavailable(" + rGpuUnavailReason + ")",
            uploadBytes,
            overdrawRatio: clippedArea / targetArea,
            draws,
            breaks
          };
          sampleRecords.push(rec);
          if (useTimer && q) {
            pendingQueries.push({query: q, rec});
          }
          if (useTimer && pendingQueries.length >= 16) {
            gl.finish();
            await yieldEventLoop();
            drainQueries(false);
          }
        }

        if (!maskTimer && roundIdx === 0 && f + 1 === totalFrames) {
          resObj.uploadBytesPerFrame = uploadBytes;
          resObj.rhiSubmittedDrawCalls = draws;
          resObj.batchBreakCount = breaks;
          resObj.overdrawRatio = clippedArea / targetArea;
        }
      }

      gl.finish();
      sampleEnd = performance.now();

      // WebGL2 spec requires yielding to the event loop before QUERY_RESULT_AVAILABLE turns true.
      if (useTimer && pendingQueries.length > 0) {
        for (let attempt = 0; attempt < 20 && pendingQueries.length > 0; ++attempt) {
          await yieldEventLoop();
          drainQueries(false);
        }
        if (pendingQueries.length > 0) {
          drainQueries(true);
        }
      }

      for (let i = 0; i < sampleRecords.length; ++i) {
        const rec = sampleRecords[i];
        rCpu.push(rec.cpuPrepareMs);
        rWait.push(rec.cpuQueueWaitMs);
        rTotal.push(rec.frameTotalMs);
        if (rec.gpuMs !== null) {
          rGpu.push(rec.gpuMs);
        } else {
          ++rGpuUnavail;
        }
        if (!maskTimer) {
          resObj._aggCpu.push(rec.cpuPrepareMs);
          resObj._aggWait.push(rec.cpuQueueWaitMs);
          resObj._aggTotal.push(rec.frameTotalMs);
          if (rec.gpuMs !== null) {
            resObj._aggGpu.push(rec.gpuMs);
          } else {
            ++resObj._aggGpuUnavail;
            resObj._aggGpuUnavailReason = rGpuUnavailReason;
          }
          csvRows.push([
            "webgl2", spec.id, spec.experiment, roundIdx + 1, rec.frameIdx,
            rec.cpuPrepareMs.toFixed(6), rec.cpuQueueWaitMs.toFixed(6),
            rec.gpuMs !== null ? rec.gpuMs.toFixed(6) : "Unavailable",
            rec.gpuStatus, rec.frameTotalMs.toFixed(6), rec.uploadBytes,
            rec.overdrawRatio.toFixed(6), rec.draws, rec.breaks
          ].join(","));
        }
      }

      return {
        round: roundIdx + 1,
        warmupFrames,
        sampleFrames,
        warmupWallSec: (warmupEnd - warmupStart) / 1000.0,
        sampleWallSec: (sampleEnd - sampleStart) / 1000.0,
        cpuPrepareMs: computeDist(rCpu, 0, "None"),
        cpuQueueWaitMs: computeDist(rWait, 0, "None"),
        gpuExecuteMs: computeDist(rGpu, rGpuUnavail, rGpuUnavailReason),
        frameTotalMs: computeDist(rTotal, 0, "None")
      };
    }

    const splitDrawProbes = [], pairedInputs = [];
    for (const spec of specs) {
      if (spec.kind === "expB" || spec.kind === "actors")
        splitDrawProbes.push(await runOneWorkloadRound(spec, null, 0, true, 1, 0, true));
      else pairedInputs.push(await runOneWorkloadRound(spec, null, 0, true, cfg.warmupFrames, 1, true));
    }

    if (firstExpA || firstExpB || coverageInputs) throw new Error("Missing paired workload reference");

    // Alternating forward/reverse paired rounds!
    for (let r = 0; r < cfg.rounds; ++r) {
      const rev = (r & 1) === 1;
      for (let step = 0; step < specs.length; ++step) {
        const idx = rev ? (specs.length - 1 - step) : step;
        const roundSummary = await runOneWorkloadRound(specs[idx], results[idx], r, false, cfg.warmupFrames, cfg.sampleFrames);
        results[idx].rounds.push(roundSummary);
      }
    }

    // Negative failure probe: masked timer extension MUST report status="Unavailable", p50Ms=null (NEVER 0)!
    const maskedProbe = await runOneWorkloadRound(specs[9], results[9], 0, true, 5, 15);
    const glErr = gl.getError();

    const finalized = results.map((r) => ({
      id: r.id,
      experiment: r.experiment,
      variant: r.variant,
      simBackend: r.simBackend,
      activeEntities: r.activeEntities,
      groupCount: r.groupCount,
      slotsPerGroup: r.slotsPerGroup,
      replacementsPerFrame: r.replacementsPerFrame,
      quadSidePx: r.quadSidePx,
      targetWidth: r.targetWidth,
      targetHeight: r.targetHeight,
      uploadBytesPerFrame: r.uploadBytesPerFrame,
      rhiSubmittedDrawCalls: r.rhiSubmittedDrawCalls,
      batchBreakCount: r.batchBreakCount,
      overdrawRatio: r.overdrawRatio,
      aggregate: {
        cpuPrepareMs: computeDist(r._aggCpu, 0, "None"),
        cpuQueueWaitMs: computeDist(r._aggWait, 0, "None"),
        gpuExecuteMs: computeDist(r._aggGpu, r._aggGpuUnavail, r._aggGpuUnavailReason),
        frameTotalMs: computeDist(r._aggTotal, 0, "None")
      },
      rounds: r.rounds
    }));

    const payload = {
      status: "PASS",
      backend: "WebGL2",
      userAgent: navigator.userAgent,
      unmaskedVendor,
      unmaskedRenderer,
      timerQueryExtensionAvailable: timerExt !== null,
      glErrorAfterRun: glErr,
      config: cfg,
      splitDrawProbes, pairedInputs,
      maskedTimerNegativeProbe: maskedProbe,
      workloads: finalized,
      csvRows
    };
    document.getElementById("status").textContent = "DONE: " + unmaskedRenderer;
    await postJson("/__v12_webgl2_result", payload);
  } catch (err) {
    document.getElementById("status").textContent = "FAIL: " + String(err);
    await postJson("/__v12_webgl2_result", {status: "FAIL", error: String(err)});
  }
})();
</script>
</body>
</html>
"""


def run_webgl2_chrome_benchmark(
    chrome_bin: str, out_dir: Path, rounds: int, warmup_frames: int, sample_frames: int, target_size: int
) -> dict[str, object]:
    html_dir = out_dir / "webgl2_site"
    html_dir.mkdir(parents=True, exist_ok=True)
    bench_cfg = {
        "rounds": rounds,
        "warmupFrames": warmup_frames,
        "sampleFrames": sample_frames,
        "targetSize": target_size,
    }
    html = WEBGL2_BENCH_HTML.replace("__BENCH_CFG__", json.dumps(bench_cfg))
    (html_dir / "index.html").write_text(html, encoding="utf-8")

    result_box: dict[str, object] = {"payload": None}
    done_ev = threading.Event()

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(html_dir), **kwargs)

        def log_message(self, format, *args):
            return

        def do_POST(self):
            if self.path == "/__v12_webgl2_result":
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length).decode("utf-8", errors="replace")
                result_box["payload"] = json.loads(raw)
                self.send_response(200)
                self.end_headers()
                done_ev.set()
            else:
                self.send_response(404)
                self.end_headers()

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    profile_dir = out_dir / "chrome_v12_profile"
    if profile_dir.exists():
        shutil.rmtree(profile_dir, ignore_errors=True)
    profile_dir.mkdir(parents=True, exist_ok=True)
    chrome_log = out_dir / "chrome_v12.log"

    proc: subprocess.Popen[bytes] | None = None
    try:
        url = f"http://127.0.0.1:{port}/index.html"
        cmd = [
            chrome_bin,
            "--headless=new",
            "--no-sandbox",
            "--disable-gpu-sandbox",
            "--use-gl=angle",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            f"--user-data-dir={profile_dir}",
            url,
        ]
        with chrome_log.open("wb") as log_f:
            proc = subprocess.Popen(cmd, stdout=log_f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
            got = done_ev.wait(timeout=240.0)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)

        log_tail = chrome_log.read_text(encoding="utf-8", errors="replace")[-1200:] if chrome_log.exists() else ""
        require(got and isinstance(result_box["payload"], dict), f"Chrome WebGL2 timed out:\n{log_tail}")
        payload = result_box["payload"]
        require(payload.get("status") == "PASS", f"Chrome WebGL2 failed: {payload}")

        csv_rows = payload.pop("csvRows", [])
        csv_path = out_dir / "webgl2_raw_samples.csv"
        header = (
            "backend,workload_id,experiment,round,frame,cpu_prepare_ms,cpu_queue_wait_ms,gpu_execute_ms,"
            "gpu_status,frame_total_ms,upload_bytes,overdraw_ratio,rhi_draws,batch_breaks\n"
        )
        csv_path.write_text(header + "\n".join(csv_rows) + ("\n" if csv_rows else ""), encoding="utf-8")

        report_path = out_dir / "webgl2_report.json"
        report_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        return payload
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        server.shutdown()
        server.server_close()


def validate_backend_invariants(report: dict[str, object], backend_name: str) -> dict[str, object]:
    by_id = {w["id"]: w for w in report["workloads"]}
    expected_ids = {
        "expA_cpu_rep0", "expA_analytic_rep0",
        "expA_cpu_rep128", "expA_analytic_rep128",
        "expA_cpu_rep8192", "expA_analytic_rep8192",
        "expB_64x128", "expB_8x1024",
        "expC_quad_8x8", "expC_quad_16x16", "expC_quad_32x32", "expC_quad_32x32_simple_ps",
        "actors_1", "actors_32", "actors_128",
    }
    require(set(by_id.keys()) == expected_ids, f"{backend_name} workload ID mismatch: {set(by_id.keys())}")

    # Verify Exp A exact upload byte accounting (quality.md §2.3)
    require(by_id["expA_cpu_rep0"]["uploadBytesPerFrame"] == 393216, f"{backend_name} expA_cpu_rep0 upload != 384KiB")
    require(by_id["expA_analytic_rep0"]["uploadBytesPerFrame"] == 256, f"{backend_name} expA_analytic_rep0 upload != 256B")
    require(by_id["expA_analytic_rep128"]["uploadBytesPerFrame"] == 8448, f"{backend_name} expA_analytic_rep128 upload != 8448B")
    require(by_id["expA_analytic_rep8192"]["uploadBytesPerFrame"] == 524544, f"{backend_name} expA_analytic_rep8192 upload != 524544B")

    # Verify Exp B identical 8,192 particles, 384 KiB upload, 2.0x overdraw, distinct group draw counts (64 vs 8)
    b64 = by_id["expB_64x128"]
    b8 = by_id["expB_8x1024"]
    require(b64["uploadBytesPerFrame"] == 393216 and b8["uploadBytesPerFrame"] == 393216, f"{backend_name} ExpB upload mismatch")
    require(abs(b64["overdrawRatio"] - 2.0) < 1e-4 and abs(b8["overdrawRatio"] - 2.0) < 1e-4, f"{backend_name} ExpB overdraw != 2.0")
    require(b64["rhiSubmittedDrawCalls"] == 64 and b8["rhiSubmittedDrawCalls"] == 8, f"{backend_name} ExpB draws != 64/8")

    # Verify Exp C exact 2x side-length fill-rate scaling (0.5x -> 2.0x -> 8.0x) with identical 384 KiB upload
    c8 = by_id["expC_quad_8x8"]
    c16 = by_id["expC_quad_16x16"]
    c32 = by_id["expC_quad_32x32"]
    c32s = by_id["expC_quad_32x32_simple_ps"]
    for c in (c8, c16, c32, c32s):
        require(c["uploadBytesPerFrame"] == 393216, f"{backend_name} {c['id']} upload != 384KiB")
    require(abs(c8["overdrawRatio"] - 0.5) < 1e-4, f"{backend_name} expC 8x8 overdraw != 0.5")
    require(abs(c16["overdrawRatio"] - 2.0) < 1e-4, f"{backend_name} expC 16x16 overdraw != 2.0")
    require(abs(c32["overdrawRatio"] - 8.0) < 1e-4, f"{backend_name} expC 32x32 overdraw != 8.0")
    require(abs((c32["overdrawRatio"] / c16["overdrawRatio"]) - 4.0) < 1e-4, f"{backend_name} 2x side != 4x area")

    # Verify Actors 1 / 32 / 128 monotone upload & break scaling
    a1, a32, a128 = by_id["actors_1"], by_id["actors_32"], by_id["actors_128"]
    require(
        a1["uploadBytesPerFrame"] < a32["uploadBytesPerFrame"] < a128["uploadBytesPerFrame"],
        f"{backend_name} actor upload did not scale monotonically: {a1['uploadBytesPerFrame']}/{a32['uploadBytesPerFrame']}/{a128['uploadBytesPerFrame']}",
    )

    # Verify GPU timer honesty: NEVER Available with 0.0 when actually unavailable; if Unavailable, p50Ms MUST be null!
    for w in report["workloads"]:
        g = w["aggregate"]["gpuExecuteMs"]
        if g["status"] == "Unavailable":
            require(g["p50Ms"] is None and g["maxMs"] is None, f"{backend_name} {w['id']} Unavailable must have null values")
        else:
            require(g["status"] == "Available" and g["validCount"] > 0 and g["p50Ms"] > 0.0, f"{backend_name} {w['id']} invalid Available gpuExecuteMs: {g}")

    def metric_p50(w: dict[str, object], key: str) -> float | None:
        m = w["aggregate"][key]
        return m["p50Ms"] if m["status"] == "Available" else None

    return {
        "expA_rep0_uploadReductionPct": round((1.0 - (256.0 / 393216.0)) * 100.0, 2),
        "expA_rep128_uploadReductionPct": round((1.0 - (8448.0 / 393216.0)) * 100.0, 2),
        "expB_64x128_cpuP50Ms": metric_p50(b64, "cpuPrepareMs"),
        "expB_8x1024_cpuP50Ms": metric_p50(b8, "cpuPrepareMs"),
        "expC_16x16_gpuP50Ms": metric_p50(c16, "gpuExecuteMs"),
        "expC_32x32_gpuP50Ms": metric_p50(c32, "gpuExecuteMs"),
        "expC_32x32_simplePs_gpuP50Ms": metric_p50(c32s, "gpuExecuteMs"),
        "expC_16x16_frameTotalP50Ms": metric_p50(c16, "frameTotalMs"),
        "expC_32x32_frameTotalP50Ms": metric_p50(c32, "frameTotalMs"),
        "actors_1_32_128_uploadBytes": [
            a1["uploadBytesPerFrame"], a32["uploadBytesPerFrame"], a128["uploadBytesPerFrame"]
        ],
    }


def format_dist(d: dict[str, object]) -> str:
    if d["status"] != "Available":
        return f"Unavailable ({d.get('reason', 'Unknown')})"
    return f"P50={d['p50Ms']:.3f} / P95={d['p95Ms']:.3f} / P99={d['p99Ms']:.3f} / Max={d['maxMs']:.3f} ms"


def write_markdown_report(out_dir: Path, summary: dict[str, object]) -> Path:
    lines: list[str] = []
    lines.append("# NovaEngine V12 Real Hardware Performance & Quality-Hysteresis Report\n")
    lines.append(f"- **Timestamp (UTC)**: `{summary['timestampUtc']}`")
    lines.append(f"- **Host**: `{summary['host']['platform']}` ({summary['host']['processor']}, {summary['host']['cpuCount']} logical cores)")
    lines.append(f"- **Pre-Run GPU Load (`nvidia-smi`)**: `{json.dumps(summary['gpuLoadBefore'])}`")
    lines.append(f"- **Post-Run GPU Load (`nvidia-smi`)**: `{json.dumps(summary['gpuLoadAfter'])}`")
    lines.append(f"- **D3D12 Adapter**: `{summary['d3d12']['adapter']}` (timestampSupported=`{summary['d3d12']['timestampSupported']}`, freqHz=`{summary['d3d12']['timestampFrequencyHz']}`)")
    if summary.get("webgl2") and summary["webgl2"].get("status") == "PASS":
        w2 = summary["webgl2"]
        lines.append(
            f"- **Chrome WebGL2**: `{w2['unmaskedRenderer']}` (timerQueryExtensionAvailable=`{w2['timerQueryExtensionAvailable']}`, glErr=`{w2['glErrorAfterRun']}`)"
        )
    lines.append("")

    for key, title in (("d3d12", "D3D12 Native Hardware (RTX 3060 Ti)"), ("webgl2", "Chrome WebGL2 Hardware (ANGLE)")):
        rep = summary.get(key)
        if not rep or "workloads" not in rep:
            continue
        lines.append(f"## {title}\n")
        cfg = rep["config"]
        total_sample_sec = sum(r["sampleWallSec"] for w in rep["workloads"] for r in w["rounds"])
        total_warmup_sec = sum(r["warmupWallSec"] for w in rep["workloads"] for r in w["rounds"])
        lines.append(
            f"- **Measured Duration**: `{cfg['rounds']}` alternating rounds x (`{cfg['warmupFrames']}` warmup + `{cfg['sampleFrames']}` sample frames) per workload; "
            f"total warmup=`{total_warmup_sec:.2f}s`, total timed sampling=`{total_sample_sec:.2f}s` across `{len(rep['workloads'])}` workloads.\n"
        )
        lines.append("| Workload | Exp | Upload B/f | Overdraw | Draws | CPU Prepare (ms) | GPU Execute (ms) | Frame Total (ms) |")
        lines.append("| --- | --- | ---: | ---: | ---: | --- | --- | --- |")
        for w in rep["workloads"]:
            agg = w["aggregate"]
            lines.append(
                f"| `{w['id']}` | {w['experiment']} | {w['uploadBytesPerFrame']:,} | {w['overdrawRatio']:.2f}x | "
                f"{w['rhiSubmittedDrawCalls']} | {format_dist(agg['cpuPrepareMs'])} | "
                f"{format_dist(agg['gpuExecuteMs'])} | {format_dist(agg['frameTotalMs'])} |"
            )
        lines.append("")

    hyst = summary["d3d12"]["hysteresisAndRecovery"]
    lines.append("## V12 9-Window Hysteresis, Failure & Recovery Verification\n")
    lines.append(f"- **Hardware Switch Windows**: `{hyst['hwSwitchWindows']}` (expected `[2, 9]`)")
    lines.append(f"- **Calibrated RTX 3060 Ti GPU P95**: light=`{hyst['calibratedLightGpuP95Ms']:.4f} ms`, heavy=`{hyst['calibratedHeavyGpuP95Ms']:.4f} ms`, target=`{hyst['calibratedGpuTargetMs']:.4f} ms`")
    lines.append(f"- **Canonical 9-Window `[2, 9]`**: `{hyst['canonical9WindowOnly2And9']}` | **Exact `1.0` holds**: `{hyst['exactThreshold10Holds']}` | **Exact `0.8` holds**: `{hyst['exactThreshold08Holds']}`")
    lines.append(f"- **Missing GPU Timer -> Unavailable (never 0)**: `{hyst['missingGpuTimerMarkedUnavailableNeverZero']}` | **Disjoint -> Unavailable**: `{hyst['disjointGpuTimerMarkedUnavailableNeverZero']}`")
    lines.append(f"- **Logic Digest Identical Across High/Medium/Low/Minimal/AdaptiveRecovery/ObservationOff**: `{hyst['logicDigestIdenticalAcrossTiersAndRecovery']}` (`{hyst['logicDigests']['High']}`)")
    lines.append("")

    lines.append("## Honest Gaps (Not Claimed as Closed)\n")
    for gap in summary["honestGaps"]:
        lines.append(f"- {gap}")
    lines.append("")

    md_path = out_dir / "v12_hw_report.md"
    md_path.write_text("\n".join(lines), encoding="utf-8")
    return md_path


def main() -> int:
    parser = argparse.ArgumentParser(description="Run NovaEngine V12 real hardware D3D12 + Chrome WebGL2 benchmarks.")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Out-of-tree output directory.")
    parser.add_argument("--rounds", type=int, default=3, help="Paired alternating rounds (default: 3).")
    parser.add_argument("--warmup-frames", type=int, default=120, help="D3D12 warmup frames per round (default: 120).")
    parser.add_argument("--sample-frames", type=int, default=300, help="D3D12 sample frames per round (default: 300).")
    parser.add_argument("--webgl2-warmup-frames", type=int, default=45, help="WebGL2 warmup frames per round (default: 45).")
    parser.add_argument("--webgl2-sample-frames", type=int, default=120, help="WebGL2 sample frames per round (default: 120).")
    parser.add_argument("--target-size", type=int, default=1024, help="Square render target width/height (default: 1024).")
    parser.add_argument("--jobs", type=int, default=4, help="Parallel build jobs.")
    parser.add_argument("--skip-chrome", action="store_true", help="Skip live Headless Chrome WebGL2 run.")
    parser.add_argument("--with-p22-verify", action="store_true", help="Also run existing P22/verify.py read-only.")
    parser.add_argument("--d3d12-validation", action="store_true", help="Enable D3D12 Debug Layer during benchmark.")
    args = parser.parse_args()

    out_dir = args.output.resolve()
    require(not out_dir.is_relative_to(REPO_ROOT), f"Output directory MUST be out-of-tree: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. ADR-0012 Zero-STL Audit
    stl_violations = check_adr0012_zero_stl()
    if stl_violations:
        for v in stl_violations:
            print(f"ADR-0012 VIOLATION: {v}", file=sys.stderr)
        return 1
    print(f"PASS ADR-0012 zero-STL check ({DRIVER_CPP.relative_to(REPO_ROOT).as_posix()})")

    # 2. Optional read-only existing P22 verify.py
    p22_verify_status = "NOT_REQUESTED"
    if args.with_p22_verify:
        p22_out = out_dir / "p22_readonly_verify"
        p22_proc = subprocess.run(
            [sys.executable, "-B", str(P22_DIR / "verify.py"), "--output", str(p22_out)],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            check=False,
        )
        require(p22_proc.returncode == 0, f"Existing P22/verify.py failed:\n{p22_proc.stdout}\n{p22_proc.stderr}")
        p22_verify_status = "PASS"
        print("PASS existing tests/presentation/P22/verify.py (read-only)")

    # 3. Build D3D12 microbench driver out-of-tree
    env = load_msvc_env(out_dir)
    exe = build_d3d12_driver(out_dir, env, args.jobs)
    print(f"PASS built D3D12 V12 benchmark driver: {exe}")

    # 4. Run Failure Dimension Probes (invalid config + missing GPU timer -> Unavailable)
    failure_probes = run_d3d12_failure_probes(exe, out_dir, env)
    print("PASS D3D12 failure probes (invalid configs rejected exit=2; missing GPU timer -> Unavailable never 0)")

    # 5. Snapshot system GPU load BEFORE timed hardware runs
    gpu_load_before = query_nvidia_smi()
    print(f"GPU load before timed runs: {json.dumps(gpu_load_before)}")

    # 6. Execute real D3D12 paired benchmark + 9-window hardware hysteresis + recovery
    d3d12_json = out_dir / "d3d12_report.json"
    d3d12_csv = out_dir / "d3d12_raw_samples.csv"
    d3d12_cmd = [
        str(exe),
        "--rounds", str(args.rounds),
        "--warmup-frames", str(args.warmup_frames),
        "--sample-frames", str(args.sample_frames),
        "--target-size", str(args.target_size),
        "--output-json", str(d3d12_json),
        "--output-csv", str(d3d12_csv),
    ]
    if args.d3d12_validation:
        d3d12_cmd.append("--validation")

    t0 = time.perf_counter()
    d3d12_proc = subprocess.run(d3d12_cmd, env=env, capture_output=True, text=True, check=False)
    d3d12_wall = time.perf_counter() - t0
    print(d3d12_proc.stdout.strip())
    if d3d12_proc.stderr.strip():
        print(d3d12_proc.stderr.strip(), file=sys.stderr)
    require(d3d12_proc.returncode == 0, f"D3D12 V12 benchmark failed ({d3d12_proc.returncode})")

    d3d12_report = json.loads(d3d12_json.read_text(encoding="utf-8"))
    d3d12_metrics = validate_backend_invariants(d3d12_report, "D3D12")
    hyst = d3d12_report["hysteresisAndRecovery"]
    require(hyst["passed"] is True, f"Hysteresis & recovery verification failed: {hyst}")
    require(hyst["hwSwitchWindows"] == [2, 9], f"Expected real HW switch windows [2, 9], got {hyst['hwSwitchWindows']}")
    require(hyst["logicDigestIdenticalAcrossTiersAndRecovery"] is True, "Logic digest drifted across quality tiers!")
    print(f"PASS D3D12 real hardware paired benchmark + 9-window hysteresis ({d3d12_wall:.2f}s)")

    # 7. Execute Live Headless Chrome WebGL2 paired benchmark
    chrome_bin = find_chrome()
    webgl2_report: dict[str, object]
    webgl2_metrics: dict[str, object] | None = None
    webgl2_wall = 0.0
    if not args.skip_chrome and chrome_bin is not None:
        t1 = time.perf_counter()
        webgl2_report = run_webgl2_chrome_benchmark(
            chrome_bin, out_dir, args.rounds, args.webgl2_warmup_frames, args.webgl2_sample_frames, args.target_size
        )
        webgl2_wall = time.perf_counter() - t1
        require(webgl2_report["glErrorAfterRun"] == 0, f"WebGL2 GL error: {webgl2_report['glErrorAfterRun']}")
        masked = webgl2_report["maskedTimerNegativeProbe"]["gpuExecuteMs"]
        require(
            masked["status"] == "Unavailable" and masked["p50Ms"] is None and masked["validCount"] == 0,
            f"WebGL2 masked timer negative probe must report Unavailable/null: {masked}",
        )
        webgl2_metrics = validate_backend_invariants(webgl2_report, "WebGL2")
        print(
            f"PASS Chrome WebGL2 real hardware paired benchmark ({webgl2_wall:.2f}s, "
            f"renderer={webgl2_report['unmaskedRenderer']}, "
            f"timerExt={webgl2_report['timerQueryExtensionAvailable']})"
        )
    else:
        webgl2_report = {"status": "SKIPPED", "reason": "chrome unavailable or --skip-chrome"}

    # 8. Snapshot system GPU load AFTER timed hardware runs
    gpu_load_after = query_nvidia_smi()
    print(f"GPU load after timed runs: {json.dumps(gpu_load_after)}")

    d3d12_sample_sec = sum(r["sampleWallSec"] for w in d3d12_report["workloads"] for r in w["rounds"])
    d3d12_warmup_sec = sum(r["warmupWallSec"] for w in d3d12_report["workloads"] for r in w["rounds"])
    webgl2_sample_sec = (
        sum(r["sampleWallSec"] for w in webgl2_report["workloads"] for r in w["rounds"])
        if webgl2_report.get("status") == "PASS"
        else 0.0
    )

    honest_gaps = [
        (
            f"Sampling duration per workload was {args.rounds} alternating rounds x "
            f"({args.warmup_frames} warmup + {args.sample_frames} sample frames) on D3D12 "
            f"(total warmup={d3d12_warmup_sec:.2f}s, timed sampling={d3d12_sample_sec:.2f}s) and "
            f"{args.rounds} x ({args.webgl2_warmup_frames} warmup + {args.webgl2_sample_frames} sample frames) on Chrome WebGL2 "
            f"(total timed sampling={webgl2_sample_sec:.2f}s) — shorter than the formal 3x(30s warmup + 120s sample) protocol."
        ),
        "Does NOT substitute for >=30-minute continuous thermal/memory hardware soak tests.",
        "Desktop Windows RTX 3060 Ti (D3D12 + Chrome WebGL2) ONLY — never extrapolate to physical mobile browsers (Android Chrome / iOS Safari), Android Vulkan/GLES3, or macOS/iOS Metal.",
        "Standalone V12 paired microbenchmark harness; formal Unity 7 Player side-by-side comparison and full signed external game V12/V17 runs remain separate release gates.",
    ]

    summary: dict[str, object] = {
        "suite": "V12_real_hardware_perf_and_hysteresis",
        "status": "PASS",
        "timestampUtc": datetime.now(timezone.utc).isoformat(),
        "host": {
            "platform": platform.platform(),
            "processor": platform.processor(),
            "cpuCount": os.cpu_count(),
        },
        "adr0012ZeroStl": {"status": "PASS", "filesAudited": [DRIVER_CPP.relative_to(REPO_ROOT).as_posix()]},
        "existingP22VerifyReadOnly": p22_verify_status,
        "gpuLoadBefore": gpu_load_before,
        "gpuLoadAfter": gpu_load_after,
        "dimensions": {
            "1_normal_paired_abc": "PASS",
            "2_boundary_actors_fillrate_9window": "PASS",
            "3_failure_missing_timer_and_invalid_config": "PASS",
            "4_recovery_downgrade_upgrade_logic_digest": "PASS",
            "5_real_perf_raw_distributions_saved": "PASS",
        },
        "failureProbes": failure_probes,
        "d3d12WallSec": round(d3d12_wall, 3),
        "webgl2WallSec": round(webgl2_wall, 3),
        "d3d12Highlights": d3d12_metrics,
        "webgl2Highlights": webgl2_metrics,
        "d3d12": d3d12_report,
        "webgl2": webgl2_report,
        "artifacts": {
            "d3d12Json": str(d3d12_json),
            "d3d12Csv": str(d3d12_csv),
            "d3d12MissingTimerProbeJson": str(out_dir / "d3d12_missing_timer_probe.json"),
            "webgl2Json": str(out_dir / "webgl2_report.json") if webgl2_report.get("status") == "PASS" else None,
            "webgl2Csv": str(out_dir / "webgl2_raw_samples.csv") if webgl2_report.get("status") == "PASS" else None,
        },
        "honestGaps": honest_gaps,
    }

    summary_path = out_dir / "v12_hw_summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    md_path = write_markdown_report(out_dir, summary)

    print(f"ALL 5 V12 HARDWARE BENCHMARK DIMENSIONS PASSED.")
    print(f"Summary JSON: {summary_path}")
    print(f"Report MD:    {md_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
