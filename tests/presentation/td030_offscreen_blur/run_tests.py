"""Wave 2 TD-030 (Dynamic Camera-Driven Offscreen RTs & Recovery) + TD-020 (Path A/B/C Blur & Capture) Runner.

Named run_tests.py (NOT verify.py) to keep tests/final-review inventory uncategorized=0.
Runs strictly out-of-tree and executes:
  1. ADR-0012 Zero-STL static audit across all owned TD-030 / TD-020 C++ files.
  2. Native MSVC build & execution of nova_td030_offscreen_blur_tests (5 dimensions on NullDevice + RmlUi 6.1).
  3. Emscripten WASM build & Node execution of nova_td030_offscreen_blur_tests.js (5 dimensions on WASM).
  4. Emscripten WebGL2 build & Headless Chrome execution of nova_td030_webgl2_tests.js (real WebGL2 GPU pixels).
"""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
from typing import Any

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_td030_offscreen_blur"
VCVARS64 = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
EMSDK_ENV_PS1 = Path(r"C:\nv41sdk\env.ps1")


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def run_cmd(cmd: list[str], *, cwd: Path, env: dict[str, str] | None = None, label: str = "cmd",
            timeout: float = 600.0) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"{label} failed (rc={proc.returncode}): {' '.join(cmd)}\n"
            f"--- stdout ---\n{proc.stdout[-3000:]}\n--- stderr ---\n{proc.stderr[-3000:]}"
        )
    return proc


def load_msvc_env() -> dict[str, str]:
    env = os.environ.copy()
    if shutil.which("cl.exe", path=env.get("PATH")):
        return env
    require(VCVARS64.is_file(), f"MSVC vcvars64.bat not found at {VCVARS64}")
    proc = subprocess.run(
        f'call "{VCVARS64}" >nul && set',
        shell=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60.0,
    )
    require(proc.returncode == 0, f"Failed to load vcvars64.bat: {proc.stderr}")
    out_env = env.copy()
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k:
                out_env[k] = v
    return out_env


