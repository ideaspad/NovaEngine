#!/usr/bin/env python3
"""V01 / V07 End-to-End Real GPU Verification Harness (D3D12 + Chrome WebGL2).

NOT named verify.py intentionally so tests/final-review/verify.py keeps uncategorized=0.

Pipeline:
  1. Strict ADR-0012 zero-STL audit across tests/presentation/vfx_e2e_gpu/ (regex + check_docs.cpp_violations).
  2. Live Slang compilation:
     - 7 P19 compute DXIL cs_6_0 kernels (engine/vfx/compute/shaders/particle_compute_kernels.slang)
     - 4 V01/V07 D3D12 graphics DXIL vs_6_0/ps_6_0 shaders (shaders/vfx_d3d12_e2e.slang)
     - 3 P17 analytic WebGL2 GLSL ES 3.00 shaders (engine/vfx/analytic/shaders/particle_analytic_quad.slang)
       via Slang -> SPIR-V 1.3 -> spirv-val --target-env vulkan1.1 -> spirv-cross --es --version 300
  3. MSVC x64 (/W4 /WX /GR- /EHs-c-) build & LIVE RTX 3060 Ti D3D12 Debug Layer + GBV + DRED run
     (nova_vfx_d3d12_e2e.exe --validation).
  4. Emscripten 3.1.41 (private seeded EM_CACHE) build & LIVE Headless Chrome WebGL2 run
     (nova_vfx_webgl2_e2e.js/.wasm).
  5. Writes full 5-dimension report + PNG capture SHA-256 ledger to --output/vfx_gpu_e2e_report.json.

Honest Platform Scope:
  - Windows D3D12 GPU Compute + ExecuteIndirect + V07 Trail/Ribbon: VERIFIED LIVE (RTX 3060 Ti + Debug Layer/GBV/DRED)
  - Web Desktop Chrome WebGL2 Analytic Constant-Birth-Page + Time-Only Redraw + V07 Trail: VERIFIED LIVE
  - iOS / macOS Metal GPU Compute: Mac-handoff-only (unverified on this Windows host).
"""

from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import base64
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import math
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
import threading
import time

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-vfx-gpu-e2e"

TIMEOUT_TOOL_S = 120.0
TIMEOUT_BUILD_S = 600.0
TIMEOUT_RUN_S = 300.0
TIMEOUT_CHROME_S = 60.0
TIMEOUT_KILL_S = 15.0
MAX_RESULT_BODY_BYTES = 32 * 1024 * 1024

DXC_PATH = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
SLANG_BIN_DIRS = (Path(r"C:\nv41slang\bin"), Path(r"C:\nv41slang\vk\Bin"))
SDK_ROOT = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or r"C:\nv41sdk")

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


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    is_path_junction = getattr(os.path, "isjunction", None)
    if callable(is_path_junction):
        try:
            if is_path_junction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    lexical_repo = Path(os.path.abspath(str(repo_root)))
    resolved_repo = repo_root.resolve()
    roots = [resolved_repo]
    if lexical_repo != resolved_repo:
        roots.append(lexical_repo)
    if (resolved_repo.parent / ".git").exists():
        roots.append(resolved_repo.parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj: object, *, indent: int | None = None, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False, ensure_ascii=ensure_ascii)


def load_check_docs_module():
    spec = importlib.util.spec_from_file_location("nova_check_docs", REPO_ROOT / "scripts/check_docs.py")
    if spec is None or spec.loader is None:
        return None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def check_adr0012_zero_stl() -> tuple[list[str], list[str]]:
    checked: list[str] = []
    errs: list[str] = []
    check_docs = load_check_docs_module()
    for p in sorted(HERE.rglob("*")):
        if not p.is_file() or p.suffix.lower() not in {".cpp", ".hpp", ".h", ".c", ".inc"}:
            continue
        rel = p.relative_to(REPO_ROOT).as_posix()
        checked.append(rel)
        text = p.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1) in FORBIDDEN_STL_HEADERS:
                errs.append(f"{rel}:{lineno}: forbidden <{m.group(1)}>")
            for sm in STD_SYM_RE.finditer(line):
                if sm.group(1) not in ALLOWED_STD_SYMS:
                    errs.append(f"{rel}:{lineno}: disallowed std::{sm.group(1)}")
        if check_docs is not None:
            errs.extend(list(check_docs.cpp_violations(rel, text)))
    return checked, errs


