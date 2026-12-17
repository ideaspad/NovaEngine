#!/usr/bin/env python3
"""Reproducible live WebGL2 verification for TASK-003-01 Wave 4 (GL-01..GL-11).

Builds the WebGL2 backend as Emscripten wasm32, executes its test harness in
Headless Chrome against a real WebGL2 context served over local HTTP, and also
checks the native standalone public header, header include purity, docs/STL
checks and the scripts regression suite. All outputs stay under:
  C:/AA/.temp/NovaEngine/TASK-003-01/webgl2-20261215
"""

from __future__ import annotations

import argparse
import http.server
import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[5]
WEBGL2_ROOT = Path(__file__).resolve().parent
PUBLIC_HEADER = WEBGL2_ROOT / "webgl2_device.hpp"
INTERNAL_HEADER = WEBGL2_ROOT / "webgl2_internal.hpp"
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-003-01/webgl2-20261215")

WRAPPER_CMAKE = """cmake_minimum_required(VERSION 3.22)
project(NovaEngineWebGL2Verify LANGUAGES CXX)
set(NOVA_REPO_ROOT "{repo_root}")
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
set(NOVA_BUILD_RHI_TESTS OFF)
set(NOVA_STRICT_WARNINGS ON)
set(_saved_source_dir "${{CMAKE_SOURCE_DIR}}")
set(CMAKE_SOURCE_DIR "${{NOVA_REPO_ROOT}}")
include("${{NOVA_REPO_ROOT}}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${{_saved_source_dir}}")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/rendering/rhi" "${{CMAKE_BINARY_DIR}}/rhi_build")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/rendering/rhi/backends/webgl2" "${{CMAKE_BINARY_DIR}}/webgl2_build")
"""

