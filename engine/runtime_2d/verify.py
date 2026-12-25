#!/usr/bin/env python3
"""Independent verification suite for engine/runtime_2d (ADR-0021: WASM + WebGL2).

Verifies:
  1. Static audits:
     - 0 references to examples/ inside engine/runtime_2d/
     - 0 references to nova_save / save_system_2d / engine/save inside engine/runtime_2d/
     - 0 references to nova_animation / engine/animation / anim:: inside engine/runtime_2d/ (ADR-0020)
     - 0 references to retired Win32 runtime paths (NOVA_UI_WIN32_GDI / Win32GlyphRasterizer / test_runtime_2d_vulkan)
     - Strict zero-STL across all public headers & core C++ (regex + scripts/check_docs.cpp_violations)
  2. Offline Slang shader parity (SPIR-V 1.3 + spirv-val + GLSL ES 3.00)
  3. Public header isolation (-H trace via em++: zero STL, zero RmlUi, zero daScript, zero animation,
     zero Vulkan/GL, zero Windows.h)
  4. Emscripten wasm32 (isolated EM_CACHE + RmlUi 6.1 + daScript 0.6.6 + WebGL2):
     - nova_runtime_2d_purity_probe.js
     - Required child programs from ci/runtime2d_cases.py (independent of the in-process suites)
    - nova_runtime_2d_tests.js in Node.js (named test suites, 0 failures, 0 leaks, linker map audit)
  5. Headless Chrome WebGL2 GPU verification:
     - nova_runtime_2d_webgl2_verify.js in Headless Chrome WebGL2 (real WebGL2 pixel readback,
       external PNG load/replace/fallback pixel diff, 0 per-frame WaitIdle, 0 GL errors, 0 leaks, linker map audit)
  6. Scripts unit tests (python -B -m unittest discover -s scripts -p "test_*.py")
"""

from __future__ import annotations

import argparse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import threading

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
BASE_TEMP = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = BASE_TEMP / "engine_runtime_2d"
TOOLCHAIN_ROOT = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(BASE_TEMP / "TASK-008-03/toolchain")))
RMLUI_DIR = Path(os.environ.get("RMLUI_SOURCE_DIR") or str(BASE_TEMP / "deps/rmlui-58c75153"))
DASCRIPT_DIR = Path(os.environ.get("DASCRIPT_DIR") or str(BASE_TEMP / "deps/dascript-886801f9"))

STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|memory|functional|algorithm|iterator|iostream|sstream|fstream|"
    r"regex|filesystem|optional|variant|any|tuple|array)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple)\b)"
)

FORBIDDEN_TRACE_RE = re.compile(
    r"[/\\](windows\.h|vulkan\w*\.h|gl\.h|glfw3?\.h|SDL\w*\.h|RmlUi[/\\]|daScript[/\\]|"
    r"engine[/\\]animation[/\\]|animation\.hpp|anim_data_loader\.hpp|"
    r"bits/stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h|"
    r"bits/basic_string\.h|vector|string|string_view|map|unordered_map|unordered_set|"
    r"iostream|sstream|fstream|regex|filesystem)(?:[\r\n]|$)",
    re.I | re.M,
)

