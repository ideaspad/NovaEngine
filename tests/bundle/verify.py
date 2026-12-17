#!/usr/bin/env python3
"""TASK-004-04 CROSS-01..04 verification driver (Emscripten WASM/WebGL2, ADR-0021).

Builds the frozen browser (Emscripten wasm32/WebGL2) bundle host BEFORE
generating any bundles, records its SHA-256 digests in shell_manifest.json,
then runs same-instance A -> B -> A swap scenarios in live Headless Chrome
over a local HTTP server. CROSS-05 is retired under ADR-0020.
"""
from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
BUNDLES = ["A", "B", "bad_missing", "bad_hash", "bad_traversal", "bad_binding"]
CHROME_CANDIDATES = (
    Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
    Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
)

HARNESS_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><title>Nova Bundle Host CROSS-04</title></head>
<body>
<canvas id="nova-canvas" width="320" height="192" style="width:320px;height:192px;display:block"></canvas>
<script>
window.__pageLoads = (window.__pageLoads || 0) + 1;
</script>
<script src="nova_bundle_host_web.js"></script>
<script>
(async function () {
  'use strict';
  const cppLogs = [];
  const jsLogs = [];
  const result = { error: null, cppLogs: cppLogs, jsLogs: jsLogs, pageLoads: 0, checks: -1,
                   failures: -1, pixel: [0,0,0,0], glInfo: null, registerResults: [], runResult: -1,
                   renderFrames: 0, renderBytes: 0 };
  function logCpp(text) { const s = String(text); cppLogs.push(s); console.log(s); }
  function logJs(text) { jsLogs.push(String(text)); }
  function encodeUtf8(text) {
    const str = String(text);
    const bytes = [];
    for (let i = 0; i < str.length; ++i) {
      let code = str.charCodeAt(i);
      if (code < 0x80) bytes.push(code);
      else if (code < 0x800) bytes.push(0xc0 | (code >> 6), 0x80 | (code & 0x3f));
      else bytes.push(0xe0 | (code >> 12), 0x80 | ((code >> 6) & 0x3f), 0x80 | (code & 0x3f));
    }
    return Uint8Array.from(bytes);
  }
  try {
    result.pageLoads = window.__pageLoads;
    const module = await createNovaBundleHost({ print: logCpp, printErr: function (t) { logCpp('STDERR: ' + String(t)); } });
    const resetRc = module._nova_bundle_host_reset();
    if (resetRc !== 0) throw new Error('nova_bundle_host_reset failed ' + resetRc);
    const canvas = document.getElementById('nova-canvas');
    const gl = canvas.getContext('webgl2');
    if (gl) {
      const dbg = gl.getExtension('WEBGL_debug_renderer_info');
      result.glInfo = {
        version: gl.getParameter(gl.VERSION),
        shadingLanguageVersion: gl.getParameter(gl.SHADING_LANGUAGE_VERSION),
        vendor: gl.getParameter(gl.VENDOR),
        renderer: gl.getParameter(gl.RENDERER),
        unmaskedRenderer: dbg ? gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) : null,
        maxTextureSize: gl.getParameter(gl.MAX_TEXTURE_SIZE),
        isContextLost: gl.isContextLost()
      };
    }
    const indexResponse = await fetch('/bundles/index.json', { cache: 'no-store' });
    if (!indexResponse.ok) throw new Error('bundles index fetch failed ' + indexResponse.status);
    const index = await indexResponse.json();
    for (const entry of index.files) {
      const response = await fetch('/bundles/' + entry.url, { cache: 'no-store' });
      if (!response.ok) throw new Error('bundle fetch failed ' + entry.url + ' ' + response.status);
      const data = new Uint8Array(await response.arrayBuffer());
      const bundleBytes = encodeUtf8(entry.bundle);
      const pathBytes = encodeUtf8(entry.vpath);
      const offset = module._nova_bundle_host_stage_offset();
      const capacity = module._nova_bundle_host_stage_capacity();
      if (bundleBytes.length + pathBytes.length + data.length > capacity) throw new Error('stage overflow');
      const view = module.HEAPU8;
      if (offset <= 0 || offset + bundleBytes.length + pathBytes.length + data.length > view.byteLength) {
        throw new Error('stage out of bounds');
      }
      view.set(bundleBytes, offset);
      view.set(pathBytes, offset + bundleBytes.length);
      view.set(data, offset + bundleBytes.length + pathBytes.length);
      const rc = module._nova_bundle_host_register_file(bundleBytes.length, pathBytes.length, data.length);
      result.registerResults.push({ url: entry.url, rc: rc });
      if (rc !== 0) throw new Error('register_file failed ' + entry.url + ' rc=' + rc);
    }
    result.runResult = module._nova_bundle_host_run();
    result.checks = module._nova_bundle_host_checks();
    result.failures = module._nova_bundle_host_failures();
    result.renderFrames = module._nova_bundle_host_render_frames();
    result.renderBytes = module._nova_bundle_host_render_bytes();
    result.pixel = [module._nova_bundle_host_pixel_r(), module._nova_bundle_host_pixel_g(),
                    module._nova_bundle_host_pixel_b(), module._nova_bundle_host_pixel_a()];
  } catch (e) {
    result.error = String(e) + '\\n' + (e && e.stack ? e.stack : '');
    logJs('JS_ERROR ' + result.error);
  }
  try {
    await fetch('/result', { method: 'POST', headers: { 'Content-Type': 'application/json' },
                             body: JSON.stringify(result) });
  } catch (e) {
    console.error('POST failed', e);
  }
  document.title = 'DONE';
})();
</script>
</body></html>
"""


class ResultServer:
    def __init__(self, serve_dir):
        self.serve_dir = Path(serve_dir).resolve()
        self.result = None
        self.body = None
        self.event = threading.Event()
        self.requests = []
        parent = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                parent.requests.append(fmt % args)

            def do_GET(self):
                path = self.path.split("?", 1)[0]
                if path == "/":
                    path = "/harness.html"
                name = path.lstrip("/")
                candidate = (parent.serve_dir / name).resolve()
                try:
                    candidate.relative_to(parent.serve_dir)
                except ValueError:
                    self.send_error(403)
                    return
                if not candidate.is_file():
                    self.send_error(404)
                    return
                parent.requests.append("GET " + path)
                data = candidate.read_bytes()
                content_type = "application/octet-stream"
                if candidate.suffix == ".html":
                    content_type = "text/html; charset=utf-8"
                elif candidate.suffix == ".js":
                    content_type = "application/javascript; charset=utf-8"
                elif candidate.suffix == ".wasm":
                    content_type = "application/wasm"
                elif candidate.suffix == ".json":
                    content_type = "application/json; charset=utf-8"
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(data)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                parent.body = body.decode("utf-8", "replace")
                try:
                    parent.result = json.loads(parent.body)
                except json.JSONDecodeError:
                    parent.result = {"error": "invalid JSON result", "raw": parent.body}
                self.send_response(200)
                self.send_header("Content-Length", "2")
                self.end_headers()
                self.wfile.write(b"OK")
                parent.event.set()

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


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def which_tool(name, env):
    return shutil.which(name, path=env.get("PATH")) or name


def build_env(out):
    env = dict(os.environ)
    if os.name == "nt":
        existing_path = env.get("PATH", "")
        tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        if tc_root:
            root_path = Path(tc_root)
            candidates = [
                root_path / "emsdk" / "install" / "emscripten",
                root_path / "emsdk" / "install" / "bin",
                root_path / "emsdk" / "upstream" / "emscripten",
                root_path / "emsdk" / "upstream" / "bin",
                root_path,
            ]
            em_cfg = root_path / "emsdk" / ".emscripten"
            if em_cfg.is_file():
                env["EM_CONFIG"] = str(em_cfg)
            tc_parts = [str(p) for p in candidates if p.is_dir()]
            existing_parts = [
                p for p in existing_path.split(os.pathsep)
                if p and not p.strip(' "').upper().startswith("F:")
            ]
            ordered = [*tc_parts, *existing_parts]
        else:
            existing_parts = [p for p in existing_path.split(os.pathsep) if p]
            fallbacks = [
                str(p) for p in (
                    Path(r"F:\emsdk\upstream\emscripten"),
                    Path(r"F:\emsdk\upstream\bin"),
                    Path(r"F:\ninja-win"),
                ) if p.is_dir()
            ]
            ordered = [*existing_parts, *fallbacks]
        seen = set()
        deduped = []
        for entry in ordered:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                deduped.append(entry)
        env["PATH"] = os.pathsep.join(deduped)
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run_logged(logs_dir, name, command, cwd, env, timeout=240):
    values = wrap_command(command)
    try:
        completed = subprocess.run(values, cwd=str(cwd), env=env, capture_output=True, timeout=timeout)
        stdout = completed.stdout.decode("utf-8", "replace")
        stderr = completed.stderr.decode("utf-8", "replace")
        code = completed.returncode
    except (OSError, subprocess.TimeoutExpired) as exc:
        stdout, stderr, code = "", str(exc), -1
    (logs_dir / f"{name}.log").write_text(
        f"command: {subprocess.list2cmdline(values)}\nexit: {code}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
        encoding="utf-8", newline="\n")
    return code, stdout, stderr


def normalize(text):
    return "\n".join(line.rstrip() for line in text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines())


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    return sha256_bytes(Path(path).read_bytes())


def snapshot_sources():
    return {p.relative_to(ROOT).as_posix(): sha256_file(p) for p in sorted(HERE.rglob("*")) if p.is_file()}


def engine_manifest(game_id, title, width, height):
    return json.dumps({
        "bundleFormatVersion": 1,
        "engineAbiMajor": 1,
        "engineAbiMinorMin": 0,
        "scriptMode": "source",
        "requiredFeatures": ["scene"],
        "gameId": game_id,
        "title": title,
        "logicalResolution": [width, height],
        "fixedTickHz": 60,
        "entryScript": "res://entry.nsr",
        "initialScene": "res://rules.nsc",
        "assets": [
            {"guid": "0x01", "type": "Script", "path": "res://entry.nsr"},
            {"guid": "0x02", "type": "Scene", "path": "res://rules.nsc", "dependencies": ["0x01"]},
        ],
    }, indent=2) + "\n"


def make_package(package_format, version, bundle_id, game_id, ruleset, entry, rules,
                 files, dynamic_dependencies, extra_files=None):
    file_entries = []
    for path, data in files.items():
        file_entries.append({"path": path, "sha256": sha256_bytes(data), "size": len(data)})
    if extra_files:
        file_entries.extend(extra_files)
    return json.dumps({
        "packageFormat": package_format,
        "version": version,
        "bundleId": bundle_id,
        "gameId": game_id,
        "ruleset": ruleset,
        "entry": entry,
        "rules": rules,
        "dynamicDependencies": dynamic_dependencies,
        "files": file_entries,
    }, indent=2) + "\n"


def write_bundle(root, name, package_text, manifest_text, entry_text, rules_text, tamper_rules=None):
    directory = Path(root) / name
    directory.mkdir(parents=True, exist_ok=True)
    files = {
        "package.json": package_text.encode("utf-8"),
        "manifest.json": manifest_text.encode("utf-8"),
        "entry.nsr": entry_text.encode("utf-8"),
        "rules.nsc": rules_text.encode("utf-8"),
    }
    if tamper_rules is not None:
        files["rules.nsc"] = tamper_rules.encode("utf-8")
    for disk_name, data in files.items():
        (directory / disk_name).write_bytes(data)


def generate_bundles(out):
    root = out / "bundles"
    root.mkdir(parents=True, exist_ok=True)
    rules_a = (
        "NSC1\n"
        "ruleset=axis_quota\n"
        "seed=42\n"
        "stream=54\n"
        "width=160\n"
        "height=96\n"
        "speed=8\n"
        "player=20,48\n"
        "targetScore=6\n"
        "moveLimit=8\n"
    )
    rules_b = (
        "NSC1\n"
        "ruleset=zone_capture\n"
        "seed=7\n"
        "stream=11\n"
        "width=192\n"
        "height=128\n"
        "speed=12\n"
        "player=16,16\n"
        "zones=24,16;72,16;120,16;168,16\n"
        "targetScore=30\n"
        "targetZones=3\n"
        "timeLimitTicks=40\n"
        "zoneScore=10\n"
    )
    entry_a = "NSR1 bundle=axis-A ruleset=axis_quota\n"
    entry_b = "NSR1 bundle=zone-B ruleset=zone_capture\n"
    manifest_a = engine_manifest("nova.axis_quota", "Axis Quota", 160, 96)
    manifest_b = engine_manifest("nova.zone_capture", "Nova ZoneCapture", 192, 128)
    deps = ["res://entry.nsr", "res://rules.nsc"]

    def package_for(bundle_id, game_id, ruleset, manifest, entry, rules,
                    extra_deps=None, extra_files=None):
        files = {
            "res://manifest.json": manifest.encode("utf-8"),
            "res://entry.nsr": entry.encode("utf-8"),
            "res://rules.nsc": rules.encode("utf-8"),
        }
        return make_package(1, 1, bundle_id, game_id, ruleset, "res://entry.nsr",
                            "res://rules.nsc", files, deps + (extra_deps or []), extra_files)

    pkg_a = package_for("axis-A", "nova.axis_quota", "axis_quota", manifest_a, entry_a, rules_a)
    pkg_b = package_for("zone-B", "nova.zone_capture", "zone_capture",
                        manifest_b, entry_b, rules_b)
    write_bundle(root, "A", pkg_a, manifest_a, entry_a, rules_a)
    write_bundle(root, "B", pkg_b, manifest_b, entry_b, rules_b)

    # CROSS-01 negative: package manifest declares a dynamic dependency that is missing.
    pkg_missing = package_for("zone-bad-missing", "nova.zone_capture", "zone_capture",
                              manifest_b, entry_b, rules_b,
                              extra_deps=["res://missing_dependency.dat"])
    write_bundle(root, "bad_missing", pkg_missing, manifest_b, entry_b, rules_b)

    # CROSS-01 negative: declared SHA-256 mismatch on rules.nsc.
    write_bundle(root, "bad_hash", pkg_b, manifest_b, entry_b, rules_b,
                 tamper_rules=rules_b + "#tampered-after-hash\n")

    # CROSS-01 negative: path traversal entry in the file list.
    traversal_file = {"path": "res://../secret.txt", "sha256": sha256_bytes(b"secret"), "size": 6}
    pkg_traversal = package_for("zone-bad-traversal", "nova.zone_capture", "zone_capture",
                                manifest_b, entry_b, rules_b,
                                extra_files=[traversal_file])
    write_bundle(root, "bad_traversal", pkg_traversal, manifest_b, entry_b, rules_b)

    # CROSS-03 negative: package hashes are valid but the NSC1 binding is broken.
    bad_rules = "BAD1 not-an-nsc1-ruleset payload\n"
    pkg_binding = package_for("zone-bad-binding", "nova.zone_capture", "zone_capture",
                              manifest_b, entry_b, bad_rules)
    write_bundle(root, "bad_binding", pkg_binding, manifest_b, entry_b, bad_rules)

    index = {"files": []}
    disk_names = {"package.json": "package.json", "res://manifest.json": "manifest.json",
                  "res://entry.nsr": "entry.nsr", "res://rules.nsc": "rules.nsc"}
    for bundle in BUNDLES:
        for vpath, disk in disk_names.items():
            index["files"].append({"bundle": bundle, "vpath": vpath, "url": f"{bundle}/{disk}"})
    (root / "index.json").write_text(json.dumps(index, indent=2) + "\n", encoding="utf-8", newline="\n")
    return root


def find_chrome():
    override = os.environ.get("NOVA_CHROME")
    candidates = ([Path(override)] if override else []) + list(CHROME_CANDIDATES)
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--skip-repo-checks", action="store_true")
    parser.add_argument("--software-webgl", action="store_true",
                        help="Run a functional-only Chrome check with SwiftShader.")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    out.mkdir(parents=True, exist_ok=True)
    for name in ("wasm", "bundles", "serve", "logs", "chrome-profile", "outputs"):
        target = out / name
        if target.exists():
            shutil.rmtree(target)
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    (out / "outputs").mkdir(parents=True, exist_ok=True)
    env = build_env(out)
    before = snapshot_sources()
    (out / "sources_before.json").write_text(json.dumps(before, indent=2), encoding="utf-8", newline="\n")

    checks = []
    failures = []

    def record(condition, message):
        checks.append({"ok": bool(condition), "message": message})
        if condition:
            print(f"PASS {message}")
        else:
            print(f"FAIL {message}")
            failures.append(message)
        return bool(condition)

    # ---- zero-STL source scan -------------------------------------------------
    stl_pattern = re.compile(
        r"std::(?!(?:move|is_void_v)\b)|#include\s*<(?:vector|map|array|string|memory|algorithm|span|optional|"
        r"functional|unordered_map|unordered_set|set|list|deque|thread|mutex|atomic|chrono|iostream|sstream|"
        r"fstream|filesystem|regex|variant|any)>")
    source_files = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    violations = []
    for path in source_files:
        match = stl_pattern.search(path.read_text(encoding="utf-8"))
        if match:
            violations.append(f"{path.name}: {match.group(0)}")
    record(not violations and len(source_files) >= 5,
           f"zero-STL scan tests/bundle cpp/hpp files={len(source_files)} violations={len(violations)}")
    if violations:
        failures.extend(violations)

    cmake = which_tool("cmake", env)
    tool_versions = {}
    for key, compiler, needle in (("em++", "em++", "3.1.41"),):
        code, text, _ = run_logged(logs_dir, f"version_{key.replace('+', 'p')}", [which_tool(compiler, env), "--version"], out, env)
        tool_versions[key] = text.splitlines()[0] if text else ""
        record(code == 0 and needle in text, f"{compiler} version contains {needle}: {tool_versions[key]}")
    code, text, _ = run_logged(logs_dir, "version_cmake", [cmake, "--version"], out, env)
    tool_versions["cmake"] = text.splitlines()[0] if text else ""
    code, text, _ = run_logged(logs_dir, "version_node", [which_tool("node", env), "--version"], out, env)
    tool_versions["node"] = text.strip()
    tool_versions["python"] = sys.version.split()[0]
    chrome = find_chrome()
    tool_versions["chrome"] = None
    if chrome:
        try:
            completed = subprocess.run(
                ["powershell", "-NoProfile", "-Command",
                 f"(Get-Item -LiteralPath '{chrome}').VersionInfo.ProductVersion"],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=20)
            if completed.returncode == 0:
                tool_versions["chrome"] = completed.stdout.strip().splitlines()[-1].strip()
        except Exception:
            pass
    record(chrome is not None, f"Chrome available: {chrome} ({tool_versions['chrome']})")

    # ---- build frozen browser shell BEFORE generating bundles ----------------
    wasm_build = out / "wasm"
    emcmake = which_tool("emcmake", env)
    code, stdout, stderr = run_logged(
        logs_dir, "wasm_configure",
        [emcmake, cmake, "-G", "Ninja", "-S", HERE, "-B", wasm_build, "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"], out, env)
    if not record(code == 0, f"wasm configure exit={code}"):
        failures.append(f"wasm configure: {stderr[-1200:]}")
        return finish(out, checks, failures, before, None, {})
    code, stdout, stderr = run_logged(
        logs_dir, "wasm_build",
        [cmake, "--build", wasm_build, "--target", "nova_bundle_host_web", "--parallel", "2"], out, env, timeout=900)
    if not record(code == 0, f"wasm build exit={code}"):
        failures.append(f"wasm build: {(stderr + stdout)[-1800:]}")
        return finish(out, checks, failures, before, None, {})

    wasm_js = wasm_build / "bin" / "nova_bundle_host_web.js"
    wasm_wasm = wasm_build / "bin" / "nova_bundle_host_web.wasm"
    record(wasm_js.is_file() and wasm_wasm.is_file(), "frozen browser shell js+wasm artifacts exist")

    # Compile flag checks for tests/bundle sources.
    for abi, build_dir in (("wasm", wasm_build),):
        commands_path = build_dir / "compile_commands.json"
        if commands_path.is_file():
            commands = json.loads(commands_path.read_text(encoding="utf-8"))
            flagged = 0
            for item in commands:
                source = Path(item["file"]).resolve()
                if source.is_relative_to(HERE.resolve()):
                    flagged += 1
                    tokens = item["command"].split()
                    missing = [flag for flag in FLAGS if flag not in tokens]
                    if missing:
                        record(False, f"{abi} compile flags {source.name}: missing={missing}")
                    else:
                        record(True, f"{abi} compile flags {source.name}")
            record(flagged >= 4, f"{abi} compile commands cover tests/bundle sources ({flagged})")
        else:
            record(False, f"{abi} compile_commands.json missing")

    shell_manifest = {
        "format": 1,
        "note": "Frozen shell digests computed BEFORE bundle files are generated/loaded; shell binaries do not embed bundles.",
        "frozen_before_bundles": True,
        "browser_shell": {
            "js": {"artifact": "wasm/bin/nova_bundle_host_web.js",
                   "sha256": sha256_file(wasm_js) if wasm_js.is_file() else None,
                   "size": wasm_js.stat().st_size if wasm_js.is_file() else 0},
            "wasm": {"artifact": "wasm/bin/nova_bundle_host_web.wasm",
                     "sha256": sha256_file(wasm_wasm) if wasm_wasm.is_file() else None,
                     "size": wasm_wasm.stat().st_size if wasm_wasm.is_file() else 0},
        },
    }
    (out / "shell_manifest.json").write_text(json.dumps(shell_manifest, indent=2) + "\n",
                                             encoding="utf-8", newline="\n")
    record(shell_manifest["browser_shell"]["js"]["sha256"] is not None and
           shell_manifest["browser_shell"]["wasm"]["sha256"] is not None,
           "shell_manifest.json records frozen js/wasm SHA-256 digests before bundle creation")

    # ---- generate bundles AFTER freezing shell digests -----------------------
    bundles_dir = generate_bundles(out)
    record(bundles_dir.is_dir() and (bundles_dir / "A" / "package.json").is_file() and
           (bundles_dir / "B" / "package.json").is_file(),
           "bundles A/B and negative variants generated after shell_manifest.json")

    expected_markers = [
        "CROSS-01 PASS negative_rejections=3 active_mutated=0",
        "CROSS-01 sha256_self_check=1 bad_missing=MISSINGDEPENDENCY bad_hash=INCOMPATIBLECONTENT bad_traversal=INVALIDARGUMENT",
        "CROSS-02 PASS distinct_manifest=1 distinct_rules=1 distinct_win_loss=1",
        "CROSS-02 A ruleset=axis_quota win=tick:8/score:6/reason:QUOTAREACHED loss=tick:8/reason:MOVELIMIT game=nova.axis_quota",
        "CROSS-02 B ruleset=zone_capture win=tick:8/score:30/zones:3/reason:TARGETREACHED loss=tick:40/reason:TIMEREXPIRED game=nova.zone_capture",
        "CROSS-03 A_play tick=4 score=2 x=36 moves=2 outcome=PLAYING",
        "CROSS-03 B_win tick=8 score=30 zones=3 outcome=WON reason=TARGETREACHED",
        "CROSS-03 B_loss tick=40 score=0 zones=0 outcome=LOST reason=TIMEREXPIRED",
        "CROSS-03 late_A_rejected=1 code=STALELEASE b_state_intact=1 b_binding_intact=1",
        "CROSS-03 A_replay_match=1 tick=4 score=2 x=36 outcome=PLAYING",
        "CROSS-03 reject name=bad_missing code=MISSINGDEPENDENCY active=A intact=1",
        "CROSS-03 reject name=bad_hash code=INCOMPATIBLECONTENT active=A intact=1",
        "CROSS-03 reject name=bad_traversal code=INVALIDARGUMENT active=A intact=1",
        "CROSS-03 reject name=bad_binding code=INCOMPATIBLECONTENT active=A intact=1",
        "CROSS-03 A_interactive=1 tick=6 score=1 x=28 outcome=PLAYING active=A",
        "CROSS-03 PASS same_instance_A_B_A=1 shell_unchanged=1 late_rejected=1 rollback_interactive=1",
        "CROSS-03 leaks=0 blocks=0 bytes=0",
        "CROSS-05 RETIRED under ADR-0020",
        "NOVA_BUNDLE_HOST PASS",
    ]

    # ---- browser live Headless Chrome 158 run --------------------------------
    serve = out / "serve"
    serve.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wasm_js, serve / "nova_bundle_host_web.js")
    shutil.copy2(wasm_wasm, serve / "nova_bundle_host_web.wasm")
    shutil.copytree(bundles_dir, serve / "bundles")
    (serve / "harness.html").write_text(HARNESS_HTML, encoding="utf-8", newline="\n")
    server = ResultServer(serve)
    server.start()
    profile = out / "chrome-profile"
    url = f"http://127.0.0.1:{server.port}/"
    chrome_cmd = [
        chrome, "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist", "--no-first-run",
        "--no-default-browser-check", "--disable-background-networking", "--disable-features=Translate",
        f"--user-data-dir={profile}", url,
    ]
    if args.software_webgl:
        chrome_cmd[1:1] = ["--use-angle=swiftshader", "--enable-unsafe-swiftshader"]
    chrome_out = logs_dir / "chrome_stdout.log"
    chrome_err = logs_dir / "chrome_stderr.log"
    web_result = None
    web_requests = []
    if chrome:
        with chrome_out.open("wb") as out_file, chrome_err.open("wb") as err_file:
            proc = subprocess.Popen([str(x) for x in chrome_cmd], stdout=out_file, stderr=err_file)
            server.event.wait(150)
            if proc.poll() is None:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"], capture_output=True, timeout=20)
                else:
                    proc.terminate()
                try:
                    proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    proc.kill()
    server.stop()
    web_requests = list(server.requests)
    (logs_dir / "http_requests.log").write_text("\n".join(web_requests) + "\n", encoding="utf-8")
    web_result = server.result
    record(web_result is not None, "live Headless Chrome posted CROSS-04 result")
    if web_result is None:
        failures.append("no web result from Headless Chrome; chrome stderr tail: " +
                        (chrome_err.read_text(encoding="utf-8", errors="replace")[-1200:] if chrome_err.is_file() else ""))
    else:
        (out / "web_result.json").write_text(json.dumps(web_result, indent=2) + "\n", encoding="utf-8", newline="\n")
        cpp_logs = "\n".join(str(x) for x in web_result.get("cppLogs", []))
        (out / "outputs" / "web_cpp_logs.txt").write_text(cpp_logs + "\n", encoding="utf-8", newline="\n")
        record(web_result.get("error") is None, f"web harness error none ({str(web_result.get('error'))[:200]})")
        if web_result.get("error"):
            failures.append(f"web harness error: {web_result.get('error')}")
        record(web_result.get("pageLoads") == 1, f"same-instance browser page_load_count={web_result.get('pageLoads')} (no reload)")
        doc_get = [r for r in web_requests if r.strip() in ("GET /", "GET /harness.html")]
        record(len(doc_get) == 1, f"HTTP server observed one document GET (count={len(doc_get)})")
        record(web_result.get("runResult") == 0 and web_result.get("failures") == 0,
               f"browser bundle host runResult={web_result.get('runResult')} failures={web_result.get('failures')}")
        record(int(web_result.get("checks", -1)) > 0,
               f"browser checks={web_result.get('checks')} failures={web_result.get('failures')}")
        reg_ok = all(item.get("rc") == 0 for item in web_result.get("registerResults", []))
        record(reg_ok and len(web_result.get("registerResults", [])) >= 24,
               f"browser registered runtime bundle files ({len(web_result.get('registerResults', []))})")
        record(web_result.get("checks") == web_result.get("checks") and
               web_result.get("failures") == 0,
               "browser CROSS checks all passed")
        normalized_web = normalize(cpp_logs)
        for needle in expected_markers:
            record(needle in normalized_web, f"web marker: {needle[:80]}")
            if needle not in normalized_web:
                failures.append(f"web missing marker: {needle}")
        gl_info = web_result.get("glInfo") or {}
        version = str(gl_info.get("version") or "")
        renderer = str(gl_info.get("unmaskedRenderer") or gl_info.get("renderer") or "")
        record(bool(version) and ("WebGL 2" in version or "OpenGL ES 3.0" in version),
               f"live WebGL2 context version={version}")
        record(bool(renderer) and gl_info.get("isContextLost") is False,
               f"live WebGL2 renderer={renderer} contextLost={gl_info.get('isContextLost')}")
        pixel = web_result.get("pixel") or []
        expected_pixel = [51, 102, 153, 255]  # final active bundle A tint
        pixel_ok = len(pixel) == 4 and all(abs(int(pixel[i]) - expected_pixel[i]) <= 1 for i in range(4))
        record(pixel_ok, f"WebGL2 default framebuffer pixel={pixel} matches bundle A tint {expected_pixel}")
        record(int(web_result.get("renderFrames", 0)) >= 4 and int(web_result.get("renderBytes", 0)) ==
               int(web_result.get("renderFrames", 0)) * 32,
               f"browser render frames={web_result.get('renderFrames')} bytes={web_result.get('renderBytes')}")
        record(web_result.get("failures") == 0 and web_result.get("checks") ==
               int(re.findall(r"NOVA_BUNDLE_HOST PASS checks=(\d+) failures=0", cpp_logs)[0])
               if re.findall(r"NOVA_BUNDLE_HOST PASS checks=(\d+) failures=0", cpp_logs) else False,
               "browser shared check count matches NOVA_BUNDLE_HOST summary")
        web_artifacts_ok = (sha256_file(serve / "nova_bundle_host_web.js") ==
                            shell_manifest["browser_shell"]["js"]["sha256"] and
                            sha256_file(serve / "nova_bundle_host_web.wasm") ==
                            shell_manifest["browser_shell"]["wasm"]["sha256"])
        record(web_artifacts_ok, "frozen browser shell .js/.wasm SHA-256 identical before and after run")
        if not web_artifacts_ok:
            failures.append("browser shell artifact digest changed")

    # ---- repository gates -----------------------------------------------------
    if not args.skip_repo_checks:
        python = sys.executable
        code, stdout, stderr = run_logged(logs_dir, "check_docs", [python, "-B", "scripts/check_docs.py"], ROOT, env, timeout=180)
        docs_text = (stdout + stderr).strip()
        record(code == 0 and docs_text.startswith("OK "),
               f"python scripts/check_docs.py exit={code} ({docs_text.splitlines()[-1] if docs_text else ''})")
        if code != 0:
            failures.append(f"check_docs failed: {docs_text[-800:]}")
        code, stdout, stderr = run_logged(
            logs_dir, "scripts_unittest",
            [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"], ROOT, env, timeout=180)
        unit_text = (stdout + stderr).strip()
        ran_match = re.search(r"Ran (\d+) tests?", unit_text)
        ran_count = int(ran_match.group(1)) if ran_match else 0
        unit_lines = unit_text.rstrip().splitlines()
        unit_ok = (code == 0 and ran_match is not None and ran_count > 0 and
                   bool(unit_lines) and unit_lines[-1].strip() == "OK")
        record(unit_ok,
               f"python -B -m unittest discover -s scripts exit={code} ({ran_count}/{ran_count})")
        if not unit_ok:
            failures.append(f"scripts unittest failed: {unit_text[-800:]}")

    record(before == snapshot_sources(), "tests/bundle source tree hash unchanged by verification")
    if before != snapshot_sources():
        failures.append("tests/bundle source tree changed during verification")

    return finish(out, checks, failures, before, shell_manifest, web_result, tool_versions)


def finish(out, checks, failures, before, shell_manifest, web_result, tool_versions=None):
    all_ok = not failures and all(item["ok"] for item in checks)
    summary = {
        "result": "PASS" if all_ok else "FAIL",
        "task": "TASK-004-04",
        "checks_total": len(checks),
        "checks_passed": sum(1 for item in checks if item["ok"]),
        "failures": failures,
        "shell_manifest": shell_manifest,
        "cross_01": "PASS" if all_ok else "SEE FAILURES",
        "cross_02": "PASS" if all_ok else "SEE FAILURES",
        "cross_03": "PASS" if all_ok else "SEE FAILURES",
        "cross_04": "PASS (Headless Chrome 158 WebGL2)" if all_ok else "SEE FAILURES",
        "cross_05": "RETIRED under ADR-0020 (minigame platforms exited)",
        "web": {"pageLoads": web_result.get("pageLoads") if web_result else None,
                "checks": web_result.get("checks") if web_result else None,
                "pixel": web_result.get("pixel") if web_result else None},
        "tools": tool_versions or {},
        "checks": checks,
    }
    (out / "verification_summary.json").write_text(json.dumps(summary, indent=2) + "\n",
                                                   encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={summary['checks_passed']}/{summary['checks_total']} failures={len(failures)}")
    print(f"summary={out / 'verification_summary.json'}")
    for failure in failures:
        print(f"FAILURE {failure}")
    print("CROSS-05 RETIRED under ADR-0020")
    print("RESULT " + summary["result"])
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
