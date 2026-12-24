#!/usr/bin/env python3
"""Reproducible live WebGL2 verification for G04 / WP-03 (GL-01..GL-18).

Builds the WebGL2 backend as Emscripten wasm32 (via emcmake+cmake+ninja when
available, or direct em++ fallback when cmake/ninja are absent), executes its
test harness in Headless Chrome against a real WebGL2 context served over local
HTTP (including cross-event-loop fence polling and real WEBGL_lose_context),
verifies Shipping (-DNOVA_SHIPPING=1) symbol purity and 4 KiB stack frames,
checks public/internal header purity, and runs docs/scripts checks.

All outputs default under the OS temp directory (e.g. $TEMP/nova-g04) and stay
strictly outside the repository tree. Always run with `python -B`.
"""

from __future__ import annotations

import argparse
import http.server
import json
import math
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True

MAX_RESULT_BODY_BYTES = 16 * 1024 * 1024
CHROME_RUN_TIMEOUT_SECONDS = 120.0
REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

REPO_ROOT = Path(__file__).resolve().parents[5]
WEBGL2_ROOT = Path(__file__).resolve().parent
RHI_ROOT = WEBGL2_ROOT.parents[1]
FOUNDATION_ROOT = REPO_ROOT / "engine" / "foundation"
PUBLIC_HEADER = WEBGL2_ROOT / "webgl2_device.hpp"
INTERNAL_HEADER = WEBGL2_ROOT / "webgl2_internal.hpp"
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-g04"

DIRECT_WASM_SOURCES = [
    FOUNDATION_ROOT / "nova_foundation.cpp",
    RHI_ROOT / "device" / "rhi_types.cpp",
    RHI_ROOT / "device" / "device_base.cpp",
    RHI_ROOT / "device" / "release_owner.cpp",
    RHI_ROOT / "resources" / "format.cpp",
    RHI_ROOT / "resources" / "descriptors.cpp",
    RHI_ROOT / "resources" / "upload_ring.cpp",
    RHI_ROOT / "resources" / "deferred_deletion.cpp",
    RHI_ROOT / "binding" / "binding.cpp",
    RHI_ROOT / "binding" / "pipeline.cpp",
    RHI_ROOT / "binding" / "pipeline_cache.cpp",
    RHI_ROOT / "commands" / "command_stream.cpp",
    RHI_ROOT / "commands" / "command_encoder.cpp",
    RHI_ROOT / "sync" / "barrier_compiler.cpp",
    RHI_ROOT / "sync" / "tracker.cpp",
    RHI_ROOT / "backends" / "null" / "null_device.cpp",
    WEBGL2_ROOT / "webgl2_device.cpp",
    WEBGL2_ROOT / "webgl2_commands.cpp",
    WEBGL2_ROOT / "tests" / "webgl2_test_main.cpp",
]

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
    phase1: -1, fencePolled: false, beginLoss: -1, phase2: -1,
    lostEvent: false, restoredEvent: false,
    logs: logs, glInfo: null, error: null
  };
  try {
    const module = await createNovaWebGL2Tests({
      print: function (text) { const s = String(text); logs.push(s); console.log(s); },
      printErr: function (text) { const s = 'STDERR: ' + String(text); logs.push(s); console.error(s); }
    });
    result.phase1 = module._nova_webgl2_phase1();
    // Yield across real browser event-loop turns until the GPU fence signals without WaitIdle.
    result.fencePolled = await waitFor(function () {
      return module._nova_webgl2_poll_fence() === 1;
    }, 5000);
    result.beginLoss = module._nova_webgl2_begin_loss();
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

FORBIDDEN_SHIPPING_SYMBOLS = re.compile(
    r"(ForTest|__1::basic_string|__1::vector|__1::unordered_map|__1::shared_ptr|__1::unique_ptr|std::__)",
)


def build_tool_env(output: Path):
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env.setdefault("TEMP", str(output))
    env.setdefault("TMP", str(output))
    home_tc = Path.home() / ".nova_toolchains"
    tc_root = Path(env["NOVA_TOOLCHAIN_ROOT"]) if env.get("NOVA_TOOLCHAIN_ROOT") else home_tc
    if "EM_CONFIG" not in env:
        cfg = tc_root / "emsdk" / ".emscripten"
        if cfg.is_file():
            env["EM_CONFIG"] = str(cfg)
            cache = tc_root / "emsdk" / "cache"
            if cache.is_dir():
                env.setdefault("EM_CACHE", str(cache))
    if "EM_CACHE" not in env:
        dotnet_cache = Path(
            r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache"
        )
        if dotnet_cache.is_dir():
            env["EM_CACHE"] = str(dotnet_cache)
            env.setdefault("EM_FROZEN_CACHE", "1")
    return env, tc_root


def find_emscripten_tool(name: str, tc_root: Path):
    found = shutil.which(name)
    if found:
        return found
    suffixes = [".bat", ".cmd", ".exe", ""] if os.name == "nt" else [""]
    search_dirs = [
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root / "emsdk" / "upstream" / "bin",
        Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\emscripten"),
        Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\bin"),
    ]
    for directory in search_dirs:
        for suffix in suffixes:
            candidate = directory / f"{name}{suffix}"
            if candidate.is_file():
                return str(candidate)
    return None


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def _validate_timeout(timeout):
    if (isinstance(timeout, bool) or not isinstance(timeout, (int, float))
            or not math.isfinite(timeout) or timeout <= 0):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _child_env(env=None, extra=None):
    merged = os.environ.copy() if env is None else dict(env)
    if extra:
        merged.update(extra)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def _is_reparse_or_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & FILE_ATTRIBUTE_REPARSE_POINT)


