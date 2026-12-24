"""Parameterized subprocess execution, link/import auditing, and PNG structural validation."""
from __future__ import annotations

import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import sys
from typing import Any
import zlib

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

_REPO_ROOT = Path(__file__).resolve().parents[3]
_GIT_ROOT = _REPO_ROOT.parent if (_REPO_ROOT.parent / ".git").exists() else _REPO_ROOT

sys.path.insert(0, str(_REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)

DEFAULT_TOOL_DIRS = (
    "F:/emsdk/upstream/emscripten",
    "F:/emsdk/upstream/bin",
    "F:/ninja-win",
)

FORBIDDEN_LINK_MAP_RE = re.compile(
    r"libnova_(?:rhi|renderer_2d|render_core|ui|platform_core)\.a\(|"
    r"\b(?:vulkan-1|opengl32|d3d11|d3d12|dxgi|gdi32|user32|glfw3?|SDL2|shell32|comdlg32)\b",
    re.IGNORECASE,
)

ALLOWED_NATIVE_DLLS = frozenset({"kernel32.dll", "msvcrt.dll"})

ALLOWED_WASM_IMPORTS = frozenset({
    "abort",
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
})

ALLOWED_WASM_MODULES = frozenset({"env", "wasi_snapshot_preview1"})


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"invalid non-standard JSON constant {token!r}")


def loads_strict_json(text: str) -> Any:
    """Parse strict RFC-8259 JSON, rejecting NaN/Infinity/-Infinity."""
    return json.loads(text, parse_constant=_reject_json_constant)


def dumps_strict_json(data: Any, *, indent: int | None = 2, sort_keys: bool = True) -> str:
    """Serialize strict RFC-8259 JSON, rejecting NaN/Infinity/-Infinity."""
    return json.dumps(data, indent=indent, sort_keys=sort_keys, allow_nan=False)


def _strip_win_extended(path: Path) -> Path:
    if os.name != "nt":
        return path
    raw = str(path)
    if raw.startswith("\\\\?\\UNC\\"):
        return Path("\\\\" + raw[8:])
    if raw.startswith("\\\\?\\"):
        return Path(raw[4:])
    return path


def _validate_path_no_nul(path: Path | str, label: str = "path") -> Path:
    text = os.fspath(path)
    if not isinstance(text, str) or not text.strip() or "\x00" in text:
        raise ValueError(f"{label} must be a non-empty path without NUL bytes")
    return Path(text)


def _is_reparse_or_symlink(path: Path) -> bool:
    try:
        info = path.lstat()
    except OSError:
        return False
    if stat.S_ISLNK(info.st_mode):
        return True
    file_attr_reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(info, "st_file_attributes", 0) & file_attr_reparse)


def ensure_outside_repo(path: Path, label: str = "output path") -> Path:
    """Resolve path and verify bidirectional non-overlap with the repository and git root."""
    checked = _validate_path_no_nul(path, label)
    if _is_reparse_or_symlink(checked):
        raise ValueError(f"{label} must not be a symlink or reparse point: {checked}")
    resolved = checked.resolve()
    cmp_path = _strip_win_extended(resolved)
    for root in (_strip_win_extended(_REPO_ROOT), _strip_win_extended(_GIT_ROOT)):
        if cmp_path.is_relative_to(root) or root.is_relative_to(cmp_path):
            raise ValueError(f"{label} must be outside repository: {resolved}")
    return resolved


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"timeout must be a positive finite number, got {timeout!r}")
    return timeout


