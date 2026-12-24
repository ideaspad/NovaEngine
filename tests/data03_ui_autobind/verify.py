#!/usr/bin/env python3
"""SPEC-009 DATA-03 End-to-End Verification: UI Auto-Bind Localized Dirty Refresh & Bad-Binding Recovery.

Verifies on Headless Chrome WebGL2 (Emscripten wasm32, ANGLE D3D11 RTX 2070,
Web Canvas 2D CJK glyph rasterizer).

Pipeline:
  * Single-source-of-truth ClassDB reflection (Emscripten WASM + Node.js) -> tools/binding_generator/ (deterministic)
  * Offline Slang -> SPIR-V 1.3 -> spirv-val -> spirv-cross reflection -> GLSL ES 300
  * Real RmlUi 6.1 two-panel Chinese HUD driven strictly by generated stable field table
  * Single-field mutation (`score`, id=2001): left panel DOM & GPU pixels change (`leftDiffPixels > 0`),
    right panel DOM & GPU pixels have 0 diff (`rightDiffPixels == 0`), exactly 1 dirty layout & text refresh
  * Negative controls: nonexistent / type-conflicting / bad-action / malformed-doc bindings rejected with
    structured errors & 0 pixel/DataModel pollution; after recovery, first click executes EXACTLY ONCE
    (`clicks == 1`), updates right-panel gold/clicks DOM & GPU pixels while left panel stays 0 diff.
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
from typing import Any

try:
    from PIL import Image, ImageChops
except ImportError:
    Image = None
    ImageChops = None

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GEN_DIR = ROOT / "tools/binding_generator"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_data03_ui_autobind"


def _find_tool(env_vars: tuple[str, ...], names: tuple[str, ...], fallbacks: tuple[Path, ...]) -> Path | None:
    for var in env_vars:
        val = os.environ.get(var, "").strip()
        if val:
            p = Path(val)
            if p.is_file():
                return p
    for name in names:
        hit = shutil.which(name)
        if hit:
            return Path(hit)
    for p in fallbacks:
        if p.is_file():
            return p
    return None


def _is_hardware_renderer(renderer: str) -> bool:
    if not renderer or not renderer.strip():
        return False
    low = renderer.lower()
    for sw in ("swiftshader", "llvmpipe", "software", "microsoft basic render driver", "warp"):
        if sw in low:
            return False
    return True

CHECK_DOCS = runpy.run_path(str(ROOT / "scripts/check_docs.py"))

STL_SYMBOL_RE = re.compile(
    r"\bRml::|std::(?:vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<"
)

FORBIDDEN_LINK_PATTERNS = (
    (r"\bFT_Init_FreeType\b", "FreeType init symbol"),
    (r"\bFT_New_Face\b|\bFT_Load_Glyph\b|\bFT_Done_FreeType\b", "FreeType API symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"FontEngineInterfaceDefault|FreeTypeInterface", "RmlUi default FreeType engine"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
)

REQUIRED_RMLUI_CACHE = {
    "RMLUI_FONT_ENGINE:STRING": "none",
    "RMLUI_SVG_PLUGIN:BOOL": "OFF",
    "RMLUI_LOTTIE_PLUGIN:BOOL": "OFF",
    "RMLUI_THIRDPARTY_CONTAINERS:BOOL": "OFF",
    "BUILD_SHARED_LIBS:BOOL": "OFF",
}


def require(cond: Any, msg: str) -> None:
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


def _unique_json_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str) -> Any:
    def _reject_constant(token: str) -> Any:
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


def strict_json_dumps(obj: Any, **kwargs: Any) -> str:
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


def wrap_command(command: Any) -> list[str]:
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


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
    def __init__(self, serve_dir: Path) -> None:
        self.serve_dir = serve_dir.resolve()
        self.result: Any = None
        self.body: str | None = None
        self.event = threading.Event()
        self.requests: list[str] = []
        server_self = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: Any) -> None:
                server_self.requests.append(fmt % args)

            def do_GET(self) -> None:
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

            def do_POST(self) -> None:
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

    def start(self) -> None:
        self.thread.start()

    def stop(self) -> None:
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


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def save_json(path: Path, data: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(strict_json_dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def audit_cmake_cache(cache_path: Path) -> None:
    entries = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        k, v = line.split("=", 1)
        entries[k.strip()] = v.strip()
    for key, expected in REQUIRED_RMLUI_CACHE.items():
        actual = entries.get(key)
        require(actual == expected, f"{cache_path}: expected {key}={expected!r}, got {actual!r}")


def audit_forbidden_link_symbols(text: str, label: str) -> None:
    require(bool(text.strip()), f"{label}: empty link map")
    for pattern, desc in FORBIDDEN_LINK_PATTERNS:
        m = re.search(pattern, text)
        if m is not None:
            raise RuntimeError(f"{label}: forbidden {desc} matched ({m.group(0)!r})")


class Runner:
    def __init__(self, out_dir: Path, *, rmlui_dir: Path | None = None) -> None:
        self.out = out_dir
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        self.tc = Path(tc_env) if tc_env else (Path.home() / ".nova_toolchains")
        self.em = self.tc / "emsdk/install/emscripten"
        if not self.em.is_dir():
            em_hit = shutil.which("em++")
            if em_hit:
                self.em = Path(em_hit).resolve().parent
        self.ninja = _find_tool(
            ("NOVA_NINJA",),
            ("ninja", "ninja.exe"),
            (self.tc / "ninja.exe", self.tc / "bin/ninja.exe", self.tc / "ninja/ninja.exe"),
        )
        rml_env = os.environ.get("RMLUI_SOURCE_DIR", "").strip()
        self.rmlui_dir = rmlui_dir or (Path(rml_env) if rml_env else (self.tc / "deps/rmlui-58c75153"))
        self.slang = _find_tool(
            ("NOVA_SLANG", "SLANGC"),
            ("slangc", "slangc.exe"),
            (self.tc / "slang-2026.24.1/bin/slangc.exe", self.tc / "bin/slangc.exe"),
        )
        vk_sdk = Path(os.environ.get("VULKAN_SDK", "").strip()) if os.environ.get("VULKAN_SDK", "").strip() else self.tc
        self.cross = _find_tool(
            ("NOVA_SPIRV_CROSS", "SPIRV_CROSS"),
            ("spirv-cross", "spirv-cross.exe"),
            (vk_sdk / "Bin/spirv-cross.exe", self.tc / "bin/spirv-cross.exe"),
        )
        self.val = _find_tool(
            ("NOVA_SPIRV_VAL", "SPIRV_VAL"),
            ("spirv-val", "spirv-val.exe"),
            (vk_sdk / "Bin/spirv-val.exe", self.tc / "bin/spirv-val.exe"),
        )
        self.chrome = _find_tool(
            ("NOVA_CHROME",),
            ("chrome", "chrome.exe"),
            (Path("C:/Program Files/Google/Chrome/Application/chrome.exe"),),
        )
        self.llvm_nm = _find_tool(
            ("NOVA_LLVM_NM",),
            ("llvm-nm", "llvm-nm.exe", "emnm"),
            (self.tc / "emsdk/install/bin/llvm-nm.exe", self.em.parent / "bin/llvm-nm.exe"),
        )
        missing: list[str] = []
        if not self.em.is_dir():
            missing.append("emscripten (em++)")
        if self.ninja is None:
            missing.append("ninja")
        if not (self.rmlui_dir / "CMakeLists.txt").is_file():
            missing.append(f"RMLUI_SOURCE_DIR ({self.rmlui_dir})")
        if self.slang is None:
            missing.append("slangc")
        if self.cross is None:
            missing.append("spirv-cross")
        if self.val is None:
            missing.append("spirv-val")
        if self.chrome is None:
            missing.append("chrome (NOVA_CHROME)")
        if Image is None:
            missing.append("Pillow (pip install pillow)")
        require(not missing, "missing prerequisites: " + ", ".join(missing))

        # Respect external EM_CACHE if set; otherwise use isolated cache inside out_dir.
        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            self.em_cache = Path(env_em_cache)
            self.em_cache.mkdir(parents=True, exist_ok=True)
        else:
            self.em_cache = self.out / "em_cache"
            seed_cache = self.em / "cache"
            if not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
                shutil.copytree(seed_cache, self.em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("build", "*.lock"))
            self.em_cache.mkdir(parents=True, exist_ok=True)

        self.env = os.environ.copy()
        extra_paths = [str(self.em)]
        if self.tc.is_dir():
            extra_paths.append(str(self.tc))
        if (self.tc / "bin").is_dir():
            extra_paths.append(str(self.tc / "bin"))
        if (self.tc / "emsdk/install/bin").is_dir():
            extra_paths.append(str(self.tc / "emsdk/install/bin"))
        self.env.update(
            NOVA_TOOLCHAIN_ROOT=str(self.tc),
            PATH=os.pathsep.join([*extra_paths, self.env.get("PATH", "")]),
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run),
            TMP=str(self.run),
            TMPDIR=str(self.run),
            PYTHONDONTWRITEBYTECODE="1",
        )
        em_cfg = self.tc / "emsdk/.emscripten"
        if em_cfg.is_file() and not self.env.get("EM_CONFIG"):
            self.env["EM_CONFIG"] = str(em_cfg)
        print("Run:", self.run, flush=True)

    def execute(self, label: str, *args: Any, cwd: Path | None = None, expect_rc: int | None = 0,
                stdout_path: Path | None = None, timeout: int | float = 900) -> tuple[int, str]:
        cmd = _validate_cmd(wrap_command(args))
        validated_timeout = _validate_timeout(timeout)
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.run,
            env=_child_env(self.env),
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            timeout=validated_timeout,
        )
        log = proc.stdout + ("\n--- stderr ---\n" + proc.stderr if proc.stderr else "")
        (self.run / f"{label}.log").write_text(log, encoding="utf-8")
        if stdout_path is not None:
            stdout_path.parent.mkdir(parents=True, exist_ok=True)
            stdout_path.write_text(proc.stdout.replace("\r", ""), encoding="utf-8", newline="\n")
        if expect_rc is not None and proc.returncode != expect_rc:
            raise RuntimeError(f"{label} failed (rc={proc.returncode}, expected={expect_rc}):\n{log[-4000:]}")
        return proc.returncode, proc.stdout.strip()

    def run_stage1_generate_bindings(self) -> tuple[Path, dict[str, Any]]:
        """Build schema tool on Emscripten WASM, emit canonical schema, generate & verify bindings."""
        stage_dir = self.out / "stage1_schema"
        stage_dir.mkdir(parents=True, exist_ok=True)

        b_dir = stage_dir / "build_wasm"
        cmake: list[Any] = [
            self.em / "emcmake.bat",
            "cmake", "-G", "Ninja", "-S", HERE, "-B", b_dir,
            "-DCMAKE_BUILD_TYPE=Release",
            "-DNOVA_DATA03_BUILD_GPU=OFF",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        self.execute("schema_configure_wasm", *cmake)
        self.execute("schema_build_wasm", "cmake", "--build", b_dir, "--target", "nova_data03_schema_tool", "-j", "6")

        exe = b_dir / "nova_data03_schema_tool.js"
        require(exe.is_file(), f"missing {exe}")
        cmd_prefix = ["node", exe]

        _, st_out = self.execute("schema_selftest_wasm", *cmd_prefix, "--self-test")
        require("DATA03_SCHEMA_TOOL_SELFTEST" in st_out and "failures=0 leaks=0" in st_out,
                f"wasm schema_tool selftest failed: {st_out}")

        raw_path = self.run / "raw_api_schema_wasm.json"
        self.execute("schema_emit_wasm", *cmd_prefix, "--emit-schema", stdout_path=raw_path)

        canon_path = self.run / "api_schema_wasm.json"
        digest_path = self.run / "api_schema_wasm.sha256"
        self.execute(
            "schema_canon_wasm",
            sys.executable, "-B", str(GEN_DIR / "export_schema.py"),
            "--input", str(raw_path),
            "--output", str(canon_path),
            "--digest-out", str(digest_path),
        )
        canon_digest = digest_path.read_text(encoding="utf-8").strip()

        gen_dir = self.out / "generated"
        bindings_dir = gen_dir / "bindings"
        bindings_repeat = self.run / "bindings_repeat"
        manifest_1 = gen_dir / "bindings_manifest.json"
        manifest_2 = self.run / "bindings_repeat_manifest.json"

        self.execute(
            "generate_run1",
            sys.executable, "-B", str(GEN_DIR / "generate.py"),
            "--schema", str(canon_path),
            "--out-dir", str(bindings_dir),
            "--manifest", str(manifest_1),
        )
        self.execute(
            "generate_run2",
            sys.executable, "-B", str(GEN_DIR / "generate.py"),
            "--schema", str(canon_path),
            "--out-dir", str(bindings_repeat),
            "--manifest", str(manifest_2),
        )
        require(manifest_1.read_bytes() == manifest_2.read_bytes(), "binding generator manifest not deterministic")
        for fname in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"):
            require((bindings_dir / fname).read_bytes() == (bindings_repeat / fname).read_bytes(),
                    f"generated {fname} not deterministic")

        self.execute(
            "verify_generated",
            sys.executable, "-B", str(GEN_DIR / "verify_generated.py"),
            "--out-dir", str(bindings_dir),
            "--c-compilers", "emcc",
            "--cpp-compilers", "em++",
            "--work-dir", str(self.run / "verify_generated_work"),
        )

        return bindings_dir, {
            "schemaSha256": canon_digest,
            "manifest": strict_json_loads(manifest_1.read_text(encoding="utf-8")),
        }

    def compile_shaders(self) -> dict[str, Any]:
        source = HERE / "shaders/ui_mesh.slang"
        data: dict[str, Any] = {"sourceSha256": sha256_file(source)}
        webgl2_modules: list[bytes] = []
        varyings = None
        for stage, short in (("vertex", "vert"), ("fragment", "frag")):
            key = f"ui_mesh.{short}"
            spv = self.run / f"{key}.spv"
            glsl = self.run / f"{key}.glsl"
            self.execute(key, self.slang, source, "-entry", stage + "Main", "-stage", stage,
                         "-target", "spirv", "-profile", "spirv_1_3", "-O1", "-o", spv)
            require(spv.read_bytes()[4:8] == b"\x00\x03\x01\x00", f"{key}: SPIR-V 1.3 required")
            self.execute(key + ".val", self.val, "--target-env", "vulkan1.3", spv)
            _, refl_out = self.execute(key + ".reflect", self.cross, spv, "--reflect")
            refl = strict_json_loads(refl_out)
            require(refl["entryPoints"] == [{"name": "main", "mode": short}], key)
            inputs = sorted((v["location"], v["type"]) for v in refl.get("inputs", []))
            outputs = sorted((v["location"], v["type"]) for v in refl.get("outputs", []))
            if short == "vert":
                require(inputs == [(0, "vec4"), (1, "vec4")], f"{key} inputs={inputs}")
                varyings = outputs
            else:
                require(inputs == varyings and outputs == [(0, "vec4")], f"{key} frag mismatch")
            flags = ["--fixup-clipspace"] if short == "vert" else []
            for loc, _ in varyings or []:
                flags.extend(["--rename-interface-variable", "out" if short == "vert" else "in", str(loc), f"varying{loc}"])
            self.execute(key + ".cross", self.cross, spv, "--es", "--version", "300", *flags, "--output", glsl)
            require(glsl.read_text(encoding="utf-8").startswith("#version 300 es"), f"{key} GLSL ES 300 required")
            data[key] = {"spvSha256": sha256_file(spv), "glslSha256": sha256_file(glsl)}
            webgl2_modules.append(glsl.read_bytes())

        hdr = self.out / "shaders" / "webgl2" / "ui_mesh_shaders.hpp"
        hdr.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            "#pragma once",
            '#include "text/string_view.hpp"',
            "namespace nova::data03 {",
            "struct OfflineUiMeshShaders { StringView vert; StringView frag; };",
            "inline OfflineUiMeshShaders GetOfflineUiMeshShaders() noexcept {",
        ]
        for idx, blob in enumerate(webgl2_modules):
            lines.append(f"    alignas(4) static const unsigned char s{idx}[] = {{{','.join(map(str, blob))},0}};")
        lines.append("    return {StringView(reinterpret_cast<const char*>(s0), sizeof(s0) - 1u), "
                     "StringView(reinterpret_cast<const char*>(s1), sizeof(s1) - 1u)};")
        lines.extend(["}", "}", ""])
        body = "\n".join(lines)
        if not hdr.exists() or hdr.read_text(encoding="utf-8") != body:
            hdr.write_text(body, encoding="utf-8")
        return data

    def build_gpu(self, *, bindings_dir: Path) -> tuple[Path, dict[str, Any]]:
        label = "web"
        build_dir = self.out / f"build_{label}"
        cmake: list[Any] = [
            self.em / "emcmake.bat",
            "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir,
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            "-DNOVA_DATA03_BUILD_GPU=ON",
            f"-DNOVA_DATA03_GENERATED_DIR={bindings_dir.as_posix()}",
            f"-DNOVA_DATA03_SHADER_DIR={(self.out / 'shaders').as_posix()}",
            f"-DRMLUI_SOURCE_DIR={self.rmlui_dir.as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        print(f"Building {label} GPU target...", flush=True)
        self.execute(f"{label}_configure", *cmake)
        self.execute(f"{label}_build", "cmake", "--build", build_dir, "--target", "data03_ui_autobind_gpu", "-j", "6")

        # Audit RmlUi CMakeCache pruning, compile_commands isolation, llvm-nm purity, and link map.
        audit_cmake_cache(build_dir / "CMakeCache.txt")
        cc_db = strict_json_loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        audited_own_tu = 0
        for row in cc_db:
            fname = Path(row["file"]).name
            if fname == "data03_webgl2_main.cpp":
                cmd_line = row["command"]
                require("-fno-exceptions" in cmd_line and "-fno-rtti" in cmd_line,
                        f"{label}: missing -fno-exceptions/-fno-rtti in {fname}")
                require("rmlui-58c75153" not in cmd_line.lower(),
                        f"{label}: RmlUi vendor include leaked into {fname}")
                audited_own_tu += 1
        require(audited_own_tu == 1, f"{label}: expected 1 audited own TU, got {audited_own_tu}")

        nm = self.llvm_nm or (self.tc / "emsdk/install/bin/llvm-nm.exe")
        obj = next((build_dir / "CMakeFiles/data03_ui_autobind_gpu.dir").glob("data03_*.cpp.o*"))
        _, syms = self.execute(f"{label}_nm", nm, "-C", obj)
        require(not STL_SYMBOL_RE.search(syms), f"{label}: STL or Rml:: symbol leaked in own object")

        map_path = build_dir / "data03_ui_autobind_gpu.map"
        require(map_path.is_file(), f"{label}: missing link map {map_path}")
        map_text = map_path.read_text(encoding="utf-8", errors="replace")
        for marker in ("libnova_ui.a", "librmlui", "libnova_rhi_webgl2.a"):
            require(marker in map_text, f"{label}: link map missing {marker}")
        audit_forbidden_link_symbols(map_text, f"{label}:data03_ui_autobind_gpu.map")

        binary = build_dir / "bin" / "data03_ui_autobind_gpu.wasm"
        require(binary.is_file(), f"{label}: missing binary {binary}")
        return build_dir / "bin", {
            "binarySha256": sha256_file(binary),
            "binaryBytes": binary.stat().st_size,
            "mapBytes": map_path.stat().st_size,
        }

    def run_chrome(self, web_bin: Path) -> dict[str, Any]:
        (web_bin / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = ResultServer(web_bin)
        server.start()
        try:
            cmd = _validate_cmd([
                str(self.chrome), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
                "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
                f"--user-data-dir={self.run / 'chrome_profile'}",
                f"http://127.0.0.1:{server.port}/",
            ])
            save_json(self.run / "chrome_cmd.json", cmd)
            with (self.run / "chrome.log").open("wb") as lf:
                proc = subprocess.Popen(
                    cmd,
                    cwd=self.run,
                    env=_child_env(self.env),
                    stdout=lf,
                    stderr=lf,
                    shell=False,
                )
                try:
                    require(server.event.wait(_validate_timeout(120)), f"Chrome WebGL2 timeout: {server.requests}")
                    require(server.result is not None, f"Chrome WebGL2 posted empty result: {server.requests}")
                    save_json(self.run / "chrome_result.json",
                              {k: v for k, v in server.result.items() if k != "reportJson"})
                finally:
                    _terminate_process_tree(proc, self.env)
        finally:
            server.stop()
        return server.result


def pil_subrect_diff(img_a: Image.Image, img_b: Image.Image, rect: list[int]) -> tuple[int, int]:
    x, y, w, h = rect
    box = (x, y, x + w, y + h)
    crop_a = img_a.crop(box)
    crop_b = img_b.crop(box)
    delta = ImageChops.difference(crop_a, crop_b)
    max_ch = max(hi for _, hi in delta.getextrema())
    diff_px = sum(any(p) for p in delta.getdata())
    return diff_px, max_ch


def verify_and_archive_report(report: dict[str, Any], out_png_dir: Path, label: str) -> dict[str, Any]:
    """Independently decode all 4 GPU RGBA8 readbacks to PNGs and cross-check every DOM/layout/pixel assertion."""
    out_png_dir.mkdir(parents=True, exist_ok=True)
    require(report.get("ok") is True and report.get("failures") == 0 and report.get("deviceClean") is True,
            f"{label}: report failed: { {k: v for k, v in report.items() if k != 'frames'} }")
    w = report["width"]
    h = report["height"]
    require(w == 512 and h == 256, f"{label}: unexpected dimensions {w}x{h}")

    images: list[Image.Image] = []
    frame_summaries: list[dict[str, Any]] = []
    for f in report["frames"]:
        raw = base64.b64decode(f["rgbaBase64"])
        require(len(raw) == w * h * 4, f"{label} frame {f['name']}: byte length {len(raw)}")
        actual_sha = sha256_bytes(raw)
        require(actual_sha == f["rgbaSha256"], f"{label} frame {f['name']}: rgba SHA-256 mismatch")
        img = Image.frombytes("RGBA", (w, h), raw)
        png_path = out_png_dir / f"frame_{f['index']}_{f['name']}.png"
        img.save(png_path)
        images.append(img)
        frame_summaries.append({
            "index": f["index"],
            "name": f["name"],
            "score": f["score"],
            "gold": f["gold"],
            "clicks": f["clicks"],
            "leftUpdatePassCount": f["leftUpdatePassCount"],
            "leftLayoutCount": f["leftLayoutCount"],
            "leftLayoutVersion": f["leftLayoutVersion"],
            "rightUpdatePassCount": f["rightUpdatePassCount"],
            "rightLayoutCount": f["rightLayoutCount"],
            "rightLayoutVersion": f["rightLayoutVersion"],
            "generateStringCalls": f["generateStringCalls"],
            "drawCalls": f["drawCalls"],
            "meshVertices": f["meshVertices"],
            "leftInkPixels": f["leftInkPixels"],
            "rightInkPixels": f["rightInkPixels"],
            "dom": f["dom"],
            "rects": f["rects"],
            "rgbaSha256": actual_sha,
            "pngSha256": sha256_file(png_path),
            "pngPath": str(png_path),
        })

    # Independent PIL cross-check of ALL sub-rect pixel diffs against C++ report!
    r_left = report["frames"][1]["rects"]["left_panel"]
    r_left_score = report["frames"][1]["rects"]["left_score"]
    r_right = report["frames"][1]["rects"]["right_panel"]
    r_right_gold = report["frames"][3]["rects"]["right_gold"]
    r_right_clicks = report["frames"][3]["rects"]["right_clicks"]
    r_full = [0, 0, w, h]

    # 1. Single-field `score` dirty refresh (Frame 0 -> Frame 1)
    pil_left_diff, pil_left_max = pil_subrect_diff(images[0], images[1], r_left)
    pil_lscore_diff, _ = pil_subrect_diff(images[0], images[1], r_left_score)
    pil_right_diff, pil_right_max = pil_subrect_diff(images[0], images[1], r_right)
    dr = report["dirtyRefresh"]
    require(pil_left_diff == dr["leftDiffPixels"] and pil_left_diff > 0,
            f"{label}: leftDiffPixels PIL={pil_left_diff} vs C++={dr['leftDiffPixels']}")
    require(pil_lscore_diff == dr["leftScoreDiffPixels"] and pil_lscore_diff > 0,
            f"{label}: leftScoreDiffPixels PIL={pil_lscore_diff} vs C++={dr['leftScoreDiffPixels']}")
    require(pil_right_diff == 0 and pil_right_max == 0 and dr["rightDiffPixels"] == 0,
            f"{label}: right panel MUST have 0 pixel diff, got PIL={pil_right_diff} C++={dr['rightDiffPixels']}")
    require(dr["outsideLeftDiffPixels"] == 0, f"{label}: outside left panel diff={dr['outsideLeftDiffPixels']}")
    require(dr["idleLeftDeltaLayout"] == 0 and dr["idleRightDeltaLayout"] == 0, f"{label}: idle refresh non-zero")
    require(dr["scoreNotificationCount"] == 2, f"{label}: expected one notification per subscribed variable")
    require(dr["scoreLeftDeltaUpdatePass"] == 1 and dr["scoreLeftDeltaLayoutCount"] == 1
            and dr["scoreLeftDeltaLayoutVersion"] == 1
            and dr["scoreRightDeltaUpdatePass"] == 0 and dr["scoreRightDeltaLayoutCount"] == 0
            and dr["scoreRightDeltaLayoutVersion"] == 0
            and 1 <= dr["scoreDeltaGenerateString"] <= 3,
            f"{label}: expected strictly localized dirty refresh (left=1, right=0), got {dr}")

    # 2. Bad-binding negative controls (Frame 1 -> Frame 2 MUST be 0 diff across entire 512x256 framebuffer)
    pil_bad_diff, pil_bad_max = pil_subrect_diff(images[1], images[2], r_full)
    bn = report["badBindingNegatives"]
    require(pil_bad_diff == 0 and pil_bad_max == 0 and bn["postBadBindFullDiffPixels"] == 0,
            f"{label}: bad binding polluted framebuffer: PIL={pil_bad_diff} C++={bn['postBadBindFullDiffPixels']}")
    require(bn["rejectedBinderCount"] == 7, f"{label}: expected 7 rejected binder calls, got {bn}")
    require(bn["rejectedProductionTables"] == 8, f"{label}: expected 8 diagnosed table failures, got {bn}")

    # 3. Recovery + first click single execution (Frame 2 -> Frame 3)
    pil_rc_diff, _ = pil_subrect_diff(images[2], images[3], r_right)
    pil_rg_diff, _ = pil_subrect_diff(images[2], images[3], r_right_gold)
    pil_rk_diff, _ = pil_subrect_diff(images[2], images[3], r_right_clicks)
    pil_lc_diff, pil_lc_max = pil_subrect_diff(images[2], images[3], r_left)
    rc = report["recoveryClick"]
    require(rc["claimActionRegCount"] == 1 and rc["drainedOnFirstClick"] == 1
            and rc["clicks"] == 1 and rc["gold"] == 75 and rc["score"] == 5907
            and rc["clickLeftDeltaLayoutCount"] == 0 and rc["clickRightDeltaLayoutCount"] == 1,
            f"{label}: recovery first-click state mismatch: {rc}")
    require(pil_rc_diff == rc["rightClickDiffPixels"] and pil_rc_diff > 0,
            f"{label}: rightClickDiffPixels PIL={pil_rc_diff} vs C++={rc['rightClickDiffPixels']}")
    require(pil_rg_diff == rc["rightGoldClickDiffPixels"] and pil_rg_diff > 0,
            f"{label}: rightGoldClickDiffPixels PIL={pil_rg_diff} vs C++={rc['rightGoldClickDiffPixels']}")
    require(pil_rk_diff == rc["rightClicksClickDiffPixels"] and pil_rk_diff > 0,
            f"{label}: rightClicksClickDiffPixels PIL={pil_rk_diff} vs C++={rc['rightClicksClickDiffPixels']}")
    require(pil_lc_diff == 0 and pil_lc_max == 0 and rc["leftClickDiffPixels"] == 0,
            f"{label}: left panel drifted on right click: PIL={pil_lc_diff} C++={rc['leftClickDiffPixels']}")

    return {
        "backend": report["backend"],
        "stackBytes": report["stackBytes"],
        "adapter": report["adapter"],
        "checks": report["checks"],
        "failures": report["failures"],
        "rasterizerBackend": report["rasterizerBackend"],
        "glyphsRasterized": report["glyphsRasterized"],
        "generatedTable": report["generatedTable"],
        "dirtyRefresh": dr,
        "badBindingNegatives": bn,
        "recoveryClick": rc,
        "pilCrossCheck": {
            "scoreLeftDiffPixels": pil_left_diff,
            "scoreLeftMaxChannel": pil_left_max,
            "scoreRightDiffPixels": pil_right_diff,
            "badBindFullDiffPixels": pil_bad_diff,
            "clickRightDiffPixels": pil_rc_diff,
            "clickLeftDiffPixels": pil_lc_diff,
        },
        "frames": frame_summaries,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=None)
    args = parser.parse_args()
    out = validate_output_dir(args.output, ROOT)
    out.mkdir(parents=True, exist_ok=True)

    # 0. Strict ADR-0012 zero-STL scan on all own C++/H files using repo check_docs.cpp_violations.
    scanned: list[str] = []
    for src in sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")]):
        rel = src.relative_to(ROOT).as_posix()
        violations = list(CHECK_DOCS["cpp_violations"](rel, src.read_text(encoding="utf-8-sig")))
        require(not violations, f"ADR-0012 STL violation in {rel}: {violations}")
        scanned.append(rel)
    print(f"PASS zero-STL static scan ({len(scanned)} files)", flush=True)

    runner = Runner(out, rmlui_dir=args.rmlui_dir.resolve() if args.rmlui_dir else None)

    # 1. Stage 1: ClassDB -> tools/binding_generator/ deterministic generation & compiler verification.
    bindings_dir, gen_info = runner.run_stage1_generate_bindings()
    print(f"PASS Stage 1 generated stable field table (schema sha256={gen_info['schemaSha256'][:16]}...)", flush=True)

    # 2. Stage 2: Offline Slang -> SPIR-V 1.3 + GLSL ES 300 shader compilation.
    shader_info = runner.compile_shaders()
    print("PASS Stage 2 offline UI mesh shaders compiled & validated (SPIR-V 1.3 + GLSL ES 300)", flush=True)

    # 3. Stage 3: Headless Chrome WebGL2 (RTX 2070 ANGLE D3D11) hardware GPU execution.
    web_bin, web_art = runner.build_gpu(bindings_dir=bindings_dir)
    browser = runner.run_chrome(web_bin)
    require(not browser.get("error") and browser.get("rc") == 0 and browser.get("glError") == 0
            and browser.get("lost") is False
            and "WebGL 2.0" in browser.get("version", "")
            and _is_hardware_renderer(browser.get("renderer", ""))
            and any("PASS DATA03_WEBGL2" in line for line in browser.get("logs", []))
            and any("live=0 pending=0" in line for line in browser.get("logs", []))
            and any("leaks=0 bytes=0 invalid=0" in line for line in browser.get("logs", [])),
            f"Chrome WebGL2 gate failed: { {k: v for k, v in browser.items() if k != 'reportJson'} }")
    gl_report_path = runner.run / "data03_webgl2_report.json"
    gl_report = strict_json_loads(browser["reportJson"])
    save_json(gl_report_path, gl_report)
    gl_verified = verify_and_archive_report(gl_report, runner.run / "png_webgl2", "webgl2")
    print(f"PASS Stage 3 Chrome WebGL2 (leftDiff={gl_verified['dirtyRefresh']['leftDiffPixels']}, "
          f"rightDiff={gl_verified['dirtyRefresh']['rightDiffPixels']}, "
          f"badBindDiff={gl_verified['badBindingNegatives']['postBadBindFullDiffPixels']}, "
          f"clicks={gl_verified['recoveryClick']['clicks']})", flush=True)

    summary = {
        "result": "PASS",
        "workItem": "DATA-03",
        "runDir": str(runner.run),
        "stlScannedFiles": scanned,
        "generatedBindings": gen_info,
        "shaders": shader_info,
        "webgl2": {
            "artifact": web_art,
            "agent": browser["agent"],
            "version": browser["version"],
            "renderer": browser["renderer"],
            "vendor": browser["vendor"],
            "glError": browser["glError"],
            "lost": browser["lost"],
            "logs": browser["logs"],
            "verified": gl_verified,
        },
    }
    summary_path = runner.run / "data03_summary.json"
    save_json(summary_path, summary)
    print(f"Summary: {summary_path}", flush=True)
    print("RESULT PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