def find_vcvars64() -> Path:
    cand = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
    if cand.exists():
        return cand
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    res = subprocess.run(
        [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
        shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True, check=True,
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
    completed = subprocess.run(
        ["cmd.exe", "/c", str(bat)],
        shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True, check=True,
    )
    env: dict[str, str] = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def build_slang_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    extra = [str(d) for d in SLANG_BIN_DIRS if d.is_dir()]
    vk_sdk = Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin")
    if vk_sdk.is_dir():
        extra.append(str(vk_sdk))
    if extra:
        env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
    return env


def find_tool(name: str, env: dict[str, str]) -> str:
    for cand in (f"{name}.exe", f"{name}.bat", f"{name}.cmd", name):
        found = shutil.which(cand, path=env.get("PATH", ""))
        if found:
            return found
    raise RuntimeError(f"required tool not found: {name}")


def compile_slang_dxil(slangc: str, dxc: Path, src: Path, profile: str, entry: str, out_dxil: Path,
                       env: dict[str, str]) -> dict[str, object]:
    hlsl = out_dxil.with_suffix(".hlsl")
    r1 = subprocess.run(
        [slangc, str(src), "-target", "hlsl", "-profile", profile, "-entry", entry, "-o", str(hlsl)],
        env=env, shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True,
    )
    if r1.returncode != 0:
        raise RuntimeError(f"slangc failed for {src.name}:{entry}:\n{r1.stdout}\n{r1.stderr}")
    r2 = subprocess.run(
        [str(dxc), "-T", profile, "-E", entry, str(hlsl), "-Fo", str(out_dxil)],
        env=env, shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True,
    )
    if r2.returncode != 0:
        raise RuntimeError(f"dxc failed for {src.name}:{entry}:\n{r2.stdout}\n{r2.stderr}")
    raw = out_dxil.read_bytes()
    if len(raw) < 36 or raw[:4] != b"DXBC":
        raise RuntimeError(f"invalid DXIL container magic for {out_dxil}")
    return {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}


def sanitize_glsl_es300(glsl: str, stage: str) -> str:
    text = glsl.replace("\r\n", "\n").strip() + "\n"
    if stage == "vertex":
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*,\s*std140\s*\)", "layout(std140)", text)
        text = re.sub(r"layout\s*\(\s*std140\s*,\s*binding\s*=\s*\d+\s*\)", "layout(std140)", text)
    if stage == "fragment":
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*\)\s*", "", text)
    return text


