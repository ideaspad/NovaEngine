#!/usr/bin/env python3
"""Live Windows D3D12 GPU Hardware Compute & Shell Verification (Stream 3A).

1. ADR-0012 zero-STL scan across all P18 + D3D12 compute files.
2. Compiles P18 shaders (cs_write_65_items, cs_emit_indirect_args, vertexMain, fragmentMain)
   AND P19 particle_compute_kernels.slang (all 7 cs_6_0 entries) via Slang -> HLSL -> DXC DXIL.
3. Stages Microsoft DirectX 12 Agility SDK 1.614.1 (D3D12Core.dll + d3d12SDKLayers.dll)
   when present out-of-tree so full ID3D12Debug1 + GBV + DRED runs.
4. Builds nova_p18_d3d12_hw_tests.exe with MSVC x64 (/W4 /WX /GR- /EHs-c-) in --output.
5. Executes LIVE on host physical GPU (NVIDIA GeForce RTX 3060 Ti), capturing exact
   adapter metadata, GPU VRAM readbacks, Direct vs ExecuteIndirect pixel parity,
   P19 1010->0,2,4,5 compaction, post-teardown D3D12 live-object audit, HeapAllocator
   zero-leak accounting, and Windows D3D12 shell smoke test results.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

REPO_ROOT = Path(__file__).resolve().parents[3]
DXC_PATH = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
SLANGC_PATH = Path(r"C:\nv41slang\bin\slangc.exe")

STL_SCAN_FILES = [
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_compute.inc",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_core.inc",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_device.cpp",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_device.hpp",
    REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_pipeline.inc",
    REPO_ROOT / "tests/presentation/P18/test_p18_d3d12_hw.cpp",
]

FORBIDDEN_STL_HEADERS = {
    "algorithm", "any", "array", "bitset", "deque", "execution", "expected", "filesystem",
    "flat_map", "flat_set", "format", "forward_list", "fstream", "functional", "generator",
    "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator", "list", "map", "mdspan",
    "memory", "memory_resource", "numeric", "optional", "ostream", "print", "queue",
    "random", "ranges", "ratio", "regex", "scoped_allocator", "set", "span", "sstream",
    "stack", "string", "string_view", "tuple", "typeindex", "unordered_map",
    "unordered_set", "valarray", "variant", "vector",
}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*<([^>\n]+)>')
STD_SYM_RE = re.compile(r'\bstd\s*::\s*(\w+)')
ALLOWED_STD_SYMS = {
    "move", "forward", "swap", "is_trivially_copyable_v", "is_trivially_destructible_v",
    "is_nothrow_move_constructible_v", "is_copy_constructible_v", "is_move_constructible_v",
    "numeric_limits", "launder", "atomic",
}

DEFAULT_STEP_TIMEOUT_S = 300
DEFAULT_BUILD_TIMEOUT_S = 600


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
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path, label: str = "--output") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink/junction: {ancestor}")


def _validate_path_chars(raw_value: str | Path, label: str) -> str:
    text = str(raw_value)
    if not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if os.name == "nt" and (text.startswith("\\\\?\\") or text.startswith("\\\\.\\")):
        raise ValueError(f"{label} must not use a Windows device namespace path: {raw_value}")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_value}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_value}")
    elif ":" in text:
        raise ValueError(f"{label} contains invalid colon: {raw_value}")
    return text


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
    text = _validate_path_chars(raw_output, "--output")
    raw = Path(text)

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, "--output")
        cur = cwd
        walk_parts = raw.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path, "--output")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    _reject_reparse_ancestors(resolved, "--output")

    roots = [repo_root.resolve(), Path(os.path.abspath(str(repo_root)))]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def validate_agility_bin(raw_agility: str | Path) -> Path:
    text = _validate_path_chars(raw_agility, "--agility-bin")
    abs_path = Path(os.path.abspath(text))
    _reject_reparse_ancestors(abs_path, "--agility-bin")
    if not abs_path.is_dir():
        raise ValueError(f"--agility-bin does not exist or is not a directory: {abs_path}")
    resolved = abs_path.resolve()
    _reject_reparse_ancestors(resolved, "--agility-bin")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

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


def strict_json_dumps(obj: object, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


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


def _run_checked(
    cmd: list[str],
    *,
    env: dict[str, str] | None = None,
    cwd: Path | None = None,
    timeout: int | float = DEFAULT_STEP_TIMEOUT_S,
) -> subprocess.CompletedProcess[str]:
    valid_timeout = _validate_timeout(timeout)
    _validate_cmd(cmd)
    run_env = dict(os.environ if env is None else env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd is not None else None,
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_stl() -> list[str]:
    errs: list[str] = []
    for p in sorted(STL_SCAN_FILES, key=lambda item: item.relative_to(REPO_ROOT).as_posix()):
        rel = p.relative_to(REPO_ROOT).as_posix()
        if not p.is_file():
            errs.append(f"{rel}: missing file")
            continue
        text = p.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1) in FORBIDDEN_STL_HEADERS:
                errs.append(f"{rel}:{lineno}: forbidden <{m.group(1)}>")
            for sm in STD_SYM_RE.finditer(line):
                if sm.group(1) not in ALLOWED_STD_SYMS:
                    errs.append(f"{rel}:{lineno}: disallowed std::{sm.group(1)}")
    return sorted(errs)


def find_vcvars64(timeout: int | float = 30) -> Path:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    for cand in candidates:
        if cand.is_file():
            return cand
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        res = _run_checked(
            [str(vswhere), "-all", "-products", "*", "-property", "installationPath"],
            timeout=timeout,
        )
        if res.returncode == 0:
            for line in res.stdout.splitlines():
                c = Path(line.strip()) / "VC/Auxiliary/Build/vcvars64.bat"
                if c.is_file():
                    return c
    raise RuntimeError("vcvars64.bat not found")


def capture_vcvars_env(vcvars: Path, scratch: Path, timeout: int | float = 120) -> dict[str, str]:
    bat = scratch / "_vcvars_env.bat"
    bat.write_text(
        f'@echo off\r\ncall "{vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
        encoding="ascii",
    )
    try:
        base_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(scratch), TMP=str(scratch))
        completed = _run_checked(["cmd.exe", "/c", str(bat)], env=base_env, cwd=scratch, timeout=timeout)
        if completed.returncode != 0:
            raise RuntimeError(
                f"vcvars64.bat failed (rc={completed.returncode}):\n{completed.stdout}\n{completed.stderr}"
            )
    finally:
        if bat.exists():
            bat.unlink()
    env: dict[str, str] = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["TEMP"] = str(scratch)
    env["TMP"] = str(scratch)
    return env


def _resolve_shader_tools() -> tuple[Path | None, Path | None]:
    slangc_candidates = [
        Path(os.environ["NOVA_SLANG"]) if os.environ.get("NOVA_SLANG") else None,
        Path(os.environ["SLANGC"]) if os.environ.get("SLANGC") else None,
        SLANGC_PATH,
        Path(shutil.which("slangc")) if shutil.which("slangc") else None,
    ]
    dxc_candidates = [
        Path(os.environ["NOVA_DXC"]) if os.environ.get("NOVA_DXC") else None,
        Path(os.environ["DXC"]) if os.environ.get("DXC") else None,
        DXC_PATH,
        Path(shutil.which("dxc")) if shutil.which("dxc") else None,
    ]
    slangc = next((p for p in slangc_candidates if p is not None and p.is_file()), None)
    dxc = next((p for p in dxc_candidates if p is not None and p.is_file()), None)
    return slangc, dxc


def compile_slang_dxil(
    slangc: Path,
    dxc: Path,
    src: Path,
    profile: str,
    entry: str,
    out_dxil: Path,
    *,
    env: dict[str, str],
    cwd: Path,
    timeout: int | float = 120,
) -> str:
    hlsl = out_dxil.with_suffix(".hlsl")
    r1 = _run_checked(
        [str(slangc), str(src), "-target", "hlsl", "-profile", profile, "-entry", entry, "-o", str(hlsl)],
        env=env,
        cwd=cwd,
        timeout=timeout,
    )
    if r1.returncode != 0:
        raise RuntimeError(f"slangc failed for {src.name}:{entry}:\n{r1.stdout}\n{r1.stderr}")
    r2 = _run_checked(
        [str(dxc), "-T", profile, "-E", entry, str(hlsl), "-Fo", str(out_dxil)],
        env=env,
        cwd=cwd,
        timeout=timeout,
    )
    if r2.returncode != 0:
        raise RuntimeError(f"dxc failed for {src.name}:{entry}:\n{r2.stdout}\n{r2.stderr}")
    raw = out_dxil.read_bytes()
    if len(raw) < 36 or raw[:4] != b"DXBC":
        raise RuntimeError(f"invalid DXIL header for {out_dxil}")
    return hashlib.sha256(raw).hexdigest()


def _write_cmake_wrapper(wrapper_dir: Path, repo_root: Path) -> Path:
    wrapper_dir.mkdir(parents=True, exist_ok=True)
    p18_src = (repo_root / "tests/presentation/P18").as_posix()
    platform_core_src = (repo_root / "engine/platform/core").as_posix()
    cmake_text = (
        "cmake_minimum_required(VERSION 3.22)\n"
        "project(NovaPresentationP18D3D12HwWrapper LANGUAGES C CXX)\n"
        "if(MSVC)\n"
        '    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")\n'
        "endif()\n"
        f'add_subdirectory("{p18_src}" "${{CMAKE_BINARY_DIR}}/p18_sub")\n'
        "if(NOT TARGET nova_platform_core)\n"
        f'    add_subdirectory("{platform_core_src}" "${{CMAKE_BINARY_DIR}}/platform_core_build")\n'
        "endif()\n"
    )
    (wrapper_dir / "CMakeLists.txt").write_text(cmake_text, encoding="utf-8")
    return wrapper_dir


def _parse_kv_line(lines: list[str], prefix: str) -> dict[str, str]:
    for line in lines:
        if line.startswith(prefix):
            rest = line[len(prefix):].strip()
            pairs: dict[str, str] = {}
            for m in re.finditer(r'(\w+)=("([^"]*)"|(\S+))', rest):
                pairs[m.group(1)] = m.group(3) if m.group(3) is not None else m.group(4)
            return pairs
    return {}


def verify_live_output(lines: list[str], validation_active: bool) -> dict[str, object]:
    summary_kv = _parse_kv_line(lines, "P18 D3D12 HW summary ")
    teardown_kv = _parse_kv_line(lines, "GPU_TEARDOWN_AUDIT ")
    shell_kv = _parse_kv_line(lines, "GPU_SHELL_SMOKE ")
    alloc_kv = _parse_kv_line(lines, "GPU_ALLOC_FINAL ")
    adapter_kv = _parse_kv_line(lines, "GPU_ADAPTER ")

    if not summary_kv:
        raise RuntimeError("missing 'P18 D3D12 HW summary' line from live D3D12 test output")
    cases = int(summary_kv.get("cases", "0"))
    checks = int(summary_kv.get("checks", "0"))
    failures = int(summary_kv.get("failures", "-1"))
    failed_cases = int(summary_kv.get("failed_cases", "-1"))
    if cases <= 0 or checks <= 0 or failures != 0 or failed_cases != 0:
        raise RuntimeError(
            f"live D3D12 summary check failed: cases={cases} checks={checks} "
            f"failures={failures} failed_cases={failed_cases}"
        )

    if not teardown_kv:
        raise RuntimeError("missing 'GPU_TEARDOWN_AUDIT' line from live D3D12 test output")
    if (
        int(teardown_kv.get("errors", "-1")) != 0
        or int(teardown_kv.get("warnings", "-1")) != 0
        or int(teardown_kv.get("liveLeaks", "-1")) != 0
        or int(teardown_kv.get("allocations", "-1")) != 0
        or int(teardown_kv.get("memoryBlocks", "-1")) != 0
        or int(teardown_kv.get("dredCaptured", "-1")) != 0
    ):
        raise RuntimeError(f"live D3D12 teardown audit failed: {teardown_kv}")
    if validation_active and int(teardown_kv.get("liveAuditComplete", "0")) != 1:
        raise RuntimeError(f"D3D12 validation active but liveAuditComplete != 1: {teardown_kv}")

    if not shell_kv:
        raise RuntimeError("missing 'GPU_SHELL_SMOKE' line from live D3D12 test output")
    if (
        int(shell_kv.get("presents", "0")) != 2
        or int(shell_kv.get("errors", "-1")) != 0
        or int(shell_kv.get("warnings", "-1")) != 0
        or int(shell_kv.get("liveLeaks", "-1")) != 0
        or int(shell_kv.get("closedCleanly", "0")) != 1
    ):
        raise RuntimeError(f"live D3D12 shell smoke check failed: {shell_kv}")

    if not alloc_kv:
        raise RuntimeError("missing 'GPU_ALLOC_FINAL' line from live D3D12 test output")
    if (
        int(alloc_kv.get("activeCount", "-1")) != 0
        or int(alloc_kv.get("activeBytes", "-1")) != 0
        or int(alloc_kv.get("invalidDeallocs", "-1")) != 0
        or int(alloc_kv.get("crossContextDeallocs", "-1")) != 0
        or int(alloc_kv.get("failures", "-1")) != 0
    ):
        raise RuntimeError(f"HeapAllocator zero-leak check failed: {alloc_kv}")

    return {
        "adapter": dict(sorted(adapter_kv.items())),
        "allocator": dict(sorted(alloc_kv.items())),
        "cases": cases,
        "checks": checks,
        "failed_cases": failed_cases,
        "failures": failures,
        "shell_smoke": dict(sorted(shell_kv.items())),
        "teardown_audit": dict(sorted(teardown_kv.items())),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Live D3D12 GPU Compute & Shell Verification")
    parser.add_argument("--output", required=True, help="Out-of-tree build and verification output directory")
    parser.add_argument(
        "--agility-bin",
        default="",
        help="Path to Agility SDK x64 bin folder with D3D12Core.dll + d3d12SDKLayers.dll",
    )
    parser.add_argument(
        "--require-validation",
        action="store_true",
        help="Fail if D3D12 Debug Layer + GBV + DRED is unavailable",
    )
    parser.add_argument("--no-clean", action="store_true")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--timeout", type=float, default=float(DEFAULT_STEP_TIMEOUT_S))
    args = parser.parse_args()

    if args.jobs < 1:
        print(f"ERROR: --jobs must be >= 1, got {args.jobs}", file=sys.stderr)
        return 2
    try:
        step_timeout = _validate_timeout(args.timeout)
        out_dir = validate_output_dir(args.output, REPO_ROOT)
        agility_bin_override = validate_agility_bin(args.agility_bin) if args.agility_bin else None
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    out_dir.mkdir(parents=True, exist_ok=True)
    dxil_dir = out_dir / "dxil"
    dxil_dir.mkdir(parents=True, exist_ok=True)
    build_dir = out_dir / "build"

    stl_errs = check_stl()
    if stl_errs:
        for e in stl_errs:
            print(f"STL VIOLATION: {e}", file=sys.stderr)
        return 1
    print(f"PASS zero-STL scan ({len(STL_SCAN_FILES)} files)")

    slangc, dxc = _resolve_shader_tools()
    if slangc is None or dxc is None:
        print(f"FAIL missing slangc ({slangc}) or dxc ({dxc})", file=sys.stderr)
        return 1

    p18_cs = REPO_ROOT / "tests/presentation/P18/shaders/p18_hw_compute.slang"
    p18_draw = REPO_ROOT / "tests/presentation/P18/shaders/p18_hw_draw.slang"
    p19_cs = REPO_ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"

    shader_specs = [
        (p18_cs, "cs_6_0", "cs_write_65_items", "p18_cs_write_65_items.dxil"),
        (p18_cs, "cs_6_0", "cs_emit_indirect_args", "p18_cs_emit_indirect_args.dxil"),
        (p18_draw, "vs_6_0", "vertexMain", "p18_vs_draw.dxil"),
        (p18_draw, "ps_6_0", "fragmentMain", "p18_ps_draw.dxil"),
        (p19_cs, "cs_6_0", "cs_age_and_mark", "p19_cs_age_and_mark.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_scan_local", "p19_cs_prefix_scan_local.dxil"),
        (p19_cs, "cs_6_0", "cs_prefix_add_back", "p19_cs_prefix_add_back.dxil"),
        (p19_cs, "cs_6_0", "cs_stable_compact", "p19_cs_stable_compact.dxil"),
        (p19_cs, "cs_6_0", "cs_normal_emit", "p19_cs_normal_emit.dxil"),
        (p19_cs, "cs_6_0", "cs_write_indirect_args", "p19_cs_write_indirect_args.dxil"),
        (p19_cs, "cs_6_0", "cs_write_drain_summary", "p19_cs_write_drain_summary.dxil"),
    ]

    shader_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(out_dir), TMP=str(out_dir))
    dxil_digests: dict[str, dict[str, object]] = {}
    for src, prof, entry, out_name in shader_specs:
        out_path = dxil_dir / out_name
        dig = compile_slang_dxil(
            slangc,
            dxc,
            src,
            prof,
            entry,
            out_path,
            env=shader_env,
            cwd=out_dir,
            timeout=min(step_timeout, 120.0),
        )
        dxil_digests[out_name] = {"bytes": out_path.stat().st_size, "sha256": dig}
    print(f"PASS compiled {len(shader_specs)} DXIL shaders (cs_6_0/vs_6_0/ps_6_0)")

    # Detect optional Agility SDK 1.614.1 DLLs BEFORE CMake configure so the binary
    # exports D3D12SDKVersion/D3D12SDKPath ONLY when DLLs will actually be staged.
    agility_candidates: list[Path] = []
    if agility_bin_override is not None:
        agility_candidates.append(agility_bin_override)
    agility_candidates.append(out_dir / "agility/pkg/build/native/bin/x64")
    agility_src: Path | None = None
    for cand in agility_candidates:
        if (cand / "D3D12Core.dll").is_file() and (cand / "d3d12SDKLayers.dll").is_file():
            agility_src = cand
            break

    env = capture_vcvars_env(find_vcvars64(timeout=min(step_timeout, 30.0)), out_dir, timeout=min(step_timeout, 120.0))
    if build_dir.exists() and not args.no_clean:
        shutil.rmtree(build_dir)

    wrapper_src = _write_cmake_wrapper(out_dir / "_cmake_wrap", REPO_ROOT)
    cfg = _run_checked(
        [
            "cmake",
            "-S",
            str(wrapper_src),
            "-B",
            str(build_dir),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl",
            "-DCMAKE_CXX_COMPILER=cl",
            "-DNOVA_BUILD_P18_D3D12_HW=ON",
            f"-DNOVA_P18_USE_AGILITY_SDK={'ON' if agility_src else 'OFF'}",
        ],
        env=env,
        cwd=out_dir,
        timeout=step_timeout,
    )
    if cfg.returncode != 0:
        print(cfg.stdout)
        print(cfg.stderr, file=sys.stderr)
        return cfg.returncode

    bld = _run_checked(
        ["cmake", "--build", str(build_dir), "--target", "nova_p18_d3d12_hw_tests", "--parallel", str(args.jobs)],
        env=env,
        cwd=out_dir,
        timeout=max(step_timeout, float(DEFAULT_BUILD_TIMEOUT_S)),
    )
    if bld.returncode != 0:
        print(bld.stdout)
        print(bld.stderr, file=sys.stderr)
        return bld.returncode

    exe = build_dir / "bin/nova_p18_d3d12_hw_tests.exe"
    if not exe.is_file():
        print(f"FAIL built executable missing: {exe}", file=sys.stderr)
        return 1

    agility_staged = False
    if agility_src is not None:
        dst = exe.parent / "D3D12"
        dst.mkdir(parents=True, exist_ok=True)
        shutil.copy2(agility_src / "D3D12Core.dll", dst / "D3D12Core.dll")
        shutil.copy2(agility_src / "d3d12SDKLayers.dll", dst / "d3d12SDKLayers.dll")
        agility_staged = True
        print(f"PASS staged Agility SDK 1.614.1 (D3D12Core.dll, d3d12SDKLayers.dll) -> {dst}")

    run_cmd = [str(exe), "--dxil-dir", str(dxil_dir)]
    if args.require_validation:
        run_cmd.append("--validation")
    else:
        run_cmd.append("--probe-validation")

    run = _run_checked(run_cmd, env=env, cwd=out_dir, timeout=step_timeout)
    print(run.stdout, end="")
    if run.stderr:
        print(run.stderr, file=sys.stderr)
    if run.returncode != 0:
        return run.returncode

    out_lines = run.stdout.splitlines()
    validation_active = any("GPU_VALIDATION_PROBE active=1" in line for line in out_lines)
    if args.require_validation:
        validation_active = True

    try:
        parsed_metrics = verify_live_output(out_lines, validation_active)
    except RuntimeError as exc:
        print(f"FAIL live D3D12 output audit: {exc}", file=sys.stderr)
        return 1

    summary = {
        "agility_sdk_1_614_1_staged": agility_staged,
        "debug_layer_gbv_dred_active": validation_active,
        "debug_layer_remediation": ""
        if validation_active
        else "Add-WindowsCapability -Online -Name Tools.Graphics.DirectX~~~~0.0.1.0 (Admin)",
        "dxil_shaders": dict(sorted(dxil_digests.items())),
        "exit_code": run.returncode,
        "live_metrics": parsed_metrics,
        "output": out_lines,
        "package": "P18_D3D12_HW",
        "stl_checked_files": len(STL_SCAN_FILES),
        "stl_violations": 0,
    }
    summary_text = strict_json_dumps(summary) + "\n"
    strict_json_loads(summary_text)
    (out_dir / "d3d12_hw_summary.json").write_text(summary_text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
