#!/usr/bin/env python3
"""DEVICE-01..04 WebGL2 draw/readback + independent Node/WASM replay."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import gzip
import hashlib
import http.server
import json
import math
import os
import re
import shutil
import stat
import subprocess
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
from nova_device_performance import TIERS, evaluate, functional_result, reference_trace, first_difference
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/TASK-004-05/device-webgl2-replay-v1")
DEFAULT_TC = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")
CHROME = Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe")
MAX_RESULT_BODY_BYTES = 16 * 1024 * 1024
CHROME_WAIT_TIMEOUT_S = 150.0
CHROME_EXIT_TIMEOUT_S = 60.0
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        pass
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            pass
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_fs_or_drive_root(path: Path) -> bool:
    if path == path.parent or not path.name:
        return True
    if path.anchor and path == Path(path.anchor):
        return True
    return len(path.parts) <= 1


def validate_output_dir(raw_output: Path | str, repo_root: Path, *, must_be_empty: bool = True) -> Path:
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")

    non_drive_parts = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive_parts):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == ".":
                continue
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except FileNotFoundError:
                cur_st = None
            except NotADirectoryError as exc:
                raise ValueError(f"--output traverses a non-directory path component: {cur}") from exc
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output exists or traverses a non-directory path: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_fs_or_drive_root(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output traverses a non-directory path: {abs_path}") from exc
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve(strict=False)
    if _is_fs_or_drive_root(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    try:
        st_res = os.lstat(resolved)
    except FileNotFoundError:
        st_res = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output resolves through a non-directory path: {resolved}") from exc
    if st_res is not None and not stat.S_ISDIR(st_res.st_mode):
        raise ValueError(f"--output resolves to a non-directory: {resolved}")

    forbidden: list[Path] = [repo_root, repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        forbidden.extend((repo_root.parent, repo_root.parent.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside repository root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of repository root ({root}): {path_item}")

    if must_be_empty and resolved.exists() and any(resolved.iterdir()):
        raise ValueError("choose an empty --output directory to preserve prior results")

    return resolved


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    obj: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        obj[key] = value
    return obj


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON number not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray):
    if isinstance(raw, (bytes, bytearray)):
        if b"\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        try:
            text = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("JSON payload is not valid UTF-8") from exc
    elif isinstance(raw, str):
        if "\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        text = raw
    else:
        raise TypeError("JSON input must be str, bytes, or bytearray")
    return json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_unique_json_object,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent: int | None = 2, sort_keys: bool = False, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: list[str] | tuple[str, ...]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    validated: list[str] = []
    for idx, item in enumerate(cmd):
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else None
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess command argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        validated.append(text)
    return validated


def _child_env(env: dict[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged

BANNED_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|optional|variant|any|regex)>",
    re.I,
)

HARNESS_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><title>Nova DEVICE-01..04 WebGL2</title></head>
<body>
<canvas id="nova-device-canvas" width="256" height="256"></canvas>
<script src="nova_device_bench_web.js"></script>
<script>
(async function () {
  const res = { ok: false, error: null, gl: {}, coldStartMs: 0, replay: {}, tiers: [], soak: [], teardownLeaks: -1 };
  try {
    const t0 = performance.now();
    const mod = await createNovaDeviceBench({});
    const initRc = mod._nova_device_init();
    res.coldStartMs = performance.now() - t0;
    if (initRc !== 0) throw new Error('initRc=' + initRc);

    const canvas = document.getElementById('nova-device-canvas');
    const gl = canvas.getContext('webgl2');
    const dbg = gl ? gl.getExtension('WEBGL_debug_renderer_info') : null;
    res.gl = {
      version: gl ? gl.getParameter(gl.VERSION) : null,
      renderer: gl && dbg ? gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) : (gl ? gl.getParameter(gl.RENDERER) : null),
      maxTex: gl ? gl.getParameter(gl.MAX_TEXTURE_SIZE) : 0,
    };

    const tReplay0 = performance.now();
    const replayRc = mod._nova_device_replay();
    if (replayRc !== 0) throw new Error('replay rc=' + replayRc);
    const replayMs = performance.now() - tReplay0;
    const fpLo = (mod._nova_device_last_fingerprint_lo() >>> 0).toString(16).padStart(8, '0');
    const fpHi = (mod._nova_device_last_fingerprint_hi() >>> 0).toString(16).padStart(8, '0');
    res.replay = {
      rc: replayRc,
      ms: replayMs,
      fingerprint: fpHi + fpLo,
      trace: Array.from({length: 140}, (_, tick) =>
        [1, 0].map(high => (mod._nova_device_trace_word(tick, high) >>> 0).toString(16).padStart(8, '0')).join('')),
      peakHeapBytes: mod._nova_device_peak_bytes() >>> 0,
      wasmMemBytes: mod.HEAPU8.byteLength,
      jsHeapUsed: performance.memory ? performance.memory.usedJSHeapSize : null,
    };

    const tiers = __TIERS__;
    for (const count of tiers) {
      const frameTimes = [];
      const row = {sprites: count, drawReadbackMs: frameTimes};
      res.tiers.push(row);
      for (let f = 0; f < 30; ++f) {
        const tf0 = performance.now();
        const rc = mod._nova_device_run_tier(count, 1);
        frameTimes.push(performance.now() - tf0);
        if (rc !== 0) throw new Error('tier ' + count + ' rc=' + rc);
      }
      const px = mod._nova_device_last_pixel() >>> 0;
      Object.assign(row, {
        frames: frameTimes.length,
        pixelRgba: [px & 255, (px >> 8) & 255, (px >> 16) & 255, (px >> 24) & 255],
        glErrors: mod._nova_device_gl_errors() >>> 0,
      });
    }

    for (let r = 0; r < 3; ++r) {
      const ts0 = performance.now();
      const rc = mod._nova_device_soak_round(r, 120);
      const dt = performance.now() - ts0;
      const rLo = (mod._nova_device_last_fingerprint_lo() >>> 0).toString(16).padStart(8, '0');
      const rHi = (mod._nova_device_last_fingerprint_hi() >>> 0).toString(16).padStart(8, '0');
      res.soak.push({
        round: r + 1,
        rc: rc,
        ms: dt,
        fingerprint: rHi + rLo,
        wasmMemBytes: mod.HEAPU8.byteLength,
        liveBlocks: mod._nova_device_live_blocks() >>> 0,
        glErrors: mod._nova_device_gl_errors() >>> 0,
      });
      if (rc !== 0) throw new Error('soak round ' + r + ' rc=' + rc);
    }

    res.uploadedBytes = mod._nova_device_uploaded_bytes() >>> 0;
    res.teardownLeaks = mod._nova_device_teardown();
    res.ok = (res.teardownLeaks === 0 && res.soak.every(s => s.glErrors === 0));
  } catch (e) {
    res.error = String(e);
  }
  await fetch('/result', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(res) });
})();
</script>
</body></html>
""".replace("__TIERS__", strict_json_dumps(TIERS, indent=None))