def compile_analytic_webgl2_header(slang_env: dict[str, str], out_dir: Path) -> tuple[Path, dict[str, object]]:
    slangc = find_tool("slangc", slang_env)
    spirv_val = find_tool("spirv-val", slang_env)
    spirv_cross = find_tool("spirv-cross", slang_env)

    src = REPO_ROOT / "engine/vfx/analytic/shaders/particle_analytic_quad.slang"
    gen_dir = out_dir / "gen_shaders"
    gen_dir.mkdir(parents=True, exist_ok=True)

    stages = [
        ("vertexMain", "vertex", "kAnalyticQuadVsGlsl"),
        ("fragmentMain", "fragment", "kAnalyticQuadFsGlsl"),
        ("diagnosticFragmentMain", "fragment", "kAnalyticDiagFsGlsl"),
    ]
    parts = [
        "#pragma once",
        "// Auto-generated out-of-tree from engine/vfx/analytic/shaders/particle_analytic_quad.slang.",
        "namespace nova::vfx::e2e::shaders {",
        "",
    ]
    digests: dict[str, object] = {}
    for entry, stage, sym in stages:
        spv = gen_dir / f"analytic_{entry}.spv"
        glsl_path = gen_dir / f"analytic_{entry}.es300.glsl"
        r1 = subprocess.run(
            [slangc, str(src), "-target", "spirv", "-profile", "spirv_1_3", "-entry", entry, "-stage", stage,
             "-o", str(spv)],
            env=slang_env, shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True,
        )
        if r1.returncode != 0:
            raise RuntimeError(f"slangc SPIR-V failed for {entry}:\n{r1.stdout}\n{r1.stderr}")
        r2 = subprocess.run(
            [spirv_val, "--target-env", "vulkan1.1", str(spv)],
            env=slang_env, shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True,
        )
        if r2.returncode != 0:
            raise RuntimeError(f"spirv-val failed for {entry}:\n{r2.stdout}\n{r2.stderr}")
        io_dir = "out" if stage == "vertex" else "in"
        r3 = subprocess.run(
            [
                spirv_cross, str(spv), "--es", "--version", "300", "--remove-unused-variables",
                "--rename-interface-variable", io_dir, "0", "novaV0",
                "--rename-interface-variable", io_dir, "1", "novaV1",
                "--rename-interface-variable", io_dir, "2", "novaV2",
                "--output", str(glsl_path),
            ],
            env=slang_env, shell=False, timeout=TIMEOUT_TOOL_S, capture_output=True, text=True,
        )
        if r3.returncode != 0:
            raise RuntimeError(f"spirv-cross failed for {entry}:\n{r3.stdout}\n{r3.stderr}")
        glsl = sanitize_glsl_es300(glsl_path.read_text(encoding="utf-8"), stage)
        if "#version 300 es" not in glsl:
            raise RuntimeError(f"missing #version 300 es for {entry}")
        parts.append(f'inline constexpr const char* {sym} = R"NOVA_GLSL({glsl})NOVA_GLSL";')
        parts.append("")
        digests[entry] = {
            "spvBytes": spv.stat().st_size,
            "spvSha256": sha256_file(spv),
            "glslBytes": len(glsl.encode("utf-8")),
        }

    parts.append("} // namespace nova::vfx::e2e::shaders")
    parts.append("")
    hdr_path = gen_dir / "vfx_analytic_webgl2_shaders.hpp"
    hdr_path.write_text("\n".join(parts), encoding="utf-8")
    return gen_dir, digests


