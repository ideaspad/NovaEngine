#!/usr/bin/env python3
"""M2 TASK-003-02 / G03 RHI conformance & golden image verifier (ADR-0024: Null + WebGL2).

Builds and runs:
  * Emscripten wasm32 runner in Headless Chrome: Null + WebGL2 (real context loss)

Enforces the pre-registered golden manifest with a pinned-batch tamper/widening
guard, verifies CONF-01..CONF-05 positive/negative checks and G03 in-stream
barrier order / zero-write preflight / segmented-submit prefix checks, writes
actual RGBA/PPM images and PPM diff images + JSON diff report.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import http.server
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-rhi-conformance"
MANIFEST_PATH = HERE / "golden_manifest.json"

WIDTH = 64
HEIGHT = 64
IMAGE_BYTES = WIDTH * HEIGHT * 4
SCENES = ["scene_a", "scene_b", "scene_c"]
ARTIFACT_NAMES = ["scene_a", "scene_b", "scene_c", "recovery_pre", "recovery_post"]

# Pre-registered manifest policy. Any tolerance widening or hash/corner change
# for this batchId is rejected by validate_manifest(); a new batchId must be
# registered here by review before changing values.
PINNED_BATCHES = {
    "m2-rhi-conformance-20261215-v1": {
        "format": "RGBA8Unorm",
        "width": 64,
        "height": 64,
        "scenes": {
            "scene_a": {
                "width": 64,
                "height": 64,
                "maxChannelDiff": 2,
                "maxDiffPixels": 32,
                "referenceSha256": "f5c29d3e9733016341cc2bdd352e81f1947ed18035e04dd516ced3431bde2d1e",
                "samples": {
                    "TL": [255, 0, 0, 255],
                    "TR": [0, 255, 0, 255],
                    "BL": [0, 0, 255, 255],
                    "BR": [255, 255, 0, 255],
                },
            },
            "scene_b": {
                "width": 64,
                "height": 64,
                "maxChannelDiff": 2,
                "maxDiffPixels": 32,
                "referenceSha256": "9194843f7c8c09aa420b8e69410afc73098f61b4601b445d30af37a77043e385",
                "samples": {
                    "corner": [255, 0, 0, 255],
                    "near_center": [0, 255, 0, 255],
                    "near_left_edge": [0, 255, 0, 255],
                    "near_right_edge": [0, 255, 0, 255],
                    "outside_center": [255, 0, 0, 255],
                },
            },
            "scene_c": {
                "width": 64,
                "height": 64,
                "maxChannelDiff": 3,
                "maxDiffPixels": 512,
                "referenceSha256": "e968b658f3392b928f063c74da0cc8358f95a535c1ab1ac11bbbeb83150189b9",
                "samples": {
                    "background": [40, 80, 120, 255],
                    "blended_inside_scissor": [122, 66, 111, 128],
                    "inside_scissor_origin": [122, 66, 111, 128],
                    "outside_scissor_origin": [40, 80, 120, 255],
                },
            },
        },
        "recovery": {
            "scene": "scene_a",
            "width": 64,
            "height": 64,
            "maxChannelDiff": 2,
            "maxDiffPixels": 32,
            "referenceSha256": "f5c29d3e9733016341cc2bdd352e81f1947ed18035e04dd516ced3431bde2d1e",
        },
    }
}

WRAPPER_CMAKE = """cmake_minimum_required(VERSION 3.22)
project(NovaConformanceVerify LANGUAGES CXX)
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
add_subdirectory("${{NOVA_REPO_ROOT}}/tests/rhi" "${{CMAKE_BINARY_DIR}}/conformance_build")
"""

HARNESS_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><title>Nova RHI Null + WebGL2 Conformance</title></head>
<body>
<canvas id="nova-webgl2-fixture" width="65" height="37"></canvas>
<script>
window.__lostSeen = false;
window.__restoredSeen = false;
window.__novaLoseExt = null;
const conformanceCanvas = document.getElementById('nova-webgl2-fixture');
conformanceCanvas.addEventListener('webglcontextlost', function (e) {
  e.preventDefault();
  window.__lostSeen = true;
}, false);
conformanceCanvas.addEventListener('webglcontextrestored', function () {
  window.__restoredSeen = true;
}, false);
</script>
<script src="rhi_conformance_webgl2.js"></script>
<script>
(async function () {
  const logs = [];
  const names = ['scene_a', 'scene_b', 'scene_c', 'recovery_pre', 'recovery_post'];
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
    logs: logs, artifacts: {}, glInfo: null, error: null
  };
  try {
    const module = await createNovaConformance({
      print: function (text) { const s = String(text); logs.push(s); console.log(s); },
      printErr: function (text) { const s = 'STDERR: ' + String(text); logs.push(s); console.error(s); }
    });
    result.phase1 = module._nova_conformance_phase1();
    result.lostEvent = await waitFor(function () { return window.__lostSeen; }, 5000);
    if (window.__novaLoseExt) {
      window.__novaLoseExt.restoreContext();
    }
    result.restoredEvent = await waitFor(function () { return window.__restoredSeen; }, 8000);
    result.phase2 = module._nova_conformance_phase2();
    const count = module._nova_conformance_artifact_count();
    const heap = module.HEAPU8;
    for (let i = 0; i < count; ++i) {
      const size = module._nova_conformance_artifact_size(i);
      if (size <= 0) continue;
      const ptr = module._nova_conformance_artifact_ptr(i);
      const bytes = heap.subarray(ptr, ptr + size);
      let binary = '';
      const chunk = 0x8000;
      for (let offset = 0; offset < bytes.length; offset += chunk) {
        binary += String.fromCharCode.apply(null, bytes.subarray(offset, offset + chunk));
      }
      result.artifacts[names[i]] = btoa(binary);
    }
    const gl = conformanceCanvas.getContext('webgl2');
    if (gl) {
      const dbg = gl.getExtension('WEBGL_debug_renderer_info');
      result.glInfo = {
        version: gl.getParameter(gl.VERSION),
        shadingLanguageVersion: gl.getParameter(gl.SHADING_LANGUAGE_VERSION),
        vendor: gl.getParameter(gl.VENDOR),
        renderer: gl.getParameter(gl.RENDERER),
        unmaskedVendor: dbg ? gl.getParameter(dbg.UNMASKED_VENDOR_WEBGL) : null,
        unmaskedRenderer: dbg ? gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) : null,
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


class ManifestPolicyError(RuntimeError):
    pass


def scene_a_reference() -> bytes:
    out = bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            if y < HEIGHT // 2:
                pixel = (255, 0, 0, 255) if x < WIDTH // 2 else (0, 255, 0, 255)
            else:
                pixel = (0, 0, 255, 255) if x < WIDTH // 2 else (255, 255, 0, 255)
            out.extend(pixel)
    return bytes(out)


def scene_b_reference() -> bytes:
    out = bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            inside = 16 <= x < 48 and 16 <= y < 48
            out.extend((0, 255, 0, 255) if inside else (255, 0, 0, 255))
    return bytes(out)


def scene_c_reference() -> bytes:
    out = bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            inside = 8 <= x < 32 and 8 <= y < 28
            out.extend((122, 66, 111, 128) if inside else (40, 80, 120, 255))
    return bytes(out)


REFERENCE_FUNCTIONS = {
    "scene_a": scene_a_reference,
    "scene_b": scene_b_reference,
    "scene_c": scene_c_reference,
}


def validate_manifest(manifest: dict) -> dict:
    if not isinstance(manifest, dict):
        raise ManifestPolicyError("manifest root must be a JSON object")
    batch_id = manifest.get("batchId")
    if not isinstance(batch_id, str) or not batch_id:
        raise ManifestPolicyError("manifest missing batchId")
    if batch_id not in PINNED_BATCHES:
        raise ManifestPolicyError(
            f"rejected unregistered batchId '{batch_id}': pre-register a new batchId in verify.py before verifying"
        )
    pinned = PINNED_BATCHES[batch_id]
    for key in ("format", "width", "height"):
        if manifest.get(key) != pinned[key]:
            raise ManifestPolicyError(
                f"manifest policy mismatch for batchId '{batch_id}' field '{key}': "
                f"got {manifest.get(key)!r}, pinned {pinned[key]!r} (tamper/widening rejected; open a new batchId)"
            )
    scenes = manifest.get("scenes")
    if not isinstance(scenes, list):
        raise ManifestPolicyError("manifest scenes must be a list")
    by_id = {}
    for scene in scenes:
        if not isinstance(scene, dict) or not isinstance(scene.get("id"), str):
            raise ManifestPolicyError("invalid scene entry")
        scene_id = scene["id"]
        if scene_id in by_id:
            raise ManifestPolicyError(f"duplicate scene id '{scene_id}'")
        by_id[scene_id] = scene
    if set(by_id.keys()) != set(pinned["scenes"].keys()):
        raise ManifestPolicyError(
            f"scene set mismatch for batchId '{batch_id}': got {sorted(by_id.keys())}, "
            f"pinned {sorted(pinned['scenes'].keys())}"
        )
    for scene_id, scene_pinned in pinned["scenes"].items():
        scene = by_id[scene_id]
        if not isinstance(scene.get("name"), str) or not scene["name"]:
            raise ManifestPolicyError(f"scene '{scene_id}' missing name")
        for key in ("width", "height", "maxChannelDiff", "maxDiffPixels", "referenceSha256", "samples"):
            if scene.get(key) != scene_pinned[key]:
                raise ManifestPolicyError(
                    f"manifest scene '{scene_id}' field '{key}' tampered/widened for batchId '{batch_id}': "
                    f"got {scene.get(key)!r}, pinned {scene_pinned[key]!r} (register a new batchId)"
                )
    recovery = manifest.get("recovery")
    if not isinstance(recovery, dict):
        raise ManifestPolicyError("manifest missing recovery policy")
    for key in ("scene", "width", "height", "maxChannelDiff", "maxDiffPixels", "referenceSha256"):
        if recovery.get(key) != pinned["recovery"][key]:
            raise ManifestPolicyError(
                f"manifest recovery field '{key}' tampered/widened for batchId '{batch_id}': "
                f"got {recovery.get(key)!r}, pinned {pinned['recovery'][key]!r}"
            )
    return manifest


def write_ppm(path: Path, rgba: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    header = f"P6\n{WIDTH} {HEIGHT}\n255\n".encode("ascii")
    rgb = bytearray()
    for i in range(WIDTH * HEIGHT):
        rgb.extend(rgba[i * 4 : i * 4 + 3])
    path.write_bytes(header + bytes(rgb))


def write_rgba(path: Path, rgba: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(rgba)


def compare_rgba(left: bytes, right: bytes, max_channel_diff: int, max_diff_pixels: int) -> dict:
    if len(left) != IMAGE_BYTES or len(right) != IMAGE_BYTES:
        return {
            "maxChannelDiff": 255,
            "diffPixels": WIDTH * HEIGHT,
            "worstX": 0,
            "worstY": 0,
            "worstChannel": 0,
            "worstLeft": 0,
            "worstRight": 0,
            "allowedChannelDiff": max_channel_diff,
            "allowedDiffPixels": max_diff_pixels,
            "passed": False,
            "error": f"image size mismatch: {len(left)} vs {len(right)} expected {IMAGE_BYTES}",
        }
    max_diff = 0
    diff_pixels = 0
    worst = (0, 0, 0, 0, 0)
    for y in range(HEIGHT):
        for x in range(WIDTH):
            base = (y * WIDTH + x) * 4
            differs = False
            for c in range(4):
                a = left[base + c]
                b = right[base + c]
                diff = abs(a - b)
                if diff:
                    differs = True
                if diff > max_diff:
                    max_diff = diff
                    worst = (x, y, c, a, b)
            if differs:
                diff_pixels += 1
    passed = max_diff <= max_channel_diff and diff_pixels <= max_diff_pixels
    return {
        "maxChannelDiff": max_diff,
        "diffPixels": diff_pixels,
        "worstX": worst[0],
        "worstY": worst[1],
        "worstChannel": worst[2],
        "worstLeft": worst[3],
        "worstRight": worst[4],
        "allowedChannelDiff": max_channel_diff,
        "allowedDiffPixels": max_diff_pixels,
        "passed": passed,
    }


def write_diff_ppm(path: Path, left: bytes, right: bytes) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    header = f"P6\n{WIDTH} {HEIGHT}\n255\n".encode("ascii")
    payload = bytearray()
    nonzero = 0
    for i in range(WIDTH * HEIGHT):
        base = i * 4
        md = 0
        for c in range(4):
            md = max(md, abs(left[base + c] - right[base + c]))
        value = min(255, md * 8)
        if value:
            nonzero += 1
        payload.extend((value, value, value))
    path.write_bytes(header + bytes(payload))
    return nonzero


def compare_and_write(
    diff_dir: Path,
    name: str,
    left: bytes,
    right: bytes,
    max_channel_diff: int,
    max_diff_pixels: int,
    description: str,
) -> dict:
    entry = compare_rgba(left, right, max_channel_diff, max_diff_pixels)
    entry["name"] = name
    entry["description"] = description
    diff_path = diff_dir / f"{name}_diff.ppm"
    nonzero = write_diff_ppm(diff_path, left, right)
    entry["diffImage"] = diff_path.as_posix()
    entry["diffImageNonZeroPixels"] = nonzero
    entry["diffImageBytes"] = diff_path.stat().st_size if diff_path.is_file() else 0
    return entry


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def run_command(command, cwd=None, env=None, timeout=300, name=None, logs_dir=None):
    values = wrap_command(command)
    readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
    try:
        completed = subprocess.run(
            values,
            cwd=str(cwd) if cwd is not None else None,
            env=env,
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


class ResultServer:
    def __init__(self, serve_dir: Path):
        self.serve_dir = serve_dir.resolve()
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


def parse_kv_lines(text: str, prefix: str) -> list[dict]:
    entries = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith(prefix + " "):
            continue
        fields = dict(re.findall(r"([A-Za-z][A-Za-z0-9_]*)=([^\s]+)", stripped))
        fields["_line"] = stripped
        entries.append(fields)
    return entries


def find_kv(entries: list[dict], **criteria) -> dict | None:
    for entry in entries:
        if all(str(entry.get(key)) == str(value) for key, value in criteria.items()):
            return entry
    return None


def cleanup_output(output: Path) -> None:
    output.mkdir(parents=True, exist_ok=True)
    for name in ("wasm", "logs", "cmake_wrapper", "artifacts", "chrome-profile", "observed", "negative"):
        target = output / name
        if target.exists():
            shutil.rmtree(target)
    (output / "logs").mkdir(parents=True, exist_ok=True)
    (output / "artifacts").mkdir(parents=True, exist_ok=True)


def write_wrapper(output: Path) -> Path:
    wrapper_dir = output / "cmake_wrapper"
    wrapper_dir.mkdir(parents=True, exist_ok=True)
    (wrapper_dir / "CMakeLists.txt").write_text(
        WRAPPER_CMAKE.format(repo_root=REPO_ROOT.as_posix()), encoding="utf-8", newline="\n"
    )
    return wrapper_dir


def decode_webgl2_artifacts(result: dict, out_dir: Path, logs_dir: Path) -> tuple[bool, list[str]]:
    ok = True
    errors = []
    artifacts = result.get("artifacts", {}) if isinstance(result, dict) else {}
    for name in ARTIFACT_NAMES:
        encoded = artifacts.get(name)
        if not encoded:
            ok = False
            errors.append(f"missing webgl2 artifact '{name}'")
            continue
        try:
            data = base64.b64decode(encoded)
        except Exception as exc:
            ok = False
            errors.append(f"invalid base64 for '{name}': {exc}")
            continue
        if len(data) != IMAGE_BYTES:
            ok = False
            errors.append(f"webgl2 artifact '{name}' size {len(data)} != {IMAGE_BYTES}")
            continue
        write_rgba(out_dir / f"webgl2_{name}.rgba", data)
        write_ppm(out_dir / f"webgl2_{name}.ppm", data)
    return ok, errors


def run_webgl2_browser(chrome: str, serve_dir: Path, output: Path, observe_loss: bool) -> dict:
    """Run each loss path in a fresh browser context and retain separate evidence."""
    logs_dir = output / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    server = ResultServer(serve_dir)
    server.start()
    try:
        page = "harness.html?observeLoss=1" if observe_loss else ""
        chrome_cmd = [
            chrome,
            "--headless=new",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-background-networking",
            f"--user-data-dir={output / 'chrome-profile'}",
            f"http://127.0.0.1:{server.port}/{page}",
        ]
        with (logs_dir / "chrome_stdout.log").open("wb") as out_file, \
                (logs_dir / "chrome_stderr.log").open("wb") as err_file:
            proc = subprocess.Popen(chrome_cmd, stdout=out_file, stderr=err_file)
            try:
                server.event.wait(180)
            finally:
                if proc.poll() is None:
                    if os.name == "nt":
                        subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"], capture_output=True, timeout=20)
                    else:
                        proc.terminate()
                    try:
                        proc.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=10)
    finally:
        server.stop()
        (logs_dir / "http_requests.log").write_text("\n".join(server.requests) + "\n", encoding="utf-8")
    result = server.result or {}
    (output / "webgl2_result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")
    text = "\n".join(result.get("logs", []))
    (output / "webgl2_output.txt").write_text(text + "\n", encoding="utf-8", newline="\n")
    return result


def validation_gate(errors: int, warnings: int) -> bool:
    return errors == 0 and warnings == 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--manifest", type=Path, default=MANIFEST_PATH)
    parser.add_argument("--manifest-only", action="store_true")
    parser.add_argument("--compare-only", action="store_true")
    parser.add_argument("--scene", default="scene_a")
    parser.add_argument("--left", type=Path)
    parser.add_argument("--right", type=Path)
    parser.add_argument("--diff-out", type=Path)
    parser.add_argument("--report-out", type=Path)
    args = parser.parse_args(argv)

    if args.manifest_only:
        try:
            manifest = validate_manifest(json.loads(args.manifest.read_text(encoding="utf-8")))
        except (OSError, json.JSONDecodeError, ManifestPolicyError) as exc:
            print(f"MANIFEST_REJECTED {exc}")
            return 1
        print(f"MANIFEST_OK batchId={manifest['batchId']}")
        return 0

    if args.compare_only:
        try:
            manifest = validate_manifest(json.loads(args.manifest.read_text(encoding="utf-8")))
            policy = next(
                (scene for scene in manifest["scenes"] if scene["id"] == args.scene
                 or (args.scene == "recovery" and scene["id"] == manifest["recovery"]["scene"])),
                None,
            )
            if policy is None:
                raise ManifestPolicyError(f"unknown scene '{args.scene}'")
            if args.left is None or args.right is None or args.diff_out is None:
                raise ManifestPolicyError("compare-only requires --left, --right and --diff-out")
            left = args.left.read_bytes()
            right = args.right.read_bytes()
            entry = compare_rgba(left, right, policy["maxChannelDiff"], policy["maxDiffPixels"])
            entry["scene"] = args.scene
            entry["left"] = args.left.as_posix()
            entry["right"] = args.right.as_posix()
            entry["diffImage"] = args.diff_out.as_posix()
            entry["diffImageNonZeroPixels"] = write_diff_ppm(args.diff_out, left, right)
            entry["diffImageBytes"] = args.diff_out.stat().st_size
            if args.report_out is not None:
                args.report_out.parent.mkdir(parents=True, exist_ok=True)
                args.report_out.write_text(json.dumps(entry, indent=2) + "\n", encoding="utf-8", newline="\n")
            print(
                f"COMPARE_{'OK' if entry['passed'] else 'FAILED'} scene={args.scene} "
                f"maxChannelDiff={entry['maxChannelDiff']} diffPixels={entry['diffPixels']} "
                f"allowedChannelDiff={policy['maxChannelDiff']} allowedDiffPixels={policy['maxDiffPixels']} "
                f"diffImage={args.diff_out.as_posix()} nonzeroDiffPixels={entry['diffImageNonZeroPixels']}"
            )
            return 0 if entry["passed"] else 1
        except (OSError, json.JSONDecodeError, ManifestPolicyError) as exc:
            print(f"COMPARE_REJECTED {exc}")
            return 1

    output = args.output.resolve()
    cleanup_output(output)
    logs_dir = output / "logs"
    artifacts = output / "artifacts"
    failures: list[str] = []
    notes: list[str] = []

    def fail(message):
        failures.append(message)
        print(f"FAIL {message}")

    def record(condition, message):
        if condition:
            print(f"PASS {message}")
        else:
            fail(message)
        return condition

    # ---- CONF-01 manifest validation + tamper/widening negative checks ----
    manifest = None
    tamper_guard_ok = False
    tampered_reason = ""
    try:
        manifest = validate_manifest(json.loads(args.manifest.read_text(encoding="utf-8")))
        pinned = PINNED_BATCHES[manifest["batchId"]]
        # Verify canonical reference generation matches the pre-registered hashes.
        ref_hashes = {}
        for scene_id, func in REFERENCE_FUNCTIONS.items():
            data = func()
            digest = hashlib.sha256(data).hexdigest()
            ref_hashes[scene_id] = digest
            record(digest == pinned["scenes"][scene_id]["referenceSha256"],
                   f"CONF-01 manifest referenceSha256 {scene_id}={digest}")
        record(all(ref_hashes[s] == pinned["scenes"][s]["referenceSha256"] for s in SCENES),
               f"CONF-01 pre-registered batch={manifest['batchId']} canonical hashes match")
    except (OSError, json.JSONDecodeError, ManifestPolicyError) as exc:
        fail(f"CONF-01 manifest validation failed: {exc}")
        manifest = None

    negative_dir = output / "negative"
    negative_dir.mkdir(parents=True, exist_ok=True)
    if manifest is not None:
        widened = json.loads(json.dumps(manifest))
        widened["scenes"][0]["maxChannelDiff"] = int(widened["scenes"][0]["maxChannelDiff"]) + 2
        widened_path = negative_dir / "manifest_widened.json"
        widened_path.write_text(json.dumps(widened, indent=2) + "\n", encoding="utf-8")
        _, code_w, out_w, err_w = run_command(
            [sys.executable, "-B", str(Path(__file__).resolve()), "--manifest-only", "--manifest", str(widened_path),
             "--output", str(negative_dir)],
            name="manifest_widened_check",
            logs_dir=logs_dir,
        )
        combined_w = out_w + "\n" + err_w
        tamper_guard_ok = code_w != 0 and ("tamper" in combined_w.lower() or "widen" in combined_w.lower() or
                                          "rejected" in combined_w.lower())
        tampered_reason = first_line(combined_w)
        record(tamper_guard_ok, f"CONF-01 widened-tolerance same-batchId rejected exit={code_w}: {tampered_reason}")
        unknown = json.loads(json.dumps(manifest))
        unknown["batchId"] = "m2-rhi-conformance-20261215-v2-unregistered"
        unknown["scenes"][0]["maxChannelDiff"] = 8
        unknown_path = negative_dir / "manifest_new_unregistered_batch.json"
        unknown_path.write_text(json.dumps(unknown, indent=2) + "\n", encoding="utf-8")
        _, code_u, out_u, err_u = run_command(
            [sys.executable, "-B", str(Path(__file__).resolve()), "--manifest-only", "--manifest", str(unknown_path),
             "--output", str(negative_dir)],
            name="manifest_unknown_batch_check",
            logs_dir=logs_dir,
        )
        combined_u = out_u + "\n" + err_u
        record(code_u != 0 and "unregistered" in combined_u.lower(),
               f"CONF-01 unregistered new batchId rejected exit={code_u}: {first_line(combined_u)}")

    # ---- Environment / tool checks ----------------------------------------
    tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    tc_candidates = [Path(tc_env)] if tc_env else [Path.home() / ".nova_toolchains"]
    tc_root = next((p for p in tc_candidates if p.is_dir()), tc_candidates[0])
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["TEMP"] = str(output)
    env["TMP"] = str(output)
    em_dir = tc_root / "emsdk" / "install" / "emscripten"
    em_cfg = tc_root / "emsdk" / ".emscripten"
    if not env.get("EM_CONFIG", "").strip() and em_cfg.is_file():
        env["EM_CONFIG"] = str(em_cfg)
    if em_dir.is_dir():
        env["PATH"] = os.pathsep.join([str(em_dir), str(tc_root / "emsdk" / "install" / "bin"), str(tc_root), env.get("PATH", "")])
    env_em_cache = env.get("EM_CACHE", "").strip()
    if env_em_cache:
        em_cache = Path(env_em_cache).resolve()
    elif (tc_root / "emsdk" / "cache").is_dir():
        em_cache = (tc_root / "emsdk" / "cache").resolve()
    else:
        em_cache = (output / "em_cache").resolve()
    if env.get("EM_FROZEN_CACHE", "").strip() != "1":
        em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)

    cmake = shutil.which("cmake", path=env.get("PATH"))
    ninja = shutil.which("ninja", path=env.get("PATH"))
    emcmake = shutil.which("emcmake", path=env.get("PATH"))
    emxx = shutil.which("em++", path=env.get("PATH"))
    python = sys.executable
    chrome = find_chrome()
    tools_ok = True
    for label, value, hint in (
        ("cmake", cmake, "install cmake on PATH or set NOVA_TOOLCHAIN_ROOT"),
        ("ninja", ninja, "install ninja on PATH or set NOVA_TOOLCHAIN_ROOT"),
        ("emcmake", emcmake, "add Emscripten to PATH or set NOVA_TOOLCHAIN_ROOT/EM_CONFIG"),
        ("em++", emxx, "add Emscripten to PATH or set NOVA_TOOLCHAIN_ROOT/EM_CONFIG"),
        ("chrome", chrome, "set NOVA_CHROME to Chrome/Edge executable"),
    ):
        if not value or (isinstance(value, Path) and not value.is_file()):
            fail(f"required tool/file missing: {label}={value} ({hint})")
            tools_ok = False
    if not tools_ok:
        return 1

    wrapper_dir = write_wrapper(output)
    wasm_dir = output / "wasm"

    # ---- Emscripten wasm build + Headless Chrome run (Null + WebGL2) -------
    _, code, out, err = run_command(
        [emcmake, "cmake", "-S", wrapper_dir, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"],
        env=env,
        name="wasm_configure",
        logs_dir=logs_dir,
    )
    record(code == 0, f"wasm configure exit={code}")
    if code != 0:
        fail(f"wasm configure failed: {err[-1500:]}")
    _, code, out, err = run_command(
        [cmake, "--build", wasm_dir, "--target", "rhi_conformance_webgl2"],
        env=env,
        name="wasm_build",
        logs_dir=logs_dir,
    )
    record(code == 0, f"wasm build exit={code}")
    if code != 0:
        fail(f"wasm build failed: {err[-2000:]}")

    webgl2_text = ""
    webgl2_result = {}
    submit_result = {}
    webgl2_artifacts_dir = artifacts / "webgl2"
    webgl2_artifacts_dir.mkdir(parents=True, exist_ok=True)
    serve_dir = wasm_dir / "bin"
    webgl2_js = serve_dir / "rhi_conformance_webgl2.js"
    webgl2_wasm = serve_dir / "rhi_conformance_webgl2.wasm"
    if webgl2_js.is_file() and webgl2_wasm.is_file():
        (serve_dir / "harness.html").write_text(HARNESS_HTML, encoding="utf-8", newline="\n")
        webgl2_result = run_webgl2_browser(chrome, serve_dir, output, observe_loss=False)
        submit_result = run_webgl2_browser(chrome, serve_dir, output / "observed", observe_loss=True)
        webgl2_text = "\n".join(webgl2_result.get("logs", []))
        for mode, result in (("hook", webgl2_result), ("submit", submit_result)):
            text = "\n".join(result.get("logs", []))
            record(f"C07_LOSS_MODE source={mode}" in result.get("logs", []),
                   f"CONF-05 {mode} completed requested context loss path")
            queue = parse_kv_lines(text, "C07_QUEUE")
            record(len(queue) == 1 and queue[0].get("pending") == "256" and queue[0].get("complete") == "0"
                   and queue[0].get("liveBefore") not in (None, "0")
                   and queue[0]["liveBefore"] == queue[0].get("liveAfter"),
                   f"C07 {mode} shader failure leaves live count and in-flight queue unchanged")
            before = find_kv(parse_kv_lines(text, "CONF05_PRELOSS"), backend="webgl2") or {}
            lost = find_kv(parse_kv_lines(text, "CONF05_LOSS"), backend="webgl2") or {}
            restored = find_kv(parse_kv_lines(text, "CONF05_RECOVERY"), backend="webgl2") or {}
            record(lost.get("status") == "PASS" and lost.get("oldHandlesRejected") == "1" and
                   lost.get("lost") == "1" and restored.get("status") == "PASS" and
                   restored.get("oldEpochHandlesRejected") == "1" and
                   before.get("epoch") not in (None, "0") and lost.get("epoch") not in (None, "0") and
                   restored.get("oldEpoch") == before["epoch"] and restored.get("newEpoch") == lost["epoch"] and
                   before["epoch"] != lost["epoch"],
                   f"CONF-05 {mode} rejects old handles and advances epoch")
        record(not submit_result.get("error") and submit_result.get("phase1") == 0 and
               submit_result.get("phase2") == 0 and submit_result.get("lostEvent") and
               submit_result.get("restoredEvent") and (submit_result.get("glInfo") or {}).get("isContextLost") is False,
               "CONF-05 submit-before-event run completes both phases and restores context")
        for scene in ARTIFACT_NAMES:
            first = webgl2_result.get("artifacts", {}).get(scene)
            second = submit_result.get("artifacts", {}).get(scene)
            record(bool(first) and first == second, f"CONF-05 {scene} bytes match on both loss paths")
        record(not webgl2_result.get("error"), "webgl2 browser reported no JS error")
        if webgl2_result.get("error"):
            fail(f"webgl2 browser error: {webgl2_result.get('error')}")
        record(webgl2_result.get("phase1") == 0, f"webgl2 phase1 exit={webgl2_result.get('phase1')}")
        record(webgl2_result.get("phase2") == 0, f"webgl2 phase2 exit={webgl2_result.get('phase2')}")
        for bits in (16, 32):
            marker = f"INDEXED bits={bits} firstIndex=2 result=PASS"
            record(webgl2_result.get("logs", []).count(marker) == 2,
                   f"CONF-03 Uint{bits} indexed draws before and after WebGL2 context restoration")
        for scene in ("scene_a", "recovery_pre", "recovery_post"):
            actual = webgl2_result.get("artifacts", {}).get(scene, "")
            record(base64.b64decode(actual) == scene_a_reference(),
                   f"CONF-03 WebGL2 indexed {scene} exact reference")
        record(bool(webgl2_result.get("lostEvent")) and bool(webgl2_result.get("restoredEvent")),
               f"webgl2 real lose_context events lost={webgl2_result.get('lostEvent')} restored={webgl2_result.get('restoredEvent')}")
        gl_info = webgl2_result.get("glInfo") or {}
        record("WebGL 2" in str(gl_info.get("version", "")) and bool(gl_info.get("unmaskedRenderer")) and
               gl_info.get("isContextLost") is False,
               f"webgl2 context info version={gl_info.get('version')!r} renderer={gl_info.get('unmaskedRenderer')!r}")
        decoded_ok, decode_errors = decode_webgl2_artifacts(webgl2_result, webgl2_artifacts_dir, logs_dir)
        record(decoded_ok, "webgl2 artifacts decoded to RGBA/PPM files")
        for error in decode_errors:
            fail(error)
    else:
        fail(f"webgl2 runner artifacts missing: {webgl2_js} / {webgl2_wasm}")

    all_text = webgl2_text

    # ---- Compile flag verification (ADR-0012 own target flags) ------------
    required_flags = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
    for label, build_dir in (("wasm", wasm_dir),):
        cc_path = build_dir / "compile_commands.json"
        flags_ok = False
        if cc_path.is_file():
            try:
                commands = json.loads(cc_path.read_text(encoding="utf-8"))
                own = [item for item in commands if "tests/rhi/conformance_" in item.get("file", "").replace("\\", "/")]
                flags_ok = bool(own) and all(all(flag in item.get("command", "") for flag in required_flags) for item in own)
            except (OSError, json.JSONDecodeError):
                flags_ok = False
        record(flags_ok, f"{label} conformance compile flags include {required_flags}")
    # Source zero-STL scan for tests/rhi C++ files.
    stl_problems = []
    for path in sorted(HERE.glob("*.hpp")) + sorted(HERE.glob("*.cpp")):
        text = path.read_text(encoding="utf-8", errors="replace")
        if re.search(r"std::", text):
            stl_problems.append(f"{path.name}: std:: token")
        if re.search(r"#\s*include\s*<(vector|map|string|array|algorithm|memory|span|optional|functional|unordered_map)>", text):
            stl_problems.append(f"{path.name}: STL header")
    record(not stl_problems, f"tests/rhi C++ zero-STL scan ({len(stl_problems)} issues)")
    for problem in stl_problems:
        fail(problem)

    # ---- CONF-02 trace parity & invalid command parity --------------------
    valid_entries = parse_kv_lines(all_text, "CONF02_VALID")
    invalid_entries = parse_kv_lines(all_text, "CONF02_INVALID")
    zero_write_entries = parse_kv_lines(all_text, "CONF02_ZERO_WRITE")
    trace_fields = ["beginPass", "endPass", "setPipeline", "setBindGroup", "setVertexBuffer", "setIndexBuffer",
                    "setViewport", "setScissor", "draw", "drawIndexed", "copyBufferToBuffer",
                    "copyBufferToTexture", "barriers", "barrierOps", "commands"]
    trace_table = {}
    barrier_orders = {}
    for backend in ("null", "webgl2"):
        entries = [e for e in valid_entries if e.get("backend") == backend]
        record(bool(entries), f"CONF-02 valid trace present for backend={backend}")
        if entries:
            trace_table[backend] = {field: int(entries[0].get(field, "0")) for field in trace_fields}
            barrier_orders[backend] = entries[0].get("barrierOrder", "")
            if len(entries) > 1:
                record(all({f: int(e.get(f, "0")) for f in trace_fields} == trace_table[backend] and
                           e.get("barrierOrder", "") == barrier_orders[backend] for e in entries),
                       f"CONF-02 duplicate {backend} valid traces identical")
    traces_equal = len(trace_table) == 2 and trace_table["webgl2"] == trace_table["null"] and \
                   barrier_orders.get("null") == barrier_orders.get("webgl2") == "0:2,2:1"
    record(traces_equal,
           f"CONF-02 identical semantic command/pass trace & in-stream barrier order across Null/WebGL2: "
           f"{trace_table} barrierOrders={barrier_orders}")
    if trace_table:
        null_trace = trace_table.get("null", {})
        record(null_trace.get("beginPass", 0) >= 2 and null_trace.get("draw", 0) >= 2 and
               null_trace.get("copyBufferToBuffer", 0) >= 1 and null_trace.get("barriers", 0) == 3 and
               null_trace.get("barrierOps", 0) == 2 and null_trace.get("commands", 0) > 0,
               f"CONF-02 trace counts & in-stream barrier ops non-trivial: {null_trace}")

    invalid_table = {}
    for case_name in ("draw_without_pipeline", "unfinished_pass", "barrier_inside_pass"):
        case_values = {}
        for backend in ("null", "webgl2"):
            entries = [e for e in invalid_entries if e.get("backend") == backend and e.get("case") == case_name]
            record(bool(entries), f"CONF-02 invalid '{case_name}' reported for backend={backend}")
            if entries:
                case_values[backend] = (int(entries[0].get("code", "-1")), int(entries[0].get("position", "-1")))
                record(entries[0].get("status") == "REJECTED", f"CONF-02 invalid {case_name} {backend} status REJECTED")
        invalid_table[case_name] = {b: list(v) for b, v in case_values.items()}
        if len(case_values) == 2:
            record(case_values["null"] == case_values["webgl2"],
                   f"CONF-02 invalid '{case_name}' code/position identical across Null/WebGL2: {case_values}")
    draw_invalid = invalid_table.get("draw_without_pipeline", {})
    if len(draw_invalid) == 2:
        record(all(value == [8, 2] for value in draw_invalid.values()),
               f"CONF-02 draw_without_pipeline InvalidState(8) at command position 2: {draw_invalid}")

    zero_write_cases = (
        "unknown_op_zero_write",
        "bad_barrier_overlap_1_1",
        "bad_barrier_oob_3_1",
        "bad_barrier_zero_2_0",
        "bad_barrier_tail_missing",
        "bad_tail_command_zero_write",
        "segmented_bad_second_zero_write",
        "segmented_stale_second_zero_write",
        "segmented_runtime_second_prefix",
    )
    zero_write_table = {}
    for case_name in zero_write_cases:
        per_backend = {}
        for backend in ("null", "webgl2"):
            entry = find_kv(zero_write_entries, backend=backend, case=case_name)
            record(entry is not None and entry.get("status") == "PASS" and entry.get("unchanged") == "1",
                   f"CONF-02 G03 zero-write/prefix '{case_name}' backend={backend}: {entry}")
            if entry is not None:
                per_backend[backend] = {
                    "code": int(entry.get("code", "-1")),
                    "byteOffset": int(entry.get("byteOffset", "-1")),
                    "published": int(entry.get("published", "-1")),
                }
        zero_write_table[case_name] = per_backend
        if len(per_backend) == 2:
            record(per_backend["null"] == per_backend["webgl2"],
                   f"CONF-02 G03 '{case_name}' identical code/byteOffset/published across Null/WebGL2: {per_backend}")

    # ---- CONF-03 golden + comparisons & diff images ---------
    diff_dir = artifacts / "diff"
    diff_dir.mkdir(parents=True, exist_ok=True)
    diff_report = {"batchId": manifest["batchId"] if manifest else None, "comparisons": [], "negativeChecks": []}
    reference_images = {}
    if manifest is not None:
        golden_dir = artifacts / "golden"
        golden_dir.mkdir(parents=True, exist_ok=True)
        for scene_id in SCENES:
            ref = REFERENCE_FUNCTIONS[scene_id]()
            reference_images[scene_id] = ref
            write_rgba(golden_dir / f"golden_{scene_id}.rgba", ref)
            write_ppm(golden_dir / f"golden_{scene_id}.ppm", ref)
        actuals = {}
        for backend in ("webgl2",):
            for scene_id in SCENES:
                path = artifacts / backend / f"{backend}_{scene_id}.rgba"
                if path.is_file():
                    data = path.read_bytes()
                else:
                    data = b""
                    fail(f"missing actual image {backend}_{scene_id}.rgba")
                actuals[(backend, scene_id)] = data
                if len(data) == IMAGE_BYTES:
                    write_ppm(artifacts / backend / f"{backend}_{scene_id}.ppm", data)
        for scene_id in SCENES:
            scene_policy = manifest["scenes"][[s["id"] for s in manifest["scenes"]].index(scene_id)]
            tol = scene_policy["maxChannelDiff"]
            max_pixels = scene_policy["maxDiffPixels"]
            ref = reference_images[scene_id]
            for backend in ("webgl2",):
                entry = compare_and_write(
                    diff_dir, f"{backend}_vs_golden_{scene_id}", actuals[(backend, scene_id)], ref, tol, max_pixels,
                    f"{backend} {scene_id} vs mathematical reference",
                )
                diff_report["comparisons"].append(entry)
                record(entry["passed"],
                       f"CONF-03 {backend} {scene_id} vs reference maxChannelDiff={entry['maxChannelDiff']} "
                       f"diffPixels={entry['diffPixels']} (allowed {tol}/{max_pixels})")

        # Recovery pre/post comparisons and diff images.
        recovery_policy = manifest["recovery"]
        recovery_scene = recovery_policy["scene"]
        recovery_ref = reference_images[recovery_scene]
        for backend in ("webgl2",):
            pre_path = artifacts / backend / f"{backend}_recovery_pre.rgba"
            post_path = artifacts / backend / f"{backend}_recovery_post.rgba"
            pre = pre_path.read_bytes() if pre_path.is_file() else b""
            post = post_path.read_bytes() if post_path.is_file() else b""
            if len(pre) != IMAGE_BYTES or len(post) != IMAGE_BYTES:
                fail(f"missing recovery images for {backend}: pre={len(pre)} post={len(post)}")
            else:
                write_ppm(artifacts / backend / f"{backend}_recovery_pre.ppm", pre)
                write_ppm(artifacts / backend / f"{backend}_recovery_post.ppm", post)
            entry = compare_and_write(
                diff_dir, f"{backend}_recovery_pre_vs_post", pre, post,
                recovery_policy["maxChannelDiff"], recovery_policy["maxDiffPixels"],
                f"{backend} pre-loss vs post-recovery first frame",
            )
            diff_report["comparisons"].append(entry)
            record(entry["passed"],
                   f"CONF-05 {backend} recovery pre vs post maxChannelDiff={entry['maxChannelDiff']} "
                   f"diffPixels={entry['diffPixels']}")
            entry_ref = compare_and_write(
                diff_dir, f"{backend}_recovery_post_vs_golden", post, recovery_ref,
                recovery_policy["maxChannelDiff"], recovery_policy["maxDiffPixels"],
                f"{backend} post-recovery first frame vs reference",
            )
            diff_report["comparisons"].append(entry_ref)
            record(entry_ref["passed"],
                   f"CONF-05 {backend} post-recovery vs reference maxChannelDiff={entry_ref['maxChannelDiff']} "
                   f"diffPixels={entry_ref['diffPixels']}")

        # Controlled negative diff checks: (1) exceeding maxChannelDiff, (2) exceeding maxDiffPixels.
        negative_diff_dir = artifacts / "negative"
        negative_diff_dir.mkdir(parents=True, exist_ok=True)
        base = actuals[("webgl2", "scene_a")] if len(actuals.get(("webgl2", "scene_a"), b"")) == IMAGE_BYTES else \
            reference_images["scene_a"]
        policy_a = manifest["scenes"][[s["id"] for s in manifest["scenes"]].index("scene_a")]
        pert = bytearray(base)
        idx = (10 * WIDTH + 10) * 4
        pert[idx] = 255 if pert[idx] < 128 else 0
        pert = bytes(pert)
        write_rgba(negative_diff_dir / "negative_channel_perturbed.rgba", pert)
        write_ppm(negative_diff_dir / "negative_channel_perturbed.ppm", pert)
        neg_entry = compare_and_write(
            negative_diff_dir, "negative_channel_exceeds_tolerance", pert, reference_images["scene_a"],
            policy_a["maxChannelDiff"], policy_a["maxDiffPixels"],
            "controlled negative: one pixel channel exceeds maxChannelDiff",
        )
        neg_entry["expectedFailure"] = True
        neg_entry["rejected"] = not neg_entry["passed"]
        diff_report["negativeChecks"].append(neg_entry)
        diff_path = Path(neg_entry["diffImage"])
        record((not neg_entry["passed"]) and neg_entry["diffImageNonZeroPixels"] > 0 and
               diff_path.is_file() and diff_path.stat().st_size > 15,
               f"CONF-03 negative channel diff rejected & non-empty diff PPM written: "
               f"maxChannelDiff={neg_entry['maxChannelDiff']} diffPixels={neg_entry['diffPixels']} "
               f"nonzeroDiffPixels={neg_entry['diffImageNonZeroPixels']}")
        pert2 = bytearray(base)
        for k in range(policy_a["maxDiffPixels"] + 100):
            # Top-right quadrant is solid green (R=0): +1 only exceeds maxDiffPixels, not maxChannelDiff.
            px = 32 + (k % 32)
            py = k // 32
            p = (py * WIDTH + px) * 4
            pert2[p] = (pert2[p] + 1) & 0xFF
        pert2 = bytes(pert2)
        write_rgba(negative_diff_dir / "negative_diff_pixels_perturbed.rgba", pert2)
        write_ppm(negative_diff_dir / "negative_diff_pixels_perturbed.ppm", pert2)
        neg_entry2 = compare_and_write(
            negative_diff_dir, "negative_exceeds_diff_pixels", pert2, reference_images["scene_a"],
            policy_a["maxChannelDiff"], policy_a["maxDiffPixels"],
            "controlled negative: differing pixels exceed maxDiffPixels",
        )
        neg_entry2["expectedFailure"] = True
        neg_entry2["rejected"] = not neg_entry2["passed"]
        diff_report["negativeChecks"].append(neg_entry2)
        record((not neg_entry2["passed"]) and neg_entry2["diffPixels"] > policy_a["maxDiffPixels"] and
               neg_entry2["maxChannelDiff"] <= policy_a["maxChannelDiff"] and
               neg_entry2["diffImageNonZeroPixels"] > 0,
               f"CONF-03 negative pixel-count diff rejected & non-empty diff PPM written: "
               f"maxChannelDiff={neg_entry2['maxChannelDiff']} diffPixels={neg_entry2['diffPixels']} "
               f"allowed={policy_a['maxDiffPixels']} "
               f"nonzeroDiffPixels={neg_entry2['diffImageNonZeroPixels']}")
        # CLI-level negative diff checks: invoking verify.py --compare-only on the
        # perturbed images must exit non-zero and write non-empty diff PPMs.
        cli_negative_results = {}
        for label, left_path, diff_name in (
            ("channel_exceeds_tolerance", negative_diff_dir / "negative_channel_perturbed.rgba",
             "negative_cli_channel_diff.ppm"),
            ("exceeds_diff_pixels", negative_diff_dir / "negative_diff_pixels_perturbed.rgba",
             "negative_cli_pixels_diff.ppm"),
        ):
            diff_path = negative_diff_dir / diff_name
            report_path = negative_diff_dir / (Path(diff_name).stem + "_report.json")
            _, cli_code, cli_out, cli_err = run_command(
                [
                    sys.executable, "-B", str(Path(__file__).resolve()), "--compare-only",
                    "--manifest", str(args.manifest.resolve()), "--scene", "scene_a",
                    "--left", str(left_path), "--right", str(artifacts / "golden" / "golden_scene_a.rgba"),
                    "--diff-out", str(diff_path), "--report-out", str(report_path),
                ],
                name=f"negative_diff_cli_{label}",
                logs_dir=logs_dir,
            )
            cli_negative_results[label] = {
                "exit": cli_code,
                "diffImage": diff_path.as_posix(),
                "diffImageBytes": diff_path.stat().st_size if diff_path.is_file() else 0,
                "diffImageNonZeroPixels": 0,
            }
            if report_path.is_file():
                try:
                    report_data = json.loads(report_path.read_text(encoding="utf-8"))
                    cli_negative_results[label]["maxChannelDiff"] = report_data.get("maxChannelDiff")
                    cli_negative_results[label]["diffPixels"] = report_data.get("diffPixels")
                    cli_negative_results[label]["diffImageNonZeroPixels"] = report_data.get("diffImageNonZeroPixels")
                except (OSError, json.JSONDecodeError):
                    pass
            record(cli_code != 0 and "COMPARE_FAILED" in (cli_out + cli_err) and diff_path.is_file() and
                   diff_path.stat().st_size > 15 and
                   cli_negative_results[label].get("diffImageNonZeroPixels", 0) > 0,
                   f"CONF-03 CLI negative diff '{label}' exit={cli_code} wrote non-empty diff PPM "
                   f"({cli_negative_results[label]})")
        (artifacts / "diff_report.json").write_text(json.dumps(diff_report, indent=2) + "\n", encoding="utf-8",
                                                    newline="\n")
        (output / "negative" / "negative_diff_cli_results.json").write_text(
            json.dumps(cli_negative_results, indent=2) + "\n", encoding="utf-8", newline="\n"
        )

    # ---- CONF-04 stress / allocator checks -------------------
    stress_entries = parse_kv_lines(all_text, "CONF04_STRESS")
    stress_table = {}
    for backend in ("null", "webgl2"):
        entries = [e for e in stress_entries if e.get("backend") == backend]
        record(bool(entries), f"CONF-04 stress result present for backend={backend}")
        if not entries:
            continue
        entry = entries[-1]
        stress_table[backend] = entry
        numeric_zero_fields = [
            "liveBuffers", "liveTextures", "liveTextureViews", "liveSamplers", "liveShaders",
            "liveBindGroups", "liveBindGroupLayouts", "livePipelineLayouts", "livePipelines", "pendingDeferred",
        ]
        zero_ok = all(int(entry.get(field, "-1")) == 0 for field in numeric_zero_fields)
        extra_ok = entry.get("status") == "PASS"
        if backend == "null":
            extra_ok = extra_ok and int(entry.get("allocatorBlocks", "-1")) == 0 and \
                       int(entry.get("allocatorBytes", "-1")) == 0
            record(int(entry.get("maxPendingDeferred", "0")) > 0,
                   f"CONF-04 null observed in-flight deferred destruction maxPendingDeferred={entry.get('maxPendingDeferred')}")
        elif backend == "webgl2":
            extra_ok = extra_ok and int(entry.get("pollGlErrors", "-1")) == 0
        record(zero_ok and extra_ok,
               f"CONF-04 {backend} stress frames={entry.get('frames')} live/deferred zero & backend counters clean")
    alloc_entries = parse_kv_lines(all_text, "CONF04_ALLOC")
    for backend in ("webgl2",):
        entry = find_kv(alloc_entries, backend=backend)
        record(entry is not None and entry.get("status") == "PASS" and
               int(entry.get("allocatorBlocks", "-1")) == 0 and int(entry.get("allocatorBytes", "-1")) == 0,
               f"CONF-04 {backend} Foundation allocator blocks/bytes zero: {entry}")
    # Validation gate policy checks (warnings count as failure too).
    gate_ok = validation_gate(0, 0) and not validation_gate(1, 0) and not validation_gate(0, 1) and \
              not validation_gate(1, 1)
    record(gate_ok, "CONF-04 validation gate rejects errors>0 AND warnings>0")

    # ---- CONF-05 recovery/loss checks ---------------------------
    loss_entries = parse_kv_lines(all_text, "CONF05_LOSS")
    for backend in ("webgl2",):
        entry = find_kv(loss_entries, backend=backend)
        record(entry is not None and entry.get("status") == "PASS" and entry.get("lost") == "1" and
               entry.get("oldHandlesRejected") == "1",
               f"CONF-05 {backend} real loss + old handles rejected: {entry}")
    recovery_entries = parse_kv_lines(all_text, "CONF05_RECOVERY")
    recovery_policy = manifest["recovery"] if manifest else {"maxChannelDiff": 2, "maxDiffPixels": 32}
    for backend in ("webgl2",):
        entry = find_kv(recovery_entries, backend=backend)
        good = entry is not None and entry.get("status") == "PASS" and entry.get("oldEpochHandlesRejected") == "1"
        if good:
            good = int(entry.get("prePostMaxChannelDiff", "999")) <= recovery_policy["maxChannelDiff"] and \
                   int(entry.get("prePostDiffPixels", "999999")) <= recovery_policy["maxDiffPixels"]
        if good and "postVsRefMaxChannelDiff" in entry:
            good = int(entry.get("postVsRefMaxChannelDiff", "999")) <= recovery_policy["maxChannelDiff"] and \
                   int(entry.get("postVsRefDiffPixels", "999999")) <= recovery_policy["maxDiffPixels"]
        if good and backend == "webgl2" and "oldEpoch" in entry and "newEpoch" in entry:
            good = entry.get("oldEpoch") != entry.get("newEpoch")
        record(good, f"CONF-05 {backend} recovery pre/post pixels & old-epoch rejection: {entry}")
    webgl2_summary = parse_kv_lines(webgl2_text, "CONFORMANCE")
    summary_line_webgl2 = next((e for e in webgl2_summary if "status" in e and "backend_set" in e), None)
    record(summary_line_webgl2 is not None and summary_line_webgl2.get("status") == "PASS" and
           summary_line_webgl2.get("failures") == "0",
           f"webgl2 summary PASS: {summary_line_webgl2.get('_line') if summary_line_webgl2 else None}")

    # ---- Repository checks ------------------------------------------------
    _, code_docs, out_docs, err_docs = run_command(
        [python, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT, name="check_docs", logs_dir=logs_dir
    )
    record(code_docs == 0, f"scripts/check_docs.py exit={code_docs}")
    if out_docs.strip():
        notes.append(out_docs.strip().splitlines()[-1])
    _, code_tests, out_tests, err_tests = run_command(
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT, name="scripts_unittest", logs_dir=logs_dir,
    )
    record(code_tests == 0, f"python -B -m unittest discover -s scripts exit={code_tests}")
    unittest_text = (out_tests + "\n" + err_tests).strip()
    if code_tests != 0 and "No module named 'brotli'" in unittest_text:
        notes.append("scripts unittest requires Python package 'brotli' (pip install brotli)")
    unittest_tail = "\n".join(unittest_text.splitlines()[-3:]) if unittest_text else ""

    # ---- Version / environment summary -----------------------------------
    _, _, emxx_version, _ = run_command([emxx, "--version"], env=env, name="emxx_version", logs_dir=logs_dir)
    _, _, cmake_version, _ = run_command([cmake, "--version"], env=env, name="cmake_version", logs_dir=logs_dir)
    chrome_version = file_version(chrome) if chrome else None

    summary_payload = {
        "output_root": str(output),
        "adr": "ADR-0024",
        "manifest": {"path": MANIFEST_PATH.as_posix(), "batchId": manifest["batchId"] if manifest else None,
                     "tamperGuard": tamper_guard_ok, "tamperGuardReason": tampered_reason},
        "environment": {
            "chrome": {"path": str(chrome) if chrome else None, "version": chrome_version},
            "emscripten": first_line(emxx_version),
            "cmake": first_line(cmake_version),
            "python": sys.version.split()[0],
        },
        "conf02": {"validTrace": trace_table, "barrierOrders": barrier_orders,
                   "invalid": invalid_table, "zeroWriteAndSegmented": zero_write_table},
        "conf04": {"stress": {k: {kk: vv for kk, vv in v.items() if kk != "_line"}
                               for k, v in stress_table.items()},
                   "allocator": [{k: v for k, v in e.items() if k != "_line"} for e in alloc_entries],
                   "validationGateRejectsWarnings": gate_ok},
        "conf05": {
            "loss": [{k: v for k, v in e.items() if k != "_line"} for e in loss_entries],
            "recovery": [{k: v for k, v in e.items() if k != "_line"} for e in recovery_entries],
        },
        "webgl2Info": webgl2_result.get("glInfo"),
        "submitLossInfo": submit_result.get("glInfo"),
        "diffReport": (artifacts / "diff_report.json").as_posix() if (artifacts / "diff_report.json").is_file() else None,
        "check_docs_exit": code_docs,
        "check_docs_note": notes[-1] if notes else "",
        "scripts_unittest_exit": code_tests,
        "scripts_unittest_tail": unittest_tail,
        "failures": failures,
        "result": "PASS" if not failures else "FAIL",
    }
    (output / "verification_summary.json").write_text(json.dumps(summary_payload, indent=2) + "\n",
                                                      encoding="utf-8", newline="\n")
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