class ResultServer:
    def __init__(self, directory: Path):
        self.directory = directory.resolve()
        self.result = None
        self.event = threading.Event()
        self._lock = threading.Lock()
        self._stopped = False
        parent = self

        class Handler(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *a, **kw):
                super().__init__(*a, directory=str(parent.directory), **kw)
            def log_message(self, fmt, *a):
                pass
            def do_POST(self):
                route = self.path.split("?", 1)[0]
                if route != "/result":
                    self.send_response(404)
                    self.end_headers()
                    return
                raw_len = self.headers.get("Content-Length", "")
                try:
                    length = int(raw_len)
                except ValueError:
                    self.send_response(400)
                    self.end_headers()
                    return
                if length < 0:
                    self.send_response(400)
                    self.end_headers()
                    return
                if length > MAX_RESULT_BODY_BYTES:
                    self.send_response(413)
                    self.end_headers()
                    return
                body = self.rfile.read(length)
                if len(body) != length or b"\x00" in body:
                    parsed = {"ok": False, "error": "truncated or binary-corrupt JSON result"}
                    status = 400
                else:
                    try:
                        parsed = strict_json_loads(body)
                        if not isinstance(parsed, dict):
                            raise ValueError("expected JSON object")
                        status = 200
                    except (ValueError, TypeError) as exc:
                        parsed = {"ok": False, "error": f"invalid JSON result: {exc}"}
                        status = 400
                with parent._lock:
                    if not parent.event.is_set():
                        parent.result = parsed
                        parent.event.set()
                self.send_response(status)
                self.end_headers()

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


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int | float = 240) -> tuple[int, str]:
    valid_timeout = _validate_timeout(timeout)
    argv_cmd = _validate_cmd(cmd)
    if os.name == "nt" and argv_cmd[0].lower().endswith((".bat", ".cmd")):
        argv_cmd = _validate_cmd(["cmd.exe", "/c", *argv_cmd])
    p = subprocess.run(
        argv_cmd,
        env=_child_env(env),
        shell=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=valid_timeout,
    )
    txt = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(argv_cmd)}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
    return p.returncode, txt


