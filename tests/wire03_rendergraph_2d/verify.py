#!/usr/bin/env python3
"""SPEC-009 WIRE-03 Formal 3-Pass RenderGraph 2D Hardware Verification Suite
(Emscripten wasm32 + Headless Chrome 158 WebGL2).

Verifies:
  - Offline Slang -> SPIR-V 1.3 -> spirv-val -> spirv-cross reflection -> GLSL ES 300
  - Pass 1 (SceneOffscreenPass, World2DTransparent): writes offscreen scene_rt via Graphics2D + Batcher2D::SubmitToDevice
  - Pass 2 (CompositeScissorPass, PostProcess): samples scene_rt, overlays hardware-scissored transparent region into final_rt
  - Pass 3 (UiOverlayPass, ScreenCanvasUI): loads/writes final_rt, composites real Chinese RmlUi 6.1 HUD via Graphics2D
  - Explicit RenderGraph dependency edges & barriers (barriers > 0)
  - Negative missing-declaration graphs rejected BEFORE GPU submit (submits=0, gpuCommands=0, leaks=0)
  - Same-session declaration fix & retry: 0 pixel diff vs reference frame on Chrome 158 WebGL2.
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
import shutil
import stat
import subprocess
import tempfile
import threading

try:
    from PIL import Image, ImageChops
except ImportError:
    Image = None  # type: ignore[assignment]
    ImageChops = None  # type: ignore[assignment]

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LEGACY_BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = Path(os.environ.get("NOVA_WIRE03_OUT") or (Path(tempfile.gettempdir()) / "nova_wire03"))
MIN_CHROME_MAJOR = 158
SOFTWARE_RENDERER_RE = re.compile(r"SwiftShader|Microsoft Basic Render Driver|llvmpipe|Software Rasterizer", re.I)


def _first_existing_dir(candidates: list[Path]) -> Path:
    for cand in candidates:
        if cand and cand.is_dir():
            return cand
    return candidates[0]


def _first_existing_file(candidates: list[Path]) -> Path | None:
    for cand in candidates:
        if cand and cand.is_file():
            return cand
    return None


def discover_toolchain_root() -> Path | None:
    candidates: list[Path] = []
    env_tc = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if env_tc:
        candidates.append(Path(env_tc))
    candidates.append(Path.home() / ".nova_toolchains")
    candidates.append(LEGACY_BASE / "TASK-008-03/toolchain")
    for c in candidates:
        if c.is_dir():
            return c
    return None


def discover_default_rmlui_dir() -> Path:
    candidates: list[Path] = []
    env_rml = os.environ.get("RMLUI_SOURCE_DIR", "").strip()
    if env_rml:
        candidates.append(Path(env_rml))
    tc = discover_toolchain_root()
    if tc is not None:
        candidates.append(tc / "deps/rmlui-58c75153")
    candidates.append(Path.home() / ".nova_toolchains/deps/rmlui-58c75153")
    candidates.append(LEGACY_BASE / "deps/rmlui-58c75153")
    return _first_existing_dir(candidates)


def discover_chrome() -> Path | None:
    candidates: list[Path] = []
    env_chrome = os.environ.get("NOVA_CHROME", "").strip()
    if env_chrome:
        candidates.append(Path(env_chrome))
    candidates.extend([
        Path("C:/Program Files/Google/Chrome/Application/chrome.exe"),
        Path("C:/Program Files (x86)/Google/Chrome/Application/chrome.exe"),
    ])
    which_chrome = shutil.which("chrome") or shutil.which("google-chrome")
    if which_chrome:
        candidates.append(Path(which_chrome))
    return _first_existing_file(candidates)


def discover_shader_tools(tc: Path | None) -> tuple[Path | None, Path | None, Path | None]:
    vulkan_sdk_env = os.environ.get("VULKAN_SDK", "").strip()
    sdk_dirs: list[Path] = []
    if vulkan_sdk_env:
        sdk_dirs.append(Path(vulkan_sdk_env))
    if tc is not None:
        sdk_dirs.append(tc)
        sdk_dirs.extend(sorted(tc.glob("vulkan-sdk-*"), reverse=True))
    sdk_dirs.extend(sorted(Path("C:/VulkanSDK").glob("*"), reverse=True) if Path("C:/VulkanSDK").is_dir() else [])
    sdk_dirs.append(LEGACY_BASE / "tools/vulkan-sdk-1.4.363.1")

    slang_cands: list[Path] = []
    for k in ("NOVA_SLANGC", "SLANGC"):
        if os.environ.get(k, "").strip():
            slang_cands.append(Path(os.environ[k].strip()))
    for root_dir in [d for d in (tc, Path.home() / ".nova_toolchains", LEGACY_BASE / "tools") if d and d.is_dir()]:
        for sub in sorted(root_dir.glob("slang*"), reverse=True):
            slang_cands.append(sub / "bin/slangc.exe")
            slang_cands.append(sub / "slangc.exe")
        slang_cands.append(root_dir / "bin/slangc.exe")
    if shutil.which("slangc"):
        slang_cands.append(Path(shutil.which("slangc")))

    cross_cands: list[Path] = []
    val_cands: list[Path] = []
    for k, target in (("NOVA_SPIRV_CROSS", cross_cands), ("SPIRV_CROSS", cross_cands),
                      ("NOVA_SPIRV_VAL", val_cands), ("SPIRV_VAL", val_cands)):
        if os.environ.get(k, "").strip():
            target.append(Path(os.environ[k].strip()))
    for sd in sdk_dirs:
        cross_cands.extend([sd / "Bin/spirv-cross.exe", sd / "bin/spirv-cross.exe", sd / "spirv-cross.exe"])
        val_cands.extend([sd / "Bin/spirv-val.exe", sd / "bin/spirv-val.exe", sd / "spirv-val.exe"])
    if shutil.which("spirv-cross"):
        cross_cands.append(Path(shutil.which("spirv-cross")))
    if shutil.which("spirv-val"):
        val_cands.append(Path(shutil.which("spirv-val")))

    return (_first_existing_file(slang_cands), _first_existing_file(cross_cands), _first_existing_file(val_cands))


def discover_emscripten(tc: Path | None) -> tuple[Path | None, Path | None, Path | None, Path | None]:
    """Return (em_dir, llvm_bin_dir, em_config, seed_cache)."""
    if tc is not None:
        for em_sub in ("emsdk/install/emscripten", "emsdk/upstream/emscripten"):
            em_dir = tc / em_sub
            if (em_dir / "em++.bat").is_file():
                bin_dir = (tc / "emsdk/install/bin") if (tc / "emsdk/install/bin/llvm-nm.exe").is_file() else (
                    tc / "emsdk/upstream/bin")
                cfg = tc / "emsdk/.emscripten"
                cache = tc / "emsdk/cache" if (tc / "emsdk/cache").is_dir() else (em_dir / "cache")
                return em_dir, bin_dir if bin_dir.is_dir() else None, cfg if cfg.is_file() else None, cache
    which_empp = shutil.which("em++")
    if which_empp:
        em_dir = Path(which_empp).resolve().parent
        bin_cand = em_dir.parent / "bin"
        cfg_env = os.environ.get("EM_CONFIG", "").strip()
        return em_dir, bin_cand if bin_cand.is_dir() else None, Path(cfg_env) if cfg_env else None, em_dir / "cache"
    dotnet_sdk = Path("C:/Program Files/dotnet/packs/Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64")
    if dotnet_sdk.is_dir():
        for ver_dir in sorted(dotnet_sdk.iterdir(), reverse=True):
            em_dir = ver_dir / "tools/emscripten"
            if (em_dir / "em++.bat").is_file():
                cache_pack = Path("C:/Program Files/dotnet/packs/Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64")
                cache_dir = cache_pack / ver_dir.name / "tools/emscripten/cache"
                return em_dir, ver_dir / "tools/bin", None, cache_dir if cache_dir.is_dir() else None
    return None, None, None, None


DEFAULT_RMLUI_DIR = discover_default_rmlui_dir()

WIDTH = 256
HEIGHT = 256
MAX_CHANNEL = 0
MAX_PIXELS = 0
CAPTURE_NAMES = ("reference", "retry")
ALL_CAPTURE_PHASES = ("reference", "cached_ref", "retry")

EXPECTED_NEGATIVES = (
    ("neg_omit_scene_rt_write", "SceneOffscreenPass", False, False),
    ("neg_omit_scene_rt_read", "CompositeScissorPass", False, False),
    ("neg_omit_final_rt_rw", "UiOverlayPass", False, False),
    ("neg_omit_last_pass_ui_tex_read", "UiOverlayPass", False, False),
    ("neg_uninit_scene_rt_read", "CompositeScissorPass", True, True),
    ("neg_disable_first_clear_then_load", "CompositeScissorPass", True, True),
    ("neg_attachment_feedback_loop", "CompositeScissorPass", True, True),
    ("neg_wrong_buffer_byte_range", "SceneOffscreenPass", False, True),
    ("neg_store_discard_conflict", "SceneOffscreenPass", True, True),
    ("neg_discard_then_read", "CompositeScissorPass", True, True),
    ("neg_destroyed_cached_texture", "SceneOffscreenPass", True, True),
    ("neg_load_after_seg2_partial_fail", "UiOverlayPass", True, True),
)

COMPILE_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
FORBIDDEN_TRACE = re.compile(
    r"[/\\](windows\.h|vulkan\w*\.h|gl\.h|gl3\.h|emscripten\.h|glfw3?\.h|SDL\w*\.h|imgui\w*\.h|"
    r"d3d\w+\.h|dxgi\.h|RmlUi|scripting|editor|shells|third_party|"
    r"bits[/\\]stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h)[/\\\s]?",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)
ALLOWED_INCLUDES = {
    "inttypes.h", "stdint.h", "stdio.h", "string.h", "time.h",
    "batcher2d.hpp", "commands/command_encoder.hpp", "core/render_pipeline.hpp",
    "device/device_base.hpp", "draw_types.hpp", "gpu_shaders.hpp", "graphics2d.hpp",
    "memory/allocator.hpp", "sequence/array.hpp", "sync/tracker.hpp",
    "text/string_view.hpp", "ui_system.hpp",
    "webgl2_device.hpp", "wire03_scene.hpp",
}


def require(cond: bool, msg: str) -> None:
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


def strict_json_dumps(obj: object, **kwargs) -> str:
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
    def __init__(self, serve_dir: Path) -> None:
        self.serve_dir = serve_dir.resolve()
        self.result = None
        self.body = None
        self.event = threading.Event()
        self.requests: list[str] = []
        server_self = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args) -> None:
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


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_json(path: Path, value: object) -> None:
    path.write_text(strict_json_dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def scan_own_cpp(paths: list[Path]) -> None:
    for path in paths:
        text = path.read_text(encoding="utf-8")
        require(not re.search(r"\bstd\b|__gnu_cxx|\bRml::", text), f"STL/RmlUi violation in {path}")
        for header in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)', text, re.M):
            require(header in ALLOWED_INCLUDES, f"unexpected include '{header}' in {path}")


def audit_scene_contract(scene_path: Path) -> None:
    text = scene_path.read_text(encoding="utf-8")
    for token in (
        "render::RenderPipeline",
        "render::IRenderPass",
        "DescribeUses(",
        "batcher->SubmitToDevice(",
        "ui::UiSystem",
        "PassSlot::World2DTransparent",
        "PassSlot::PostProcess",
        "PassSlot::ScreenCanvasUI",
    ):
        require(token in text, f"missing required formal RenderGraph/2D/UI contract token '{token}' in {scene_path}")


def parse_kv_lines(lines: list[str], prefix: str) -> list[dict]:
    records = []
    for line in lines:
        if not line.startswith(prefix + " "):
            continue
        item: dict = {}
        for token in line.split()[1:]:
            if "=" not in token:
                continue
            k, v = token.split("=", 1)
            item[k] = int(v) if re.fullmatch(r"-?\d+", v) else v
        records.append(item)
    return records


def verify_capture_records(records: list[dict], edges: list[dict], ui_records: list[dict],
                           seg_records: list[dict], label: str) -> dict:
    require(len(ui_records) == 1, f"{label}: expected 1 wire03_ui record, got {len(ui_records)}")
    ui = ui_records[0]
    require(ui.get("draws", 0) >= 2 and ui.get("g2dSubmissions", 0) >= 2
            and ui.get("glyphsRasterized", 0) >= 4 and ui.get("uiBatches", 0) >= 2,
            f"{label}: RmlUi Chinese HUD stats insufficient: {ui}")

    require(len(records) == 3, f"{label}: expected 3 capture records (reference+cached_ref+retry), got {len(records)}")
    by_phase = {r.get("phase"): r for r in records}
    require(set(by_phase.keys()) == set(ALL_CAPTURE_PHASES), f"{label}: unexpected phases {set(by_phase.keys())}")
    for phase in ALL_CAPTURE_PHASES:
        r = by_phase[phase]
        require(r.get("executedPasses") == 3 and r.get("slotsOk") == 1,
                f"{label} {phase}: expected 3 ordered passes: {r}")
        require(r.get("edges", 0) >= 2 and r.get("barriers", 0) > 0 and r.get("imageBarriers", 0) > 0,
                f"{label} {phase}: expected edges >= 2 and barriers > 0: {r}")
        require(r.get("token", 0) > 0 and r.get("epoch", 0) > 0 and r.get("offscreenPeakBytes", 0) > 0,
                f"{label} {phase}: missing frame/token/epoch/offscreenPeakBytes correlation: {r}")
        require(r.get("edgeSceneRt") == 1 and r.get("edgeFinalRt") == 1,
                f"{label} {phase}: missing explicit resource dependency edges: {r}")
        require(r.get("submits") == 1 and r.get("gpuCommands", 0) > 0 and r.get("renderPasses") == 3
                and r.get("drawCalls", 0) >= 6 and r.get("scissorSets", 0) >= 3 and r.get("ringUsed") == 0,
                f"{label} {phase}: GPU submit/draw audit mismatch: {r}")

    require(by_phase["reference"].get("cacheHit") == 0 and by_phase["reference"].get("invalidation") == "InitialCompile",
            f"{label}: reference should be InitialCompile miss: {by_phase['reference']}")
    require(by_phase["cached_ref"].get("cacheHit") == 1 and by_phase["cached_ref"].get("invalidation") == "None",
            f"{label}: cached_ref should be a plan cache hit: {by_phase['cached_ref']}")
    require(by_phase["retry"].get("cacheHit") == 0,
            f"{label}: retry after destroyed texture + segmented failure must recompile: {by_phase['retry']}")

    for phase in ALL_CAPTURE_PHASES:
        phase_edges = [e for e in edges if e.get("phase") == phase]
        scene_edges = [e for e in phase_edges if e.get("resource") == "scene_rt"
                       and e.get("from") == "SceneOffscreenPass" and e.get("to") == "CompositeScissorPass"
                       and e.get("old") == "ColorAttachment" and e.get("new") == "ShaderReadOnly"]
        final_edges = [e for e in phase_edges if e.get("resource") == "final_rt"
                       and e.get("from") == "CompositeScissorPass" and e.get("to") == "UiOverlayPass"
                       and e.get("old") == "ColorAttachment" and e.get("new") == "ColorAttachment"]
        require(len(scene_edges) == 1 and len(final_edges) == 1,
                f"{label} {phase}: explicit graph_edge mismatch: {phase_edges}")

    require(len(seg_records) == 1, f"{label}: expected 1 wire03_segmented_fail record, got {len(seg_records)}")
    seg = seg_records[0]
    require(seg.get("ok") == 1 and seg.get("succeededSegments") == 1 and seg.get("failedSegment") == 1
            and seg.get("prefixTokenValid") == 1 and seg.get("presented") == 0 and seg.get("auditSubmits") == 1
            and seg.get("sceneValid") == 1 and seg.get("finalInvalidated") == 1
            and seg.get("loadAfterInvalidRejected") == 1,
            f"{label}: segmented second-submit failure check failed: {seg}")

    return dict(ui=ui, captures=by_phase, edges=edges, segmentedFailure=seg)


def verify_negative_records(records: list[dict], label: str) -> dict:
    by_name = {r.get("name"): r for r in records}
    expected_names = {x[0] for x in EXPECTED_NEGATIVES}
    require(set(by_name.keys()) == expected_names,
            f"{label}: negative checks mismatch: expected={expected_names} got={set(by_name.keys())}")
    for name, expected_pass, expect_zero_p1, expect_zero_p2 in EXPECTED_NEGATIVES:
        r = by_name[name]
        require(r.get("rejected") == 1 and r.get("aborted") == 1 and r.get("commitsPreserved") == 1
                and r.get("failedPass") == expected_pass
                and r.get("submits") == 0 and r.get("gpuCommands") == 0
                and r.get("writeBuffers") == 0 and r.get("ringDelta") == 0,
                f"{label}: negative case {name} failed pre-submit rejection gate: {r}")
        if name != "neg_load_after_seg2_partial_fail":
            require(r.get("ringUsed") == 0, f"{label}: {name} expected ringUsed == 0: {r}")
        if expect_zero_p1:
            require(r.get("p1ExecDelta") == 0,
                    f"{label}: {name} should reject before Pass 1 Execute(): {r}")
        if expect_zero_p2:
            require(r.get("p2ExecDelta") == 0,
                    f"{label}: {name} should reject before Pass 2 Execute(): {r}")
    return by_name


def verify_g08_records(records: list[dict], label: str) -> dict:
    require(len(records) == 1, f"{label}: expected 1 wire03_g08 record, got {len(records)}")
    g = records[0]
    require(
        g.get("ok") == 1
        and g.get("mergePhysical") == 1
        and g.get("unmergePhysical") == 2
        and g.get("mergeDiffBytes") == 0
        and g.get("emptyClearOk") == 1
        and g.get("deadCulled") == 1
        and g.get("planned96Rejected") == 1
        and g.get("planned96Writes") == 0
        and g.get("planned96Submits") == 0
        and g.get("planned48Ok") == 1
        and g.get("diagOffEdges") == 0
        and g.get("diagOnDemandEdges", 0) >= 1
        and g.get("diagParityOk") == 1
        and g.get("cacheHitRecheckOk") == 1,
        f"{label}: G08 RenderCore verification failed: {g}",
    )
    return g


def verify_webgl2_draws(draws: list[dict]) -> dict:
    require(len(draws) >= 18, f"expected >= 18 WebGL2 hardware draws (reference + cached_ref + seg0 + retry), got {len(draws)}")
    for d in draws:
        require(d.get("kind") != "arrays", f"expanded drawArrays fallback forbidden: {d}")
        require(d.get("scissorEnabled") is True, f"hardware scissor disabled on draw: {d}")
        if d.get("kind") == "indexed":
            require(d.get("indexBound") is True, f"indexed draw missing EBO binding: {d}")

    # Pass 2 hardware scissor Rect2D{28, 144, 80, 80} maps in WebGL2 bottom-left space to [28, 256-144-80=32, 80, 80].
    scissored = [d for d in draws if d.get("scissorBox") == [28, 32, 80, 80]]
    require(len(scissored) == 6,
            f"expected 6 hardware-scissored draws (2 reference + 2 cached_ref + 2 retry) at [28,32,80,80], got {len(scissored)}")
    indexed = sum(1 for d in draws if d.get("kind") == "indexed")
    instanced = sum(1 for d in draws if d.get("kind") == "instanced")
    require(indexed >= 12 and instanced >= 6,
            f"unexpected WebGL2 draw breakdown: indexed={indexed} instanced={instanced}")
    return dict(totalDraws=len(draws), indexedDraws=indexed, instancedDraws=instanced, scissoredDraws=len(scissored))


def difference(left: Image.Image, right: Image.Image) -> dict:
    delta = ImageChops.difference(left, right)
    maximum = max(high for _, high in delta.getextrema())
    count = sum(any(pixel) for pixel in delta.getdata())
    return dict(maxChannel=maximum, pixels=count)


def verify_pixel_probes(img: Image.Image, label: str) -> dict:
    scene_bg = (18, 26, 44, 255)
    probes: dict = {}

    def px(x: int, y: int) -> tuple[int, int, int, int]:
        return img.getpixel((x, y))

    # Pass 1 offscreen clear sampled 1:1 into Pass 2 final_rt
    probes["scene_bg_4_4"] = list(px(4, 4))
    require(px(4, 4) == scene_bg, f"{label} scene_rt bg(4,4) mismatch: {px(4, 4)}")

    # Pass 1 K=2 sprites + AtlasB transparent emblem sampled from scene_rt into final_rt
    probes["p1_crimson_20_20"] = list(px(20, 20))
    probes["p1_gold_32_20"] = list(px(32, 20))
    probes["p1_emblem_border_42_30"] = list(px(42, 30))
    probes["p1_emblem_cutout_52_40"] = list(px(52, 40))
    probes["p1_emblem_cross_blend_64_52"] = list(px(64, 52))
    probes["p1_coral_blend_170_44"] = list(px(170, 44))
    probes["p1_w3_glyph_202_32"] = list(px(202, 32))
    require(px(20, 20) == (220, 48, 56, 255), f"{label} p1 crimson: {px(20, 20)}")
    require(px(32, 20) == (248, 200, 48, 255), f"{label} p1 gold: {px(32, 20)}")
    require(px(42, 30) == (255, 176, 32, 255), f"{label} p1 emblem gold border: {px(42, 30)}")
    # Cutout at local (12, 12) in emblem (40+12=52, 28+12=40): underlies Sprite 1 at (36, 24) -> chk=(3+2)&1==1 -> gold
    require(px(52, 40) == (248, 200, 48, 255), f"{label} p1 emblem alpha=0 cutout: {px(52, 40)}")
    cross = px(64, 52)
    require(cross != scene_bg and cross[2] > 120, f"{label} p1 emblem magenta cross blend: {cross}")
    coral = px(170, 44)
    require(coral != scene_bg and coral[0] > 140, f"{label} p1 semi-transparent coral blend: {coral}")
    require(px(202, 32) == (255, 232, 88, 255), f"{label} p1 W3 glyph: {px(202, 32)}")

    # Pass 2 Picture-in-Picture 1:1 cropped offscreen sample [152..248) x [144..240) of scene_rt [16..112)x[16..112)
    # Scene (20, 20) -> offset (4, 4) into PiP -> (156, 148)
    probes["p2_pip_sampled_crimson"] = list(px(156, 148))
    require(px(156, 148) == (220, 48, 56, 255), f"{label} p2 PiP offscreen sample mismatch: {px(156, 148)}")

    # Pass 2 Hardware Scissor [28..108) x [144..224) over Pass 1 teal/lime backdrop [20..116) x [136..232)
    # Outside all 4 edges must remain pure Pass 1 AtlasA Tile 1 (teal (24,156,168,255) or lime (120,248,96,255)), zero bleed!
    allowed_unclipped = {(24, 156, 168, 255), (120, 248, 96, 255)}
    for edge_name, pt in (("left", (24, 180)), ("right", (112, 180)), ("top", (68, 140)), ("bottom", (68, 228))):
        val = px(*pt)
        probes[f"p2_scissor_out_{edge_name}"] = list(val)
        require(val in allowed_unclipped, f"{label} scissor leak outside {edge_name} edge {pt}: {val}")

    # Inside scissor: transparent overlay + magenta scene echo + cyan glyph must modify the teal/lime backdrop!
    inside_blend = px(38, 168)
    inside_glyph = px(50, 176)
    probes["p2_scissor_in_blend"] = list(inside_blend)
    probes["p2_scissor_in_glyph"] = list(inside_glyph)
    require(inside_blend not in allowed_unclipped and inside_blend != scene_bg,
            f"{label} scissor interior blend missing: {inside_blend}")
    require(inside_glyph not in allowed_unclipped and inside_glyph[2] > 180,
            f"{label} scissor interior cyan glyph missing: {inside_glyph}")

    # Pass 3 Real Chinese RmlUi 6.1 HUD bar [12..244) x [88..128) composited via LoadOp::Load + PremultipliedAlpha
    hud_bg = px(16, 92)
    probes["p3_ui_hud_panel"] = list(hud_bg)
    require(hud_bg != scene_bg and hud_bg[2] > 40, f"{label} Pass 3 RmlUi HUD panel missing: {hud_bg}")
    # Count bright golden Chinese glyph pixels (#ffea60 -> high R and G) inside the text area of #hud_bar
    glyph_pixels = 0
    for y in range(92, 124):
        for x in range(18, 238):
            r, g, b, _ = px(x, y)
            if r >= 180 and g >= 160 and r > b + 40:
                glyph_pixels += 1
    probes["p3_ui_chinese_glyph_pixels"] = glyph_pixels
    require(glyph_pixels >= 120, f"{label} Pass 3 RmlUi Chinese glyph pixels too low: {glyph_pixels}")
    return probes


class Runner:
    def __init__(self, out_dir: Path, rmlui_dir: Path):
        self.out = out_dir
        self.rmlui_dir = rmlui_dir
        self.out.mkdir(parents=True, exist_ok=True)
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        self.tc = discover_toolchain_root()
        self.slang, self.cross, self.val = discover_shader_tools(self.tc)
        self.chrome = discover_chrome()
        self.em, self.llvm_bin, em_cfg, seed_cache = discover_emscripten(self.tc)
        self.cmake = Path(shutil.which("cmake")) if shutil.which("cmake") else None
        ninja_cands = []
        if self.tc is not None:
            ninja_cands.extend([self.tc / "ninja.exe", self.tc / "bin/ninja.exe", self.tc / "ninja/ninja.exe"])
        if shutil.which("ninja"):
            ninja_cands.append(Path(shutil.which("ninja")))
        self.ninja = _first_existing_file(ninja_cands)

        missing: list[str] = []
        if Image is None or ImageChops is None:
            missing.append("Pillow (PIL python package)")
        if not (self.rmlui_dir / "CMakeLists.txt").is_file():
            missing.append(f"RMLUI_SOURCE_DIR ({self.rmlui_dir})")
        if self.em is None:
            missing.append("em++/emcmake (NOVA_TOOLCHAIN_ROOT or PATH)")
        if self.cmake is None:
            missing.append("cmake (PATH)")
        if self.ninja is None:
            missing.append("ninja (NOVA_TOOLCHAIN_ROOT or PATH)")
        if self.slang is None:
            missing.append("slangc (NOVA_SLANGC or NOVA_TOOLCHAIN_ROOT)")
        if self.cross is None:
            missing.append("spirv-cross (NOVA_SPIRV_CROSS or VULKAN_SDK)")
        if self.val is None:
            missing.append("spirv-val (NOVA_SPIRV_VAL or VULKAN_SDK)")
        if self.chrome is None:
            missing.append("chrome (NOVA_CHROME or standard Chrome install)")
        require(not missing, "WIRE-03 missing prerequisites: " + ", ".join(missing))

        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        frozen_cache = os.environ.get("EM_FROZEN_CACHE", "").strip() in ("1", "true", "TRUE")
        if env_em_cache:
            self.em_cache = Path(env_em_cache)
            if not frozen_cache:
                self.em_cache.mkdir(parents=True, exist_ok=True)
        elif frozen_cache and seed_cache is not None and seed_cache.is_dir():
            self.em_cache = seed_cache
        else:
            self.em_cache = self.out / "em_cache"
            if not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache is not None and seed_cache.is_dir():
                shutil.copytree(
                    seed_cache,
                    self.em_cache,
                    dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("*.lock"),
                )
            self.em_cache.mkdir(parents=True, exist_ok=True)
            for lock_file in self.em_cache.glob("*.lock"):
                lock_file.unlink(missing_ok=True)

        self.env = os.environ.copy()
        extra_path = [str(self.em)]
        if self.llvm_bin is not None:
            extra_path.append(str(self.llvm_bin))
        if self.tc is not None:
            extra_path.append(str(self.tc))
        if self.ninja is not None:
            extra_path.append(str(self.ninja.parent))
        inherited = [p for p in self.env.get("PATH", "").split(os.pathsep) if p]
        self.env.update(
            PATH=os.pathsep.join([*extra_path, *inherited]),
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run), TMP=str(self.run), TMPDIR=str(self.run), PYTHONDONTWRITEBYTECODE="1",
        )
        if not self.env.get("EM_CONFIG", "").strip() and em_cfg is not None:
            self.env["EM_CONFIG"] = str(em_cfg)
        self.commands: list[dict] = []
        print("Run:", self.run, flush=True)

    def execute(self, label: str, *args, cwd: Path | None = None) -> str:
        cmd = _validate_cmd(wrap_command(args))
        self.commands.append(dict(name=label, command=cmd, cwd=str(cwd or self.run)))
        save_json(self.run / "commands.json", self.commands)
        cmd_timeout = _validate_timeout(float(os.environ.get("NOVA_WIRE03_CMD_TIMEOUT", "1200")))
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.run,
            env=_child_env(self.env),
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            timeout=cmd_timeout,
        )
        log = proc.stdout + proc.stderr
        (self.run / (label + ".log")).write_text(log, encoding="utf-8")
        require(proc.returncode == 0, label + "\n" + log[-3500:])
        return log.strip()

    def compile_shaders(self) -> dict:
        specs = (
            ("quad2d", [(0, "vec4"), (1, "vec2"), (2, "uvec4"), (3, "uint"), (4, "vec4")], 2),
            ("mesh2d", [(0, "vec2"), (1, "uvec4"), (2, "vec2")], 1),
        )
        data: dict = {}
        webgl2_modules: list[bytes] = []
        for name, expected_inputs, tex_count in specs:
            source = HERE / "shaders" / f"{name}.slang"
            data[source.name] = digest(source)
            varyings = None
            for stage, short in (("vertex", "vert"), ("fragment", "frag")):
                key = f"{name}.{short}"
                spv_gl = self.run / f"{key}.gl.spv"
                glsl = self.run / f"{key}.glsl"

                # Offline Slang -> SPIR-V 1.3 -> spirv-val -> spirv-cross reflection -> GLSL ES 300
                # WebGL2Device uploads CPU textures top-row-first (storedTopRowFirst=true, row 0 = v=0.0),
                # so shaders keep top-left UVs unflipped and offscreen FBO samples flip V explicitly.
                extra_def: list[str] = []
                self.execute(key + ".gl", self.slang, source, *extra_def, "-entry", stage + "Main", "-stage", stage,
                             "-target", "spirv", "-profile", "spirv_1_3", "-O1", "-o", spv_gl)
                require(spv_gl.read_bytes()[4:8] == b"\x00\x03\x01\x00", f"{key}: SPIR-V 1.3 required")
                self.execute(key + ".gl.val", self.val, "--target-env", "vulkan1.3", spv_gl)
                reflection = strict_json_loads(self.execute(key + ".reflect", self.cross, spv_gl, "--reflect"))
                require(reflection["entryPoints"] == [{"name": "main", "mode": short}], key)
                inputs, outputs = [sorted((v["location"], v["type"]) for v in reflection.get(side, []))
                                   for side in ("inputs", "outputs")]
                if short == "vert":
                    require(inputs == expected_inputs, f"{key} vertex input mismatch: got={inputs}")
                    varyings = outputs
                else:
                    require(inputs == varyings and outputs == [(0, "vec4")],
                            f"{key} fragment interface mismatch: in={inputs} out={outputs}")
                bindings = [(kind, x["set"], x["binding"]) for kind in ("separate_images", "separate_samplers")
                            for x in reflection.get(kind, [])]
                expected_b = ([("separate_images", 0, i) for i in range(tex_count)] +
                              [("separate_samplers", 0, tex_count + i) for i in range(tex_count)]) if short == "frag" else []
                require(bindings == expected_b, f"{key} binding mismatch: got={bindings} expected={expected_b}")

                flags = ["--fixup-clipspace"] if short == "vert" else []
                for loc, _ in varyings:
                    flags.extend(["--rename-interface-variable", "out" if short == "vert" else "in",
                                  str(loc), "varying" + str(loc)])
                self.execute(key + ".cross", self.cross, spv_gl, "--es", "--version", "300", *flags, "--output", glsl)
                text = glsl.read_text(encoding="utf-8")
                uniforms = sorted(re.findall(r"uniform\s+(?:highp\s+)?sampler2D\s+(\w+);", text))
                expected_u = tex_count if short == "frag" else 0
                require(text.startswith("#version 300 es") and len(uniforms) == expected_u,
                        f"{key} GLSL ES 300 remap mismatch: {uniforms}")
                data[key] = dict(spvGl=digest(spv_gl), glsl=digest(glsl),
                                 bindings=bindings, varyings=varyings)
                webgl2_modules.append(glsl.read_bytes())

        save_json(self.run / "shaders.json", data)
        target = self.out / "shaders" / "webgl2" / "gpu_shaders.hpp"
        target.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            "#pragma once",
            '#include "text/string_view.hpp"',
            "namespace nova::wire03_rendergraph_2d {",
            "struct OfflineShaderSet { StringView quad[2]; StringView mesh[2]; };",
            "inline OfflineShaderSet OfflineShaders() noexcept {",
        ]
        for i, blob in enumerate(webgl2_modules):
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

    def build(self) -> Path:
        label = "web"
        build_dir = self.out / label
        cmake = [
            self.em / "emcmake.bat",
            str(self.cmake), "-G", "Ninja", "-S", HERE, "-B", build_dir, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DSHADER_DIR={(self.out / 'shaders').as_posix()}",
            f"-DRMLUI_SOURCE_DIR={self.rmlui_dir.as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        print("Building", label, flush=True)
        self.execute(label + "_configure", *cmake)
        self.execute(label + "_build", str(self.cmake), "--build", build_dir, "--target", "wire03_rendergraph_2d", "-j", "6")
        return build_dir / "bin"

    def audit(self) -> dict:
        label = "web"
        build_dir = self.out / label
        commands = strict_json_loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        main_cmd = next(x["command"] for x in commands if Path(x["file"]).name.startswith("wire03_"))
        includes = [inc for inc in re.findall(r"-I\S+", main_cmd) if "backends/" not in inc and "rmlui" not in inc.lower()]
        includes.append(f"-I{HERE.as_posix()}")
        compiler = self.em / "em++.bat"
        probe = self.run / f"{label}_wire03_scene.cpp"
        probe.write_text('#include "wire03_scene.hpp"\n', encoding="utf-8")
        trace = self.execute(f"{label}_hdr_wire03_scene", compiler, *includes,
                             *COMPILE_FLAGS, "-ffp-contract=off", "-H", "-fsyntax-only", probe)
        require(not FORBIDDEN_TRACE.search(trace), f"backend SDK/RmlUi/STL leaked in wire03_scene.hpp ({label}):\n{trace}")

        obj = next((build_dir / "CMakeFiles/wire03_rendergraph_2d.dir").glob("wire03_*.cpp.o*"))
        nm_cands = []
        if self.llvm_bin is not None:
            nm_cands.append(self.llvm_bin / "llvm-nm.exe")
        if shutil.which("llvm-nm"):
            nm_cands.append(Path(shutil.which("llvm-nm")))
        nm = _first_existing_file(nm_cands)
        require(nm is not None, "missing llvm-nm for symbol audit")
        symbols = self.execute(label + "_symbols", nm, "-C", obj)
        require(not STL_CONTAINER_SYMBOL_PATTERN.search(symbols), f"STL symbol leaked in {label}")

        link_map = (build_dir / "gpu.map").read_text(errors="replace")
        for req_lib in ("libnova_render_core.a", "libnova_renderer_2d.a", "libnova_ui.a",
                        "librmlui.a", "libnova_rhi_webgl2.a"):
            require(req_lib in link_map, f"missing {req_lib} in {label} link map")

        binary = build_dir / "bin" / "wire03_rendergraph_2d.wasm"
        return dict(bytes=binary.stat().st_size, sha256=digest(binary), linkMap=digest(build_dir / "gpu.map"))

    def run_browser(self, binary_dir: Path) -> dict:
        (binary_dir / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = ResultServer(binary_dir)
        server.start()
        try:
            cmd = _validate_cmd([
                str(self.chrome), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
                "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
                f"--user-data-dir={self.run / 'profile'}", f"http://127.0.0.1:{server.port}/",
            ])
            save_json(self.run / "chrome-command.json", cmd)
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
                    require(server.event.wait(_validate_timeout(120)), f"Chrome timeout: {server.requests}")
                finally:
                    _terminate_process_tree(proc, self.env)
        finally:
            server.stop()

        result = server.result
        require(result is not None, f"Chrome did not post a result: {server.requests}")
        save_json(self.run / "browser.json", result)
        artifacts = result.pop("artifacts", [])
        draws = result.pop("draws", [])
        print("Browser summary:", {k: v for k, v in result.items() if k != "logs"}, flush=True)
        agent_match = re.search(r"Chrome/(\d+)\.", result.get("agent", ""))
        agent_major = int(agent_match.group(1)) if agent_match else 0
        renderer = result.get("renderer", "")
        require(not result.get("error") and result.get("rc") == 0
                and result.get("glError") == 0 and not result.get("lost")
                and len(artifacts) == 2 and agent_major >= MIN_CHROME_MAJOR
                and "WebGL 2.0" in result.get("version", "") and "ANGLE" in renderer
                and not SOFTWARE_RENDERER_RE.search(renderer)
                and any(s.startswith("glErrors=0 ") for s in result["logs"])
                and "leaks=0 bytes=0 invalid=0" in result["logs"]
                and "live=0 pending=0" in result["logs"],
                f"Chrome WebGL2 hardware gate failed: {result}")

        result["drawSummary"] = verify_webgl2_draws(draws)
        for i, blob in enumerate(artifacts):
            (self.run / f"gl{i}.rgba").write_bytes(base64.b64decode(blob, validate=True))
        return result

    def versions(self) -> dict:
        commands = {
            "slang": (self.slang, "-version"), "cross": (self.cross, "--revision"), "val": (self.val, "--version"),
            "em++": (self.em / "em++.bat", "--version"),
            "cmake": (self.cmake, "--version"), "ninja": (self.ninja, "--version"),
        }
        nvidia_smi = _first_existing_file([
            Path("C:/Windows/System32/nvidia-smi.exe"),
            Path(shutil.which("nvidia-smi")) if shutil.which("nvidia-smi") else None,
        ])
        if nvidia_smi is not None:
            commands["gpu"] = (nvidia_smi, "--query-gpu=name,driver_version", "--format=csv,noheader")
        ver = {name: self.execute(name + "_version", *args).splitlines()[0] for name, args in commands.items()}
        ver.update(chrome=file_version(self.chrome, self.env), python=sys.version.split()[0], pillow=Image.__version__,
                   sdk=self.cross.parent.parent.name, rmluiDir=self.rmlui_dir.name)
        chrome_ver = ver.get("chrome") or ""
        chrome_major = int(chrome_ver.split(".", 1)[0]) if chrome_ver.split(".", 1)[0].isdigit() else 0
        require(chrome_major >= MIN_CHROME_MAJOR, f"Chrome >= {MIN_CHROME_MAJOR} required, got {ver.get('chrome')}")
        return ver


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    args = parser.parse_args()
    out_dir = validate_output_dir(args.output, ROOT)
    rmlui_dir = args.rmlui_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    own_sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    scan_own_cpp(own_sources)
    audit_scene_contract(HERE / "wire03_scene.hpp")

    runner = Runner(out_dir, rmlui_dir)
    versions = runner.versions()
    shaders = runner.compile_shaders()
    web_bin = runner.build()
    binaries = dict(web=runner.audit())

    print(f"Running Headless Chrome {versions.get('chrome', '')} WebGL2 ...", flush=True)
    gl_result = runner.run_browser(web_bin)
    gl_summary = verify_capture_records(
        parse_kv_lines(gl_result["logs"], "wire03_capture"),
        parse_kv_lines(gl_result["logs"], "graph_edge"),
        parse_kv_lines(gl_result["logs"], "wire03_ui"),
        parse_kv_lines(gl_result["logs"], "wire03_segmented_fail"),
        "webgl2",
    )
    gl_negatives = verify_negative_records(parse_kv_lines(gl_result["logs"], "neg_check"), "webgl2")
    gl_g08 = verify_g08_records(parse_kv_lines(gl_result["logs"], "wire03_g08"), "webgl2")

    gl_imgs: dict[str, Image.Image] = {}
    for i, name in enumerate(CAPTURE_NAMES):
        gl_imgs[name] = Image.frombytes("RGBA", (WIDTH, HEIGHT), (runner.run / f"gl{i}.rgba").read_bytes())
        gl_imgs[name].save(runner.run / f"gl-{name}.png")

    comparisons = {
        "gl_reference_vs_retry": difference(gl_imgs["reference"], gl_imgs["retry"]),
    }
    for comp_name, metric in comparisons.items():
        require(metric["maxChannel"] <= MAX_CHANNEL and metric["pixels"] <= MAX_PIXELS,
                f"pixel diff exceeded threshold for {comp_name}: {metric}")

    probes = {
        "webgl2_reference": verify_pixel_probes(gl_imgs["reference"], "gl-reference"),
        "webgl2_retry": verify_pixel_probes(gl_imgs["retry"], "gl-retry"),
    }
    require(probes["webgl2_reference"] == probes["webgl2_retry"],
            "pixel probe parity mismatch across WebGL2 reference/retry")

    report = dict(
        run=str(runner.run),
        versions=versions,
        binaries=binaries,
        shaders=shaders,
        webgl2=dict(summary=gl_summary, negatives=gl_negatives, g08=gl_g08,
                    renderer=gl_result["renderer"], version=gl_result["version"],
                    drawSummary=gl_result["drawSummary"]),
        comparisons=comparisons,
        probes=probes["webgl2_reference"],
        result="PASS",
    )
    save_json(runner.run / "report.json", report)
    print("WIRE-03 PASS:", strict_json_dumps(comparisons), flush=True)


if __name__ == "__main__":
    main()