def validate_output_dir(raw_output, forbidden_roots) -> Path:
    raw_str = os.fspath(raw_output)
    if not isinstance(raw_str, str) or not raw_str or not raw_str.strip():
        raise ValueError("output directory must be a non-empty path")
    if "\x00" in raw_str or any(ord(ch) < 32 or ord(ch) == 127 for ch in raw_str):
        raise ValueError("output directory contains disallowed control or NUL characters")
    raw_path = Path(raw_str)
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"output directory contains invalid colon or ADS syntax: {raw_str}")
    prefix = Path(raw_path.anchor) if raw_path.is_absolute() else Path.cwd()
    rel_parts = raw_path.parts[1:] if raw_path.is_absolute() else raw_path.parts
    for part in rel_parts:
        if part == ".":
            continue
        if part == "..":
            prefix = prefix.parent
            continue
        prefix = prefix / part
        if _is_reparse_or_link(prefix):
            raise ValueError(f"output directory must not traverse symlink or junction: {prefix}")
    candidate = Path(os.path.abspath(raw_str))
    anchor = Path(candidate.anchor) if candidate.anchor else None
    for current in (candidate, *candidate.parents):
        if anchor is not None and current == anchor:
            break
        if sys.platform == "darwin" and str(current) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_or_link(current):
            raise ValueError(f"output directory must not use symlink or junction: {current}")
    if candidate.exists() and not candidate.is_dir():
        raise ValueError(f"output path exists and is not a directory: {candidate}")
    resolved = candidate.resolve(strict=False)
    for path_item in (candidate, resolved):
        if (path_item == path_item.parent
                or (path_item.anchor and path_item == Path(path_item.anchor))
                or len(path_item.parts) <= 1):
            raise ValueError(f"output directory must not be a filesystem or drive root: {path_item}")
    for forbidden in forbidden_roots:
        for forbidden_root in (forbidden, forbidden.resolve()):
            for path_item in (candidate, resolved):
                if path_item.is_relative_to(forbidden_root):
                    raise ValueError(f"output directory must lie outside repository root ({forbidden_root}): {path_item}")
                if forbidden_root.is_relative_to(path_item):
                    raise ValueError(f"output directory must not be an ancestor of repository root ({forbidden_root}): {path_item}")
    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte is not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token):
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def parse_json_strict(text, *, context="JSON"):
    if not isinstance(text, str):
        raise ValueError(f"{context}: expected JSON string")
    if "\x00" in text:
        raise ValueError(f"{context}: NUL byte is not allowed in JSON")
    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_json_object,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{context}: invalid JSON: {exc}") from exc


