"""E04 2D Same-Texture Batching Audit + Real GPU (Chrome WebGL2, ADR-0021)
Offscreen Mixed Sprite / Font Glyph / VFX2D Particle & Ribbon Trail Readback Verification."""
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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_render2d_gpu"
SDK = Path(os.environ.get("VULKAN_SDK") or (BASE / "tools/vulkan-sdk-1.4.363.1"))
SLANG = Path(
    os.environ.get("NOVA_SLANGC")
    or os.environ.get("NOVA_SLANG")
    or shutil.which("slangc")
    or (BASE / "tools/slang-2026.24/bin/slangc.exe")
)
CROSS = Path(
    os.environ.get("NOVA_SPIRV_CROSS")
    or (str(SDK / "Bin/spirv-cross.exe") if (SDK / "Bin/spirv-cross.exe").is_file() else None)
    or shutil.which("spirv-cross")
    or (SDK / "Bin/spirv-cross.exe")
)
VAL = Path(
    os.environ.get("NOVA_SPIRV_VAL")
    or (str(SDK / "Bin/spirv-val.exe") if (SDK / "Bin/spirv-val.exe").is_file() else None)
    or shutil.which("spirv-val")
    or (SDK / "Bin/spirv-val.exe")
)
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")

# Frozen before first capture: target exact 0 channel diff / 0 different pixels across initial & restored Chrome WebGL2.
MAX_CHANNEL = 0
MAX_PIXELS = 0
WIDTH = 256
HEIGHT = 256
NAMES = ("mixed", "same_tex_1k", "restored")

COMPILE_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
FORBIDDEN_TRACE = re.compile(
    r"[/\\](windows\.h|vulkan\w*\.h|gl\.h|glfw3?\.h|SDL\w*\.h|imgui\w*\.h|d3d\w+\.h|dxgi\.h|"
    r"scripting|editor|shells|third_party)[/\\\s]?",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)

ALLOWED_INCLUDES = {
    "inttypes.h", "math.h", "stdint.h", "stdio.h", "string.h",
    "backends/null/null_device.hpp", "batch_audit.hpp", "batch_frames2d.hpp", "batcher2d.hpp",
    "canvas_composer.hpp", "canvas_output_2d.hpp", "commands/command_encoder.hpp",
    "device/device_base.hpp", "draw_types.hpp", "glyph_atlas.hpp", "gpu_shaders.hpp",
    "graphics2d.hpp", "material_slots2d.hpp", "memory/allocator.hpp",
    "render2d_gpu_scene.hpp", "text/string_view.hpp", "texture_view_cache2d.hpp", "vfx.hpp",
    "webgl2_device.hpp",
}


def require(condition, message):
    if not condition:
        raise RuntimeError(str(message))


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


def wrap_command(command) -> list[str]:
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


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


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(strict_json_dumps(value, indent=2, ensure_ascii=False), encoding="utf-8")


def scan_own_cpp(paths):
    for path in paths:
        text = path.read_text(encoding="utf-8")
        require(not re.search(r"\bstd\b|__gnu_cxx", text), f"STL namespace in {path}")
        for header in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)', text, re.M):
            require(header in ALLOWED_INCLUDES, f"unexpected include '{header}' in {path}")


def parse_kv_lines(lines, prefix):
    records = []
    for line in lines:
        if not line.startswith(prefix + " "):
            continue
        item = {}
        for token in line.split()[1:]:
            if "=" not in token:
                continue
            k, v = token.split("=", 1)
            if re.fullmatch(r"-?\d+", v):
                item[k] = int(v)
            else:
                item[k] = v
        records.append(item)
    return records