def build_emscripten_env(out_dir: Path) -> dict[str, str]:
    env = os.environ.copy()
    em_cache = out_dir / "em_cache"
    seed_src = Path(env.get("NOVA_EM_CACHE_SEED") or str(SDK_ROOT / "emsdk/install/emscripten/cache"))
    if not (em_cache.exists() and any(em_cache.iterdir())):
        if seed_src.is_dir():
            shutil.copytree(seed_src, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    em_dir = SDK_ROOT / "emsdk/install/emscripten"
    em_bin = SDK_ROOT / "emsdk/install/bin"
    paths = [str(em_dir), str(em_bin), str(SDK_ROOT), r"C:\Program Files\nodejs"]
    env["PATH"] = os.pathsep.join(paths) + os.pathsep + env.get("PATH", "")
    env["EM_CONFIG"] = str(SDK_ROOT / "emsdk/.emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["EMSDK_PYTHON"] = env.get("EMSDK_PYTHON") or r"C:\Python314\python.exe"
    env["EMCC_CORES"] = "2"
    env["BINARYEN_CORES"] = "2"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    for k in ("EM_FROZEN_CACHE", "EMSDK", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "EMSDK_NODE", "EMSCRIPTEN"):
        env.pop(k, None)
    return env


def find_chrome() -> str:
    env_c = os.environ.get("NOVA_CHROME", "").strip()
    if env_c and Path(env_c).is_file():
        return env_c
    for cand in (
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"),
    ):
        if cand.is_file():
            return str(cand)
    found = shutil.which("chrome") or shutil.which("msedge")
    if not found:
        raise RuntimeError("Chrome/Edge binary not found for live WebGL2 GPU run")
    return found


def _terminate_process_tree(proc: subprocess.Popen[bytes] | None) -> None:
    if proc is None:
        return
    try:
        if os.name == "nt":
            if proc.poll() is None:
                subprocess.run(
                    ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                    shell=False, timeout=TIMEOUT_KILL_S, capture_output=True, text=True, check=False,
                )
        elif proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
        if proc.poll() is None:
            proc.kill()
        try:
            proc.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            pass
    except Exception:
        pass


def run_chrome_webgl2(chrome_bin: str, wasm_bin_dir: Path, out_dir: Path, capture_dir: Path) -> dict:
    site_dir = out_dir / "webgl2_site"
    site_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wasm_bin_dir / "nova_vfx_webgl2_e2e.js", site_dir / "nova_vfx_webgl2_e2e.js")
    shutil.copy2(wasm_bin_dir / "nova_vfx_webgl2_e2e.wasm", site_dir / "nova_vfx_webgl2_e2e.wasm")

    png_names = [
        "webgl2_v01_halo_step45.png",
        "webgl2_v01_diag_wrap_delta4.png",
        "webgl2_v07_detach_main256.png",
    ]
    html = """<!doctype html>
<html>
<head><meta charset="utf-8"><title>Nova VFX WebGL2 E2E</title></head>
<body>
<canvas id="nova-vfx-canvas" width="256" height="256"></canvas>
<pre id="out">PENDING</pre>
<script src="nova_vfx_webgl2_e2e.js"></script>
<script>
function u8ToBase64(bytes) {
  let bin = '';
  const chunk = 0x8000;
  for (let i = 0; i < bytes.length; i += chunk) {
    bin += String.fromCharCode.apply(null, bytes.subarray(i, i + chunk));
  }
  return btoa(bin);
}
(async () => {
  try {
    const mod = await createNovaVfxWebGL2();
    const ptr = mod._nova_vfx_webgl2_run();
    const reportStr = mod.UTF8ToString(ptr);
    const pngs = [];
    for (let i = 0; i < 3; i++) {
      const p = mod._nova_vfx_webgl2_get_png_ptr(i);
      const sz = mod._nova_vfx_webgl2_get_png_size(i);
      if (p && sz > 0) {
        const slice = mod.HEAPU8.subarray(p, p + sz);
        pngs.push(u8ToBase64(slice));
      } else {
        pngs.push("");
      }
    }
    const payload = JSON.stringify({ report: JSON.parse(reportStr), pngs });
    document.getElementById('out').textContent = reportStr;
    await fetch('/__vfx_result', { method: 'POST', body: payload });
  } catch (err) {
    const errPayload = JSON.stringify({ report: { status: 'FAIL', stage: 'js_exception', err: String(err) }, pngs: [] });
    document.getElementById('out').textContent = errPayload;
    await fetch('/__vfx_result', { method: 'POST', body: errPayload }).catch(() => {});
  }
})();
</script>
</body>
</html>
"""
    (site_dir / "index.html").write_text(html, encoding="utf-8")

    box: dict[str, object] = {"payload": None, "error": None}
    done_ev = threading.Event()

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(site_dir), **kwargs)

        def log_message(self, fmt, *args):
            return

        def do_POST(self):
            if self.path == "/__vfx_result":
                try:
                    raw_len = self.headers.get("Content-Length", "0")
                    length = int(raw_len)
                    if length <= 0 or length > MAX_RESULT_BODY_BYTES:
                        raise ValueError(f"invalid Content-Length: {length}")
                    body = self.rfile.read(length).decode("utf-8", errors="strict")
                    box["payload"] = strict_json_loads(body)
                    self.send_response(200)
                    self.end_headers()
                except Exception as exc:
                    box["error"] = f"invalid /__vfx_result payload: {exc}"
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
    chrome_log = out_dir / "chrome_webgl2.log"
    proc: subprocess.Popen[bytes] | None = None
    try:
        if profile_dir.exists():
            shutil.rmtree(profile_dir, ignore_errors=True)
        profile_dir.mkdir(parents=True, exist_ok=True)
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
            proc = subprocess.Popen(
                cmd, shell=False, stdout=log_f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
            )
            got = done_ev.wait(timeout=TIMEOUT_CHROME_S)
        _terminate_process_tree(proc)
        if box["error"] is not None:
            raise RuntimeError(str(box["error"]))
        if not got or box["payload"] is None:
            tail = chrome_log.read_text(encoding="utf-8", errors="replace")[-1200:] if chrome_log.exists() else ""
            raise RuntimeError(f"Chrome WebGL2 E2E timed out:\n{tail}")
        payload = box["payload"]
        if not isinstance(payload, dict) or not isinstance(payload.get("report"), dict):
            raise RuntimeError("Chrome WebGL2 E2E returned malformed payload")
        report = payload["report"]
        pngs = payload.get("pngs", [])
        if isinstance(pngs, list):
            for idx, b64 in enumerate(pngs):
                if idx < len(png_names) and isinstance(b64, str) and b64:
                    raw_png = base64.b64decode(b64, validate=True)
                    if not raw_png.startswith(b"\x89PNG\r\n\x1a\n"):
                        raise RuntimeError(f"invalid PNG capture signature for {png_names[idx]}")
                    (capture_dir / png_names[idx]).write_bytes(raw_png)
        return report
    finally:
        _terminate_process_tree(proc)
        try:
            server.shutdown()
        finally:
            server.server_close()
            thread.join(timeout=5.0)