HARNESS_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><title>Nova WebGL2 Backend Tests</title></head>
<body>
<canvas id="nova-webgl2-fixture" width="65" height="37"></canvas>
<script>
window.__lostSeen = false;
window.__restoredSeen = false;
window.__novaLoseExt = null;
const novaCanvas = document.getElementById('nova-webgl2-fixture');
novaCanvas.addEventListener('webglcontextlost', function (e) {
  e.preventDefault();
  window.__lostSeen = true;
}, false);
novaCanvas.addEventListener('webglcontextrestored', function () {
  window.__restoredSeen = true;
}, false);
</script>
<script src="nova_webgl2_tests.js"></script>
<script>
(async function () {
  const logs = [];
  const waitFor = async function (predicate, timeoutMs) {
    const start = Date.now();
    while (!predicate()) {
      if (Date.now() - start > timeoutMs) return false;
      await new Promise(function (resolve) { setTimeout(resolve, 10); });
    }
    return true;
  };
  const result = {
    phase1: -1, phase2: -1, lostEvent: false, restoredEvent: false,
    logs: logs, glInfo: null, error: null
  };
  try {
    const module = await createNovaWebGL2Tests({
      print: function (text) { const s = String(text); logs.push(s); console.log(s); },
      printErr: function (text) { const s = 'STDERR: ' + String(text); logs.push(s); console.error(s); }
    });
    result.phase1 = module._nova_webgl2_phase1();
    result.lostEvent = await waitFor(function () { return window.__lostSeen; }, 4000);
    if (window.__novaLoseExt) {
      window.__novaLoseExt.restoreContext();
    }
    result.restoredEvent = await waitFor(function () { return window.__restoredSeen; }, 6000);
    result.phase2 = module._nova_webgl2_phase2();
    const gl = novaCanvas.getContext('webgl2');
    if (gl) {
      const dbg = gl.getExtension('WEBGL_debug_renderer_info');
      result.glInfo = {
        version: gl.getParameter(gl.VERSION),
        shadingLanguageVersion: gl.getParameter(gl.SHADING_LANGUAGE_VERSION),
        vendor: gl.getParameter(gl.VENDOR),
        renderer: gl.getParameter(gl.RENDERER),
        unmaskedVendor: dbg ? gl.getParameter(dbg.UNMASKED_VENDOR_WEBGL) : null,
        unmaskedRenderer: dbg ? gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) : null,
        maxTextureImageUnits: gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS),
        maxUniformBufferBindings: gl.getParameter(gl.MAX_UNIFORM_BUFFER_BINDINGS),
        uniformBufferOffsetAlignment: gl.getParameter(gl.UNIFORM_BUFFER_OFFSET_ALIGNMENT),
        isContextLost: gl.isContextLost()
      };
    }
  } catch (e) {
    result.error = String(e) + '\\n' + (e && e.stack ? e.stack : '');
    logs.push('JS_ERROR: ' + result.error);
  }
  try {
    await fetch('/result', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(result)
    });
  } catch (e) {
    console.error('POST failed', e);
  }
  document.title = 'DONE';
})();
</script>
</body></html>
"""

FORBIDDEN_PUBLIC_HEADER_INCLUDE = re.compile(
    r"#\s*include\s*[<\"](GLES|GL/|GLES2|GLES3|webgl|emscripten/|SDL|GLFW|imgui|"
    r"vulkan|d3d|dxgi|Metal/|vector|string|optional|functional|memory|array|map|"
    r"unordered_map|set|algorithm|limits|utility|type_traits|atomic|mutex|thread|"
    r"cstdio|cstdlib|cstdint|cstring|iostream|sstream)[>\"]",
    re.IGNORECASE,
)
ALLOWED_PUBLIC_INCLUDE = re.compile(
    r'#\s*include\s*"(device/|memory/|sequence/|text/|binding/|resources/|commands/|sync/|webgl2_device\.hpp)'
)


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def run_command(command, cwd=None, timeout=300, name=None, logs_dir=None):
    values = wrap_command(command)
    readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
    try:
        completed = subprocess.run(
            values,
            cwd=str(cwd) if cwd is not None else None,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        if logs_dir is not None and name is not None:
            (logs_dir / f"{name}.log").write_text(
                f"command: {readable}\nexception: {exc}\n", encoding="utf-8", newline="\n"
            )
        return readable, -1, "", str(exc)
    if logs_dir is not None and name is not None:
        (logs_dir / f"{name}.log").write_text(
            f"command: {readable}\nexit: {completed.returncode}\n--- stdout ---\n{completed.stdout}\n"
            f"--- stderr ---\n{completed.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
    return readable, completed.returncode, completed.stdout, completed.stderr


def first_line(text):
    for line in text.splitlines():
        if line.strip():
            return line.strip()
    return ""


class ResultServer:
    def __init__(self, serve_dir):
        self.serve_dir = Path(serve_dir).resolve()
        self.result = None
        self.body = None
        self.event = threading.Event()
        self.requests = []
        server_self = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                server_self.requests.append(fmt % args)

            def do_GET(self):
                name = "harness.html" if self.path in ("/", "") else self.path.split("?", 1)[0].lstrip("/")
                candidate = (server_self.serve_dir / name).resolve()
                try:
                    candidate.relative_to(server_self.serve_dir)
                except ValueError:
                    self.send_error(403)
                    return
                if not candidate.is_file():
                    self.send_error(404)
                    return
                data = candidate.read_bytes()
                content_type = "application/octet-stream"
                if candidate.suffix == ".html":
                    content_type = "text/html; charset=utf-8"
                elif candidate.suffix == ".js":
                    content_type = "application/javascript; charset=utf-8"
                elif candidate.suffix == ".wasm":
                    content_type = "application/wasm"
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(data)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                server_self.body = body.decode("utf-8", "replace")
                try:
                    server_self.result = json.loads(server_self.body)
                except json.JSONDecodeError:
                    server_self.result = {"error": "invalid JSON result", "raw": server_self.body}
                self.send_response(200)
                self.send_header("Content-Length", "2")
                self.end_headers()
                self.wfile.write(b"OK")
                server_self.event.set()

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self):
        self.thread.start()

    def stop(self):
        try:
            self.httpd.shutdown()
        except Exception:
            pass
        try:
            self.httpd.server_close()
        except Exception:
            pass


def find_chrome():
    env = os.environ.get("NOVA_CHROME")
    candidates = []
    if env:
        candidates.append(Path(env))
    candidates.extend(
        [
            Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
            Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
            Path(r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"),
            Path(r"C:\Program Files\Microsoft\Edge\Application\msedge.exe"),
        ]
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def file_version(path):
    try:
        completed = subprocess.run(
            [
                "powershell",
                "-NoProfile",
                "-Command",
                f"(Get-Item -LiteralPath '{path}').VersionInfo.ProductVersion",
            ],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=20,
        )
        if completed.returncode == 0 and completed.stdout.strip():
            return completed.stdout.strip().splitlines()[-1].strip()
    except Exception:
        pass
    return None


def scan_header(path):
    problems = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for line_number, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if stripped.startswith("#include"):
            if FORBIDDEN_PUBLIC_HEADER_INCLUDE.search(stripped) or not ALLOWED_PUBLIC_INCLUDE.search(stripped):
                problems.append(f"{path.name}:{line_number}: disallowed include: {stripped}")
    for token in ("std::", "GLES", "GL/gl", "webgl2.h", "emscripten/", "gl3.h", "SDL_", "glfw", "vulkan"):
        if token in text:
            problems.append(f"{path.name}: forbidden token '{token}'")
    return problems


def write_wrapper(output):
    wrapper_dir = output / "cmake_wrapper"
    wrapper_dir.mkdir(parents=True, exist_ok=True)
    (wrapper_dir / "CMakeLists.txt").write_text(
        WRAPPER_CMAKE.format(repo_root=REPO_ROOT.as_posix()), encoding="utf-8", newline="\n"
    )
    return wrapper_dir


def cleanup_output(output):
    output.mkdir(parents=True, exist_ok=True)
    for name in (
        "wasm",
        "native",
        "logs",
        "cmake_wrapper",
        "header_probes",
        "chrome-profile",
    ):
        target = output / name
        if target.exists():
            shutil.rmtree(target)
    (output / "logs").mkdir(parents=True, exist_ok=True)


def parse_summary(logs):
    pattern = re.compile(
        r"NOVA_WEBGL2_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)"
    )
    for line in logs:
        match = pattern.search(line)
        if match:
            return {
                "cases": int(match.group(1)),
                "checks": int(match.group(2)),
                "failures": int(match.group(3)),
                "failed_cases": int(match.group(4)),
            }
    return None


def parse_pixel_line(logs, prefix):
    for line in logs:
        if line.startswith(prefix):
            match = re.search(r"\((\d+),(\d+),(\d+),(\d+)\)", line)
            if match:
                return tuple(int(value) for value in match.groups())
    return None


def parse_int_line(logs, prefix, key):
    for line in logs:
        if line.startswith(prefix):
            match = re.search(rf"{re.escape(key)}=(\d+)", line)
            if match:
                return int(match.group(1))
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--chrome", type=Path, default=None)
    args = parser.parse_args(argv)
    output = args.output.resolve()
    cleanup_output(output)
    logs_dir = output / "logs"
    failures = []
    notes = []

    def fail(message):
        failures.append(message)
        print(f"FAIL {message}")

    def record(condition, message):
        if condition:
            print(f"PASS {message}")
        else:
            fail(message)
        return condition

    cmake = shutil.which("cmake")
    emcmake = shutil.which("emcmake")
    emxx = shutil.which("em++")
    gxx = shutil.which("g++")
    python = sys.executable
    chrome = args.chrome.resolve() if args.chrome else find_chrome()
    for label, value in (
        ("cmake", cmake),
        ("emcmake", emcmake),
        ("em++", emxx),
        ("g++", gxx),
        ("chrome", chrome),
    ):
        if not value or (isinstance(value, Path) and not value.is_file()):
            fail(f"required tool missing: {label}")
    if failures:
        return 1

    wrapper_dir = write_wrapper(output)
    wasm_dir = output / "wasm"
    native_dir = output / "native"

    # ---- Emscripten wasm32 build ------------------------------------------
    _, code, out, err = run_command(
        [emcmake, "cmake", "-S", wrapper_dir, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
        name="wasm_configure",
        logs_dir=logs_dir,
    )
    record(code == 0, f"wasm configure exit={code}")
    if code != 0:
        fail(f"wasm configure failed: {err[-1000:]}")

    _, code, out, err = run_command(
        [cmake, "--build", wasm_dir, "--target", "nova_webgl2_tests"],
        name="wasm_build",
        logs_dir=logs_dir,
    )
    record(code == 0, f"wasm build exit={code}")
    if code != 0:
        fail(f"wasm build failed: {err[-1500:]}")

    # ---- Native header probe build/run ------------------------------------
    _, code, out, err = run_command(
        [cmake, "-S", wrapper_dir, "-B", native_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_CXX_COMPILER=g++"],
        name="native_configure",
        logs_dir=logs_dir,
    )
    record(code == 0, f"native configure exit={code}")
    _, code, out, err = run_command(
        [cmake, "--build", native_dir, "--target", "nova_rhi_webgl2_header_probe"],
        name="native_build",
        logs_dir=logs_dir,
    )
    record(code == 0, f"native header probe build exit={code}")
    native_probe = native_dir / "bin" / "nova_rhi_webgl2_header_probe.exe"
    native_probe_ok = False
    if native_probe.is_file():
        _, code, out, err = run_command([native_probe], name="native_header_probe", logs_dir=logs_dir)
        native_probe_ok = code == 0 and "webgl2_header_probe PASS" in out
        record(native_probe_ok, f"native header probe run exit={code}: {first_line(out)}")
    else:
        fail(f"native header probe binary missing: {native_probe}")

    # ---- Serve and run in Headless Chrome (real WebGL2) -------------------
    serve_dir = wasm_dir / "bin"
    harness_path = serve_dir / "harness.html"
    wasm_js = serve_dir / "nova_webgl2_tests.js"
    wasm_bin = serve_dir / "nova_webgl2_tests.wasm"
    record(wasm_js.is_file() and wasm_bin.is_file(), "wasm artifacts nova_webgl2_tests.js + .wasm exist")
    if not (wasm_js.is_file() and wasm_bin.is_file()):
        fail("missing wasm test artifacts")
    else:
        harness_path.write_text(HARNESS_HTML, encoding="utf-8", newline="\n")
        server = ResultServer(serve_dir)
        server.start()
        profile_dir = output / "chrome-profile"
        url = f"http://127.0.0.1:{server.port}/"
        chrome_cmd = [
            chrome,
            "--headless=new",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-background-networking",
            f"--user-data-dir={profile_dir}",
            url,
        ]
        chrome_stdout_path = logs_dir / "chrome_stdout.log"
        chrome_stderr_path = logs_dir / "chrome_stderr.log"
        with chrome_stdout_path.open("wb") as out_file, chrome_stderr_path.open("wb") as err_file:
            proc = subprocess.Popen(chrome_cmd, stdout=out_file, stderr=err_file)
            server.event.wait(120)
            if proc.poll() is None:
                if os.name == "nt":
                    subprocess.run(
                        ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                        capture_output=True,
                        timeout=20,
                    )
                else:
                    proc.terminate()
                try:
                    proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    proc.kill()
        server.stop()
        (logs_dir / "http_requests.log").write_text("\n".join(server.requests) + "\n", encoding="utf-8")
        result = server.result
        record(result is not None, "headless Chrome posted result to local server")
        if result is None:
            fail(f"no result from Chrome; stderr tail: {chrome_stderr_path.read_text(encoding='utf-8', errors='replace')[-1200:]}")
            result = {}
        (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")
        logs = result.get("logs", []) if isinstance(result, dict) else []
        (output / "webgl2_test_output.txt").write_text("\n".join(logs) + "\n", encoding="utf-8", newline="\n")
        record(not result.get("error"), "browser harness reported no JS error")
        if result.get("error"):
            fail(f"browser error: {result.get('error')}")
        record(result.get("phase1") == 0, f"phase1 exit={result.get('phase1')}")
        record(result.get("phase2") == 0, f"phase2 exit={result.get('phase2')}")
        record(bool(result.get("lostEvent")) and bool(result.get("restoredEvent")),
               f"real WEBGL_lose_context lost/restored events: lost={result.get('lostEvent')} restored={result.get('restoredEvent')}")
        summary = parse_summary(logs)
        record(summary is not None and summary["cases"] == 11 and summary["failures"] == 0 and summary["failed_cases"] == 0,
               f"test summary: {summary}")
        for case_id in [f"GL-{number:02d}" for number in range(1, 12)]:
            record(any(line.startswith(f"PASS {case_id}") for line in logs), f"{case_id} passed")
        record(any("NOVA_WEBGL2_TESTS PASS" in line for line in logs), "NOVA_WEBGL2_TESTS PASS marker")

        gl_info = result.get("glInfo") or {}
        renderer = gl_info.get("unmaskedRenderer") or gl_info.get("renderer") or ""
        version = gl_info.get("version") or ""
        record(bool(renderer) and bool(version) and gl_info.get("isContextLost") is False,
               f"live WebGL2 context info: version={version!r} renderer={renderer!r}")
        record("WebGL 2" in version or "OpenGL ES 3.0" in version,
               "live context reports WebGL 2 / OpenGL ES 3.0")
        record(any("GL01_LIMITS" in line for line in logs), "GL-01 probed limits logged")
        record(parse_int_line(logs, "GL02_HEAP_GROWTH", "grew") == 1, "GL-02 WASM heap growth logged")
        record(parse_int_line(logs, "GL02_HEAP_GROWTH", "after") is not None and
               (parse_int_line(logs, "GL02_HEAP_GROWTH", "after") or 0) >
               (parse_int_line(logs, "GL02_HEAP_GROWTH", "before") or 0),
               "GL-02 HEAPU8 length increased after growth allocation")
        record(parse_int_line(logs, "GL09_SCISSOR", "white_pixels") == 55, "GL-09 scissor top-left translation 55 pixels")
        record(parse_int_line(logs, "GL09_VIEWPORT", "white_pixels") == 200, "GL-09 viewport top-left translation 200 pixels")
        record(any("GL11_RESTORED_PIXELS_MATCH=1" in line for line in logs),
               "GL-11 restored reference pixels match exactly")
        corners = {
            "TL": (255, 0, 0, 255),
            "TR": (0, 255, 0, 255),
            "BL": (0, 0, 255, 255),
            "BR": (255, 255, 0, 255),
        }
        corner_logs = {}
        for pass_prefix in ("GL09_RESAMPLE", "GL11_REF", "GL11_RESTORED"):
            for corner_name, expected in corners.items():
                actual = parse_pixel_line(logs, f"{pass_prefix}_{corner_name}")
                corner_logs[f"{pass_prefix}_{corner_name}"] = actual
                record(actual == expected, f"{pass_prefix}_{corner_name}={actual} expected={expected}")
        (output / "readback_corners.json").write_text(
            json.dumps(corner_logs, indent=2) + "\n", encoding="utf-8", newline="\n"
        )

    # ---- Standalone public header compile + include purity ----------------
    probes = output / "header_probes"
    probes.mkdir(parents=True, exist_ok=True)
    header_probe_cpp = probes / "public_header_probe.cpp"
    header_probe_cpp.write_text('#include "webgl2_device.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    header_flags = [
        "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
        "-I", REPO_ROOT / "engine" / "foundation",
        "-I", REPO_ROOT / "engine" / "rendering" / "rhi",
        "-I", WEBGL2_ROOT,
        "-fsyntax-only",
        header_probe_cpp,
    ]
    _, code_gxx, out_g, err_g = run_command([gxx, *header_flags], name="header_gxx", logs_dir=logs_dir)
    record(code_gxx == 0, f"public webgl2_device.hpp standalone g++ compile exit={code_gxx}")
    if code_gxx != 0:
        fail(f"g++ public header compile failed: {err_g[-1200:]}")
    _, code_emxx, out_e, err_e = run_command([emxx, *header_flags], name="header_emxx", logs_dir=logs_dir)
    record(code_emxx == 0, f"public webgl2_device.hpp standalone em++ compile exit={code_emxx}")
    if code_emxx != 0:
        fail(f"em++ public header compile failed: {err_e[-1200:]}")

    header_problems = scan_header(PUBLIC_HEADER)
    record(not header_problems, "public header scan: no GL/Emscripten/STL include or token leakage")
    for problem in header_problems:
        fail(f"public header scan: {problem}")
    internal_problems = scan_header(INTERNAL_HEADER)
    record(not internal_problems, "internal header scan: no GL/Emscripten/STL include or token leakage")
    for problem in internal_problems:
        fail(f"internal header scan: {problem}")

    # Negative control: injected GLES include into a public header copy must be
    # rejected by both the compiler and the header scanner.
    injected_dir = probes / "injected"
    injected_dir.mkdir(parents=True, exist_ok=True)
    injected_header = injected_dir / "webgl2_device_bad.hpp"
    injected_header.write_text(
        PUBLIC_HEADER.read_text(encoding="utf-8") + '\n#include <GLES3/gl3.h>\n', encoding="utf-8"
    )
    injected_scan = scan_header(injected_header)
    record(bool(injected_scan), "negative control: header scanner flags injected GLES3 include")
    injected_probe = probes / "injected_probe.cpp"
    injected_probe.write_text(
        '#include "webgl2_device_bad.hpp"\nint main() { return 0; }\n', encoding="utf-8"
    )
    _, code_neg, _, _ = run_command(
        [gxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
         "-I", REPO_ROOT / "engine" / "foundation", "-I", REPO_ROOT / "engine" / "rendering" / "rhi",
         "-I", injected_dir, "-fsyntax-only", injected_probe],
        name="negative_gles_include",
        logs_dir=logs_dir,
    )
    record(code_neg != 0, f"negative control: injected GLES include rejected by compiler exit={code_neg}")

    # ---- Repository checks ------------------------------------------------
    _, code_docs, out_docs, err_docs = run_command(
        [python, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT, name="check_docs", logs_dir=logs_dir
    )
    record(code_docs == 0, f"scripts/check_docs.py exit={code_docs}")
    docs_last_line = first_line("\n".join(out_docs.strip().splitlines()[-1:])) if out_docs.strip() else ""
    if out_docs.strip():
        notes.append(out_docs.strip().splitlines()[-1])
    _, code_tests, out_tests, err_tests = run_command(
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
        name="scripts_unittest",
        logs_dir=logs_dir,
    )
    record(code_tests == 0, f"python -B -m unittest discover -s scripts exit={code_tests}")
    unittest_text = (out_tests + "\n" + err_tests).strip()
    unittest_tail = "\n".join(unittest_text.splitlines()[-3:]) if unittest_text else ""

    # Version info
    _, _, emcc_version_out, _ = run_command([emxx, "--version"], name="emxx_version", logs_dir=logs_dir)
    _, _, gxx_version_out, _ = run_command([gxx, "--version"], name="gxx_version", logs_dir=logs_dir)
    _, _, cmake_version_out, _ = run_command([cmake, "--version"], name="cmake_version", logs_dir=logs_dir)
    chrome_version = file_version(chrome) if chrome else None

    summary_payload = {
        "output_root": str(output),
        "chrome": {"path": str(chrome) if chrome else None, "version": chrome_version},
        "emscripten": first_line(emcc_version_out),
        "compiler": first_line(gxx_version_out),
        "cmake": first_line(cmake_version_out),
        "python": sys.version.split()[0],
        "browser_result": {
            "phase1": (server.result or {}).get("phase1") if "server" in locals() else None,
            "phase2": (server.result or {}).get("phase2") if "server" in locals() else None,
            "lostEvent": (server.result or {}).get("lostEvent") if "server" in locals() else None,
            "restoredEvent": (server.result or {}).get("restoredEvent") if "server" in locals() else None,
            "glInfo": (server.result or {}).get("glInfo") if "server" in locals() else None,
            "error": (server.result or {}).get("error") if "server" in locals() else None,
        },
        "test_summary": parse_summary((server.result or {}).get("logs", [])) if "server" in locals() and isinstance(server.result, dict) else None,
        "native_header_probe": native_probe_ok,
        "public_header_gxx_exit": code_gxx,
        "public_header_emxx_exit": code_emxx,
        "header_scan_problems": header_problems + internal_problems,
        "check_docs_exit": code_docs,
        "check_docs_note": docs_last_line,
        "scripts_unittest_exit": code_tests,
        "scripts_unittest_tail": unittest_tail,
        "notes": notes,
        "failures": failures,
        "result": "PASS" if not failures else "FAIL",
    }
    (output / "verification_summary.json").write_text(
        json.dumps(summary_payload, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    print("----")
    print(f"Output root: {output}")
    print(f"Summary: {output / 'verification_summary.json'}")
    for note in notes:
        print(f"NOTE {note}")
    for failure in failures:
        print(f"FAILURE {failure}")
    print("RESULT " + summary_payload["result"])
    return 0 if summary_payload["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