def verify_indexed_draws(draws):
    # The ribbon has 24 unique vertices and 11 segments of two triangles each.
    # Attribute reflection alone also accepts the previous 66-vertex array fallback.
    ribbon = [d for d in draws if len(d["inputs"]) == 2]
    require(len(ribbon) == 2, f"expected two ribbon draws, got {len(ribbon)}")
    for d, restored in zip(ribbon, (False, True)):
        require(d.get("kind") == "indexed" and d.get("indexBound") is True
                and d.get("indexType") == 0x1403 and d.get("indexOffset") == 0
                and d.get("restored") is restored and d["count"] == 66 and d["instances"] == 1,
                f"expected a bound Uint16 indexed ribbon draw (restored={restored}), got {d}")


def verify_special_a(records, label):
    by_name = {r["name"]: r for r in records}
    expected_names = {
        "same_tex_1k_4m", "same_tex_10k_4m", "same_tex_20k_4m", "same_tex_50k_4m", "same_tex_50k_2m",
        "atlas4_k4_20k_4m", "atlas4_k4_50k_4m", "atlas4_k4_50k_2m",
        "atlas12_k4_1k_bench", "atlas12_k4_20k_bench", "atlas12_k4_50k_bench",
        "break_matrix_same_tex",
    }
    require(set(by_name.keys()) == expected_names, f"{label} missing batch_case entries: {set(by_name.keys())}")

    for n in ("same_tex_1k_4m", "same_tex_10k_4m", "same_tex_20k_4m", "same_tex_50k_4m",
              "atlas4_k4_20k_4m", "atlas4_k4_50k_4m"):
        r = by_name[n]
        require(r["draws"] == 1 and r["draws"] <= 5 and r["first"] == 1 and r["texSlotsFull"] == 0
                and r["uploadChunk"] == 0, f"{label} {n}: {r}")

    for n in ("same_tex_50k_2m", "atlas4_k4_50k_2m"):
        r = by_name[n]
        require(r["draws"] == 2 and r["draws"] <= 5 and r["first"] == 1 and r["uploadChunk"] == 1
                and r["texSlotsFull"] == 0, f"{label} {n}: {r}")

    for n in ("atlas12_k4_1k_bench", "atlas12_k4_20k_bench", "atlas12_k4_50k_bench"):
        r = by_name[n]
        require(r["draws"] == r["first"] + r["texSlotsFull"] and r["first"] == 1 and r["texSlotsFull"] > 0
                and r["uploadChunk"] == 0 and r["clip"] == 0 and r["blend"] == 0,
                f"{label} {n}: {r}")

    bm = by_name["break_matrix_same_tex"]
    require(bm["draws"] == 10 and bm["first"] == 1 and bm["pipe"] == 1 and bm["mat"] == 1
            and bm["samp"] == 1 and bm["blend"] == 1 and bm["clip"] == 1 and bm["layout"] == 1
            and bm["group"] == 1 and bm["texSlotsFull"] == 1 and bm["canvas"] == 1,
            f"{label} break_matrix_same_tex: {bm}")
    return by_name


class Runner:
    def __init__(self, out_dir):
        require(Image is not None and ImageChops is not None, "Pillow (PIL) is required")
        self.out = out_dir
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        self.tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or BASE / "TASK-008-03/toolchain")
        self.em = self.tc / "emsdk/install/emscripten"
        if not self.em.is_dir():
            emxx_path = shutil.which("em++")
            if emxx_path:
                self.em = Path(emxx_path).resolve().parent
        require(self.em.is_dir(), f"Emscripten toolchain not found (checked NOVA_TOOLCHAIN_ROOT and PATH): {self.em}")
        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            self.em_cache = Path(env_em_cache).resolve()
            require(not self.em_cache.is_relative_to(ROOT), "EM_CACHE must be outside repository")
        else:
            self.em_cache = self.out / "em_cache"
        seed_cache = self.em / "cache"
        # An explicit EM_CACHE may be shared by parallel verifiers. Only
        # emcc can safely initialize or lock that cache.
        if not env_em_cache and not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
            self.em_cache.mkdir(parents=True, exist_ok=True)
            shutil.copytree(seed_cache, self.em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
        self.em_cache.mkdir(parents=True, exist_ok=True)
        self.env = os.environ.copy()
        inherited = [p for p in self.env.get("PATH", "").split(os.pathsep) if p]
        path_prefix = [str(self.em)]
        if (self.tc / "emsdk/install/bin").is_dir():
            path_prefix.append(str(self.tc / "emsdk/install/bin"))
        if self.tc.is_dir():
            path_prefix.append(str(self.tc))
        self.env.update(
            PATH=os.pathsep.join([*path_prefix, *inherited]),
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run), TMP=str(self.run), TMPDIR=str(self.run), PYTHONDONTWRITEBYTECODE="1",
        )
        if not self.env.get("EM_CONFIG") and (self.tc / "emsdk/.emscripten").is_file():
            self.env["EM_CONFIG"] = str(self.tc / "emsdk/.emscripten")
        self.emcmake = self._resolve_tool([self.em / "emcmake.bat", self.em / "emcmake"], ["emcmake.bat", "emcmake"])
        self.emxx = self._resolve_tool([self.em / "em++.bat", self.em / "em++"], ["em++.bat", "em++"])
        self.ninja = self._resolve_tool([self.tc / "ninja.exe"], ["ninja", "ninja.exe"])
        self.llvm_nm = self._resolve_tool(
            [self.tc / "emsdk/install/bin/llvm-nm.exe", self.em.parent / "bin/llvm-nm.exe"],
            ["llvm-nm", "llvm-nm.exe", "emnm"],
        )
        self.commands = []
        print("Run:", self.run, flush=True)

    def _resolve_tool(self, candidates, which_names):
        for cand in candidates:
            p = Path(cand)
            if p.is_file():
                return p
        for name in which_names:
            found = shutil.which(name, path=self.env.get("PATH"))
            if found:
                return Path(found)
        raise RuntimeError(f"required tool not found: candidates={candidates} which={which_names}")

    def execute(self, label, *args, cwd=None, timeout=600):
        cmd = _validate_cmd(wrap_command(args))
        validated_timeout = _validate_timeout(timeout)
        self.commands.append(dict(name=label, command=cmd, cwd=str(cwd or self.run)))
        save(self.run / "commands.json", self.commands)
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
        log = proc.stdout + proc.stderr
        (self.run / (label + ".log")).write_text(log, encoding="utf-8")
        require(proc.returncode == 0, label + "\n" + log[-3500:])
        return log.strip()

    def compile_shaders(self):
        specs = (
            ("quad2d", 5, 4),
            ("mesh2d", 2, 1),
        )
        data = {}
        embedded = {"webgl2": []}
        for name, input_vec4_count, tex_count in specs:
            source = HERE / "shaders" / f"{name}.slang"
            data[source.name] = digest(source)
            varyings = None
            for stage, short in (("vertex", "vert"), ("fragment", "frag")):
                key = f"{name}.{short}"
                spv = self.run / f"{key}.spv"
                glsl = self.run / f"{key}.glsl"
                self.execute(key, SLANG, source, "-entry", stage + "Main", "-stage", stage,
                             "-target", "spirv", "-profile", "spirv_1_3", "-O1", "-o", spv)
                require(spv.read_bytes()[4:8] == b"\x00\x03\x01\x00", f"{key}: SPIR-V 1.3 required")
                self.execute(key + ".val", VAL, "--target-env", "vulkan1.3", spv)
                reflection = strict_json_loads(self.execute(key + ".reflect", CROSS, spv, "--reflect"))
                require(reflection["entryPoints"] == [{"name": "main", "mode": short}], key)
                inputs, outputs = [sorted((v["location"], v["type"]) for v in reflection.get(side, []))
                                   for side in ("inputs", "outputs")]
                if short == "vert":
                    require(inputs == [(i, "vec4") for i in range(input_vec4_count)],
                            f"{key} vertex input mismatch: {inputs}")
                    varyings = outputs
                else:
                    require(inputs == varyings and outputs == [(0, "vec4")],
                            f"{key} fragment interface mismatch: in={inputs} out={outputs}")
                bindings = [(kind, x["set"], x["binding"]) for kind in ("separate_images", "separate_samplers")
                            for x in reflection.get(kind, [])]
                if short == "frag":
                    expected_b = ([("separate_images", 0, i) for i in range(tex_count)] +
                                  [("separate_samplers", 0, tex_count + i) for i in range(tex_count)])
                else:
                    expected_b = []
                require(bindings == expected_b and not any(reflection.get(k) for k in
                        ("ubos", "ssbos", "textures", "push_constants", "images")),
                        f"{key} binding mismatch: got={bindings} expected={expected_b}")

                flags = ["--fixup-clipspace"] if short == "vert" else []
                for loc, _ in varyings:
                    flags.extend(["--rename-interface-variable", "out" if short == "vert" else "in",
                                  str(loc), "varying" + str(loc)])
                self.execute(key + ".cross", CROSS, spv, "--es", "--version", "300", *flags, "--output", glsl)
                text = glsl.read_text(encoding="utf-8")
                uniforms = sorted(re.findall(r"uniform\s+(?:highp\s+)?sampler2D\s+(\w+);", text))
                expected_u = tex_count if short == "frag" else 0
                require(text.startswith("#version 300 es") and len(uniforms) == expected_u,
                        f"{key} GLSL ES 300 remap mismatch: {uniforms}")
                data[key] = dict(spv=digest(spv), glsl=digest(glsl), bindings=bindings, varyings=varyings,
                                 glUnits={u: idx for idx, u in enumerate(uniforms)})
                embedded["webgl2"].append(glsl.read_bytes())

        save(self.run / "shaders.json", data)
        for backend, modules in embedded.items():
            target = self.out / "shaders" / backend / "gpu_shaders.hpp"
            target.parent.mkdir(parents=True, exist_ok=True)
            lines = [
                "#pragma once",
                '#include "text/string_view.hpp"',
                "namespace nova::render2d_gpu {",
                "struct OfflineShaderSet { StringView quad[2]; StringView mesh[2]; };",
                "inline OfflineShaderSet OfflineShaders() noexcept {",
            ]
            for i, blob in enumerate(modules):
                lines.append(f"    alignas(4) static const unsigned char s{i}[] = {{" +
                             ",".join(map(str, blob)) + ",0};")
            views = [f"StringView(reinterpret_cast<const char*>(s{i}), sizeof(s{i}) - 1u)" for i in range(4)]
            lines.append(f"    return {{{{{views[0]}, {views[1]}}}, {{{views[2]}, {views[3]}}}}};")
            lines.extend(["}", "}", ""])
            body = "\n".join(lines)
            if not target.exists() or target.read_text(encoding="utf-8") != body:
                target.write_text(body, encoding="utf-8")
            scan_own_cpp([target])
        return data

    def build(self):
        label = "web"
        build_dir = self.out / "build" / label
        cmake = [
            self.emcmake,
            "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DSHADER_DIR={(self.out / 'shaders').as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        print("Building", label, flush=True)
        self.execute(label + "_configure", *cmake)
        self.execute(label + "_build", "cmake", "--build", build_dir, "--target", "render2d_gpu", "-j", "6")
        return build_dir / "bin"

    def audit(self):
        label = "web"
        build_dir = self.out / "build" / label
        commands = strict_json_loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        main_cmd = next(x["command"] for x in commands if Path(x["file"]).name.startswith("render2d_"))
        includes = [inc for inc in re.findall(r"-I\S+", main_cmd) if "backends/" not in inc]
        includes.append(f"-I{HERE.as_posix()}")
        compiler = self.emxx
        for header_name in ("batch_audit.hpp", "render2d_gpu_scene.hpp"):
            probe = self.run / f"{label}_{header_name}.cpp"
            probe.write_text(f'#include "{header_name}"\n', encoding="utf-8")
            trace = self.execute(f"{label}_hdr_{header_name}", compiler, *includes,
                                 *COMPILE_FLAGS, "-ffp-contract=off", "-H", "-fsyntax-only", probe)
            require(not FORBIDDEN_TRACE.search(trace), f"backend SDK leaked in {header_name}")

        obj = next((build_dir / "CMakeFiles/render2d_gpu.dir").glob("render2d_*.cpp.o*"))
        glyph_lib = build_dir / "libnova_render2d_gpu_glyph.a"
        vfx_adp_lib = build_dir / "libnova_render2d_gpu_vfx_adapter.a"
        nm = self.llvm_nm
        symbols = self.execute(label + "_symbols", nm, "-C", obj, glyph_lib, vfx_adp_lib)
        require(not STL_CONTAINER_SYMBOL_PATTERN.search(symbols), f"STL symbol leaked in {label}")

        link_map = (build_dir / "gpu.map").read_text(errors="replace")
        for req_lib in ("libnova_renderer_2d.a", "libnova_vfx.a", "libnova_render2d_gpu_glyph.a",
                        "libnova_rhi_webgl2.a"):
            require(req_lib in link_map, f"missing {req_lib} in {label} link map")

        binary = build_dir / "bin" / "render2d_gpu.wasm"
        return dict(bytes=binary.stat().st_size, sha256=digest(binary), linkMap=digest(build_dir / "gpu.map"))

    def run_browser(self, binary_dir, shaders):
        (binary_dir / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = ResultServer(binary_dir)
        server.start()
        try:
            cmd = _validate_cmd([
                str(CHROME), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
                "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
                f"--user-data-dir={self.run / 'profile'}", f"http://127.0.0.1:{server.port}/",
            ])
            save(self.run / "chrome-command.json", cmd)
            with (self.run / "chrome.log").open("wb") as log_file:
                proc = subprocess.Popen(
                    cmd,
                    cwd=self.run,
                    env=_child_env(self.env),
                    stdout=log_file,
                    stderr=log_file,
                    shell=False,
                )
                try:
                    require(server.event.wait(_validate_timeout(90)), f"Chrome timeout: {server.requests}")
                finally:
                    _terminate_process_tree(proc, self.env)
        finally:
            server.stop()

        result = server.result
        require(result is not None, f"Chrome did not post a result: {server.requests}")
        save(self.run / "browser.json", result)
        artifacts = result.pop("artifacts", [])
        draws = result.pop("draws", [])
        print("Browser summary:", {k: v for k, v in result.items() if k != "logs"}, flush=True)
        require(not result.get("error") and result["start"] == 0 and result["restore"] == 0
                and result["glError"] == 0 and not result["lost"]
                and result["events"] == ["webglcontextlost", "webglcontextrestored"]
                and len(artifacts) == 3 and "Chrome/" in result["agent"]
                and "WebGL 2.0" in result["version"] and bool(result.get("renderer"))
                and sum(s.startswith("glErrors=0 ") for s in result["logs"]) == 2
                and "special_a_audit ok=1 leaks=0 bytes=0 invalid=0" in result["logs"]
                and "leaks=0 bytes=0 invalid=0" in result["logs"]
                and result["logs"].count("live=0 pending=0") == 3,
                f"Chrome hardware/restore gate failed: {result}")

        # Verify live GLSL attribute & sampler unit reflection on every WebGL2 draw call.
        quad_expect = dict(
            inputs=[[i, 0x8B52, 1] for i in range(5)],
            units={u: [0x8B5E, unit] for u, unit in shaders["quad2d.frag"]["glUnits"].items()},
        )
        mesh_expect = dict(
            inputs=[[i, 0x8B52, 1] for i in range(2)],
            units={u: [0x8B5E, unit] for u, unit in shaders["mesh2d.frag"]["glUnits"].items()},
        )
        require(len(draws) >= 3, f"expected >= 3 reflected draws, got {len(draws)}")
        verify_indexed_draws(draws)
        inst_1k_draws = 0
        mesh_draws = 0
        for d in draws:
            if len(d["inputs"]) == 5:
                require(d["inputs"] == quad_expect["inputs"] and d["units"] == quad_expect["units"]
                        and d["kind"] == "instanced" and d["count"] == 6, f"quad2d live reflection mismatch: {d}")
                if d["instances"] == 1000:
                    inst_1k_draws += 1
            elif len(d["inputs"]) == 2:
                require(d["inputs"] == mesh_expect["inputs"] and d["units"] == mesh_expect["units"]
                        and d["instances"] == 1 and d["count"] >= 6, f"mesh2d live reflection mismatch: {d}")
                mesh_draws += 1
            else:
                raise RuntimeError(f"unexpected draw signature: {d}")
        require(inst_1k_draws == 1 and mesh_draws == 2,
                f"expected 1x 1000-sprite instanced draw and 2x ribbon trail indexed draws (initial+restore), "
                f"got inst1k={inst_1k_draws} mesh={mesh_draws}")
        result["reflectedDraws"] = len(draws)
        result["reflectedInst1KDraws"] = inst_1k_draws
        result["reflectedMeshDraws"] = mesh_draws

        for i, blob in enumerate(artifacts):
            (self.run / f"gl{i}.rgba").write_bytes(base64.b64decode(blob, validate=True))
        return result

    def versions(self):
        commands = {
            "slang": (SLANG, "-version"), "cross": (CROSS, "--revision"), "val": (VAL, "--version"),
            "em++": (self.emxx, "--version"),
            "cmake": ("cmake", "--version"), "ninja": (self.ninja, "--version"),
            "gpu": ("C:/Windows/System32/nvidia-smi.exe", "--query-gpu=name,driver_version", "--format=csv,noheader"),
        }
        ver = {name: self.execute(name + "_version", *args).splitlines()[0] for name, args in commands.items()}
        ver.update(chrome=file_version(CHROME, self.env), python=sys.version.split()[0], pillow=Image.__version__)
        chrome_ver = ver["chrome"] or ""
        chrome_major = int(chrome_ver.split(".", 1)[0]) if chrome_ver.split(".", 1)[0].isdigit() else 0
        require(chrome_major >= 120, f"Chrome >= 120 required, got {ver['chrome']}")
        return ver


def difference(left, right):
    delta = ImageChops.difference(left, right)
    maximum = max(high for _, high in delta.getextrema())
    count = sum(any(pixel) for pixel in delta.getdata())
    return {"maxChannel": maximum, "pixels": count}


def count_region_pixels(img, box, predicate):
    x0, y0, x1, y1 = box
    hits = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            if predicate(img.getpixel((x, y))):
                hits += 1
    return hits


def check_images(run_dir):
    images = {}
    for api in ("gl",):
        frames = []
        for i, name in enumerate(NAMES):
            raw_path = run_dir / f"{api}{i}.rgba"
            data = raw_path.read_bytes()
            require(len(data) == WIDTH * HEIGHT * 4, f"invalid readback size for {raw_path}")
            frame = Image.frombytes("RGBA", (WIDTH, HEIGHT), data)
            frame.save(run_dir / f"{api}-{name}.png")
            frames.append(frame)
        images[api] = frames

    metrics = {"limits": dict(maxChannel=MAX_CHANNEL, pixels=MAX_PIXELS)}
    save(run_dir / "metrics.json", metrics)

    for api, (mixed, same1k, restored) in images.items():
        bg = mixed.getpixel((4, 4))
        sprite_a_tile0_a = mixed.getpixel((20, 20))
        sprite_a_tile0_b = mixed.getpixel((32, 20))
        sprite_b_border = mixed.getpixel((82, 20))
        sprite_b_cross = mixed.getpixel((104, 40))
        alpha_overlap = mixed.getpixel((56, 56))
        rotated_sprite = mixed.getpixel((196, 44))
        hud_bg = mixed.getpixel((14, 236))
        clip_inside = mixed.getpixel((160, 114))
        clip_out_left = mixed.getpixel((148, 120))
        clip_out_right = mixed.getpixel((238, 120))

        # Region pixel counts verifying real GPU rasterization of VFX2D trail, VFX2D particles,
        # DynamicGlyphAtlas ASCII/CJK/tofu/overlay glyphs, clipped screen particles, and 1K same-texture batch.
        vfx_trail_px = count_region_pixels(mixed, (20, 110, 145, 155), lambda p: p[2] > 180 and p[1] > 120 and p[0] < 180)
        vfx_particle_px = count_region_pixels(mixed, (12, 95, 150, 165), lambda p: p[0] > 200 and p[1] > 80 and p[2] < 140)
        hud_ascii_px = count_region_pixels(mixed, (18, 190, 112, 224), lambda p: p[0] > 180 and p[1] > 170 and p[2] < 140)
        hud_cjk_px = count_region_pixels(mixed, (114, 190, 166, 224), lambda p: p[2] > 180 and p[1] > 180 and p[0] < 140)
        hud_tofu_px = count_region_pixels(mixed, (170, 190, 194, 224), lambda p: p[0] > 180 and p[1] < 130 and p[2] < 130)
        overlay_glyph_px = count_region_pixels(mixed, (54, 54, 100, 82), lambda p: p[0] > 235 and p[1] > 235 and p[2] > 235)
        clipped_vfx_px = count_region_pixels(mixed, (156, 108, 232, 164), lambda p: p[1] > 180 and p[0] < 230)
        same1k_fg_px = count_region_pixels(same1k, (8, 8, 248, 233), lambda p: p != bg)

        probes = {
            "bg": bg,
            "spriteA_chk0": sprite_a_tile0_a,
            "spriteA_chk1": sprite_a_tile0_b,
            "spriteB_border": sprite_b_border,
            "spriteB_cross": sprite_b_cross,
            "alphaOverlap": alpha_overlap,
            "rotatedSprite": rotated_sprite,
            "hudBg": hud_bg,
            "clipInside": clip_inside,
            "clipOutLeft": clip_out_left,
            "clipOutRight": clip_out_right,
            "counts": {
                "vfxTrailPx": vfx_trail_px,
                "vfxParticlePx": vfx_particle_px,
                "hudAsciiPx": hud_ascii_px,
                "hudCjkPx": hud_cjk_px,
                "hudTofuPx": hud_tofu_px,
                "overlayGlyphPx": overlay_glyph_px,
                "clippedVfxPx": clipped_vfx_px,
                "same1kFgPx": same1k_fg_px,
            },
        }
        rec_diff = difference(mixed, restored)
        metrics[api] = {"probes": probes, "recovery": rec_diff}
        save(run_dir / "metrics.json", metrics)

        # Strict semantic assertions
        require(bg == (20, 28, 41, 255), f"{api} unexpected clear bg: {bg}")
        require(sprite_a_tile0_a == (220, 48, 56, 255) and sprite_a_tile0_b == (248, 200, 48, 255),
                f"{api} Atlas A checker mismatch: {sprite_a_tile0_a}, {sprite_a_tile0_b}")
        require(sprite_b_border == (255, 176, 32, 255) and sprite_b_cross == (240, 64, 208, 255),
                f"{api} Atlas B slot1 emblem mismatch: {sprite_b_border}, {sprite_b_cross}")
        require(alpha_overlap != sprite_a_tile0_a and alpha_overlap != bg and alpha_overlap[3] == 255,
                f"{api} alpha overlap failed: {alpha_overlap}")
        require(rotated_sprite[2] > 200 and rotated_sprite[0] < 130, f"{api} rotated sprite mismatch: {rotated_sprite}")
        require(hud_bg != bg and hud_bg[2] > hud_bg[1] > hud_bg[0], f"{api} HUD panel mismatch: {hud_bg}")
        require(clip_inside == (192, 48, 144, 255) and clip_out_left == bg and clip_out_right == bg,
                f"{api} hardware scissor mismatch: in={clip_inside} outL={clip_out_left} outR={clip_out_right}")
        require(vfx_trail_px >= 150, f"{api} VFX2D ribbon trail too small: {vfx_trail_px}")
        require(vfx_particle_px >= 120, f"{api} VFX2D world particles too small: {vfx_particle_px}")
        require(hud_ascii_px >= 120, f"{api} HUD ASCII glyphs too small: {hud_ascii_px}")
        require(hud_cjk_px >= 120, f"{api} HUD CJK glyphs too small: {hud_cjk_px}")
        require(hud_tofu_px >= 40, f"{api} HUD tofu fallback glyph too small: {hud_tofu_px}")
        require(overlay_glyph_px >= 60, f"{api} world-overlapping CJK+ASCII glyphs too small: {overlay_glyph_px}")
        require(clipped_vfx_px >= 40, f"{api} clipped ScreenCanvas VFX2D particles too small: {clipped_vfx_px}")
        require(same1k_fg_px >= 35000, f"{api} same-texture 1K sprite grid coverage too small: {same1k_fg_px}")
        require(rec_diff["pixels"] == 0 and rec_diff["maxChannel"] == 0, f"{api} recovery pixel drift: {rec_diff}")

    metrics["recoveryParity"] = metrics["gl"]["recovery"]
    save(run_dir / "metrics.json", metrics)
    return metrics


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = validate_output_dir(args.output, ROOT)
    out.mkdir(parents=True, exist_ok=True)

    runner = Runner(out)
    sources = sorted(p for p in HERE.rglob("*") if p.is_file())
    hashes = {p.relative_to(ROOT).as_posix(): digest(p) for p in sources}
    save(runner.run / "inputs.json", hashes)
    cpp_targets = [p for p in sources if p.suffix in {".cpp", ".hpp", ".h", ".c", ".cc", ".inl", ".hxx", ".cxx"}]
    scan_own_cpp(cpp_targets)

    report = {
        "stlScanned": [p.relative_to(HERE).as_posix() for p in cpp_targets],
    }
    try:
        report["versions"] = runner.versions()
        report["shaders"] = runner.compile_shaders()

        web_bin = runner.build()
        report["web"] = runner.audit()
        browser = runner.run_browser(web_bin, report["shaders"])
        gl_batch = verify_special_a(parse_kv_lines(browser["logs"], "batch_case"), "wasm32")
        gl_captures = parse_kv_lines(browser["logs"], "gpu_capture")
        require(len(gl_captures) == 3, f"expected 3 WebGL2 captures, got {len(gl_captures)}")
        for slot, capture in enumerate(gl_captures):
            expected = (0, 0, 0) if slot == 1 else (1, 24, 66)
            require(capture["slot"] == slot
                    and (capture["indexedDraws"], capture["uploadedVerts"], capture["indices"]) == expected,
                    f"unexpected indexed mesh stream for slot {slot}: {capture}")
        require(gl_captures[1]["mode"] == "same_tex_1k" and gl_captures[1]["batches"] == 1
                and gl_captures[1]["gpuDraws"] == 1 and gl_captures[1]["instances"] == 1000,
                f"WebGL2 same_tex_1k single-draw gate failed: {gl_captures[1]}")
        require(gl_captures[0]["mode"] == "mixed" and gl_captures[0]["glyphDirty"] >= 1
                and gl_captures[0]["glyphCount"] >= 8 and gl_captures[0]["meshDraws"] == 1
                and gl_captures[0]["instDraws"] >= 4,
                f"WebGL2 mixed capture gate failed: {gl_captures[0]}")
        report["specialA"] = gl_batch
        report["browser"] = {k: v for k, v in browser.items() if k != "logs"}
        report["browserCaptures"] = gl_captures

        report["metrics"] = check_images(runner.run)
        require(all(digest(p) == hashes[p.relative_to(ROOT).as_posix()] for p in sources), "source drift detected")
    finally:
        save(runner.run / "report.json", report)

    print("PASS", report["metrics"]["recoveryParity"], flush=True)


if __name__ == "__main__":
    main()