def query_nvidia_smi() -> dict:
    smi = shutil.which("nvidia-smi")
    if not smi:
        return {"available": False}
    try:
        p = subprocess.run(
            _validate_cmd([
                smi, "--query-gpu=name,temperature.gpu,utilization.gpu,memory.used,memory.total",
                "--format=csv,noheader,nounits",
            ]),
            env=_child_env(),
            shell=False,
            capture_output=True,
            text=True,
            timeout=_validate_timeout(10),
        )
        if p.returncode == 0 and p.stdout.strip():
            parts = [x.strip() for x in p.stdout.strip().splitlines()[0].split(",")]
            return {
                "available": True,
                "gpu": parts[0],
                "temp_c": int(parts[1]),
                "util_pct": int(parts[2]),
                "vram_used_mb": int(parts[3]),
                "vram_total_mb": int(parts[4]),
            }
    except Exception:
        pass
    return {"available": False}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--require-performance", action="store_true",
                        help="Exit 2 if the lab checks pass but product performance remains blocked")
    parser.add_argument("--swiftshader", action="store_true",
                        help="Use software WebGL2 for functional checks only")
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, ROOT, must_be_empty=True)
    except ValueError as exc:
        parser.error(str(exc))
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out) or not out.is_dir():
        parser.error(f"--output must be a real directory: {out}")

    tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TC)))
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out),
               PYTHONDONTWRITEBYTECODE="1", EM_CONFIG=str(tc / "emsdk/.emscripten"))
    clean_path = [p for p in env.get("PATH", "").split(";") if p and not p.upper().startswith("F:")]
    env["PATH"] = ";".join([
        str(tc / "emsdk/install/emscripten"),
        str(tc / "emsdk/install/bin"),
        str(tc),
    ] + clean_path)

    env.setdefault("CMAKE_BUILD_PARALLEL_LEVEL", "2")
    checks: list[dict] = []

    def rec(ok: bool, msg: str) -> None:
        checks.append({"ok": bool(ok), "message": msg})
        print(("PASS " if ok else "FAIL ") + msg, flush=True)

    # 1. Zero-STL scan
    stl_hits = [str(p.relative_to(ROOT)) for p in HERE.glob("*.cpp") if BANNED_STL.search(p.read_text(encoding="utf-8"))]
    rec(not stl_hits, f"zero-STL scan violations={len(stl_hits)}")

    # 2. DEVICE-01: Freeze explicit device/runtime matrix
    gpu_before = {"available": False} if args.swiftshader else query_nvidia_smi()
    matrix = {
        "batch": "device-webgl2-replay-v1",
        "executed_samples": [
            {"id": "NODE-WASM", "gpu": "none", "status": "active"},
            {"id": "CHROME-WEBGL2", "gpu": "see web_result.gl.renderer", "status": "active"},
        ],
        "pending_physical_devices": [
            {"id": "ANDROID-PHYSICAL-PENDING", "reason": "outside the desktop test"},
            {"id": "MOBILE-WEB-BROWSER-PENDING", "reason": "outside the desktop test"},
        ],
    }
    (out / "device_matrix.json").write_text(strict_json_dumps(matrix, indent=2) + "\n", encoding="utf-8")
    rec(True, f"DEVICE-01 frozen matrix executed={len(matrix['executed_samples'])} pending={len(matrix['pending_physical_devices'])}")

    # 3. Build WebGL2 WASM & measure sizes
    emcmake = str(tc / "emsdk/install/emscripten/emcmake.bat")
    wasm_build = out / "wasm"
    rc, _ = run([emcmake, "cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", wasm_build.as_posix(),
                 "-DCMAKE_BUILD_TYPE=Release"], env, logs / "wasm_cfg.log")
    rec(rc == 0, "wasm WebGL2 configure exit=0")
    rc, _ = run(["cmake", "--build", wasm_build.as_posix()], env, logs / "wasm_build.log")
    rec(rc == 0, "wasm WebGL2 build exit=0")
    wasm_js = wasm_build / "bin/nova_device_bench_web.js"
    wasm_bin = wasm_build / "bin/nova_device_bench_web.wasm"
    rec(wasm_js.is_file() and wasm_bin.is_file(), "wasm js+wasm artifacts exist")

    # 4. Replay the same workload without GL, checking every step against an independent oracle.
    node_js = wasm_build / "bin/nova_device_bench_headless.js"
    expected = reference_trace()
    rc_node, node_log = run(["node", str(node_js)], env, logs / "node.log", timeout=60)
    rows = re.findall(r"^T (\d+) ([0-9a-f]{16})$", node_log, re.MULTILINE)
    summary = re.search(r"NOVA_DEVICE_HEADLESS PASS fp=([0-9a-f]{16}) peak_bytes=(\d+) uploaded_bytes=(\d+) leaks=0", node_log)
    headless_fp = summary.group(1) if summary else ""
    rec(rc_node == 0 and bool(summary), "Node/WASM replay, tier bounds, restarts and leak checks")
    rec([int(tick) for tick, _ in rows] == list(range(140)), "Node/WASM trace has 140 ordered steps")
    diff = first_difference(expected, [digest for _, digest in rows])
    rec(diff is None and headless_fp == expected[-1], f"closed-form replay parity firstDifference={diff}")
    expected_upload = (sum(TIERS) * 30 + 3 * 5000 * 120) * 24
    rec(bool(summary) and int(summary.group(2)) > 0 and int(summary.group(3)) == expected_upload,
        f"headless buffer peak and {expected_upload} upload bytes")

    wasm_bytes = wasm_bin.read_bytes()
    wasm_gzip = len(gzip.compress(wasm_bytes, compresslevel=9))
    wasm_sha = sha256(wasm_bin)

    # 5. Run live Headless Chrome WebGL2 (DEVICE-02..04)
    serve = out / "serve"
    serve.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wasm_js, serve / "nova_device_bench_web.js")
    shutil.copy2(wasm_bin, serve / "nova_device_bench_web.wasm")
    (serve / "index.html").write_text(HARNESS_HTML, encoding="utf-8")

    server = ResultServer(serve)
    server.start()
    profile = out / "chrome-profile"
    chrome_exe = Path(os.environ.get("NOVA_CHROME", str(CHROME)))
    cmd = _validate_cmd([
        str(chrome_exe), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist", "--no-first-run",
        *(["--use-angle=swiftshader", "--enable-unsafe-swiftshader"] if args.swiftshader else []),
        "--no-default-browser-check", "--disable-background-networking", f"--user-data-dir={profile}",
        f"http://127.0.0.1:{server.port}/index.html",
    ])
    proc = None
    try:
        with (logs / "chrome_out.log").open("wb") as fout, (logs / "chrome_err.log").open("wb") as ferr:
            proc = subprocess.Popen(
                cmd,
                env=_child_env(env),
                shell=False,
                stdout=fout,
                stderr=ferr,
            )
            server.event.wait(_validate_timeout(CHROME_WAIT_TIMEOUT_S))
            if server.result is not None:
                (out / "browser.json").write_text(strict_json_dumps(server.result, indent=2) + "\n", encoding="utf-8")
    finally:
        if proc is not None:
            if proc.poll() is None:
                # This is our own isolated Chrome instance. Track the parent by its
                # process handle so a slow system utility cannot lose the result.
                proc.terminate()
            try:
                proc.wait(timeout=_validate_timeout(CHROME_EXIT_TIMEOUT_S))
            except subprocess.TimeoutExpired:
                if os.name == "nt":
                    try:
                        subprocess.run(
                            _validate_cmd(["taskkill", "/PID", str(proc.pid), "/T", "/F"]),
                            env=_child_env(env),
                            shell=False,
                            capture_output=True,
                            timeout=_validate_timeout(20),
                        )
                    except (OSError, subprocess.TimeoutExpired):
                        pass
                try:
                    proc.kill()
                except OSError:
                    pass
                try:
                    proc.wait(timeout=_validate_timeout(10))
                except subprocess.TimeoutExpired:
                    pass
        server.stop()

    gpu_after = {"available": False} if args.swiftshader else query_nvidia_smi()
    web = server.result
    tiers = (web or {}).get("tiers", [])
    assessment = evaluate(tiers)
    rec(web is not None and web.get("ok") is True, f"live Chrome WebGL2 DEVICE-02..04 ok={web.get('ok') if web else None} err={web.get('error') if web else 'timeout'}")
    if args.swiftshader:
        rec("SwiftShader" in ((web or {}).get("gl", {}).get("renderer") or ""), "software WebGL2 confirmed")
    if web:
        replay = web.get("replay", {})
        web_fp = replay.get("fingerprint", "")
        diff = first_difference(expected, replay.get("trace", []))
        rec(diff is None and replay.get("rc") == 0, f"WebGL2 replay firstDifference={diff}")
        rec(web_fp == headless_fp and bool(web_fp), f"DEVICE-02 Replay 140-tick parity Node/WASM==WebGL2 ({web_fp}) coldStartMs={web.get('coldStartMs', 0):.1f}")
        tiers_ok = (assessment["performance"]["sampleStatus"] == "complete"
                    and all(t.get("pixelRgba") in ([51, 153, 229, 255], [51, 153, 230, 255]) for t in tiers))
        rec(tiers_ok, "DEVICE-03 1K/5K/10K/20K/50K WebGL2 draw/readback sample integrity")
        soak = web.get("soak", [])
        soak_ok = (len(soak) == 3 and all(s["rc"] == 0 and s["liveBlocks"] == 0 and s["glErrors"] == 0 and s["fingerprint"] == headless_fp for s in soak)
                   and all(s["wasmMemBytes"] == soak[0]["wasmMemBytes"] > 0 for s in soak)
                   and web.get("uploadedBytes") == expected_upload and web.get("teardownLeaks") == 0)
        rec(soak_ok, f"DEVICE-04 3-round soak (360 frames + 3 Replay restarts) stable wasmMem={soak[-1]['wasmMemBytes'] if soak else 0} leaks={web.get('teardownLeaks')}")

    report = {
        **assessment,
        "requestedRenderer": "swiftshader" if args.swiftshader else "default",
        "matrix": matrix,
        "artifact": {"wasm_bytes": len(wasm_bytes), "wasm_gzip_bytes": wasm_gzip, "wasm_sha256": wasm_sha},
        "gpu_telemetry": {"before": gpu_before, "after": gpu_after},
        "headless_fp": headless_fp,
        "web_result": web,
        "checks": checks,
        "passed": sum(1 for c in checks if c["ok"]),
        "failed": sum(1 for c in checks if not c["ok"]),
    }
    (out / "device_report.json").write_text(strict_json_dumps(report, indent=2) + "\n", encoding="utf-8")
    return functional_result(report, args.require_performance)


if __name__ == "__main__":
    raise SystemExit(main())