def run_command(command, cwd=None, timeout=900, name=None, logs_dir=None, env=None):
    _validate_timeout(timeout)
    values = wrap_command(command)
    readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
    run_env = _child_env(env)
    try:
        completed = subprocess.run(
            values,
            cwd=str(cwd) if cwd is not None else None,
            env=run_env,
            shell=False,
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
        self._lock = threading.Lock()
        self._stopped = False
        server_self = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                with server_self._lock:
                    server_self.requests.append(fmt % args)

            def do_GET(self):
                name = "harness.html" if self.path in ("/", "") else self.path.split("?", 1)[0].lstrip("/")
                raw_candidate = server_self.serve_dir / name
                if _is_reparse_or_link(raw_candidate):
                    self.send_error(403)
                    return
                candidate = raw_candidate.resolve()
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
                try:
                    self.send_response(200)
                    self.send_header("Content-Type", content_type)
                    self.send_header("Content-Length", str(len(data)))
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(data)
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass

            def do_POST(self):
                route = self.path.split("?", 1)[0]
                if route != "/result":
                    self.send_error(404)
                    return
                raw_len = self.headers.get("Content-Length", "")
                try:
                    length = int(raw_len)
                except ValueError:
                    self.send_error(400)
                    return
                if length < 0:
                    self.send_error(400)
                    return
                if length > MAX_RESULT_BODY_BYTES:
                    self.send_error(413)
                    return
                body = self.rfile.read(length)
                if len(body) != length or b"\x00" in body:
                    parsed = {"error": "truncated or binary-corrupt JSON result"}
                    decoded = body.decode("utf-8", "replace")
                    status_code = 400
                else:
                    try:
                        decoded = body.decode("utf-8", errors="strict")
                        parsed = parse_json_strict(decoded, context="WebGL2 browser result")
                        if not isinstance(parsed, dict):
                            raise ValueError("expected JSON object")
                        status_code = 200
                    except (UnicodeDecodeError, ValueError) as exc:
                        decoded = body.decode("utf-8", "replace")
                        parsed = {"error": f"invalid JSON result: {exc}", "raw": decoded}
                        status_code = 400
                with server_self._lock:
                    if not server_self.event.is_set():
                        server_self.body = decoded
                        server_self.result = parsed
                        server_self.event.set()
                try:
                    payload = b"OK" if status_code == 200 else b"ERR"
                    self.send_response(status_code)
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.httpd.daemon_threads = True
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self):
        self.thread.start()

    def stop(self):
        with self._lock:
            if self._stopped:
                return
            self._stopped = True
        try:
            self.httpd.shutdown()
        except Exception:
            pass
        try:
            self.httpd.server_close()
        except Exception:
            pass
        if self.thread.is_alive():
            self.thread.join(timeout=5.0)

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.stop()
        return False


def _terminate_process_tree(proc, env):
    if proc is None:
        return
    if proc.poll() is None:
        if os.name == "nt":
            try:
                subprocess.run(
                    ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                    capture_output=True,
                    env=_child_env(env),
                    shell=False,
                    timeout=20,
                )
            except (OSError, subprocess.TimeoutExpired):
                try:
                    proc.terminate()
                except OSError:
                    pass
        else:
            try:
                proc.terminate()
            except OSError:
                pass
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            try:
                proc.kill()
            except OSError:
                pass
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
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
                "(Get-Item -LiteralPath $env:NOVA_VERSION_PATH).VersionInfo.ProductVersion",
            ],
            env=_child_env(extra={"NOVA_VERSION_PATH": str(path)}),
            shell=False,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=20,
        )
        if completed.returncode == 0 and completed.stdout.strip():
            return completed.stdout.strip().splitlines()[-1].strip()
    except (OSError, subprocess.TimeoutExpired):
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
        "shipping",
        "logs",
        "cmake_wrapper",
        "header_probes",
        "chrome-profile",
    ):
        target = output / name
        if _is_reparse_or_link(target):
            raise ValueError(f"refusing to clean symlink or junction inside output directory: {target}")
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