def build_toolchain_env(temp_dir: Path, extra_paths: tuple[str, ...] = DEFAULT_TOOL_DIRS) -> dict[str, str]:
    """Construct a clean environment with Emscripten/Ninja on PATH and temp isolated out-of-repo."""
    resolved_temp = ensure_outside_repo(temp_dir, "temp_dir")
    env = dict(os.environ)
    tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    parts: list[str] = []
    if tc_root_raw:
        tc_root = Path(tc_root_raw)
        for cand in (
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "ninja-win",
            tc_root,
        ):
            if cand.is_dir():
                parts.append(str(cand))
        em_cfg = tc_root / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not env.get("EM_CONFIG"):
            env["EM_CONFIG"] = str(em_cfg)
    if not parts:
        parts = [p for p in extra_paths if Path(p).is_dir()]
    existing = env.get("PATH", "")
    if parts:
        env["PATH"] = os.pathsep.join([*parts, existing]) if existing else os.pathsep.join(parts)
    temp_str = str(resolved_temp)
    env["TEMP"] = temp_str
    env["TMP"] = temp_str
    env["TMPDIR"] = temp_str
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def resolve_executable(tool: str, env: dict[str, str]) -> list[str]:
    """Resolve executable path without shell expansion; wrap .bat/.cmd via cmd /c."""
    found = shutil.which(tool, path=env.get("PATH")) or tool
    if os.name == "nt" and found.lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", found]
    return [found]


def run_argv(
    argv: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
    timeout: int = 300,
) -> tuple[int, str, str]:
    """Execute a command strictly with parameterized argv (shell=False)."""
    if not argv:
        raise ValueError("argv must be non-empty")
    validated_timeout = _validate_timeout(timeout)
    validated_cwd = _validate_path_no_nul(cwd, "cwd")
    str_argv = [str(a) for a in argv]
    if any("\x00" in a for a in str_argv):
        raise ValueError("argv must not contain NUL bytes")
    cmd = [*resolve_executable(str_argv[0], env), *str_argv[1:]]
    completed = subprocess.run(
        cmd,
        cwd=str(validated_cwd),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=validated_timeout,
        check=False,
    )
    stdout = completed.stdout.decode("utf-8", errors="replace").replace("\r\n", "\n")
    stderr = completed.stderr.decode("utf-8", errors="replace").replace("\r\n", "\n")
    return completed.returncode, stdout, stderr


def invoke_qa_runner(
    runner_path: Path,
    args: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
    timeout: int = 120,
) -> tuple[int, dict[str, Any], str]:
    """Invoke Emscripten/Node (.js) or headless executable nova_qa_runner and parse its JSON stdout."""
    validated_timeout = _validate_timeout(timeout)
    path = _validate_path_no_nul(runner_path, "runner_path").resolve()
    if path.suffix.lower() == ".js":
        argv = ["node", str(path), *args]
    else:
        argv = [str(path), *args]
    rc, stdout, stderr = run_argv(argv, cwd=cwd, env=env, timeout=validated_timeout)
    lines = [line.strip() for line in stdout.splitlines() if line.strip()]
    if not lines:
        return rc, {}, stderr or stdout
    try:
        payload = loads_strict_json(lines[-1])
    except (json.JSONDecodeError, ValueError) as exc:
        return rc, {"parseError": str(exc), "rawStdout": stdout[-2000:]}, stderr
    return rc, payload, stderr


def audit_link_map(map_path: Path) -> dict[str, Any]:
    """Verify a linker .map file contains ZERO graphics, RHI GPU, window, or UI libraries."""
    checked_map = _validate_path_no_nul(map_path, "map_path")
    text = checked_map.read_text(encoding="utf-8", errors="replace")
    nova_libs = sorted(set(re.findall(r"libnova_[A-Za-z0-9_]+\.a\(", text)))
    forbidden_matches = sorted(set(FORBIDDEN_LINK_MAP_RE.findall(wasm_link_names(text))))
    return {
        "ok": len(forbidden_matches) == 0,
        "mapPath": str(checked_map),
        "novaLibs": [lib[:-1] for lib in nova_libs],
        "forbiddenMatches": forbidden_matches,
    }


def audit_native_pe_imports(exe_path: Path, *, cwd: Path, env: dict[str, str]) -> dict[str, Any]:
    """Retired under ADR-0021: Native Windows PE runner imports audit is no longer supported."""
    _ = (exe_path, cwd, env)
    return {
        "ok": False,
        "dlls": [],
        "code": "retired_target_adr0021",
        "error": "Native Windows PE audit retired under ADR-0021; use audit_wasm_imports for WASM runners.",
    }


