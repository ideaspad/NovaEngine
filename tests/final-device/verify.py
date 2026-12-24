#!/usr/bin/env python3
"""FINAL-01..03 desktop WebGL2 startup, bundle build and short draw/readback checks."""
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
import shutil
import stat
import subprocess
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent / "device"))
from nova_device_performance import evaluate, functional_result, reference_trace
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/TASK-006-02/final-device-webgl2-replay-v1")
DEFAULT_TC = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")
CHROME = Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe")
MAX_RESULT_JSON_BYTES = 16 * 1024 * 1024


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
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output: Path | str, repo_root: Path = ROOT) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"--output must not use device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                st_cur = os.lstat(cur)
            except (FileNotFoundError, NotADirectoryError):
                st_cur = None
            if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    roots = [repo_root.resolve()]
    if repo_root.parent != repo_root and (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> object:
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray) -> object:
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj: object, *, indent: int | None = 2) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: list[str] | tuple[str, ...]) -> list[str]:
    if isinstance(cmd, (str, bytes, bytearray)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    values = [str(item) for item in cmd]
    if not values[0].strip() or "\x00" in values[0]:
        raise ValueError(f"invalid subprocess executable: {values[0]!r}")
    for item in values[1:]:
        if "\x00" in item:
            raise ValueError(f"invalid subprocess argument containing NUL: {item!r}")
    return values


def _child_env(env: dict[str, str] | None) -> dict[str, str]:
    child = dict(os.environ if env is None else env)
    child["PYTHONDONTWRITEBYTECODE"] = "1"
    return child

ENDURANCE_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><title>Nova FINAL-01..03 WebGL2 Endurance</title></head>
<body>
<canvas id="nova-device-canvas" width="256" height="256"></canvas>
<script src="nova_device_bench_web.js"></script>
<script>
(async function () {
  const out = { ok: false, error: null, coldStartMs: 0, residentWasmBytes: 0, replayFp: '',
                rounds: [], totalFrames: 0, glErrors: 0, teardownLeaks: -1 };
  try {
    const t0 = performance.now();
    const mod = await createNovaDeviceBench({});
    if (mod._nova_device_init() !== 0) throw new Error('init failed');
    out.coldStartMs = performance.now() - t0;
    const gl = document.getElementById('nova-device-canvas').getContext('webgl2');
    const dbg = gl.getExtension('WEBGL_debug_renderer_info');
    out.renderer = gl.getParameter(dbg ? dbg.UNMASKED_RENDERER_WEBGL : gl.RENDERER);

    if (mod._nova_device_replay() !== 0) throw new Error('replay failed');
    const lo = (mod._nova_device_last_fingerprint_lo() >>> 0).toString(16).padStart(8, '0');
    const hi = (mod._nova_device_last_fingerprint_hi() >>> 0).toString(16).padStart(8, '0');
    out.replayFp = hi + lo;

    // FINAL-03: synchronous draw/readback. No presentation timestamps are available.
    for (let r = 0; r < 5; ++r) {
      const fts = [];
      const row = {round: r + 1, sprites: 20000, drawReadbackMs: fts};
      out.rounds.push(row);
      const rt0 = performance.now();
      for (let f = 0; f < 120; ++f) {
        const tf0 = performance.now();
        const rc = mod._nova_device_run_tier(20000, 1);
        fts.push(performance.now() - tf0);
        if (rc !== 0) throw new Error('endurance round ' + r + ' frame ' + f + ' rc=' + rc);
      }
      const totalMs = performance.now() - rt0;
      out.totalFrames += fts.length;
      Object.assign(row, {
        frames: fts.length,
        totalMs: totalMs,
        wasmMemBytes: mod.HEAPU8.byteLength,
        liveBlocks: mod._nova_device_live_blocks() >>> 0,
        glErrors: mod._nova_device_gl_errors() >>> 0,
      });
    }
    out.residentWasmBytes = mod.HEAPU8.byteLength;
    out.glErrors = mod._nova_device_gl_errors() >>> 0;
    out.teardownLeaks = mod._nova_device_teardown();
    out.ok = (out.teardownLeaks === 0 && out.glErrors === 0 && out.totalFrames === 600);
  } catch (e) {
    out.error = String(e);
  }
  await fetch('/result', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(out) });
})();
</script>
</body></html>
"""


class ResultServer:
    def __init__(self, directory: Path):
        self.directory = directory
        self.result = None
        self.error: str | None = None
        self.event = threading.Event()
        parent = self

        class Handler(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *a, **kw):
                super().__init__(*a, directory=str(directory), **kw)
            def log_message(self, fmt, *a):
                pass
            def do_POST(self):
                if self.path == "/result":
                    try:
                        length = int(self.headers.get("Content-Length", "0"))
                        if length < 0 or length > MAX_RESULT_JSON_BYTES:
                            raise ValueError(f"invalid Content-Length: {length}")
                        raw_body = self.rfile.read(length)
                        parsed = strict_json_loads(raw_body)
                        if not isinstance(parsed, dict):
                            raise ValueError("result payload must be a JSON object")
                        parent.result = parsed
                    except (ValueError, UnicodeDecodeError, json.JSONDecodeError) as exc:
                        parent.error = str(exc)
                        self.send_response(400)
                        self.end_headers()
                        parent.event.set()
                        return
                    self.send_response(200)
                    self.end_headers()
                    parent.event.set()
                    return
                self.send_response(404)
                self.end_headers()

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.httpd.daemon_threads = True
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self):
        self.thread.start()

    def stop(self):
        try:
            self.httpd.shutdown()
        except Exception:
            pass
        finally:
            try:
                self.httpd.server_close()
            except Exception:
                pass


def query_nvidia_smi() -> dict:
    smi = shutil.which("nvidia-smi")
    if not smi:
        for cand in (r"C:\Windows\System32\nvidia-smi.exe", r"C:\Program Files\NVIDIA Corporation\NVSMI\nvidia-smi.exe"):
            if Path(cand).is_file():
                smi = cand
                break
    if not smi:
        return {"available": False, "mobile_battery_soc_temp": "unavailable on Windows host"}
    try:
        smi_cmd = _validate_cmd([
            smi, "--query-gpu=name,temperature.gpu,utilization.gpu,memory.used,memory.total",
            "--format=csv,noheader,nounits",
        ])
        p = subprocess.run(
            smi_cmd,
            env=_child_env(None),
            shell=False,
            capture_output=True, text=True, timeout=_validate_timeout(10),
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
                "mobile_battery_soc_temp": "unavailable on Windows host",
            }
    except Exception:
        pass
    return {"available": False, "mobile_battery_soc_temp": "unavailable on Windows host"}


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def _terminate_process_tree(
    proc: subprocess.Popen[bytes] | None,
    wait_timeout_s: float = 60.0,
    kill_timeout_s: float = 15.0,
) -> None:
    if proc is None:
        return
    wait_t = _validate_timeout(wait_timeout_s)
    kill_t = _validate_timeout(kill_timeout_s)
    if proc.poll() is None:
        try:
            # This is our own isolated Chrome instance. Track the parent by its
            # process handle so a slow system utility cannot lose the result.
            proc.terminate()
        except OSError:
            pass
    try:
        proc.wait(timeout=wait_t)
        return
    except subprocess.TimeoutExpired:
        pass
    if os.name == "nt" and proc.pid:
        try:
            subprocess.run(
                _validate_cmd(["taskkill", "/PID", str(proc.pid), "/T", "/F"]),
                env=_child_env(None),
                shell=False,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=kill_t,
            )
        except (OSError, subprocess.TimeoutExpired):
            pass
    if proc.poll() is None:
        try:
            proc.kill()
        except OSError:
            pass
    try:
        proc.wait(timeout=kill_t)
    except subprocess.TimeoutExpired:
        pass


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int | float = 240) -> tuple[int, str]:
    values = _validate_cmd(cmd)
    valid_timeout = _validate_timeout(timeout)
    run_env = _child_env(env)
    try:
        p = subprocess.run(
            values,
            env=run_env,
            shell=False,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=valid_timeout,
        )
        txt = p.stdout.decode("utf-8", errors="replace")
        code = p.returncode
    except (OSError, subprocess.TimeoutExpired) as exc:
        txt = str(exc)
        code = -1
    log.write_text(f"$ {' '.join(values)}\nexit={code}\n\n{txt}", encoding="utf-8")
    return code, txt


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--require-performance", action="store_true",
                        help="Exit 2 if the lab checks pass but product performance remains blocked")
    parser.add_argument("--swiftshader", action="store_true",
                        help="Use software WebGL2 for functional checks only")
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    if out.exists() and any(out.iterdir()):
        parser.error("choose an empty --output directory to preserve prior results")
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out) or _is_reparse_point(logs):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")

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

    # 1. Build WebGL2 Starfield+Bench WASM (for FINAL-01 & FINAL-03)
    emcmake = str(tc / "emsdk/install/emscripten/emcmake.bat")
    wasm_build = out / "wasm-device"
    rc, _ = run([emcmake, "cmake", "-G", "Ninja", "-S", (ROOT / "tests/device").as_posix(),
                 "-B", wasm_build.as_posix(), "-DCMAKE_BUILD_TYPE=Release"], env, logs / "wasm_cfg.log")
    rec(rc == 0, "FINAL-01 wasm configure exit=0")
    rc, _ = run(["cmake", "--build", wasm_build.as_posix()], env, logs / "wasm_build.log")
    rec(rc == 0, "FINAL-01 wasm build exit=0")
    wasm_js = wasm_build / "bin/nova_device_bench_web.js"
    wasm_bin = wasm_build / "bin/nova_device_bench_web.wasm"
    raw_bytes = wasm_bin.read_bytes()
    gz_bytes = len(gzip.compress(raw_bytes, compresslevel=9))
    rec(wasm_js.is_file() and wasm_bin.is_file(),
        f"FINAL-01 profile A (Core+Starfield+WebGL2) raw={len(raw_bytes)} B gzip={gz_bytes} B sha256={sha256(wasm_bin)[:12]}")

    # 2. FINAL-02: Build WebGL2 Bundle-Swap WASM cleanly (Profile B, no F: drive)
    bundle_build = out / "bundle-wasm"
    rc_bc, _ = run([emcmake, "cmake", "-G", "Ninja", "-S", (ROOT / "tests/bundle").as_posix(),
                    "-B", bundle_build.as_posix(), "-DCMAKE_BUILD_TYPE=Release"], env, logs / "final02_cfg.log")
    # A clean bundle build also compiles Scene, Asset and RHI. Its build timeout
    # is independent of the measured startup and frame deadlines.
    rc_bb, _ = run(["cmake", "--build", bundle_build.as_posix(), "--target", "nova_bundle_host_web"],
                   env, logs / "final02_build.log", timeout=600) if rc_bc == 0 else (1, "")
    rc_b = 0 if (rc_bc == 0 and rc_bb == 0) else 1
    bundle_wasm = bundle_build / "bin/nova_bundle_host_web.wasm"
    bundle_raw = bundle_wasm.stat().st_size if bundle_wasm.is_file() else 0
    bundle_gz = len(gzip.compress(bundle_wasm.read_bytes(), compresslevel=9)) if bundle_wasm.is_file() else 0
    rec(rc_b == 0 and bundle_wasm.is_file(),
        f"FINAL-02 profile B (BundleSwap WebGL2 host) built cleanly raw={bundle_raw} B gzip={bundle_gz} B sha256={sha256(bundle_wasm)[:12] if bundle_wasm.is_file() else 'none'}")

    # 3. FINAL-03: Sustained 600-frame live Chrome WebGL2 20K-sprite endurance + optional GPU telemetry
    serve = out / "serve"
    serve.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wasm_js, serve / "nova_device_bench_web.js")
    shutil.copy2(wasm_bin, serve / "nova_device_bench_web.wasm")
    (serve / "index.html").write_text(ENDURANCE_HTML, encoding="utf-8")

    def telemetry() -> dict:
        return {"available": False} if args.swiftshader else query_nvidia_smi()

    telemetry_samples = [telemetry()]
    server = ResultServer(serve)
    server.start()
    profile = out / "chrome-profile"
    cmd = [
        str(CHROME), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist", "--no-first-run",
        *(["--use-angle=swiftshader", "--enable-unsafe-swiftshader"] if args.swiftshader else []),
        "--no-default-browser-check", "--disable-background-networking", f"--user-data-dir={profile}",
        f"http://127.0.0.1:{server.port}/index.html",
    ]
    proc: subprocess.Popen[bytes] | None = None
    try:
        chrome_cmd = _validate_cmd(cmd)
        chrome_env = _child_env(env)
        deadline_s = _validate_timeout(180)
        with (logs / "chrome_out.log").open("wb") as fout, (logs / "chrome_err.log").open("wb") as ferr:
            try:
                proc = subprocess.Popen(chrome_cmd, env=chrome_env, shell=False, stdout=fout, stderr=ferr)
                deadline = time.monotonic() + deadline_s
                while not server.event.is_set() and time.monotonic() < deadline:
                    server.event.wait(2.0)
                    telemetry_samples.append(telemetry())
                if server.result is not None:
                    browser_json = strict_json_dumps(server.result, indent=2) + "\n"
                    strict_json_loads(browser_json)
                    (out / "browser.json").write_text(browser_json, encoding="utf-8")
            finally:
                _terminate_process_tree(proc, wait_timeout_s=60, kill_timeout_s=15)
    finally:
        try:
            server.stop()
        except Exception:
            pass
    telemetry_samples.append(telemetry())

    endurance = server.result
    rounds = (endurance or {}).get("rounds", [])
    assessment = evaluate(rounds, endurance=True)
    rec(endurance is not None and endurance.get("ok") is True,
        f"FINAL-03 600 WebGL2 draw/readback calls ok={endurance.get('ok') if endurance else None}")
    rec((endurance or {}).get("replayFp") == reference_trace()[-1],
        "FINAL-01 starfield replay fingerprint matches the 140-tick oracle")
    if args.swiftshader:
        rec("SwiftShader" in (endurance or {}).get("renderer", ""), "FINAL-03 software WebGL2 confirmed")
    if endurance:
        mem_stable = (assessment["performance"]["sampleStatus"] == "complete"
                      and endurance.get("residentWasmBytes", 0) > 0
                      and all(r.get("liveBlocks") == 0 and r.get("wasmMemBytes") == endurance["residentWasmBytes"] for r in rounds))
        temps = [s["temp_c"] for s in telemetry_samples if s.get("available")]
        temp_range = f"{min(temps)}C..{max(temps)}C" if temps else "unavailable"
        rec(mem_stable and endurance.get("glErrors") == 0 and endurance.get("teardownLeaks") == 0,
            f"FINAL-03 5x120 frames (600 total) wasmMem={endurance.get('residentWasmBytes')} stable={mem_stable} "
            f"gpu_temp={temp_range} leaks={endurance.get('teardownLeaks')}")

    report = {
        **assessment,
        "requestedRenderer": "swiftshader" if args.swiftshader else "default",
        "final01_profiles": {
            "core_probe_webgl2": {"raw_bytes": len(raw_bytes), "gzip_bytes": gz_bytes, "cold_start_ms": endurance.get("coldStartMs") if endurance else None},
            "bundle_swap_webgl2": {"raw_bytes": bundle_raw, "gzip_bytes": bundle_gz},
            "historical_dascript_interpreter_brotli_over_budget_bytes": 356358,
        },
        "final02_bundle_swap_exit": rc_b,
        "final03_endurance": endurance,
        "gpu_telemetry_samples": telemetry_samples,
        "checks": checks,
        "passed": sum(1 for c in checks if c["ok"]),
        "failed": sum(1 for c in checks if not c["ok"]),
    }
    report_text = strict_json_dumps(report, indent=2) + "\n"
    strict_json_loads(report_text)
    (out / "final_device_report.json").write_text(report_text, encoding="utf-8")
    return functional_result(report, args.require_performance)


if __name__ == "__main__":
    raise SystemExit(main())