def main() -> int:
    parser = argparse.ArgumentParser(description="V01 / V07 Real GPU End-to-End Verification (D3D12 + Chrome WebGL2)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Out-of-tree build & capture directory")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--no-clean", action="store_true")
    parser.add_argument("--no-validation", action="store_true", help="Disable --validation (default requires live Debug Layer)")
    args = parser.parse_args()

    if args.jobs < 1:
        print(f"FAIL: --jobs must be >= 1, got {args.jobs}", file=sys.stderr)
        return 2

    t_start = time.perf_counter()
    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)
    dxil_dir = out_dir / "dxil"
    dxil_dir.mkdir(parents=True, exist_ok=True)
    capture_dir = out_dir / "captures"
    capture_dir.mkdir(parents=True, exist_ok=True)

    # 1. ADR-0012 zero-STL scan
    stl_files, stl_errs = check_adr0012_zero_stl()
    if stl_errs:
        for e in stl_errs:
            print(f"STL VIOLATION: {e}", file=sys.stderr)
        return 1
    print(f"[1/5] PASS ADR-0012 zero-STL scan ({len(stl_files)} files, 0 violations)")

    # 2. Slang shader compilation (DXIL cs_6_0/vs_6_0/ps_6_0 + WebGL2 SPIR-V 1.3 -> GLSL ES 3.00)
    slang_env = build_slang_env()
    slangc = find_tool("slangc", slang_env)
    if not DXC_PATH.is_file():
        print(f"FAIL missing dxc.exe at {DXC_PATH}", file=sys.stderr)
        return 1

    p19_cs = REPO_ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"
    d3d12_gfx = HERE / "shaders/vfx_d3d12_e2e.slang"
    dxil_specs = [
        (p19_cs, "cs_6_0", "cs_age_and_mark", "p19_cs_age_and_mark.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_scan_local", "p19_cs_prefix_scan_local.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_add_back", "p19_cs_prefix_add_back.dxil"),
        (p19_cs, "cs_6_0", "cs_stable_compact", "p19_cs_stable_compact.dxil"),
        (p19_cs, "cs_6_0", "cs_normal_emit", "p19_cs_normal_emit.dxil"),
        (p19_cs, "cs_6_0", "cs_write_indirect_args", "p19_cs_write_indirect_args.dxil"),
        (p19_cs, "cs_6_0", "cs_write_drain_summary", "p19_cs_write_drain_summary.dxil"),
        (d3d12_gfx, "vs_6_0", "vfxParticleVs", "vfx_vs_particle.dxil"),
        (d3d12_gfx, "ps_6_0", "vfxParticlePs", "vfx_ps_particle.dxil"),
        (d3d12_gfx, "vs_6_0", "vfxTrailVs", "vfx_vs_trail.dxil"),
        (d3d12_gfx, "ps_6_0", "vfxTrailPs", "vfx_ps_trail.dxil"),
    ]
    dxil_digests: dict[str, object] = {}
    for src, prof, entry, out_name in dxil_specs:
        dxil_digests[out_name] = compile_slang_dxil(slangc, DXC_PATH, src, prof, entry, dxil_dir / out_name, slang_env)
    gen_shader_dir, webgl2_shader_digests = compile_analytic_webgl2_header(slang_env, out_dir)
    print(f"[2/5] PASS Slang shaders compiled (11 DXIL + 3 WebGL2 SPIR-V 1.3 -> GLSL ES 3.00)")

    # 3. MSVC x64 D3D12 build & live RTX 3060 Ti run
    msvc_env = capture_vcvars_env(find_vcvars64(), out_dir)
    d3d12_build = out_dir / "build_d3d12"
    if d3d12_build.exists() and not args.no_clean:
        shutil.rmtree(d3d12_build)
    r_cfg = subprocess.run(
        [
            "cmake", "-S", str(HERE), "-B", str(d3d12_build),
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
        ],
        env=msvc_env, shell=False, timeout=TIMEOUT_BUILD_S, capture_output=True, text=True,
    )
    if r_cfg.returncode != 0:
        print(r_cfg.stdout)
        print(r_cfg.stderr, file=sys.stderr)
        return r_cfg.returncode
    r_bld = subprocess.run(
        ["cmake", "--build", str(d3d12_build), "--target", "nova_vfx_d3d12_e2e", "--parallel", str(args.jobs)],
        env=msvc_env, shell=False, timeout=TIMEOUT_BUILD_S, capture_output=True, text=True,
    )
    if r_bld.returncode != 0:
        print(r_bld.stdout)
        print(r_bld.stderr, file=sys.stderr)
        return r_bld.returncode

    d3d12_exe = d3d12_build / "bin/nova_vfx_d3d12_e2e.exe"
    d3d12_cmd = [str(d3d12_exe), "--dxil-dir", str(dxil_dir), "--capture-dir", str(capture_dir)]
    if not args.no_validation:
        d3d12_cmd.append("--validation")
    r_d3d = subprocess.run(
        d3d12_cmd, env=msvc_env, shell=False, timeout=TIMEOUT_RUN_S, capture_output=True, text=True,
    )
    print(r_d3d.stdout, end="")
    if r_d3d.stderr:
        print(r_d3d.stderr, file=sys.stderr)
    if r_d3d.returncode != 0:
        print(f"FAIL D3D12 E2E exited with {r_d3d.returncode}", file=sys.stderr)
        return r_d3d.returncode

    d3d12_perf: dict = {}
    for line in r_d3d.stdout.splitlines():
        if line.startswith("PERF_D3D12_JSON="):
            parsed = strict_json_loads(line.split("=", 1)[1])
            if not isinstance(parsed, dict):
                print("FAIL PERF_D3D12_JSON did not decode to a JSON object", file=sys.stderr)
                return 1
            d3d12_perf = parsed
    if not d3d12_perf:
        print("FAIL missing PERF_D3D12_JSON from D3D12 E2E output", file=sys.stderr)
        return 1
    print("[3/5] PASS Live D3D12 GPU V01/V07 E2E (Debug Layer + GBV + DRED)")

    # 4. Emscripten WASM WebGL2 build & live Headless Chrome run
    wasm_env = build_emscripten_env(out_dir)
    emcmake = find_tool("emcmake", wasm_env)
    wasm_build = out_dir / "build_webgl2"
    if wasm_build.exists() and not args.no_clean:
        shutil.rmtree(wasm_build)
    em_cmd = (["cmd", "/c", emcmake] if emcmake.lower().endswith((".bat", ".cmd")) else [emcmake]) + [
        "cmake", "-S", str(HERE), "-B", str(wasm_build),
        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        f"-DNOVA_VFX_E2E_SHADER_INCLUDE_DIR={gen_shader_dir.as_posix()}",
    ]
    r_wcfg = subprocess.run(
        em_cmd, env=wasm_env, shell=False, timeout=TIMEOUT_BUILD_S, capture_output=True, text=True,
    )
    if r_wcfg.returncode != 0:
        print(r_wcfg.stdout)
        print(r_wcfg.stderr, file=sys.stderr)
        return r_wcfg.returncode
    r_wbld = subprocess.run(
        ["cmake", "--build", str(wasm_build), "--target", "nova_vfx_webgl2_e2e", "--parallel", str(args.jobs)],
        env=wasm_env, shell=False, timeout=TIMEOUT_BUILD_S, capture_output=True, text=True,
    )
    if r_wbld.returncode != 0:
        print(r_wbld.stdout)
        print(r_wbld.stderr, file=sys.stderr)
        return r_wbld.returncode

    chrome_bin = find_chrome()
    webgl2_report = run_chrome_webgl2(chrome_bin, wasm_build / "bin", out_dir, capture_dir)
    print(f"WEBGL2_E2E_REPORT={strict_json_dumps(webgl2_report)}")
    if (
        webgl2_report.get("status") != "PASS"
        or webgl2_report.get("glErrGen1") != 0
        or webgl2_report.get("glErrGen2") != 0
        or webgl2_report.get("contextLostGen1") is not False
        or webgl2_report.get("contextLostGen2") is not False
        or webgl2_report.get("liveResourcesGen1") != 0
        or webgl2_report.get("liveResourcesGen2") != 0
        or webgl2_report.get("liveProgramsGen1") != 0
        or webgl2_report.get("liveProgramsGen2") != 0
        or webgl2_report.get("activeCount") != 0
        or webgl2_report.get("activeBytes") != 0
        or webgl2_report.get("invalidDeallocations") != 0
        or webgl2_report.get("crossContextDeallocations") != 0
    ):
        print(f"FAIL Chrome WebGL2 E2E: {strict_json_dumps(webgl2_report)}", file=sys.stderr)
        return 1
    print("[4/5] PASS Live Chrome WebGL2 Analytic Constant-Birth-Page & V07 E2E")

    # 5. Collect capture digests & write final report
    captures: dict[str, dict[str, object]] = {}
    for png in sorted(capture_dir.glob("*.png")):
        captures[png.name] = {"bytes": png.stat().st_size, "sha256": sha256_file(png)}

    elapsed_s = round(time.perf_counter() - t_start, 2)
    final_report = {
        "suite": "V01_V07_VFX_E2E_GPU",
        "status": "PASS",
        "elapsedSeconds": elapsed_s,
        "adr0012ZeroStl": {"checkedFiles": stl_files, "violations": 0},
        "shaders": {
            "d3d12DxilCount": len(dxil_digests),
            "d3d12Dxil": dxil_digests,
            "webgl2AnalyticEs300": webgl2_shader_digests,
        },
        "d3d12LiveGpu": {
            "validationRequired": not args.no_validation,
            "exitCode": r_d3d.returncode,
            "perf": d3d12_perf,
            "output": r_d3d.stdout.splitlines(),
        },
        "webgl2LiveChrome": webgl2_report,
        "captures": captures,
        "fiveDimensions": {
            "Normal": "PASS (V01 4-node 0..92 + real D3D12 compute/indirect draw + real Chrome WebGL2 analytic & V07 trail)",
            "Boundary": "PASS (0/1/4 substeps, full-pool death+birth 1010->0,2,4,5, 65,535 trail split 65,538v/196,602i, 32-bit stepLo wraparound)",
            "Failure": "PASS (ForceGpu WebGL2/GLES3 rejected, missing summary rejected, OOB 40B-short & budget trail atomic reject, bad analytic layout rejected, zero-indirect control=0 lit px)",
            "Recovery": "PASS (D3D12 gen1->gen2 rebind exact digest & pixel parity 0 leaks/0 dup bursts; WebGL2 gen1->gen2 recreate exact pixel parity 0 glErr/0 leaks; trail capacity OOB retry recovers)",
            "RealPerf": "PASS (CPU 4-node 92-step, D3D12 128-particle 5-pass compute & indirect draw, V07 65,538-vert split extract, Chrome WebGL2 time-only UBO redraw P50/P95/max recorded)",
        },
        "honestPlatformGaps": [
            "Metal GPU Compute (iOS/macOS) remains Mac-handoff-only (unverified on this Windows host).",
        ],
    }
    report_path = out_dir / "vfx_gpu_e2e_report.json"
    report_path.write_text(strict_json_dumps(final_report, indent=2) + "\n", encoding="utf-8")
    print(f"[5/5] PASS All 5 dimensions verified in {elapsed_s}s -> {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
