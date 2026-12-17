#!/usr/bin/env python3
"""DEVICE-01..04 WebGL2 draw/readback + independent Node/WASM replay."""
from __future__ import annotations

import argparse
import gzip
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from nova_device_performance import TIERS, evaluate, functional_result, reference_trace, first_difference
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/TASK-004-05/device-webgl2-replay-v1")
DEFAULT_TC = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")
CHROME = Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe")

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
""".replace("__TIERS__", json.dumps(TIERS))


class ResultServer:
    def __init__(self, directory: Path):
        self.directory = directory
        self.result = None
        self.event = threading.Event()
        parent = self

        class Handler(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *a, **kw):
                super().__init__(*a, directory=str(directory), **kw)
            def log_message(self, fmt, *a):
                pass
            def do_POST(self):
                if self.path == "/result":
                    length = int(self.headers.get("Content-Length", "0"))
                    parent.result = json.loads(self.rfile.read(length).decode("utf-8"))
                    self.send_response(200)
                    self.end_headers()
                    parent.event.set()
                    return
                self.send_response(404)
                self.end_headers()

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self):
        self.thread.start()

    def stop(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int = 240) -> tuple[int, str]:
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    txt = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(cmd)}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
    return p.returncode, txt


def query_nvidia_smi() -> dict:
    smi = shutil.which("nvidia-smi")
    if not smi:
        return {"available": False}
    try:
        p = subprocess.run(
            [smi, "--query-gpu=name,temperature.gpu,utilization.gpu,memory.used,memory.total",
             "--format=csv,noheader,nounits"],
            capture_output=True, text=True, timeout=10,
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


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--require-performance", action="store_true",
                        help="Exit 2 if the lab checks pass but product performance remains blocked")
    parser.add_argument("--swiftshader", action="store_true",
                        help="Use software WebGL2 for functional checks only")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    if out.exists() and any(out.iterdir()):
        parser.error("choose an empty --output directory to preserve prior results")
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)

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
    (out / "device_matrix.json").write_text(json.dumps(matrix, indent=2) + "\n", encoding="utf-8")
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
    cmd = [
        str(CHROME), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist", "--no-first-run",
        *(["--use-angle=swiftshader", "--enable-unsafe-swiftshader"] if args.swiftshader else []),
        "--no-default-browser-check", "--disable-background-networking", f"--user-data-dir={profile}",
        f"http://127.0.0.1:{server.port}/index.html",
    ]
    try:
        with (logs / "chrome_out.log").open("wb") as fout, (logs / "chrome_err.log").open("wb") as ferr:
            proc = subprocess.Popen(cmd, stdout=fout, stderr=ferr)
            server.event.wait(150)
            if server.result is not None:
                (out / "browser.json").write_text(json.dumps(server.result, indent=2) + "\n", encoding="utf-8")
            if proc.poll() is None:
                # This is our own isolated Chrome instance. Track the parent by its
                # process handle so a slow system utility cannot lose the result.
                proc.terminate()
            proc.wait(timeout=60)
    finally:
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
    (out / "device_report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return functional_result(report, args.require_performance)


if __name__ == "__main__":
    raise SystemExit(main())