def load_emsdk_env(em_cache: Path) -> dict[str, str]:
    env = os.environ.copy()
    if shutil.which("emcmake.bat", path=env.get("PATH")) or shutil.which("emcmake", path=env.get("PATH")):
        out_env = env
    else:
        require(EMSDK_ENV_PS1.is_file(), f"EMSDK env.ps1 not found at {EMSDK_ENV_PS1}")
        ps_cmd = f'. "{EMSDK_ENV_PS1}"; Get-ChildItem Env: | ForEach-Object {{ "$($_.Name)=$($_.Value)" }}'
        proc = subprocess.run(
            ["powershell.exe", "-NoProfile", "-Command", ps_cmd],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=180.0,
        )
        require(proc.returncode == 0, f"Failed to source {EMSDK_ENV_PS1}: {proc.stderr}")
        out_env = env.copy()
        for line in proc.stdout.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                if k:
                    out_env["PATH" if k.upper() == "PATH" else k] = v

    libc_marker = em_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a"
    if not libc_marker.is_file():
        candidates = []
        seed = out_env.get("NOVA_EM_CACHE_SEED", "").strip()
        if seed:
            candidates.append(Path(seed))
        candidates.append(Path(r"C:\nv41sdk\emsdk\install\emscripten\cache"))
        candidates.append(Path(r"C:\nv41sdk\emsdk\upstream\emscripten\cache"))
        seeded = False
        for cand in candidates:
            if cand.is_dir() and (cand / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file():
                if em_cache.exists():
                    shutil.rmtree(em_cache, ignore_errors=True)
                shutil.copytree(cand, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
                seeded = True
                break
        if not seeded:
            em_cache.mkdir(parents=True, exist_ok=True)

    out_env["EM_CACHE"] = str(em_cache)
    return out_env


def find_tool(name: str, env: dict[str, str]) -> str:
    for cand in (f"{name}.bat", f"{name}.cmd", f"{name}.exe", name):
        found = shutil.which(cand, path=env.get("PATH"))
        if found:
            return found
    raise RuntimeError(f"Required tool '{name}' not found in PATH")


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


def run_zero_stl_audit() -> dict[str, Any]:
    spec = importlib.util.spec_from_file_location("nova_check_docs", REPO_ROOT / "scripts" / "check_docs.py")
    require(spec is not None and spec.loader is not None, "Cannot load scripts/check_docs.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)

    targets = [
        REPO_ROOT / "engine/runtime_2d/renderer_2d.hpp",
        REPO_ROOT / "engine/runtime_2d/renderer_2d.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_render.cpp",
        HERE / "test_td030_offscreen_blur.cpp",
        HERE / "test_td030_webgl2.cpp",
    ]
    violations: list[str] = []
    for path in targets:
        rel = path.relative_to(REPO_ROOT).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        violations.extend(list(mod.cpp_violations(rel, text)))
    require(not violations, f"ADR-0012 STL violations: {violations}")
    return {"status": "PASS", "checkedFiles": len(targets), "violations": 0}


def run_native_msvc(out_dir: Path) -> dict[str, Any]:
    build_dir = out_dir / "build_msvc"
    cmake = find_tool("cmake", os.environ.copy())
    exe = build_dir / "nova_td030_offscreen_blur_tests.exe"
    need_configure = not (build_dir / "build.ninja").is_file()

    if shutil.which("cl.exe"):
        env = os.environ.copy()
        if need_configure:
            run_cmd(
                [cmake, "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_C_COMPILER=cl.exe", "-DCMAKE_CXX_COMPILER=cl.exe"],
                cwd=REPO_ROOT, env=env, label="cmake-configure-msvc",
            )
        run_cmd([cmake, "--build", str(build_dir), "--target", "nova_td030_offscreen_blur_tests", "-j", "4"],
                cwd=REPO_ROOT, env=env, label="cmake-build-msvc")
        require(exe.is_file(), f"Missing native test binary: {exe}")
        res = run_cmd([str(exe)], cwd=build_dir, env=env, label="run-native-msvc")
    else:
        require(VCVARS64.is_file(), f"MSVC vcvars64.bat not found at {VCVARS64}")
        run_bat = out_dir / "run_td030_msvc.cmd"
        lines = [
            "@echo off",
            f'call "{VCVARS64}" >nul',
            "if errorlevel 1 exit /b 1",
        ]
        if need_configure:
            lines.extend([
                f'"{cmake}" -S "{HERE}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl.exe -DCMAKE_CXX_COMPILER=cl.exe',
                "if errorlevel 1 exit /b 2",
            ])
        lines.extend([
            f'"{cmake}" --build "{build_dir}" --target nova_td030_offscreen_blur_tests -j 4',
            "if errorlevel 1 exit /b 3",
            f'"{exe}"',
            "if errorlevel 1 exit /b 4",
        ])
        run_bat.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")
        res = run_cmd(["cmd.exe", "/d", "/c", str(run_bat)], cwd=REPO_ROOT, label="run-native-msvc", timeout=900.0)

    require("PASS nova_td030_offscreen_blur_tests" in res.stdout, f"Unexpected output:\n{res.stdout}")
    return {
        "status": "PASS",
        "backend": "NullDevice (Native MSVC host)",
        "stdout": [ln for ln in res.stdout.strip().splitlines() if ln.startswith(("PERF_", "PASS ", "FAIL "))],
    }


def run_wasm_and_webgl2(out_dir: Path, *, skip_chrome: bool) -> dict[str, Any]:
    em_cache = out_dir / "em_cache"
    wasm_env = load_emsdk_env(em_cache)
    build_dir = out_dir / "build_wasm"
    emcmake = find_tool("emcmake", wasm_env)
    cmake = find_tool("cmake", wasm_env)
    node = find_tool("node", wasm_env)

    if not (build_dir / "build.ninja").is_file():
        run_cmd(
            [
                emcmake, cmake, "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DNOVA_BUILD_TD030_WEBGL2=ON",
            ],
            cwd=REPO_ROOT,
            env=wasm_env,
            label="emcmake-configure",
            timeout=600.0,
        )
    run_cmd(
        [cmake, "--build", str(build_dir), "--target", "nova_td030_offscreen_blur_tests", "nova_td030_webgl2_tests",
         "-j", "4"],
        cwd=REPO_ROOT,
        env=wasm_env,
        label="emcmake-build",
        timeout=1200.0,
    )

    wasm_js = build_dir / "nova_td030_offscreen_blur_tests.js"
    require(wasm_js.is_file(), f"Missing WASM Node test JS: {wasm_js}")
    node_res = run_cmd([node, str(wasm_js)], cwd=build_dir, env=wasm_env, label="run-wasm-node")
    require("PASS nova_td030_offscreen_blur_tests" in node_res.stdout, f"WASM Node failed:\n{node_res.stdout}")

    out: dict[str, Any] = {
        "wasmNodeNullDevice": {
            "status": "PASS",
            "backend": "NullDevice (Emscripten wasm32 Node)",
            "stdout": node_res.stdout.strip().splitlines(),
        }
    }

    if skip_chrome:
        out["webgl2ChromeGpu"] = {"status": "SKIPPED", "reason": "--skip-chrome specified"}
        return out

    chrome_bin = find_chrome()
    require(chrome_bin is not None, "Chrome/Edge executable not found for WebGL2 GPU pixel verification")
    bin_dir = build_dir / "bin"
    webgl_js = bin_dir / "nova_td030_webgl2_tests.js"
    require(webgl_js.is_file(), f"Missing WebGL2 JS artifact: {webgl_js}")

    index_html = """<!doctype html>
<html><head><meta charset="utf-8"><title>TD-030/TD-020 WebGL2 Verify</title></head>
<body>
<canvas id="canvas" width="320" height="192"></canvas>
<script src="/nova_td030_webgl2_tests.js"></script>
<script>
(async () => {
  try {
    const mod = await createNovaTd030WebGL2();
    const ptr = mod._nova_td030_webgl2_run();
    const report = mod.UTF8ToString(ptr);
    await fetch('/result', { method: 'POST', body: report });
  } catch (e) {
    await fetch('/result', { method: 'POST', body: 'FAIL exception=' + String(e) });
  }
})();
</script>
</body></html>
"""

    done_ev = threading.Event()
    result_box: dict[str, str | None] = {"report": None}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:
            return

        def do_GET(self) -> None:
            if self.path == "/" or self.path == "/index.html":
                body = index_html.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            rel = self.path.lstrip("/").split("?", 1)[0]
            fpath = (bin_dir / rel).resolve()
            if fpath.is_file() and fpath.is_relative_to(bin_dir.resolve()):
                data = fpath.read_bytes()
                ctype = "application/wasm" if fpath.suffix == ".wasm" else "application/javascript"
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            self.send_response(404)
            self.end_headers()

        def do_POST(self) -> None:
            if self.path == "/result":
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8", errors="replace")
                result_box["report"] = body
                self.send_response(200)
                self.end_headers()
                done_ev.set()
                return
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
    chrome_log = out_dir / "chrome_td030_webgl2.log"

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
            proc = subprocess.Popen(cmd, stdout=log_f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
            got = done_ev.wait(timeout=90.0)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)
        log_tail = chrome_log.read_text(encoding="utf-8", errors="replace")[-1500:] if chrome_log.exists() else ""
        require(got and result_box["report"] is not None, f"Chrome WebGL2 timed out:\n{log_tail}")
        report_line = result_box["report"] or ""
        require(report_line.startswith("PASS "), f"Chrome WebGL2 pixel verification failed: {report_line}")
        out["webgl2ChromeGpu"] = {
            "status": "PASS",
            "backend": "WebGL2 (Headless Chrome ANGLE GPU)",
            "report": report_line,
        }
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        server.shutdown()
        server.server_close()

    return out


def main() -> int:
    parser = argparse.ArgumentParser(description="Run TD-030 & TD-020 verification suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Out-of-tree output directory")
    parser.add_argument("--skip-wasm", action="store_true", help="Skip Emscripten WASM & WebGL2 Chrome runs")
    parser.add_argument("--skip-chrome", action="store_true", help="Skip WebGL2 Headless Chrome run")
    args = parser.parse_args()

    out_dir = args.output.resolve()
    require(not out_dir.is_relative_to(REPO_ROOT), f"Output dir must be out-of-tree: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    report: dict[str, Any] = {
        "suite": "td030_offscreen_blur",
        "outputDir": str(out_dir),
    }
    print("[1/3] Running ADR-0012 Zero-STL static audit...")
    report["zeroStl"] = run_zero_stl_audit()

    print("[2/3] Building & running native MSVC 5-dimension suite (NullDevice + RmlUi 6.1)...")
    report["nativeMsvc"] = run_native_msvc(out_dir)

    if not args.skip_wasm:
        print("[3/3] Building & running Emscripten WASM (Node) + Headless Chrome WebGL2 GPU pixel suite...")
        report.update(run_wasm_and_webgl2(out_dir, skip_chrome=args.skip_chrome))
    else:
        report["wasmNodeNullDevice"] = {"status": "SKIPPED", "reason": "--skip-wasm"}
        report["webgl2ChromeGpu"] = {"status": "SKIPPED", "reason": "--skip-wasm"}

    report_path = out_dir / "td030_offscreen_blur_report.json"
    report_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