EXAMPLES_REF_RE = re.compile(
    # The module's own tests/ sources remain legal. Exclude imports of repository
    # examples, shared fixtures and external suites, regardless of project names.
    r"\bexamples[/\\]|\btests[/\\](?:fixtures|performance|\w+_correctness|\w+_e2e)\b|(?:\.\.[/\\]){2,}tests[/\\]",
    re.I,
)
SAVE_REF_RE = re.compile(r"\bnova_save\b|\bsave_system_2d\b|engine[/\\]save", re.I)
ANIM_REF_RE = re.compile(
    r"\bnova_animation\b|engine[/\\]animation|\banim::|\banim_data_loader\.hpp\b|\banimation\.hpp\b|"
    r"\bLoadAnimationClipJson\b|\bActiveAnimationClipHash\b|\bActiveAnimationClipName\b|"
    r"\banimClockTick\b|\banimConfirmedMarkers\b|\banimClipHash\b|"
    r"\bClockBank\b|\bTweenScheduler\b|\bAnimationSystem\b|\bLoadedAnimationClip\b",
    re.I,
)
WIN32_REF_RE = re.compile(
    r"\bNOVA_UI_WIN32_GDI\b|\bWin32GlyphRasterizer\b|\btest_runtime_2d_vulkan\b|"
    r"#\s*include\s*<\s*windows\.h\s*>|\bVK_KHR_WIN32_SURFACE_EXTENSION_NAME\b",
    re.I,
)
MAP_ANIM_REF_RE = re.compile(
    r"nova_animation|engine[/\\]animation|anim_data_loader|AnimationSystem|TweenScheduler|ClockBank",
    re.I,
)
SHIPPING_FORBIDDEN_SYM_RE = re.compile(
    r"(?:nova::probe::|LocalProbe|libnova_ai_probe|\bai_probe\b|nova::diag::DebugDraw|\bDebugDraw\b|"
    r"\bScopedCpuZone\b|NullDevice|DesktopGlyphRasterizer|ForTest\b)",
    re.I,
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def resolve_tool(exe: str) -> list[str]:
    if exe.lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", exe]
    return [exe]


def run_checked_cmd(
    cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, label: str = ""
) -> subprocess.CompletedProcess[str]:
    full_cmd = [*resolve_tool(str(cmd[0])), *[str(c) for c in cmd[1:]]]
    res = subprocess.run(full_cmd, cwd=str(cwd) if cwd else None, env=env, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"[{label or 'cmd'}] failed ({res.returncode}): {' '.join(full_cmd)}\n"
            f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )
    return res


def run_cmd(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, label: str = "") -> str:
    res = run_checked_cmd(cmd, cwd, env, label)
    return res.stdout + ("\n" + res.stderr if res.stderr else "")


def run_wasm_suite(node_bin: str, script: Path, wasm_env: dict[str, str]) -> str:
    res = run_checked_cmd([node_bin, str(script)], env=wasm_env, label="wasm_tests")
    # Node emits suite evidence on stdout and runtime diagnostics on stderr.
    # Concatenating the two streams before taking the tail hides the final result.
    expected = "PASS: engine/runtime_2d test suite (0 failures)"
    lines = res.stdout.rstrip("\r\n").splitlines()
    summaries = [line for line in lines if line.startswith(("PASS:", "FAIL:"))]
    require(
        summaries == [expected] and lines[-1] == expected
        and not any(line.startswith(("PASS:", "FAIL:")) for line in res.stderr.splitlines()),
        f"WASM tests failed:\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}",
    )
    return res.stdout


def run_view_lifetime(node_bin: str, build: Path, wasm_env: dict[str, str]) -> str:
    name = "nova_runtime_2d_view_lifetime"
    audit_link_map(build / f"{name}.map")
    res = run_checked_cmd([node_bin, str(build / "bin" / f"{name}.js")], env=wasm_env, label=name)
    expected = "PASS external_view_lifetime"
    lines = res.stdout.splitlines()
    require(
        [line for line in lines if line.startswith(("PASS", "FAIL"))] == [expected]
        and lines[-1] == expected and not any(line.startswith(("PASS", "FAIL")) for line in res.stderr.splitlines()),
        f"External view lifetime checks failed:\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}",
    )
    return expected


def build_wasm_env(em_cache: Path) -> dict[str, str]:
    env = os.environ.copy()
    emsdk = TOOLCHAIN_ROOT / "emsdk"
    em_dir = emsdk / "install/emscripten"
    em_bin = emsdk / "install/bin"
    if not em_dir.exists():
        em_dir = emsdk / "upstream/emscripten"
        em_bin = emsdk / "upstream/bin"
    node_dirs = list((emsdk / "node").glob("*/bin")) if (emsdk / "node").exists() else []
    py_dirs = list((emsdk / "python").glob("*")) if (emsdk / "python").exists() else []
    paths = [str(TOOLCHAIN_ROOT), str(em_dir), str(em_bin)]
    paths.extend(str(d) for d in node_dirs)
    paths.extend(str(d) for d in py_dirs if d.is_dir())
    env["EMSDK"] = env.get("EMSDK") or str(emsdk)
    env["EM_CONFIG"] = env.get("EM_CONFIG") or str(emsdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["RMLUI_SOURCE_DIR"] = env.get("RMLUI_SOURCE_DIR") or str(RMLUI_DIR)
    env["DASCRIPT_DIR"] = env.get("DASCRIPT_DIR") or str(DASCRIPT_DIR)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PATH"] = os.pathsep.join(paths) + os.pathsep + env.get("PATH", "")
    return env


def seed_em_cache(em_cache: Path) -> None:
    if em_cache.exists() and any(em_cache.iterdir()):
        return
    emsdk = TOOLCHAIN_ROOT / "emsdk"
    src_cache = emsdk / "install/emscripten/cache"
    if not src_cache.is_dir():
        src_cache = emsdk / "upstream/emscripten/cache"
    if src_cache.is_dir():
        shutil.copytree(src_cache, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
    else:
        em_cache.mkdir(parents=True, exist_ok=True)


def find_node(wasm_env: dict[str, str]) -> str:
    node = shutil.which("node", path=wasm_env.get("PATH"))
    require(node is not None, "node executable not found in EMSDK toolchain PATH")
    return node


def find_em_tool(name: str, wasm_env: dict[str, str]) -> str:
    for candidate in (f"{name}.bat", f"{name}.cmd", name):
        found = shutil.which(candidate, path=wasm_env.get("PATH"))
        if found is not None:
            return found
    raise RuntimeError(f"{name} not found in EMSDK toolchain PATH")


def find_chrome() -> str | None:
    env_chrome = os.environ.get("NOVA_CHROME", "").strip()
    if env_chrome and Path(env_chrome).exists():
        return env_chrome
    candidates = [
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"),
    ]
    for c in candidates:
        if c.exists():
            return str(c)
    return shutil.which("chrome") or shutil.which("msedge")


def load_check_docs_module():
    spec = importlib.util.spec_from_file_location("nova_check_docs", REPO_ROOT / "scripts/check_docs.py")
    if spec is None or spec.loader is None:
        return None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run_static_audits() -> dict:
    examples_hits = []
    save_hits = []
    anim_hits = []
    win32_hits = []
    stl_hits = []
    checked_files = []
    check_docs_mod = load_check_docs_module()

    cpp_suffixes = {".hpp", ".h", ".inc", ".inl", ".cpp", ".c"}
    audited_suffixes = cpp_suffixes | {".cmake", ".txt", ".slang", ".rml", ".rcss"}
    for p in sorted(HERE.rglob("*")):
        if not p.is_file():
            continue
        if p.name == "verify.py":
            continue
        if p.suffix.lower() not in audited_suffixes:
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        rel = str(p.relative_to(REPO_ROOT)).replace("\\", "/")
        checked_files.append(rel)
        if EXAMPLES_REF_RE.search(text):
            examples_hits.append(rel)
        if SAVE_REF_RE.search(text):
            save_hits.append(rel)
        if ANIM_REF_RE.search(text):
            anim_hits.append(rel)
        if WIN32_REF_RE.search(text):
            win32_hits.append(rel)
        # ADR-0012: script_bridge_das.cpp is the ONLY isolated private bridge TU allowed to include daScript.
        if p.suffix.lower() in cpp_suffixes and p.name != "script_bridge_das.cpp":
            if STL_FORBIDDEN_RE.search(text):
                stl_hits.append(rel)
            if check_docs_mod is not None:
                viols = list(check_docs_mod.cpp_violations(rel, text))
                if viols:
                    stl_hits.extend(viols)

    require(len(examples_hits) == 0, f"Forbidden example or external suite references: {examples_hits}")
    require(len(save_hits) == 0, f"Forbidden save references found: {save_hits}")
    require(len(anim_hits) == 0, f"Forbidden animation references found: {anim_hits}")
    require(len(win32_hits) == 0, f"Forbidden Win32 runtime references found: {win32_hits}")
    require(len(stl_hits) == 0, f"Forbidden STL usage found in own C++: {stl_hits}")
    return {
        "checkedFiles": len(checked_files),
        "examplesRefs": 0,
        "saveRefs": 0,
        "animRefs": 0,
        "win32Refs": 0,
        "stlViolations": 0,
    }


def audit_link_map(map_path: Path) -> dict:
    require(map_path.is_file(), f"Missing linker map file: {map_path}")
    text = map_path.read_text(encoding="utf-8", errors="replace")
    anim_hits = MAP_ANIM_REF_RE.findall(text)
    save_hits = SAVE_REF_RE.findall(text)
    require(len(anim_hits) == 0, f"Linker map {map_path.name} contains forbidden animation refs: {anim_hits[:5]}")
    require(len(save_hits) == 0, f"Linker map {map_path.name} contains forbidden save refs: {save_hits[:5]}")
    return {"map": map_path.name, "animRefs": 0, "saveRefs": 0}


def parse_tagged_json_line(output: str, prefix: str) -> dict:
    for line in output.splitlines():
        s = line.strip()
        if s.startswith(prefix):
            return json.loads(s[len(prefix):])
    raise RuntimeError(f"Missing required tagged JSON line '{prefix}' in output:\n{output[-1500:]}")


def find_nm_tool(wasm_env: dict[str, str]) -> str:
    for name in ("llvm-nm", "emnm"):
        for candidate in (f"{name}.exe", f"{name}.bat", f"{name}.cmd", name):
            found = shutil.which(candidate, path=wasm_env.get("PATH"))
            if found is not None:
                return found
    raise RuntimeError("Neither llvm-nm nor emnm found in EMSDK toolchain PATH")


def run_shipping_isolation_check(wasm_env: dict[str, str], out_dir: Path, emcmake: str, node_bin: str) -> tuple[dict, dict]:
    ship_build = out_dir / "build_wasm_shipping"
    run_cmd(
        [
            emcmake,
            "cmake",
            "-S",
            str(HERE),
            "-B",
            str(ship_build),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DNOVA_SHIPPING=ON",
            "-DNOVA_DIAG_PROFILE_MODE=SHIPPING",
            "-DNOVA_RUNTIME_2D_ENABLE_UI=ON",
            "-DNOVA_RUNTIME_2D_ENABLE_DASCRIPT=OFF",
            "-DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=OFF",
            "-DNOVA_BUILD_RUNTIME_2D_TESTS=OFF",
            "-DNOVA_BUILD_RUNTIME_2D_GPU_VERIFY=OFF",
            "-DNOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE=ON",
        ],
        env=wasm_env,
        label="cmake_wasm_shipping",
    )
    run_cmd(
        ["cmake", "--build", str(ship_build), "--target", "nova_runtime_2d_shipping_probe"],
        env=wasm_env,
        label="build_wasm_shipping",
    )
    ship_out = run_cmd(
        [node_bin, str(ship_build / "bin/nova_runtime_2d_shipping_probe.js")],
        env=wasm_env,
        label="wasm_shipping_probe",
    )
    require("PASS: shipping_probe" in ship_out and "leaks=0" in ship_out, f"Shipping probe failed:\n{ship_out}")
    ship_mods = parse_tagged_json_line(ship_out, "SHIPPING_ACTIVE_MODULES=")
    require(
        ship_mods.get("shippingProfile") is True
        and ship_mods.get("aiProbeCompiled") is False
        and ship_mods.get("aiProbeActive") is False
        and ship_mods.get("debugDrawCompiled") is False
        and ship_mods.get("scopedCpuZoneCompiled") is False,
        f"Unexpected Shipping activeModules: {ship_mods}",
    )

    nm_tool = find_nm_tool(wasm_env)
    archives_to_scan = [
        ship_build / "libnova_runtime_2d.a",
        ship_build / "engine/diagnostics/libnova_diagnostics.a",
        ship_build / "engine/rendering/rhi/libnova_rhi.a",
    ]
    scanned: list[str] = []
    for arc in archives_to_scan:
        require(arc.is_file(), f"Missing Shipping archive for symbol audit: {arc}")
        nm_out = run_cmd([nm_tool, "-C", "--defined-only", str(arc)], env=wasm_env, label=f"nm_{arc.name}")
        bad_syms = SHIPPING_FORBIDDEN_SYM_RE.findall(nm_out)
        require(len(bad_syms) == 0, f"Forbidden dev/debug symbols leaked in Shipping {arc.name}: {bad_syms[:8]}")
        scanned.append(arc.name)

    ship_map = ship_build / "nova_runtime_2d_shipping_probe.map"
    map_audit = audit_link_map(ship_map)
    map_text = ship_map.read_text(encoding="utf-8", errors="replace")
    map_bad = SHIPPING_FORBIDDEN_SYM_RE.findall(map_text)
    require(len(map_bad) == 0, f"Forbidden dev/debug symbols in Shipping linker map: {map_bad[:8]}")

    isolation = {
        "status": "PASS",
        "nmTool": Path(nm_tool).name,
        "scannedArchives": scanned,
        "aiProbeSymbols": 0,
        "debugDrawSymbols": 0,
        "scopedCpuZoneSymbols": 0,
        "mapForbiddenRefs": 0,
        "mapAudit": map_audit,
        "probeOutput": ship_out.strip().splitlines()[-1],
    }
    return isolation, ship_mods


def run_header_isolation_check(wasm_env: dict[str, str], out_dir: Path) -> dict:
    emxx = find_em_tool("em++", wasm_env)
    probe_cpp = HERE / "tests/purity_probe.cpp"
    obj_out = out_dir / "purity_trace.o"
    inc_dirs = [
        HERE,
        REPO_ROOT / "engine/foundation",
        REPO_ROOT / "engine/platform/core",
        REPO_ROOT / "engine/kernel/core",
        REPO_ROOT / "engine/kernel/jobs",
        REPO_ROOT / "engine/rendering",
        REPO_ROOT / "engine/rendering/rhi",
        REPO_ROOT / "engine/rendering/renderer_2d",
        REPO_ROOT / "engine/camera/2d",
        REPO_ROOT / "engine/input",
        REPO_ROOT / "engine/diagnostics",
        REPO_ROOT / "engine/scene",
        REPO_ROOT / "engine/vfx",
    ]
    cmd = [
        *resolve_tool(emxx),
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-exceptions",
        "-fno-rtti",
        "-H",
        "-c",
        str(probe_cpp),
        "-o",
        str(obj_out),
    ]
    for inc in inc_dirs:
        cmd.extend(["-I", str(inc)])
    res = subprocess.run(cmd, env=wasm_env, capture_output=True, text=True)
    require(res.returncode == 0, f"purity_probe compile failed:\n{res.stderr}")
    bad = FORBIDDEN_TRACE_RE.findall(res.stderr)
    require(len(bad) == 0, f"Forbidden headers leaked into runtime_2d public headers: {bad}")
    return {"status": "PASS", "compiler": "em++", "leakedHeaders": 0}


def run_webgl2_chrome_verify(chrome_bin: str, wasm_bin_dir: Path, out_dir: Path) -> dict:
    html_dir = out_dir / "webgl2_site"
    html_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wasm_bin_dir / "nova_runtime_2d_webgl2_verify.js", html_dir / "nova_runtime_2d_webgl2_verify.js")
    shutil.copy2(wasm_bin_dir / "nova_runtime_2d_webgl2_verify.wasm", html_dir / "nova_runtime_2d_webgl2_verify.wasm")
    html = """<!doctype html>
<html>
<head><meta charset="utf-8"><title>Nova Runtime2D WebGL2 Verify</title></head>
<body>
<canvas id="nova-r2d-canvas" width="640" height="384"></canvas>
<pre id="result">PENDING</pre>
<script src="nova_runtime_2d_webgl2_verify.js"></script>
<script>
const postResult = (txt) => fetch('/__nova_r2d_result', { method: 'POST', body: txt }).catch(() => {});
(async () => {
  try {
    const mod = await createNovaRuntime2DWebGL2();
    const yieldFrame = () => new Promise((resolve) => {
      if (typeof requestAnimationFrame === 'function') {
        requestAnimationFrame(() => setTimeout(resolve, 0));
      } else {
        setTimeout(resolve, 4);
      }
    });
    let pending = mod._nova_r2d_webgl2_begin();
    let guard = 0;
    while (pending === 1 && guard < 600) {
      await yieldFrame();
      pending = mod._nova_r2d_webgl2_step();
      guard++;
    }
    const ptr = mod._nova_r2d_webgl2_finish();
    const txt = mod.UTF8ToString(ptr);
    document.getElementById('result').textContent = txt;
    document.title = 'DONE:' + txt;
    await postResult(txt);
  } catch (err) {
    const txt = 'FAIL:JS_EXCEPTION:' + String(err);
    document.getElementById('result').textContent = txt;
    document.title = 'DONE:' + txt;
    await postResult(txt);
  }
})();
</script>
</body>
</html>
"""
    (html_dir / "index.html").write_text(html, encoding="utf-8")

    result_box: dict[str, str | None] = {"report": None}
    done_ev = threading.Event()

    class QuietHandler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(html_dir), **kwargs)

        def log_message(self, format, *args):
            return

        def do_POST(self):
            if self.path == "/__nova_r2d_result":
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8", errors="replace").strip()
                result_box["report"] = body
                self.send_response(200)
                self.end_headers()
                done_ev.set()
            else:
                self.send_response(404)
                self.end_headers()

    server = ThreadingHTTPServer(("127.0.0.1", 0), QuietHandler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    profile_dir = out_dir / "chrome_profile"
    if profile_dir.exists():
        shutil.rmtree(profile_dir, ignore_errors=True)
    profile_dir.mkdir(parents=True, exist_ok=True)
    chrome_log = out_dir / "chrome_webgl2.log"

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
            got_result = done_ev.wait(timeout=60.0)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)
        stderr_tail = chrome_log.read_text(encoding="utf-8", errors="replace")[:1000] if chrome_log.exists() else ""
        require(got_result and result_box["report"] is not None, f"WebGL2 Chrome timed out waiting for result:\n{stderr_tail}")
        report_line = result_box["report"] or ""
        require(report_line.startswith("PASS|"), f"WebGL2 Chrome verification failed: {report_line}")
        return {"status": "PASS", "report": report_line}
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        server.shutdown()
        server.server_close()


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify engine/runtime_2d on Emscripten wasm32 + Chrome WebGL2 (ADR-0021)")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT, help="Temp output directory")
    parser.add_argument("--skip-chrome", action="store_true", help="Skip Headless Chrome WebGL2 run")
    parser.add_argument("--with-check-docs", action="store_true", help="Also run full repo scripts/check_docs.py")
    args = parser.parse_args()

    out_dir: Path = args.out.resolve()
    require(not out_dir.is_relative_to(REPO_ROOT), f"output dir must be out-of-repo: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    report: dict = {"target": "engine/runtime_2d", "platformMatrix": "wasm32-emscripten+webgl2"}

    print("[1/6] Running static zero-examples, zero-save, zero-anim, zero-Win32 & zero-STL audits...")
    report["staticAudits"] = run_static_audits()

    print("[2/6] Checking offline Slang shader parity (SPIR-V 1.3 + GLSL ES 3.00)...")
    run_cmd([sys.executable, "-B", str(HERE / "shaders/compile_shaders.py"), "--check"], cwd=REPO_ROOT, label="shaders")
    report["shaders"] = "PASS"

    env_em_cache = os.environ.get("EM_CACHE")
    em_cache = Path(env_em_cache).resolve() if env_em_cache else (out_dir / "em_cache")
    require(not em_cache.is_relative_to(REPO_ROOT), f"EM_CACHE must be out-of-repo: {em_cache}")
    seed_em_cache(em_cache)
    wasm_env = build_wasm_env(em_cache)

    print("[3/6] Checking public header isolation (-H trace via em++)...")
    report["headerIsolation"] = run_header_isolation_check(wasm_env, out_dir)

    print("[4/6] Building & running Emscripten wasm32 (named development suites + Shipping symbol isolation + WebGL2)...")
    cases = runpy.run_path(str(REPO_ROOT / "ci/runtime2d_cases.py"))
    wasm_build = out_dir / "build_wasm"
    emcmake = find_em_tool("emcmake", wasm_env)

    run_cmd(
        [
            emcmake,
            "cmake",
            "-S",
            str(HERE),
            "-B",
            str(wasm_build),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DNOVA_SHIPPING=OFF",
            "-DNOVA_ENABLE_SPINE=OFF",
            "-DNOVA_DIAG_PROFILE_MODE=DEVELOPMENT",
            "-DNOVA_RUNTIME_2D_ENABLE_UI=ON",
            "-DNOVA_RUNTIME_2D_ENABLE_DASCRIPT=ON",
            "-DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=ON",
            "-DNOVA_BUILD_RUNTIME_2D_TESTS=ON",
            "-DNOVA_BUILD_RUNTIME_2D_GPU_VERIFY=ON",
        ],
        env=wasm_env,
        label="cmake_wasm",
    )
    run_cmd(
        [
            "cmake",
            "--build",
            str(wasm_build),
            "--target",
            "nova_runtime_2d_purity_probe",
            "nova_runtime_2d_tests",
            "nova_runtime_2d_view_lifetime",
            "nova_runtime_2d_webgl2_verify",
            *cases["CASES"],
        ],
        env=wasm_env,
        label="build_wasm",
    )

    node_bin = find_node(wasm_env)
    run_cmd([node_bin, str(wasm_build / "nova_runtime_2d_purity_probe.js")], env=wasm_env, label="wasm_purity")
    wasm_tests_out = run_wasm_suite(node_bin, wasm_build / "bin/nova_runtime_2d_tests.js", wasm_env)
    completed = cases["suite_names"](wasm_tests_out)
    suite_errors = cases["check_suites"](completed, len(completed), wasm_tests_out)
    require(not suite_errors, f"incomplete Runtime2D execution: {suite_errors}")
    for line in cases["suite_evidence"](wasm_tests_out):
        print(line)
    subtests = (
        "touch_pointercancel_hud", "web_pointer_button_touch_cancel", "HudMissingRequiredLocaleKey",
        "hierarchy_world_visibility", "sprite_submit_retry", "snapshot_visibility_rollback", "window_restart", "hud_retry_before_restart",
        "external_view_lifetime",
    )
    evidence = [line.strip() for line in wasm_tests_out.splitlines() if line.strip().startswith("PASS ")]
    evidence.append(run_view_lifetime(node_bin, wasm_build, wasm_env))
    children = cases["run_cases"](wasm_build, node_bin, wasm_env, run_checked_cmd)
    for name in subtests:
        matches = [line for line in evidence if line.startswith(f"PASS {name}")]
        require(len(matches) == 1, f"missing or duplicate WASM subtest: {name}")
        print(matches[0])
    dev_mods = parse_tagged_json_line(wasm_tests_out, "DEV_ACTIVE_MODULES=")
    require(
        dev_mods.get("shippingProfile") is False
        and dev_mods.get("aiProbeCompiled") is True
        and dev_mods.get("aiProbeActive") is True
        and dev_mods.get("debugDrawCompiled") is True
        and dev_mods.get("scopedCpuZoneCompiled") is True,
        f"Unexpected Development activeModules: {dev_mods}",
    )

    shipping_isolation, ship_mods = run_shipping_isolation_check(wasm_env, out_dir, emcmake, node_bin)

    report["wasmTests"] = {
        "status": "PASS",
        "suites": len(completed),
        "inProcessCases": completed,
        "subtestEvidence": evidence,
        "childPrograms": children,
        "mapAudit": audit_link_map(wasm_build / "nova_runtime_2d_tests.map"),
        "outputTail": wasm_tests_out.rstrip("\r\n").splitlines()[-4:],
    }
    report["shippingIsolation"] = shipping_isolation
    report["activeModules"] = {
        "development": dev_mods,
        "shipping": ship_mods,
    }

    chrome_bin = find_chrome()
    if not args.skip_chrome and chrome_bin is not None:
        print("[5/6] Running Headless Chrome WebGL2 GPU verification...")
        gl_res = run_webgl2_chrome_verify(chrome_bin, wasm_build / "bin", out_dir)
        for marker in ("spriteABC=PASS", "diffAfterUploadFailure=0", "hierarchyPixels=PASS"):
            require(marker in gl_res["report"].split("|"), f"missing WebGL2 evidence: {marker}")
        print(gl_res["report"])
        gl_res["mapAudit"] = audit_link_map(wasm_build / "nova_runtime_2d_webgl2_verify.map")
        report["wasmWebGL2Gpu"] = gl_res
    else:
        report["wasmWebGL2Gpu"] = {"status": "SKIPPED", "reason": "chrome unavailable or --skip-chrome"}

    print("[6/6] Running scripts unit tests...")
    scripts_out = run_cmd(
        [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
        label="scripts_unittest",
    )
    repo_checks: dict[str, str] = {"scriptsUnittest": "PASS", "scriptsTail": scripts_out.strip().splitlines()[-1]}
    if args.with_check_docs:
        docs_out = run_cmd([sys.executable, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT, label="check_docs")
        repo_checks["checkDocs"] = docs_out.strip()
    report["repoChecks"] = repo_checks

    report_path = out_dir / "verify_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"ALL CHECKS PASSED. Report written to {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