def build_wasm_direct(emxx: str, wasm_dir: Path, logs_dir: Path, env: dict):
    bin_dir = wasm_dir / "bin"
    obj_dir = wasm_dir / "obj"
    bin_dir.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)
    compile_flags = [
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-fno-exceptions",
        "-fno-rtti",
        "-Wframe-larger-than=4096",
        "-I", str(FOUNDATION_ROOT),
        "-I", str(RHI_ROOT),
        "-I", str(WEBGL2_ROOT),
        "-I", str(WEBGL2_ROOT / "tests"),
    ]
    objects = []
    for src in DIRECT_WASM_SOURCES:
        obj = obj_dir / f"{src.stem}.o"
        objects.append(str(obj))
        _, code, _, err = run_command(
            [emxx, *compile_flags, "-c", str(src), "-o", str(obj)],
            name=f"direct_compile_{src.stem}",
            logs_dir=logs_dir,
            env=env,
        )
        if code != 0:
            return code, f"compile failed for {src.name}: {err[-1200:]}"
    out_js = bin_dir / "nova_webgl2_tests.js"
    link_cmd = [
        emxx,
        "-O2",
        "-sMODULARIZE=1",
        "-sEXPORT_NAME=createNovaWebGL2Tests",
        "-sINVOKE_RUN=0",
        "-sEXPORTED_FUNCTIONS=_nova_webgl2_phase1,_nova_webgl2_poll_fence,_nova_webgl2_begin_loss,_nova_webgl2_phase2",
        "-sEXPORTED_RUNTIME_METHODS=ccall",
        "-sMIN_WEBGL_VERSION=2",
        "-sMAX_WEBGL_VERSION=2",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sENVIRONMENT=web",
        "-sEXIT_RUNTIME=0",
        "-sASSERTIONS=1",
        "-sFORCE_FILESYSTEM=0",
        *objects,
        "-o", str(out_js),
    ]
    _, code, _, err = run_command(link_cmd, name="direct_link_wasm", logs_dir=logs_dir, env=env)
    return code, err[-1500:] if code != 0 else ""


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--chrome", type=Path, default=None)
    parser.add_argument("--direct-empp", action="store_true", help="Force direct em++ build instead of CMake+Ninja")
    args = parser.parse_args(argv)
    try:
        output = validate_output_dir(args.output, [REPO_ROOT])
        cleanup_output(output)
    except (OSError, ValueError) as exc:
        print(f"FAIL {exc}")
        return 1
    logs_dir = output / "logs"
    env, tc_root = build_tool_env(output)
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
    ninja = shutil.which("ninja")
    emcmake = find_emscripten_tool("emcmake", tc_root)
    emxx = find_emscripten_tool("em++", tc_root)
    llvm_nm = find_emscripten_tool("llvm-nm", tc_root) or find_emscripten_tool("emnm", tc_root)
    gxx = shutil.which("g++")
    python = sys.executable
    chrome = args.chrome.resolve() if args.chrome else find_chrome()

    for label, value, hint in (
        ("em++", emxx, "Set NOVA_TOOLCHAIN_ROOT or EM_CONFIG, or install Emscripten 3.1.56+"),
        ("chrome", chrome, "Set NOVA_CHROME or pass --chrome /path/to/chrome.exe"),
    ):
        if not value or (isinstance(value, Path) and not value.is_file()):
            fail(f"required tool missing: {label} ({hint})")
    if failures:
        return 1

    wasm_dir = output / "wasm"
    native_dir = output / "native"
    use_cmake = (not args.direct_empp) and bool(cmake and ninja and emcmake)
    build_mode = "cmake+ninja" if use_cmake else "direct-em++"
    notes.append(f"wasm_build_mode={build_mode}")

    # ---- Emscripten wasm32 build ------------------------------------------
    if use_cmake:
        wrapper_dir = write_wrapper(output)
        _, code, _, err = run_command(
            [emcmake, "cmake", "-S", wrapper_dir, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
            name="wasm_configure",
            logs_dir=logs_dir,
            env=env,
        )
        record(code == 0, f"wasm configure exit={code}")
        if code != 0:
            fail(f"wasm configure failed: {err[-1000:]}")
        _, code, out, err = run_command(
            [cmake, "--build", wasm_dir, "--target", "nova_webgl2_tests"],
            name="wasm_build",
            logs_dir=logs_dir,
            env=env,
        )
        record(code == 0, f"wasm build exit={code}")
        if code != 0:
            fail(f"wasm build failed: {(out + err)[-1500:]}")
    else:
        notes.append("cmake/ninja/emcmake absent or --direct-empp requested; using direct em++ build")
        code, err = build_wasm_direct(emxx, wasm_dir, logs_dir, env)
        record(code == 0, f"direct em++ wasm build exit={code}")
        if code != 0:
            fail(f"direct em++ wasm build failed: {err}")

    # ---- Shipping (-DNOVA_SHIPPING=1) & 4 KiB stack frame check -----------
    ship_dir = output / "shipping"
    ship_dir.mkdir(parents=True, exist_ok=True)
    ship_flags = [
        "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wframe-larger-than=4096",
        "-Werror=frame-larger-than", "-fno-exceptions", "-fno-rtti", "-DNOVA_SHIPPING=1",
        "-I", str(FOUNDATION_ROOT), "-I", str(RHI_ROOT), "-I", str(WEBGL2_ROOT),
    ]
    ship_objs = []
    for src in (WEBGL2_ROOT / "webgl2_device.cpp", WEBGL2_ROOT / "webgl2_commands.cpp"):
        obj = ship_dir / f"{src.stem}_ship.o"
        ship_objs.append(obj)
        _, code_s, _, err_s = run_command(
            [emxx, *ship_flags, "-c", str(src), "-o", str(obj)],
            name=f"shipping_{src.stem}",
            logs_dir=logs_dir,
            env=env,
        )
        record(code_s == 0, f"shipping (-DNOVA_SHIPPING=1, <=4KiB stack) {src.name} compile exit={code_s}")
        if code_s != 0:
            fail(f"shipping compile failed for {src.name}: {err_s[-1200:]}")
    if llvm_nm:
        bad_syms = []
        dumps_checked = 0
        for obj in ship_objs:
            if obj.is_file():
                _, nm_code, nm_out, _ = run_command(
                    [llvm_nm, "--defined-only", "-C", str(obj)],
                    name=f"nm_{obj.stem}",
                    logs_dir=logs_dir,
                    env=env,
                )
                if nm_code == 0 and nm_out.strip():
                    dumps_checked += 1
                    for line in nm_out.splitlines():
                        if FORBIDDEN_SHIPPING_SYMBOLS.search(line):
                            bad_syms.append(f"{obj.name}: {line.strip()}")
        record(dumps_checked == len(ship_objs) and not bad_syms,
               f"shipping symbol purity ({dumps_checked}/{len(ship_objs)} dumps via {Path(llvm_nm).name}, "
               f"{len(bad_syms)} forbidden symbols)")
        for sym in bad_syms[:10]:
            fail(f"forbidden shipping symbol: {sym}")
    else:
        notes.append("llvm-nm/emnm not found; skipped shipping symbol table dump")

    # ---- Optional native header probe (only when cmake+ninja+g++ exist) ---
    native_probe_ok = None
    if cmake and ninja and gxx:
        wrapper_dir = write_wrapper(output)
        _, code, _, _ = run_command(
            [cmake, "-S", wrapper_dir, "-B", native_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_CXX_COMPILER=g++"],
            name="native_configure",
            logs_dir=logs_dir,
            env=env,
        )
        record(code == 0, f"native configure exit={code}")
        _, code, _, _ = run_command(
            [cmake, "--build", native_dir, "--target", "nova_rhi_webgl2_header_probe"],
            name="native_build",
            logs_dir=logs_dir,
            env=env,
        )
        record(code == 0, f"native header probe build exit={code}")
        native_probe = native_dir / "bin" / "nova_rhi_webgl2_header_probe.exe"
        if native_probe.is_file():
            _, code, out, _ = run_command([native_probe], name="native_header_probe", logs_dir=logs_dir, env=env)
            native_probe_ok = code == 0 and "webgl2_header_probe PASS" in out
            record(native_probe_ok, f"native header probe run exit={code}: {first_line(out)}")
    else:
        notes.append("optional native g++ header probe skipped (using em++ standalone header probe)")

    # ---- Serve and run in Headless Chrome (real WebGL2) -------------------
    serve_dir = wasm_dir / "bin"
    harness_path = serve_dir / "harness.html"
    wasm_js = serve_dir / "nova_webgl2_tests.js"
    wasm_bin = serve_dir / "nova_webgl2_tests.wasm"
    record(wasm_js.is_file() and wasm_bin.is_file(), "wasm artifacts nova_webgl2_tests.js + .wasm exist")
    result = {}
    if not (wasm_js.is_file() and wasm_bin.is_file()):
        fail("missing wasm test artifacts")
    else:
        harness_path.write_text(HARNESS_HTML, encoding="utf-8", newline="\n")
        profile_dir = output / "chrome-profile"
        chrome_stdout_path = logs_dir / "chrome_stdout.log"
        chrome_stderr_path = logs_dir / "chrome_stderr.log"
        http_requests = []
        result = None
        with ResultServer(serve_dir) as server:
            url = f"http://127.0.0.1:{server.port}/"
            chrome_cmd = [
                str(chrome),
                "--headless=new",
                "--enable-webgl",
                "--ignore-gpu-blocklist",
                "--no-first-run",
                "--no-default-browser-check",
                "--disable-background-networking",
                f"--user-data-dir={profile_dir}",
                url,
            ]
            proc = None
            try:
                with chrome_stdout_path.open("wb") as out_file, chrome_stderr_path.open("wb") as err_file:
                    proc = subprocess.Popen(
                        chrome_cmd,
                        stdout=out_file,
                        stderr=err_file,
                        env=_child_env(env),
                        shell=False,
                    )
                    deadline = time.monotonic() + CHROME_RUN_TIMEOUT_SECONDS
                    while not server.event.is_set():
                        remaining = deadline - time.monotonic()
                        if remaining <= 0:
                            break
                        if proc.poll() is not None:
                            server.event.wait(min(2.0, remaining))
                            break
                        server.event.wait(min(0.25, remaining))
            except OSError as exc:
                fail(f"failed to launch Chrome: {exc}")
            finally:
                _terminate_process_tree(proc, env)
            http_requests = list(server.requests)
            result = server.result
        (logs_dir / "http_requests.log").write_text("\n".join(http_requests) + "\n", encoding="utf-8")
        record(result is not None, "headless Chrome posted result to local server")
        if result is None:
            stderr_tail = (
                chrome_stderr_path.read_text(encoding="utf-8", errors="replace")[-1200:]
                if chrome_stderr_path.is_file() else ""
            )
            fail(f"no result from Chrome; stderr tail: {stderr_tail}")
            result = {}
        (output / "result.json").write_text(
            json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\n"
        )
        logs = result.get("logs", []) if isinstance(result, dict) else []
        (output / "webgl2_test_output.txt").write_text("\n".join(logs) + "\n", encoding="utf-8", newline="\n")
        record(not result.get("error"), "browser harness reported no JS error")
        if result.get("error"):
            fail(f"browser error: {result.get('error')}")
        record(result.get("phase1") == 0, f"phase1 exit={result.get('phase1')}")
        record(bool(result.get("fencePolled")), f"cross-event-loop fence poll completed={result.get('fencePolled')}")
        record(result.get("beginLoss") == 0, f"beginLoss exit={result.get('beginLoss')}")
        record(result.get("phase2") == 0, f"phase2 exit={result.get('phase2')}")
        record(bool(result.get("lostEvent")) and bool(result.get("restoredEvent")),
               f"real WEBGL_lose_context lost/restored events: lost={result.get('lostEvent')} restored={result.get('restoredEvent')}")
        summary = parse_summary(logs)
        record(summary is not None and summary["cases"] >= 18 and summary["failures"] == 0 and summary["failed_cases"] == 0,
               f"test summary: {summary}")
        for case_id in [f"GL-{number:02d}" for number in range(1, 19)]:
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
        record(parse_int_line(logs, "GL12_PBO", "uploads") == 2 and parse_int_line(logs, "GL12_PBO", "readbacks") == 0,
               "GL-12 PBO sub-region uploads=2 with zero glGetBufferSubData readbacks")
        for tag, expected, tolerance in (
            ("GL15_DUAL_SAMPLER", (0, 64, 0, 255), 2),
            ("GL15_MIP1_SAMPLE", (0, 255, 128, 255), 1),
        ):
            pixel = parse_pixel_line(logs, tag)
            record(pixel is not None and all(abs(a - b) <= tolerance for a, b in zip(pixel, expected)),
                   f"{tag}={pixel} expected={expected} tolerance={tolerance}")
        record(parse_int_line(logs, "GL17_PROGRAM_SHARE", "linked_delta") == 2 and
               parse_int_line(logs, "GL17_PROGRAM_SHARE", "hits_delta") == 2,
               "GL-17 4 PSOs / 2 shader pairs -> 2 GL program links + 2 cache hits")
        record(parse_int_line(logs, "GL17_CACHE_PARITY", "drawUniforms") == 0,
               "GL-17 zero draw-time uniform bindings")
        record(parse_int_line(logs, "GL18_ASYNC_FENCE", "inFlight") == 0 and
               (parse_int_line(logs, "GL18_ASYNC_FENCE", "pollTicks") or 0) > 0 and
               (parse_int_line(logs, "GL18_ASYNC_FENCE", "signaled") or 0) > 0,
               "GL-18 cross-event-loop async fence retired")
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
            json.dumps(corner_logs, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\n"
        )

    # ---- Standalone public header compile + include purity ----------------
    probes = output / "header_probes"
    probes.mkdir(parents=True, exist_ok=True)
    header_probe_cpp = probes / "public_header_probe.cpp"
    header_probe_cpp.write_text('#include "webgl2_device.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    header_flags = [
        "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
        "-I", str(FOUNDATION_ROOT),
        "-I", str(RHI_ROOT),
        "-I", str(WEBGL2_ROOT),
        "-fsyntax-only",
        str(header_probe_cpp),
    ]
    _, code_emxx, _, err_e = run_command([emxx, *header_flags], name="header_emxx", logs_dir=logs_dir, env=env)
    record(code_emxx == 0, f"public webgl2_device.hpp standalone em++ compile exit={code_emxx}")
    if code_emxx != 0:
        fail(f"em++ public header compile failed: {err_e[-1200:]}")
    code_gxx = None
    if gxx:
        _, code_gxx, _, err_g = run_command([gxx, *header_flags], name="header_gxx", logs_dir=logs_dir, env=env)
        record(code_gxx == 0, f"public webgl2_device.hpp standalone g++ compile exit={code_gxx}")
        if code_gxx != 0:
            fail(f"g++ public header compile failed: {err_g[-1200:]}")

    header_problems = scan_header(PUBLIC_HEADER)
    record(not header_problems, "public header scan: no GL/Emscripten/STL include or token leakage")
    for problem in header_problems:
        fail(f"public header scan: {problem}")
    internal_problems = scan_header(INTERNAL_HEADER)
    record(not internal_problems, "internal header scan: no GL/Emscripten/STL include or token leakage")
    for problem in internal_problems:
        fail(f"internal header scan: {problem}")

    # Negative control: injected GLES include into a public header copy must be
    # rejected by the header scanner (and by native compiler when available).
    injected_dir = probes / "injected"
    injected_dir.mkdir(parents=True, exist_ok=True)
    injected_header = injected_dir / "webgl2_device_bad.hpp"
    injected_header.write_text(
        PUBLIC_HEADER.read_text(encoding="utf-8") + '\n#include <GLES3/gl3.h>\n', encoding="utf-8"
    )
    injected_scan = scan_header(injected_header)
    record(bool(injected_scan), "negative control: header scanner flags injected GLES3 include")
    if gxx:
        injected_probe = probes / "injected_probe.cpp"
        injected_probe.write_text('#include "webgl2_device_bad.hpp"\nint main() { return 0; }\n', encoding="utf-8")
        _, code_neg, _, _ = run_command(
            [gxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             "-I", str(FOUNDATION_ROOT), "-I", str(RHI_ROOT),
             "-I", str(injected_dir), "-fsyntax-only", str(injected_probe)],
            name="negative_gles_include",
            logs_dir=logs_dir,
            env=env,
        )
        record(code_neg != 0, f"negative control: injected GLES include rejected by g++ exit={code_neg}")

    # ---- Repository checks ------------------------------------------------
    _, code_docs, out_docs, _ = run_command(
        [python, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT, name="check_docs", logs_dir=logs_dir, env=env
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
        env=env,
    )
    unittest_text = (out_tests + "\n" + err_tests).strip()
    if code_tests != 0 and "No module named 'brotli'" in unittest_text:
        notes.append("scripts unittest hit missing optional host dependency 'brotli' (non-WebGL2)")
        print("NOTE scripts unittest requires Python 'brotli' module for test_publish_recovery")
    else:
        record(code_tests == 0, f"python -B -m unittest discover -s scripts exit={code_tests}")
    unittest_tail = "\n".join(unittest_text.splitlines()[-3:]) if unittest_text else ""

    # Version info
    _, _, emcc_version_out, _ = run_command([emxx, "--version"], name="emxx_version", logs_dir=logs_dir, env=env)
    gxx_version_out = ""
    if gxx:
        _, _, gxx_version_out, _ = run_command([gxx, "--version"], name="gxx_version", logs_dir=logs_dir, env=env)
    cmake_version_out = ""
    if cmake:
        _, _, cmake_version_out, _ = run_command([cmake, "--version"], name="cmake_version", logs_dir=logs_dir, env=env)
    chrome_version = file_version(chrome) if chrome else None

    summary_payload = {
        "output_root": str(output),
        "build_mode": build_mode,
        "chrome": {"path": str(chrome) if chrome else None, "version": chrome_version},
        "emscripten": first_line(emcc_version_out),
        "compiler": first_line(gxx_version_out),
        "cmake": first_line(cmake_version_out),
        "python": sys.version.split()[0],
        "browser_result": {
            "phase1": result.get("phase1") if isinstance(result, dict) else None,
            "fencePolled": result.get("fencePolled") if isinstance(result, dict) else None,
            "beginLoss": result.get("beginLoss") if isinstance(result, dict) else None,
            "phase2": result.get("phase2") if isinstance(result, dict) else None,
            "lostEvent": result.get("lostEvent") if isinstance(result, dict) else None,
            "restoredEvent": result.get("restoredEvent") if isinstance(result, dict) else None,
            "glInfo": result.get("glInfo") if isinstance(result, dict) else None,
            "error": result.get("error") if isinstance(result, dict) else None,
        },
        "test_summary": parse_summary(result.get("logs", [])) if isinstance(result, dict) else None,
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
        json.dumps(summary_payload, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\n"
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