def audit_wasm_imports(wasm_path: Path, *, cwd: Path, env: dict[str, str]) -> dict[str, Any]:
    """Verify WebAssembly module imports stay strictly inside minimal WASI/Emscripten headless allowlist."""
    checked_wasm = _validate_path_no_nul(wasm_path, "wasm_path")
    js = (
        "const fs=require('fs');"
        "const m=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)));"
    )
    rc, stdout, stderr = run_argv(["node", "-e", js, str(checked_wasm)], cwd=cwd, env=env, timeout=60)
    if rc != 0:
        return {"ok": False, "imports": [], "error": stderr or stdout}
    try:
        imports = loads_strict_json(stdout)
    except (json.JSONDecodeError, ValueError) as exc:
        return {"ok": False, "imports": [], "error": f"invalid wasm imports json: {exc}"}
    if not isinstance(imports, list):
        return {"ok": False, "imports": [], "error": "wasm imports payload must be a list"}
    names = sorted(set(item.get("name", "") for item in imports))
    modules = sorted(set(item.get("module", "") for item in imports))
    bad_names = [n for n in names if n not in ALLOWED_WASM_IMPORTS]
    bad_modules = [m for m in modules if m not in ALLOWED_WASM_MODULES]
    return {
        "ok": (not bad_names and not bad_modules),
        "modules": modules,
        "names": names,
        "unexpectedNames": bad_names,
        "unexpectedModules": bad_modules,
    }


MAX_PNG_DIMENSION = 8192


def validate_png_bytes(data: bytes) -> dict[str, Any]:
    """Structurally decode and validate a real RGBA8 PNG (signature, CRCs, IHDR, zlib IDAT, IEND)."""
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("invalid PNG signature")
    pos = 8
    width = height = bit_depth = color_type = 0
    idat_chunks: list[bytes] = []
    saw_ihdr = False
    saw_iend = False
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        ctype = data[pos + 4 : pos + 8]
        payload_start = pos + 8
        payload_end = payload_start + length
        crc_end = payload_end + 4
        if crc_end > len(data):
            raise ValueError("truncated PNG chunk")
        payload = data[payload_start:payload_end]
        expected_crc = struct.unpack(">I", data[payload_end:crc_end])[0]
        actual_crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            raise ValueError(f"CRC mismatch in PNG chunk {ctype!r}")
        if ctype == b"IHDR":
            if saw_ihdr:
                raise ValueError("duplicate IHDR chunk")
            if length != 13:
                raise ValueError("invalid IHDR length")
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", payload)
            if comp != 0 or filt != 0 or interlace != 0:
                raise ValueError("unsupported PNG compression/filter/interlace")
            saw_ihdr = True
        elif ctype == b"IDAT":
            idat_chunks.append(payload)
        elif ctype == b"IEND":
            saw_iend = True
            pos = crc_end
            break
        pos = crc_end

    if not saw_ihdr or not saw_iend or not idat_chunks:
        raise ValueError("missing required PNG chunks (IHDR/IDAT/IEND)")
    if pos != len(data):
        raise ValueError("trailing bytes after PNG IEND chunk")
    if (
        width <= 0
        or height <= 0
        or width > MAX_PNG_DIMENSION
        or height > MAX_PNG_DIMENSION
        or bit_depth != 8
        or color_type != 6
    ):
        raise ValueError(f"unexpected PNG format: {width}x{height} depth={bit_depth} color={color_type}")
    expected_raw_len = height * (1 + width * 4)
    inflater = zlib.decompressobj()
    raw = inflater.decompress(b"".join(idat_chunks), expected_raw_len + 1)
    if not inflater.eof or inflater.unused_data or inflater.unconsumed_tail:
        raise ValueError("malformed or oversized PNG zlib stream")
    if len(raw) != expected_raw_len:
        raise ValueError(f"decompressed scanline length {len(raw)} != {expected_raw_len}")
    return {
        "valid": True,
        "width": width,
        "height": height,
        "bitDepth": bit_depth,
        "colorType": color_type,
        "byteSize": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }
