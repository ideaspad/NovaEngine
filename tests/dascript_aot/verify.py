"""E02 daScript 0.6.6 Interpreter vs Standalone AOT (Nano) visible-state GPU equivalence verifier.

Runs the exact same real `.das` gameplay script (`gameplay.das`) and deterministic 80-tick input stream
through Emscripten wasm32 Chrome WebGL2:
  1. Emscripten wasm32 Chrome WebGL2 + daScript Interpreter (`libnova_das_full.a`)
  2. Emscripten wasm32 Chrome WebGL2 + daScript Standalone AOT (`libnova_das_nano.a`, generated offline by host `nova_daslang_host.exe`)

Both feed NovaEngine `Graphics2D` + `Batcher2D` -> real WebGL2 offscreen RGBA8Unorm targets,
read back framebuffers, export PNGs, and assert 0-pixel divergence across Interpreter vs Standalone AOT,
plus controlled negative perturbed-input divergence and panic recovery.
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import base64
import hashlib
import http.server
import json
import math
import os
from pathlib import Path
import re
import runpy
import shutil
import stat
import subprocess
import tempfile
import threading

try:
    from PIL import Image, ImageChops
except ImportError:
    Image = None
    ImageChops = None

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
NOVA_TOOLCHAINS = Path.home() / ".nova_toolchains"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-dascript-aot"
DEFAULT_TC = NOVA_TOOLCHAINS if (NOVA_TOOLCHAINS / "emsdk").is_dir() else (BASE / "TASK-008-03/toolchain")
DAS_DIR = (
    (NOVA_TOOLCHAINS / "deps/dascript-886801f9")
    if (NOVA_TOOLCHAINS / "deps/dascript-886801f9").is_dir()
    else (BASE / "deps/dascript-886801f9")
)
DAS_REV = "886801f9d006a878deb83de86f73f02545459338"
DAS_CACHE = (
    (NOVA_TOOLCHAINS / "das_cache")
    if (NOVA_TOOLCHAINS / "das_cache").is_dir()
    else (BASE / "TASK-001-01/run-20261215")
)
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")

LOCKED_ARCHIVES = {
    "wasm": {
        "libnova_das_full.a": "ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8",
        "libnova_das_nano.a": "8fe8b66fc6c6c87db5d571ffdf97e450d012abb91a12a19e6b55744befd06016",
        "libnova_das_uriparser.a": "79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e",
    },
}
# Rebuilt 2026-12-16 from the exact same locked daScript 0.6.6 commit 886801f9d006a878deb83de86f73f02545459338
# (previous 2026-12-15 PE build SHA-256: 15ed4241dd2033381556b09e4969fb4e081272677ca8eaafaa8e1e4856506f72).
# All three wasm archives in LOCKED_ARCHIVES remain unchanged.
LOCKED_DASLANG_HOST_SHA = "0661d628a41436886120e30ddbd075ceb633a1bc150a4ef671615e16068f493a"

FORBIDDEN_NANO_SYMBOLS = (
    "das_yyparse",
    "das2_yyparse",
    "compileDaScript",
    "Module_BuiltIn",
    "simulateProgram",
)

CAPTURE_STEMS = ("tick01", "tick24", "tick48", "tick80", "perturbed48")
FRAME_SIZE = 256
FRAME_BYTES = FRAME_SIZE * FRAME_SIZE * 4

DOCS_CHECK = runpy.run_path(str(ROOT / "scripts/check_docs.py"))

WEBGL2_VERT_GLSL = """#version 300 es
precision highp float;
layout(location = 0) in vec4 aPosSize;
layout(location = 1) in vec2 aRotDepth;
layout(location = 2) in vec4 aColorU8;
layout(location = 3) in vec4 aFlagsU8;
layout(location = 4) in vec4 aUvRect;

out vec4 vColor;
out vec2 vLocalPx;
out vec2 vHalfSize;
out float vCornerRadius;

void main() {
    vec2 c = vec2(0.0);
    if (gl_VertexID == 0 || gl_VertexID == 3) {
        c = vec2(-0.5, -0.5);
    } else if (gl_VertexID == 1) {
        c = vec2( 0.5, -0.5);
    } else if (gl_VertexID == 2 || gl_VertexID == 4) {
        c = vec2( 0.5,  0.5);
    } else {
        c = vec2(-0.5,  0.5);
    }
    vec2 localPx = c * aPosSize.zw;
    vec2 px = aPosSize.xy + localPx;
    float ndcX = (px.x / 256.0) * 2.0 - 1.0;
    float ndcY = 1.0 - (px.y / 256.0) * 2.0;
    gl_Position = vec4(ndcX, ndcY, aRotDepth.y, 1.0);
    vColor = aColorU8 / 255.0;
    vLocalPx = localPx;
    vHalfSize = aPosSize.zw * 0.5;
    float radius88 = aFlagsU8.z + aFlagsU8.w * 256.0;
    vCornerRadius = radius88 / 256.0;
}
"""

WEBGL2_FRAG_GLSL = """#version 300 es
precision highp float;
in vec4 vColor;
in vec2 vLocalPx;
in vec2 vHalfSize;
in float vCornerRadius;

out vec4 outColor;

void main() {
    if (vCornerRadius > 0.0) {
        vec2 q = abs(vLocalPx) - (vHalfSize - vec2(vCornerRadius));
        float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - vCornerRadius;
        if (d > 0.0) {
            discard;
        }
    }
    outColor = vColor;
}
"""


def require(cond, msg):
    if not cond:
        raise RuntimeError(str(msg))


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def validate_output_dir(raw_output: Path | str, repo_root: Path) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")
    if len(text) >= 2 and text[1] == ":":
        if not text[0].isascii() or not text[0].isalpha():
            raise ValueError(f"--output contains invalid drive prefix: {raw_output}")
        if len(text) == 2 or text[2] not in ("\\", "/"):
            raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
        if ":" in text[2:]:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    anchor_str = probe.anchor
    cur = Path(anchor_str) if anchor_str else Path()
    for part in (probe.parts[1:] if anchor_str else probe.parts):
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        try:
            st = os.lstat(cur)
        except FileNotFoundError:
            st = None
        if st is not None and not stat.S_ISDIR(st.st_mode):
            raise ValueError(f"--output path component exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if abs_path == abs_path.parent or not abs_path.name:
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if resolved == resolved.parent or not resolved.name:
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        if resolved == root or resolved.is_relative_to(root) or root.is_relative_to(resolved):
            raise ValueError(f"--output must be out-of-repo ({root}): {resolved}")

    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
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


def strict_json_dumps(obj, **kwargs) -> str:
    kwargs["allow_nan"] = False
    return json.dumps(obj, **kwargs)


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess argument: {item!r}")
    return cmd


def _child_env(env: dict[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def file_version(path: Path, env: dict[str, str] | None = None) -> str | None:
    try:
        ps_path = str(path).replace("'", "''")
        completed = subprocess.run(
            _validate_cmd([
                "powershell", "-NoProfile", "-Command",
                f"(Get-Item -LiteralPath '{ps_path}').VersionInfo.ProductVersion",
            ]),
            env=_child_env(env),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            timeout=_validate_timeout(20),
        )
        if completed.returncode == 0 and completed.stdout.strip():
            return completed.stdout.strip().splitlines()[-1].strip()
    except Exception:
        pass
    return None


def _terminate_process_tree(proc: subprocess.Popen, env: dict[str, str] | None = None) -> None:
    if proc.poll() is None:
        if os.name == "nt":
            try:
                subprocess.run(
                    ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                    env=_child_env(env),
                    capture_output=True,
                    shell=False,
                    timeout=_validate_timeout(20),
                )
            except (OSError, subprocess.TimeoutExpired):
                pass
        else:
            try:
                proc.terminate()
            except OSError:
                pass
    try:
        proc.wait(timeout=_validate_timeout(15))
    except subprocess.TimeoutExpired:
        try:
            proc.kill()
        except OSError:
            pass
        try:
            proc.wait(timeout=_validate_timeout(10))
        except subprocess.TimeoutExpired:
            pass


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
                elif candidate.suffix == ".json":
                    content_type = "application/json; charset=utf-8"
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(data)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self):
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = -1
                if length < 0:
                    self.send_error(400)
                    return
                body = self.rfile.read(length)
                server_self.body = body.decode("utf-8", "replace")
                try:
                    server_self.result = strict_json_loads(server_self.body)
                except (json.JSONDecodeError, ValueError) as exc:
                    server_self.result = {"error": f"invalid JSON result: {exc}", "raw": server_self.body}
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
        if self.thread.is_alive():
            self.thread.join(timeout=5)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def save_json(path: Path, data) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(strict_json_dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def bytes_to_c_array(blob: bytes) -> str:
    return ",".join(str(b) for b in blob)


class Runner:
    def __init__(self, out_dir: Path, skip_build: bool, das_dir: Path = DAS_DIR, das_cache: Path = DAS_CACHE,
                 tc_root: Path | None = None, chrome: Path = CHROME, allow_custom_archives: bool = False):
        require(Image is not None and ImageChops is not None, "Pillow (PIL) is required")
        self.out = validate_output_dir(out_dir, ROOT)
        self.skip_build = skip_build
        self.das_dir = das_dir.resolve()
        self.das_cache = das_cache.resolve()
        self.chrome = chrome
        self.allow_custom_archives = allow_custom_archives or (
            os.environ.get("NOVA_ALLOW_CUSTOM_DAS_ARCHIVES", "").strip() == "1"
        )
        self.logs_dir = self.out / "logs"
        self.frames_dir = self.out / "frames"
        self.gen_dir = self.out / "standalone_gen"
        self.assets_dir = self.out / "assets"
        for d in (self.out, self.logs_dir, self.frames_dir, self.gen_dir, self.assets_dir):
            d.mkdir(parents=True, exist_ok=True)

        self.tc = (tc_root or Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TC)).resolve()
        em_candidates = [self.tc / "emsdk/install/emscripten", self.tc / "tools/emscripten"]
        self.em = next((p for p in em_candidates if (p / "em++.bat").is_file()), self.tc / "emsdk/install/emscripten")
        search_paths = [
            str(p)
            for p in (self.em, self.tc / "emsdk/install/bin", self.tc / "tools/bin", self.tc / "bin", self.tc)
            if p.is_dir()
        ]
        search_paths += [p for p in os.environ.get("PATH", "").split(os.pathsep) if p]
        path_str = os.pathsep.join(search_paths)
        self.cxx = (self.em / "em++.bat") if (self.em / "em++.bat").is_file() else Path(shutil.which("em++", path=path_str) or str(self.em / "em++.bat"))
        self.emcmake = (self.em / "emcmake.bat") if (self.em / "emcmake.bat").is_file() else Path(shutil.which("emcmake", path=path_str) or str(self.em / "emcmake.bat"))
        self.ninja = next((p for p in (self.tc / "ninja.exe", self.tc / "bin/ninja.exe") if p.is_file()), None) or Path(
            shutil.which("ninja", path=path_str) or str(self.tc / "ninja.exe")
        )
        self.nm = next(
            (p for p in (self.em.parent / "bin/llvm-nm.exe", self.tc / "emsdk/install/bin/llvm-nm.exe", self.tc / "tools/bin/llvm-nm.exe") if p.is_file()),
            None,
        ) or Path(shutil.which("llvm-nm", path=path_str) or str(self.tc / "emsdk/install/bin/llvm-nm.exe"))

        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            em_cache = Path(env_em_cache)
            em_cache.mkdir(parents=True, exist_ok=True)
        else:
            em_cache = self.out / "em_cache"
            em_cache.mkdir(parents=True, exist_ok=True)
            for seed in (self.tc / "emsdk/cache", self.em / "cache"):
                if not (em_cache / "sysroot_install.stamp").exists() and (seed / "sysroot_install.stamp").exists():
                    shutil.copytree(seed / "sysroot", em_cache / "sysroot", dirs_exist_ok=True)
                    shutil.copyfile(seed / "sysroot_install.stamp", em_cache / "sysroot_install.stamp")
                    break

        self.env = os.environ.copy()
        self.env.update(
            PATH=path_str,
            NOVA_TOOLCHAIN_ROOT=str(self.tc),
            EM_CACHE=str(em_cache),
            TMP=str(self.out),
            TEMP=str(self.out),
            TMPDIR=str(self.out),
            PYTHONDONTWRITEBYTECODE="1",
            BINARYEN_CORES="4",
        )
        em_cfg = self.tc / "emsdk/.emscripten"
        if em_cfg.is_file():
            self.env["EM_CONFIG"] = str(em_cfg)
        self.commands = []

    def exec(self, label: str, *args, cwd=None, timeout=600) -> str:
        cmd = [str(a) for a in args]
        resolved = shutil.which(cmd[0], path=self.env["PATH"]) or cmd[0]
        cmd[0] = resolved
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd.exe", "/c", *cmd]
        cmd = _validate_cmd(cmd)
        validated_timeout = _validate_timeout(timeout)
        self.commands.append({"name": label, "cmd": cmd, "cwd": str(cwd or self.out)})
        save_json(self.out / "commands.json", self.commands)
        print(f"[{label}]", flush=True)
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.out,
            env=_child_env(self.env),
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            timeout=validated_timeout,
        )
        combined = (proc.stdout or "") + (proc.stderr or "")
        (self.logs_dir / f"{label}.log").write_text(combined, encoding="utf-8")
        require(proc.returncode == 0, f"{label} failed (rc={proc.returncode}):\n{combined[-3500:]}")
        return combined.strip()

    def scan_sources(self) -> dict:
        sources = sorted(p for p in HERE.rglob("*") if p.is_file() and "__pycache__" not in p.parts)
        hashes = {p.relative_to(ROOT).as_posix(): sha256_file(p) for p in sources}
        cpp_files = [p for p in sources if p.suffix in {".hpp", ".h", ".cpp", ".c"}]
        for p in cpp_files:
            rel = p.relative_to(ROOT).as_posix()
            text = p.read_text(encoding="utf-8")
            issues = list(DOCS_CHECK["cpp_violations"](rel, text))
            require(not issues, f"ADR-0012 STL violation in {rel}: {issues}")
            require(not re.search(r"\bstd\s*::", text), f"Explicit std:: in {rel}")
            if p.name not in ("bridge_interp.cpp", "bridge_aot.cpp"):
                require(not re.search(r'#\s*include\s*[<"]daScript/|\bdas::', text), f"daScript leak in {rel}")
        return hashes

    def verify_locked_dascript(self) -> dict:
        rev = self.exec("das_rev", "git", "rev-parse", "HEAD", cwd=self.das_dir)
        require(rev == DAS_REV, f"daScript HEAD mismatch: {rev} != {DAS_REV}")
        dirty = self.exec("das_status", "git", "status", "--porcelain", cwd=self.das_dir)
        require(dirty == "", f"daScript checkout dirty:\n{dirty}")
        cmake_txt = (self.das_dir / "CMakeLists.txt").read_text(encoding="utf-8")
        m = re.search(r"project\s*\(DAS VERSION ([0-9.]+)\)", cmake_txt)
        require(m and m.group(1) == "0.6.6", "Expected daScript 0.6.6")

        host_exe = self.das_cache / "native/nova_daslang_host.exe"
        require(host_exe.is_file(), f"Missing {host_exe}")
        pins = None
        if "NOVA_VENDOR_LOCK" in os.environ:
            lock = runpy.run_path(str(ROOT / "scripts/nova_vendor_lock.py"))
            pins = lock["configured_vendor_lock"](self.das_cache)
        host_sha = sha256_file(host_exe)
        if pins is not None or not self.allow_custom_archives:
            expected_host = pins["daslangHostSha256"] if pins is not None else LOCKED_DASLANG_HOST_SHA
            require(host_sha == expected_host, f"nova_daslang_host.exe SHA mismatch: {host_sha}")

        verified_archives = {}
        for target, expected_map in LOCKED_ARCHIVES.items():
            verified_archives[target] = {}
            for name, expected_sha in expected_map.items():
                p = self.das_cache / target / name
                require(p.is_file(), f"Missing prebuilt archive {p}")
                actual = sha256_file(p)
                if pins is not None:
                    expected_sha = pins[lock["WASM_KEYS"][name]]
                if pins is not None or not self.allow_custom_archives:
                    require(actual == expected_sha, f"Archive SHA mismatch for {target}/{name}: {actual}")
                verified_archives[target][name] = actual
        return {
            "version": m.group(1),
            "commit": rev,
            "hostExeSha256": host_sha,
            "archives": verified_archives,
        }

    def generate_standalone_aot(self) -> dict:
        host_exe = self.das_cache / "native/nova_daslang_host.exe"
        gameplay_das = HERE / "gameplay.das"
        tmp_gen = self.out / "standalone_gen_tmp"
        if tmp_gen.exists():
            shutil.rmtree(tmp_gen)
        tmp_gen.mkdir(parents=True, exist_ok=True)
        self.exec(
            "aot_codegen",
            host_exe,
            "utils/aot/main.das",
            "--",
            "-ctx",
            gameplay_das.as_posix(),
            f"{tmp_gen.as_posix()}/",
            "-cross_platform",
            cwd=self.das_dir,
        )
        for fname in ("gameplay.das.h", "gameplay.das.cpp"):
            src = tmp_gen / fname
            dst = self.gen_dir / fname
            require(src.is_file(), f"Standalone AOT codegen did not emit {fname}")
            raw = src.read_bytes()
            if not dst.exists() or dst.read_bytes() != raw:
                dst.write_bytes(raw)
        gen_h = self.gen_dir / "gameplay.das.h"
        gen_cpp = self.gen_dir / "gameplay.das.cpp"
        return {
            "gameplayDasSha256": sha256_file(gameplay_das),
            "gameplayDasBytes": gameplay_das.stat().st_size,
            "generatedHeaderBytes": gen_h.stat().st_size,
            "generatedHeaderSha256": sha256_file(gen_h),
            "generatedCppBytes": gen_cpp.stat().st_size,
            "generatedCppSha256": sha256_file(gen_cpp),
        }

    def generate_assets(self) -> dict:
        gameplay_bytes = (HERE / "gameplay.das").read_bytes()
        gl_vert_bytes = WEBGL2_VERT_GLSL.encode("utf-8")
        gl_frag_bytes = WEBGL2_FRAG_GLSL.encode("utf-8")

        hdr = self.assets_dir / "webgl2" / "aot_assets.hpp"
        hdr.parent.mkdir(parents=True, exist_ok=True)
        body = "\n".join([
            "#pragma once",
            '#include "text/string_view.hpp"',
            "namespace nova::aot_test {",
            "struct Sprite2DShaders { StringView vertex; StringView fragment; };",
            f"alignas(4) inline constexpr unsigned char kVsBytes[] = {{{bytes_to_c_array(gl_vert_bytes)},0}};",
            f"alignas(4) inline constexpr unsigned char kFsBytes[] = {{{bytes_to_c_array(gl_frag_bytes)},0}};",
            f"inline constexpr unsigned char kGameplayDasBytes[] = {{{bytes_to_c_array(gameplay_bytes)},0}};",
            "inline Sprite2DShaders OfflineSprite2DShaders() noexcept {",
            "    return {StringView(reinterpret_cast<const char*>(kVsBytes), sizeof(kVsBytes) - 1u),",
            "            StringView(reinterpret_cast<const char*>(kFsBytes), sizeof(kFsBytes) - 1u)};",
            "}",
            "inline StringView EmbeddedGameplayDasSource() noexcept {",
            "    return StringView(reinterpret_cast<const char*>(kGameplayDasBytes), sizeof(kGameplayDasBytes) - 1u);",
            "}",
            "} // namespace nova::aot_test",
            "",
        ])
        if not hdr.exists() or hdr.read_text(encoding="utf-8") != body:
            hdr.write_text(body, encoding="utf-8")
        issues = list(DOCS_CHECK["cpp_violations"](hdr.name, body))
        require(not issues, f"STL violation in generated {hdr}: {issues}")

        return {
            "glVertSha256": hashlib.sha256(gl_vert_bytes).hexdigest(),
            "glFragSha256": hashlib.sha256(gl_frag_bytes).hexdigest(),
        }

    def check_public_header_isolation(self) -> dict:
        compiler = self.cxx
        probe = self.out / "public_header_check_wasm.cpp"
        probe.write_text('#include "aot_bridge.hpp"\n', encoding="utf-8")
        trace = self.exec(
            "wasm_public_header",
            compiler,
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-exceptions",
            "-fno-rtti",
            f"-I{HERE.as_posix()}",
            "-H",
            "-fsyntax-only",
            probe,
        )
        lower = trace.lower().replace("\\", "/")
        require("dascript-886801f9" not in lower and "/dascript/" not in lower,
                f"wasm public header leaked daScript include:\n{trace}")
        require("bits/stl_" not in lower and "/vector" not in lower and "/string" not in lower,
                f"wasm public header leaked STL header:\n{trace}")
        return {"isolated": True}

    def build_target(self) -> Path:
        bdir = self.out / "build_wasm"
        if not self.skip_build:
            cmake = [
                self.emcmake,
                "cmake", "-G", "Ninja", "-S", HERE, "-B", bdir,
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
                f"-DDASCRIPT_DIR={self.das_dir.as_posix()}",
                f"-DNOVA_STANDALONE_GEN_DIR={self.gen_dir.as_posix()}",
                f"-DNOVA_ASSET_DIR={self.assets_dir.as_posix()}",
                f"-DNOVA_DAS_ARCHIVE_DIR={(self.das_cache / 'wasm').as_posix()}",
            ]
            self.exec("wasm_configure", *cmake)
            targets = ["dascript_aot_gl_interp", "dascript_aot_gl_aot"]
            self.exec("wasm_build", "cmake", "--build", bdir, "--target", *targets,
                      "-j", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL", "6"), timeout=900)
        return bdir

    def audit_target(self, bdir: Path) -> dict:
        db = strict_json_loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
        runner_cmd = next(row["command"] for row in db if row["file"].endswith("aot_webgl2_main.cpp"))
        require("dascript-886801f9" not in runner_cmd, "wasm runner leaked daScript include path")
        require("-fno-exceptions" in runner_cmd and "-fno-rtti" in runner_cmd, "wasm runner missing -fno-exceptions/-fno-rtti")

        # Audit own runner object symbols (zero das:: or STL containers).
        obj_glob = list((bdir / "CMakeFiles/nova_aot_runner_obj.dir").glob("aot_*.cpp.o*"))
        require(len(obj_glob) == 1, f"Missing runner obj in {bdir}")
        syms = self.exec("wasm_runner_symbols", self.nm, "-C", obj_glob[0])
        require(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", syms),
                "wasm runner obj contains vendor or STL container symbols")

        # Audit link maps: Interpreter MUST include compiler, Standalone AOT MUST have 0 compiler symbols!
        interp_name = "dascript_aot_gl_interp"
        aot_name = "dascript_aot_gl_aot"
        backend_lib = "libnova_rhi_webgl2.a"

        interp_map = (bdir / f"{interp_name}.map").read_text(encoding="utf-8", errors="replace")
        aot_map = (bdir / f"{aot_name}.map").read_text(encoding="utf-8", errors="replace")

        interp_found = [s for s in FORBIDDEN_NANO_SYMBOLS if s in interp_map]
        aot_found = [s for s in FORBIDDEN_NANO_SYMBOLS if s in aot_map]
        require(len(interp_found) >= 2 and "libnova_das_full.a" in interp_map and "libnova_renderer_2d.a" in interp_map and backend_lib in interp_map,
                "wasm interpreter link map missing expected symbols/libs")
        require(len(aot_found) == 0 and "libnova_das_nano.a" in aot_map and "gameplay.das.cpp" in aot_map and "libnova_renderer_2d.a" in aot_map and backend_lib in aot_map,
                f"wasm standalone AOT link map failed audit (forbidden={aot_found})")

        # Audit nano header shadow via ninja -t deps
        nano_obj = "CMakeFiles/nova_aot_bridge_nano.dir/bridge_aot.cpp.o"
        nano_deps = self.exec("wasm_nano_deps", self.ninja, "-C", bdir, "-t", "deps", nano_obj).replace("\\", "/")
        require("/nano/include/daScript/das_config.h" in nano_deps and "/nano/include/daScript/simulate/simulate.h" in nano_deps,
                "wasm nano bridge did not select nano/include headers")

        interp_bin = bdir / "bin" / f"{interp_name}.wasm"
        aot_bin = bdir / "bin" / f"{aot_name}.wasm"
        return {
            "publicHeader": self.check_public_header_isolation(),
            "interpCompilerSymbols": interp_found,
            "aotCompilerSymbols": aot_found,
            "interpBinaryBytes": interp_bin.stat().st_size,
            "interpBinarySha256": sha256_file(interp_bin),
            "aotBinaryBytes": aot_bin.stat().st_size,
            "aotBinarySha256": sha256_file(aot_bin),
        }

    def run_wasm_webgl2(self, bdir: Path) -> dict:
        bin_dir = bdir / "bin"
        shutil.copyfile(HERE / "harness.html", bin_dir / "harness.html")
        out = {}
        for mode, query_mode, file_mode in (
            ("gl_interp", "interp", "interpreter"),
            ("gl_aot", "aot", "standalone_aot"),
        ):
            server = ResultServer(bin_dir)
            server.start()
            try:
                profile_dir = self.out / f"chrome_profile_{mode}"
                if profile_dir.exists():
                    shutil.rmtree(profile_dir, ignore_errors=True)
                cmd = _validate_cmd([
                    str(self.chrome),
                    "--headless=new",
                    "--enable-webgl",
                    "--ignore-gpu-blocklist",
                    "--no-first-run",
                    "--no-default-browser-check",
                    "--disable-background-networking",
                    f"--user-data-dir={profile_dir}",
                    f"http://127.0.0.1:{server.port}/harness.html?mode={query_mode}",
                ])
                save_json(self.logs_dir / f"chrome_{mode}_cmd.json", cmd)
                with (self.logs_dir / f"chrome_{mode}.log").open("wb") as clog:
                    proc = subprocess.Popen(
                        cmd,
                        cwd=self.out,
                        env=_child_env(self.env),
                        stdout=clog,
                        stderr=clog,
                        shell=False,
                    )
                    try:
                        require(server.event.wait(_validate_timeout(120)), f"Chrome timeout for {mode}: {server.requests}")
                    finally:
                        _terminate_process_tree(proc, self.env)
            finally:
                server.stop()

            res = server.result
            require(res is not None, f"No result posted for {mode}")
            artifacts = res.pop("artifacts", [])
            save_json(self.logs_dir / f"browser_{mode}.json", res)
            log_text = "\n".join(res.get("logs", []))
            print(log_text, flush=True)
            require(not res.get("error"), f"{mode} browser error: {res.get('error')}")
            require(res.get("rc") == 0, f"{mode} aot_gl_run rc={res.get('rc')}")
            require(res.get("glError") == 0 and not res.get("lost"), f"{mode} WebGL2 error/lost: {res}")
            renderer_str = str(res.get("renderer", ""))
            renderer_low = renderer_str.lower()
            expect_gpu = os.environ.get("NOVA_EXPECT_GPU", "").strip()
            require(
                "WebGL 2.0" in str(res.get("version", ""))
                and bool(renderer_str.strip())
                and "swiftshader" not in renderer_low
                and "llvmpipe" not in renderer_low
                and "microsoft basic render" not in renderer_low
                and (not expect_gpu or expect_gpu.lower() in renderer_low),
                f"{mode} unexpected WebGL2 renderer: {res}",
            )
            require("ALLOC activeCount=0 activeBytes=0 invalidFree=0" in log_text, f"{mode} Foundation leak")
            require("RHI_CLEAN live=0 pending=0" in log_text, f"{mode} RHI handle leak")
            require(f"RESULT PASS mode={file_mode} backend=webgl2" in log_text, f"{mode} missing PASS")
            require(len(artifacts) == len(CAPTURE_STEMS), f"{mode} expected {len(CAPTURE_STEMS)} frames, got {len(artifacts)}")

            frames = {}
            for stem, b64 in zip(CAPTURE_STEMS, artifacts):
                raw = base64.b64decode(b64, validate=True)
                require(len(raw) == FRAME_BYTES, f"{mode} {stem} bad size {len(raw)}")
                (self.frames_dir / f"gl_{file_mode}_{stem}.rgba").write_bytes(raw)
                img = Image.frombytes("RGBA", (FRAME_SIZE, FRAME_SIZE), raw)
                png_path = self.frames_dir / f"{mode}_{stem}.png"
                img.save(png_path)
                frames[stem] = {
                    "rgbaSha256": hashlib.sha256(raw).hexdigest(),
                    "png": png_path.name,
                    "image": img,
                }
            out[mode] = {
                "parsed": parse_run_log(log_text),
                "frames": frames,
                "browser": {
                    "agent": res.get("agent"),
                    "version": res.get("version"),
                    "renderer": res.get("renderer"),
                    "glError": res.get("glError"),
                },
                "rawLog": res.get("logs", []),
            }
        return out


def parse_run_log(text: str) -> dict:
    frames = {}
    ticks = {}
    traj = None
    neg = None
    panic = None
    for line in text.splitlines():
        if line.startswith("FRAME "):
            kv = dict(tok.split("=", 1) for tok in line.split()[1:] if "=" in tok)
            frames[kv["tag"]] = kv
        elif line.startswith("TICK_STATE "):
            kv = dict(tok.split("=", 1) for tok in line.split()[1:] if "=" in tok)
            ticks[kv["tick"]] = kv
        elif line.startswith("TRAJECTORY "):
            traj = dict(tok.split("=", 1) for tok in line.split()[1:] if "=" in tok)
        elif line.startswith("NEGATIVE_PERTURB "):
            neg = dict(tok.split("=", 1) for tok in line.split()[1:] if "=" in tok)
        elif line.startswith("PANIC_RECOVERY "):
            panic = dict(tok.split("=", 1) for tok in line.split()[1:] if "=" in tok)
    require(len(frames) == len(CAPTURE_STEMS), f"Incomplete FRAME lines: {list(frames)}")
    require(len(ticks) == 4, f"Incomplete TICK_STATE lines: {list(ticks)}")
    require(traj is not None and neg is not None and panic is not None, "Missing TRAJECTORY/NEGATIVE/PANIC lines")
    require(panic.get("panicRc") == "-20" and panic.get("unchanged") == "1", f"Panic recovery failed: {panic}")
    require(neg.get("differs") == "1", f"Perturbed input did not diverge: {neg}")
    return {"frames": frames, "ticks": ticks, "trajectory": traj, "negative": neg, "panic": panic}


def compare_images(img_a: Image.Image, img_b: Image.Image) -> dict:
    diff = ImageChops.difference(img_a, img_b)
    max_channel = max(hi for _, hi in diff.getextrema())
    diff_pixels = sum(1 for px in diff.getdata() if any(px))
    return {"maxChannelDiff": max_channel, "diffPixels": diff_pixels}


def verify_all_equivalence(runs: dict) -> dict:
    keys = ("gl_interp", "gl_aot")
    ref = runs["gl_interp"]["parsed"]

    # 1. Exact state trajectory, per-tick checkpoints, panic recovery, and negative perturbation across Interpreter vs AOT.
    for k in keys[1:]:
        cur = runs[k]["parsed"]
        require(cur["trajectory"] == ref["trajectory"], f"TRAJECTORY mismatch gl_interp vs {k}: {ref['trajectory']} != {cur['trajectory']}")
        require(cur["ticks"] == ref["ticks"], f"TICK_STATE mismatch gl_interp vs {k}")
        require(cur["frames"] == ref["frames"], f"FRAME metadata/hash mismatch gl_interp vs {k}:\n{ref['frames']}\nvs\n{cur['frames']}")
        require(cur["negative"] == ref["negative"], f"NEGATIVE_PERTURB mismatch gl_interp vs {k}")

    # 2. Pixel-by-pixel GPU framebuffer comparisons (target: 0 maxChannelDiff, 0 diffPixels).
    pairs = (
        ("gl_interp_vs_gl_aot", "gl_interp", "gl_aot"),
    )
    comparisons = {}
    for label, left, right in pairs:
        comparisons[label] = {}
        for stem in CAPTURE_STEMS:
            m = compare_images(runs[left]["frames"][stem]["image"], runs[right]["frames"][stem]["image"])
            comparisons[label][stem] = m
            require(m["maxChannelDiff"] == 0 and m["diffPixels"] == 0, f"Pixel mismatch {label} {stem}: {m}")

    # 3. Verify controlled negative perturbed48 visibly differs from tick48 AND images have rich visible content.
    neg_delta = compare_images(runs["gl_interp"]["frames"]["tick48"]["image"],
                               runs["gl_interp"]["frames"]["perturbed48"]["image"])
    require(neg_delta["diffPixels"] > 100 and neg_delta["maxChannelDiff"] > 40,
            f"Controlled negative perturbed48 visual delta too small: {neg_delta}")

    color_counts = {}
    for stem in CAPTURE_STEMS:
        img = runs["gl_interp"]["frames"][stem]["image"]
        unique_colors = len(set(img.getdata()))
        require(unique_colors >= 10, f"Frame {stem} has too few distinct visible colors ({unique_colors})")
        color_counts[stem] = unique_colors

    # Strip PIL Image objects before JSON serialization.
    frame_hashes = {
        k: {stem: {"rgbaSha256": runs[k]["frames"][stem]["rgbaSha256"], "png": runs[k]["frames"][stem]["png"]}
            for stem in CAPTURE_STEMS}
        for k in keys
    }
    return {
        "trajectory": ref["trajectory"],
        "ticks": ref["ticks"],
        "frameMetadata": ref["frames"],
        "pixelComparisons": comparisons,
        "negativeVisualDeltaTick48VsPerturbed48": neg_delta,
        "visibleColorCounts": color_counts,
        "frameSha256": frame_hashes,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--dascript-dir", type=Path, default=os.environ.get("DASCRIPT_DIR") or DAS_DIR)
    parser.add_argument("--das-cache", type=Path, default=os.environ.get("NOVA_DAS_CACHE") or DAS_CACHE)
    parser.add_argument("--toolchain-root", type=Path, default=os.environ.get("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TC)
    parser.add_argument("--chrome", type=Path, default=os.environ.get("NOVA_CHROME") or CHROME)
    parser.add_argument("--allow-custom-archives", action="store_true")
    args = parser.parse_args()

    out = validate_output_dir(args.output, ROOT)
    runner = Runner(
        out,
        args.skip_build,
        das_dir=args.dascript_dir,
        das_cache=args.das_cache,
        tc_root=args.toolchain_root,
        chrome=args.chrome,
        allow_custom_archives=args.allow_custom_archives,
    )

    sources_before = runner.scan_sources()
    dascript_info = runner.verify_locked_dascript()
    aot_gen_info = runner.generate_standalone_aot()
    shader_info = runner.generate_assets()

    wasm_dir = runner.build_target()
    wasm_audit = runner.audit_target(wasm_dir)

    gl_runs = runner.run_wasm_webgl2(wasm_dir)
    equiv = verify_all_equivalence(gl_runs)

    sources_after = runner.scan_sources()
    require(sources_before == sources_after, "Source files changed during verification")

    nvidia_smi = shutil.which("nvidia-smi", path=runner.env["PATH"])
    gpu_info = "unavailable"
    if nvidia_smi:
        try:
            gpu_info = runner.exec(
                "ver_gpu",
                nvidia_smi,
                "--query-gpu=name,driver_version",
                "--format=csv,noheader",
            ).splitlines()[0]
        except RuntimeError:
            gpu_info = "unavailable"
    versions = {
        "em++": runner.exec("ver_emxx", runner.cxx, "--version").splitlines()[0],
        "cmake": runner.exec("ver_cmake", "cmake", "--version").splitlines()[0],
        "ninja": runner.exec("ver_ninja", runner.ninja, "--version").splitlines()[0],
        "chrome": file_version(runner.chrome, runner.env),
        "python": sys.version.split()[0],
        "pillow": Image.__version__,
        "gpu": gpu_info,
    }

    summary = {
        "result": "PASS",
        "versions": versions,
        "dascript": dascript_info,
        "standaloneAotGen": aot_gen_info,
        "shaders": shader_info,
        "audits": {"wasm": wasm_audit},
        "browsers": {k: gl_runs[k]["browser"] for k in ("gl_interp", "gl_aot")},
        "equivalence": equiv,
        "sources": sources_before,
    }
    save_json(out / "summary.json", summary)
    print(
        f"PASS E02 daScript AOT Equivalence: WebGL2 Interpreter vs Standalone AOT | "
        f"80 ticks trajectoryHash={equiv['trajectory']['trajectoryHash']} | "
        f"finalScore={equiv['trajectory']['finalScore']} coins={equiv['trajectory']['coins']} hits={equiv['trajectory']['hits']} | "
        f"all 2x5 frames 0-pixel-diff | perturbed48 delta={equiv['negativeVisualDeltaTick48VsPerturbed48']['diffPixels']} px",
        flush=True,
    )


if __name__ == "__main__":
    main()
