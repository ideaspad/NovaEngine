#!/usr/bin/env python3
"""N02 Windows Direct3D 12 5-Dimension Robustness & Recovery Runner.

Runs out-of-tree under --output:
1. ADR-0012 zero-STL static scan across engine/rendering/rhi/backends/d3d12/ and tests/rhi_d3d12/.
2. Compiles mesh_vs.dxil, mesh_ps.dxil (via Slang -> SPIRV-Cross -> DXC) and compute_cs.dxil (via Slang -> DXC).
3. Configures & builds nova_rhi_d3d12_tests and nova_rhi_d3d12_recovery_tests with MSVC x64 (/W4 /WX /EHs-c- /GR-).
4. Runs BOTH executables on the live GPU with D3D12 Debug Layer + GBV + DRED (ZERO suppression filters):
   - Normal (21+ presents, clear/draw 256/256, compute 64/64)
   - Boundary (0x0 minimize, rapid DPI/resize storm, 12 max in-flight submits, swapchain imageCount limits)
   - Failure (OOB uploads, corrupt DXIL, bad PSOs, injected DXGI_ERROR_DEVICE_REMOVED + DRED breadcrumbs,
              injected DXGI_ERROR_DEVICE_RESET)
   - Recovery (full device/swapchain/PSO rebuild + first valid frame parity, 0 errors/0 warnings/0 live leaks)
   - Real Perf (present latency validation=0 vs validation=1 overhead)
5. Writes strict validated JSON report to <output>/d3d12_hardening_report.json with honest host/adapter reporting.
"""

from __future__ import annotations

import argparse
import ctypes
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import time
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
VCVARS_DEFAULT = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
SLANGC_DEFAULT = Path(r"C:\nv41slang\bin\slangc.exe")
DXC_DEFAULT = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
SPIRV_CROSS_DEFAULT = Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin\spirv-cross.exe")

REPORT_SCHEMA_VERSION = 1
MAX_JOBS = 64

TIMEOUT_GIT_SEC = 15.0
TIMEOUT_VCVARS_SEC = 60.0
TIMEOUT_SHADER_SEC = 120.0
TIMEOUT_CONFIGURE_SEC = 300.0
TIMEOUT_BUILD_SEC = 600.0
TIMEOUT_TEST_RUN_SEC = 180.0

CPP_SOURCE_SUFFIXES = frozenset({".h", ".hh", ".hpp", ".hxx", ".c", ".cc", ".cpp", ".cxx", ".inc", ".inl"})
SOFTWARE_ADAPTER_TOKENS = (
    "microsoft basic render",
    "warp",
    "swiftshader",
    "llvmpipe",
    "software",
)
BATCH_UNSAFE_CHARS_RE = re.compile(r'["&|<>%!^\r\n\x00]')

FORBIDDEN_STL_HEADERS = {
    "algorithm", "any", "array", "bitset", "chrono", "deque", "execution", "expected",
    "filesystem", "flat_map", "flat_set", "format", "forward_list", "fstream", "functional",
    "generator", "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator", "list",
    "map", "mdspan", "memory", "memory_resource", "numeric", "optional", "ostream", "print",
    "queue", "random", "ranges", "ratio", "regex", "scoped_allocator", "set", "span",
    "sstream", "stack", "string", "string_view", "tuple", "typeindex", "unordered_map",
    "unordered_set", "valarray", "variant", "vector",
}
INCLUDE_RE = re.compile(r"^\s*#\s*include\s*<([^>\n]+)>")
STD_SYM_RE = re.compile(r"\bstd\s*::\s*(\w+)")
ALLOWED_STD_SYMS = {
    "move", "forward", "swap", "is_trivially_copyable_v", "is_trivially_destructible_v",
    "is_nothrow_move_constructible_v", "is_copy_constructible_v", "is_move_constructible_v",
    "numeric_limits", "launder", "atomic",
}

ADAPTER_SUMMARY_RE = re.compile(
    r"^adapter=(?P<adapter>.+?)\s+"
    r"tier=(?P<tier>\d+)\s+"
    r"validation=(?P<validation>\d+)\s+"
    r"presents=(?P<presents>\d+)\s+"
    r"resizes=(?P<resizes>\d+)\s+"
    r"dpi=(?P<dpi>\d+)\s+"
    r"waits=(?P<waits>\d+)\s+"
    r"errors=(?P<errors>\d+)\s+"
    r"warnings=(?P<warnings>\d+)\s+"
    r"liveLeaks=(?P<live_leaks>\d+)\s+"
    r"suppressed=(?P<suppressed>\d+)\s+"
    r"allocations=(?P<allocations>\d+)\s+"
    r"heaps=(?P<heaps>\d+)\s+"
    r"cpuBytes=(?P<cpu_bytes>\d+)\b"
)
PERF_OVERHEAD_RE = re.compile(
    r"^PERF_OVERHEAD\s+"
    r"p50_off=(?P<p50_off>-?[0-9]+(?:\.[0-9]+)?)ms\s+"
    r"p50_on=(?P<p50_on>-?[0-9]+(?:\.[0-9]+)?)ms\s+"
    r"delta=(?P<delta>-?[0-9]+(?:\.[0-9]+)?)ms\s+"
    r"ratio=(?P<ratio>-?[0-9]+(?:\.[0-9]+)?)x$"
)
PHASE_TEARDOWN_RE = re.compile(
    r"^(?P<phase>phase[12]_(?:removed|reset)_teardown)\s+"
    r"errors=(?P<errors>\d+)\s+"
    r"warnings=(?P<warnings>\d+)\s+"
    r"liveLeaks=(?P<live_leaks>\d+)\s+"
    r"allocs=(?P<allocs>\d+)\s+"
    r"heaps=(?P<heaps>\d+)\s+"
    r"cpuBytes=(?P<cpu_bytes>\d+)$"
)


@dataclass(frozen=True)
class StepResult:
    returncode: int
    stdout: str
    stderr: str
    timed_out: bool
    timeout_seconds: float
    duration_ms: int
    error: str = ""


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Non-standard JSON constant is forbidden: {token}")


def _unique_object_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"Duplicate JSON object key: {key!r}")
        obj[key] = value
    return obj


def parse_strict_json(raw: str) -> Any:
    """Parse strict RFC 8259 JSON, rejecting NaN/Infinity and duplicate object keys."""
    if not isinstance(raw, str) or not raw.strip():
        raise ValueError("JSON input must be a non-empty string")
    return json.loads(
        raw,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_unique_object_pairs,
    )


def write_json_strict(path: Path, payload: dict[str, Any]) -> None:
    """Atomically write strict RFC 8259 JSON (no NaN/Inf, no duplicate keys)."""
    encoded = json.dumps(payload, indent=2, allow_nan=False) + "\n"
    parse_strict_json(encoded)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    try:
        tmp_path.write_text(encoded, encoding="utf-8", newline="\n")
        os.replace(tmp_path, path)
    except Exception:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass
        raise


def repo_boundary(repo_root: Path = REPO_ROOT) -> Path:
    resolved = repo_root.resolve()
    parent = resolved.parent
    if (parent / ".git").exists():
        return parent
    return resolved


def validate_out_of_tree_dir(raw_path: str | Path, *, label: str, repo_root: Path = REPO_ROOT) -> Path:
    text = str(raw_path).strip()
    if not text or "\x00" in text:
        raise ValueError(f"{label} must be a non-empty path without NUL bytes")
    candidate = Path(text)
    resolved = candidate.resolve()
    if resolved.exists() and not resolved.is_dir():
        raise ValueError(f"{label} exists and is not a directory: {resolved}")
    root_resolved = repo_root.resolve()
    boundary = repo_boundary(root_resolved)
    for guarded in (root_resolved, boundary):
        if resolved.is_relative_to(guarded) or guarded.is_relative_to(resolved):
            raise ValueError(f"{label} must be strictly outside repository boundary ({guarded}): {resolved}")
    return resolved


def validate_jobs(jobs: int) -> int:
    if isinstance(jobs, bool) or not isinstance(jobs, int) or jobs < 1 or jobs > MAX_JOBS:
        raise ValueError(f"--jobs must be an integer in [1, {MAX_JOBS}], got {jobs!r}")
    return jobs


def validate_timeout(timeout: float, *, label: str = "timeout") -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"{label} must be a positive finite number, got {timeout!r}")
    return float(timeout)


def resolve_tool(default_path: Path, exe_name: str, override: str = "") -> Path | None:
    """Resolve an executable file path without falling back to Path('.')."""
    override_clean = override.strip()
    if override_clean:
        if "\x00" in override_clean:
            return None
        cand = Path(override_clean).resolve()
        return cand if cand.is_file() else None
    if default_path.is_file():
        return default_path.resolve()
    found = shutil.which(exe_name)
    if found:
        cand = Path(found).resolve()
        if cand.is_file():
            return cand
    return None


def validate_vcvars_path(vcvars: Path) -> Path:
    resolved = vcvars.resolve()
    if not resolved.is_file():
        raise ValueError(f"vcvars64 script not found: {resolved}")
    if resolved.suffix.lower() not in {".bat", ".cmd"}:
        raise ValueError(f"vcvars64 script must be .bat or .cmd: {resolved}")
    raw = str(resolved)
    if BATCH_UNSAFE_CHARS_RE.search(raw):
        raise ValueError(f"vcvars64 path contains unsafe batch metacharacters: {raw!r}")
    try:
        raw.encode("ascii")
    except UnicodeEncodeError as exc:
        raise ValueError(f"vcvars64 path must be ASCII for cmd.exe batch safety: {raw!r}") from exc
    return resolved


def scan_zero_stl(repo_root: Path = REPO_ROOT) -> tuple[int, list[str]]:
    resolved_root = repo_root.resolve()
    roots = (
        resolved_root / "engine/rendering/rhi/backends/d3d12",
        resolved_root / "tests/rhi_d3d12",
    )
    errs: list[str] = []
    targets: list[Path] = []
    for scan_dir in roots:
        if not scan_dir.is_dir():
            errs.append(f"missing scan directory: {scan_dir}")
            continue
        for candidate in sorted(scan_dir.rglob("*")):
            if candidate.is_file() and candidate.suffix.lower() in CPP_SOURCE_SUFFIXES:
                targets.append(candidate)
    if not targets and not errs:
        errs.append("zero C/C++ source files found for ADR-0012 scan")
        return 0, errs

    for path in targets:
        rel = path.relative_to(resolved_root).as_posix()
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as exc:
            errs.append(f"{rel}: failed to read UTF-8 source ({exc})")
            continue
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_RE.match(line)
            if m and m.group(1).strip() in FORBIDDEN_STL_HEADERS:
                errs.append(f"{rel}:{lineno}: forbidden <{m.group(1).strip()}>")
            for sm in STD_SYM_RE.finditer(line):
                if sm.group(1) not in ALLOWED_STD_SYMS:
                    errs.append(f"{rel}:{lineno}: disallowed std::{sm.group(1)}")
    return len(targets), errs


def default_sdklayers_path() -> Path:
    sysroot = os.environ.get("SystemRoot", r"C:\Windows").strip() or r"C:\Windows"
    return Path(sysroot) / "System32" / "d3d12SDKLayers.dll"


def get_file_version(path: Path) -> str:
    if not path.is_file():
        return "missing"
    if os.name != "nt" or not hasattr(ctypes, "windll"):
        return "unsupported_host"
    try:
        ver = ctypes.windll.version
        ver.GetFileVersionInfoSizeW.argtypes = [ctypes.c_wchar_p, ctypes.c_void_p]
        ver.GetFileVersionInfoSizeW.restype = ctypes.c_uint32
        ver.GetFileVersionInfoW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        ver.GetFileVersionInfoW.restype = ctypes.c_int
        ver.VerQueryValueW.argtypes = [
            ctypes.c_void_p,
            ctypes.c_wchar_p,
            ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_uint),
        ]
        ver.VerQueryValueW.restype = ctypes.c_int

        size = ver.GetFileVersionInfoSizeW(str(path), None)
        if not size:
            return "unknown"
        buf = ctypes.create_string_buffer(size)
        if not ver.GetFileVersionInfoW(str(path), 0, size, buf):
            return "unknown"
        ptr = ctypes.c_void_p()
        length = ctypes.c_uint()
        if not ver.VerQueryValueW(buf, "\\", ctypes.byref(ptr), ctypes.byref(length)):
            return "unknown"
        if not ptr.value or length.value < 16:
            return "unknown"
        # VS_FIXEDFILEINFO: dwFileVersionMS at uint32[2], dwFileVersionLS at uint32[3]
        vals = (ctypes.c_uint32 * 4).from_address(ptr.value)
        ms, ls = vals[2], vals[3]
        return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}.{ls & 0xFFFF}"
    except (AttributeError, OSError, ValueError):
        return "unknown"


def _coerce_text(value: str | bytes | None) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value


def run_step(
    cmd: list[str],
    env: dict[str, str] | None = None,
    cwd: Path | None = None,
    timeout: float = TIMEOUT_TEST_RUN_SEC,
) -> StepResult:
    """Run a parameterized subprocess strictly with shell=False and an explicit timeout."""
    timeout_s = validate_timeout(timeout, label="subprocess timeout")
    if not cmd or any((not isinstance(part, str)) or ("\x00" in part) for part in cmd):
        raise ValueError(f"Invalid command vector: {cmd!r}")
    if not cmd[0].strip():
        raise ValueError("Command executable must be non-empty")

    run_env = dict(os.environ if env is None else env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    started = time.monotonic()
    try:
        completed = subprocess.run(
            cmd,
            env=run_env,
            cwd=str(cwd) if cwd is not None else None,
            shell=False,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_s,
            check=False,
        )
        elapsed_ms = int(round((time.monotonic() - started) * 1000.0))
        return StepResult(
            returncode=completed.returncode,
            stdout=_coerce_text(completed.stdout).replace("\r\n", "\n"),
            stderr=_coerce_text(completed.stderr).replace("\r\n", "\n"),
            timed_out=False,
            timeout_seconds=timeout_s,
            duration_ms=elapsed_ms,
        )
    except subprocess.TimeoutExpired as exc:
        elapsed_ms = int(round((time.monotonic() - started) * 1000.0))
        stderr_text = _coerce_text(exc.stderr).replace("\r\n", "\n")
        note = f"Command timed out after {timeout_s:.1f}s"
        stderr_joined = f"{stderr_text}\n{note}".strip() if stderr_text else note
        return StepResult(
            returncode=124,
            stdout=_coerce_text(exc.stdout).replace("\r\n", "\n"),
            stderr=stderr_joined,
            timed_out=True,
            timeout_seconds=timeout_s,
            duration_ms=elapsed_ms,
            error=note,
        )
    except OSError as exc:
        elapsed_ms = int(round((time.monotonic() - started) * 1000.0))
        return StepResult(
            returncode=127,
            stdout="",
            stderr=str(exc),
            timed_out=False,
            timeout_seconds=timeout_s,
            duration_ms=elapsed_ms,
            error=str(exc),
        )


def capture_vcvars_env(vcvars: Path, scratch: Path, timeout: float = TIMEOUT_VCVARS_SEC) -> dict[str, str]:
    safe_vcvars = validate_vcvars_path(vcvars)
    scratch.mkdir(parents=True, exist_ok=True)
    bat = scratch / f"_vcvars_env_{os.getpid()}.bat"
    try:
        bat.write_text(
            f'@echo off\r\ncall "{safe_vcvars}" >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
            encoding="ascii",
        )
        res = run_step(["cmd.exe", "/d", "/c", str(bat)], cwd=scratch, timeout=timeout)
    finally:
        if bat.exists():
            try:
                bat.unlink()
            except OSError:
                pass
    if res.timed_out or res.returncode != 0:
        raise RuntimeError(
            f"vcvars64 capture failed (exit={res.returncode}, timed_out={res.timed_out}): {res.stderr.strip()}"
        )
    env: dict[str, str] = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k:
                env[k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def compile_shaders(
    dxil_dir: Path,
    slangc: Path,
    spirv_cross: Path,
    dxc: Path,
    *,
    repo_root: Path = REPO_ROOT,
    timeout: float = TIMEOUT_SHADER_SEC,
) -> dict[str, dict[str, object]]:
    dxil_dir.mkdir(parents=True, exist_ok=True)
    mesh_slang = repo_root / "engine/runtime_2d/shaders/mesh2d_vert.slang"
    compute_slang = repo_root / "tools/shader_compiler/fixtures/compute.slang"
    for src in (mesh_slang, compute_slang):
        if not src.is_file():
            raise RuntimeError(f"Missing shader source fixture: {src}")

    artifacts: dict[str, dict[str, object]] = {}
    for stage, entry, prof, stem in (
        ("vertex", "vertexMain", "vs_6_0", "mesh_vs"),
        ("fragment", "fragmentMain", "ps_6_0", "mesh_ps"),
    ):
        spv = dxil_dir / f"{stem}.spv"
        hlsl = dxil_dir / f"{stem}.hlsl"
        dxil = dxil_dir / f"{stem}.dxil"
        for cmd in (
            [str(slangc), str(mesh_slang), "-target", "spirv", "-profile", "glsl_450", "-stage", stage, "-entry", entry, "-o", str(spv)],
            [str(spirv_cross), str(spv), "--hlsl", "--shader-model", "60", "--output", str(hlsl)],
            [str(dxc), "-T", prof, "-E", "main", "-Dpoint=nova_point", str(hlsl), "-Fo", str(dxil)],
        ):
            r = run_step(cmd, cwd=dxil_dir, timeout=timeout)
            if r.timed_out or r.returncode != 0:
                raise RuntimeError(
                    f"Shader compile failed (exit={r.returncode}, timed_out={r.timed_out}): {' '.join(cmd)}\n"
                    f"{r.stdout}\n{r.stderr}"
                )
        raw = dxil.read_bytes()
        if not raw:
            raise RuntimeError(f"Compiled DXIL artifact is empty: {dxil}")
        artifacts[f"{stem}.dxil"] = {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}

    cs_hlsl = dxil_dir / "compute_cs.hlsl"
    cs_dxil = dxil_dir / "compute_cs.dxil"
    for cmd in (
        [str(slangc), str(compute_slang), "-target", "hlsl", "-profile", "cs_6_0", "-entry", "computeMain", "-o", str(cs_hlsl)],
        [str(dxc), "-T", "cs_6_0", "-E", "computeMain", str(cs_hlsl), "-Fo", str(cs_dxil)],
    ):
        r = run_step(cmd, cwd=dxil_dir, timeout=timeout)
        if r.timed_out or r.returncode != 0:
            raise RuntimeError(
                f"Compute shader compile failed (exit={r.returncode}, timed_out={r.timed_out}): {' '.join(cmd)}\n"
                f"{r.stdout}\n{r.stderr}"
            )
    cs_raw = cs_dxil.read_bytes()
    if not cs_raw:
        raise RuntimeError(f"Compiled compute DXIL artifact is empty: {cs_dxil}")
    artifacts["compute_cs.dxil"] = {"bytes": len(cs_raw), "sha256": hashlib.sha256(cs_raw).hexdigest()}
    return artifacts


def is_software_adapter(adapter_name: str) -> bool:
    normalized = adapter_name.strip().lower()
    if not normalized:
        return True
    return any(token in normalized for token in SOFTWARE_ADAPTER_TOKENS)


def parse_d3d12_run_output(lines: list[str]) -> dict[str, Any]:
    summary: dict[str, Any] = {
        "parsed": False,
        "adapter_name": "",
        "binding_tier": None,
        "is_software_adapter": True,
        "validation_enabled": False,
        "presents": 0,
        "resizes": 0,
        "dpi": 0,
        "waits": 0,
        "errors": 0,
        "warnings": 0,
        "live_leaks": 0,
        "suppressed": 0,
        "allocations": 0,
        "heaps": 0,
        "cpu_bytes": 0,
        "perf_overhead": None,
        "recovery_phases": {},
    }
    for raw_line in lines:
        line = raw_line.strip()
        if not line:
            continue
        m_adapter = ADAPTER_SUMMARY_RE.match(line)
        if m_adapter:
            adapter_name = m_adapter.group("adapter").strip()
            summary.update(
                {
                    "parsed": bool(adapter_name),
                    "adapter_name": adapter_name,
                    "binding_tier": int(m_adapter.group("tier")),
                    "is_software_adapter": is_software_adapter(adapter_name),
                    "validation_enabled": int(m_adapter.group("validation")) != 0,
                    "presents": int(m_adapter.group("presents")),
                    "resizes": int(m_adapter.group("resizes")),
                    "dpi": int(m_adapter.group("dpi")),
                    "waits": int(m_adapter.group("waits")),
                    "errors": int(m_adapter.group("errors")),
                    "warnings": int(m_adapter.group("warnings")),
                    "live_leaks": int(m_adapter.group("live_leaks")),
                    "suppressed": int(m_adapter.group("suppressed")),
                    "allocations": int(m_adapter.group("allocations")),
                    "heaps": int(m_adapter.group("heaps")),
                    "cpu_bytes": int(m_adapter.group("cpu_bytes")),
                }
            )
            continue
        m_perf = PERF_OVERHEAD_RE.match(line)
        if m_perf:
            vals = {k: float(m_perf.group(k)) for k in ("p50_off", "p50_on", "delta", "ratio")}
            if all(math.isfinite(v) for v in vals.values()):
                summary["perf_overhead"] = vals
            continue
        m_phase = PHASE_TEARDOWN_RE.match(line)
        if m_phase:
            summary["recovery_phases"][m_phase.group("phase")] = {
                "errors": int(m_phase.group("errors")),
                "warnings": int(m_phase.group("warnings")),
                "live_leaks": int(m_phase.group("live_leaks")),
                "allocs": int(m_phase.group("allocs")),
                "heaps": int(m_phase.group("heaps")),
                "cpu_bytes": int(m_phase.group("cpu_bytes")),
            }
    return summary


def evaluate_run_honesty(
    run_name: str,
    exit_code: int,
    timed_out: bool,
    parsed: dict[str, Any],
    *,
    require_validation: bool = True,
    require_perf: bool = False,
    require_recovery_phases: bool = False,
    allow_warp: bool = False,
) -> tuple[bool, list[str]]:
    reasons: list[str] = []
    if timed_out:
        reasons.append(f"{run_name}: timed out")
    if exit_code != 0:
        reasons.append(f"{run_name}: non-zero exit code {exit_code}")
    if not parsed.get("parsed"):
        reasons.append(f"{run_name}: missing authoritative adapter summary line")
        return False, reasons
    if not parsed.get("adapter_name"):
        reasons.append(f"{run_name}: empty adapter name")
    if parsed.get("is_software_adapter") and not allow_warp:
        reasons.append(
            f"{run_name}: software/WARP adapter ({parsed.get('adapter_name')!r}) is not hardware GPU evidence"
        )
    if require_validation and not parsed.get("validation_enabled"):
        reasons.append(f"{run_name}: D3D12 validation layer was not active")
    if parsed.get("presents", 0) < 20:
        reasons.append(f"{run_name}: insufficient presents ({parsed.get('presents', 0)} < 20)")
    for field in ("errors", "warnings", "live_leaks", "suppressed", "allocations", "heaps", "cpu_bytes"):
        if parsed.get(field, 0) != 0:
            reasons.append(f"{run_name}: non-zero {field}={parsed.get(field)}")
    if require_perf and parsed.get("perf_overhead") is None:
        reasons.append(f"{run_name}: missing PERF_OVERHEAD telemetry")
    if require_recovery_phases:
        phases = parsed.get("recovery_phases", {})
        for expected_phase in ("phase1_removed_teardown", "phase2_reset_teardown"):
            info = phases.get(expected_phase)
            if not isinstance(info, dict):
                reasons.append(f"{run_name}: missing {expected_phase} summary")
            else:
                for pf in ("errors", "warnings", "live_leaks", "allocs", "heaps", "cpu_bytes"):
                    if info.get(pf, 0) != 0:
                        reasons.append(f"{run_name}: {expected_phase} non-zero {pf}={info.get(pf)}")
    return len(reasons) == 0, reasons


def collect_host_info(repo_root: Path = REPO_ROOT) -> dict[str, Any]:
    git_head = "unknown"
    git_res = run_step(["git", "rev-parse", "--short", "HEAD"], cwd=repo_root, timeout=TIMEOUT_GIT_SEC)
    if not git_res.timed_out and git_res.returncode == 0 and git_res.stdout.strip():
        git_head = git_res.stdout.strip().splitlines()[0]
    return {
        "platform": sys.platform,
        "system": platform.system(),
        "release": platform.release(),
        "version": platform.version(),
        "machine": platform.machine(),
        "python_version": platform.python_version(),
        "cpu_count": os.cpu_count() or 0,
        "git_head": git_head,
        "timestamp_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


def build_report(
    *,
    passed: bool,
    execution_status: str,
    host: dict[str, Any],
    stl_checked_files: int,
    stl_violations: list[str],
    sdklayers_path: Path,
    sdklayers_version: str,
    dxil_shaders: dict[str, dict[str, object]],
    runs: list[dict[str, Any]],
    failures: list[str],
    allow_warp: bool,
) -> dict[str, Any]:
    adapters_seen: list[str] = []
    tiers_seen: list[int] = []
    any_software = False
    all_parsed = bool(runs)
    for run in runs:
        parsed = run.get("parsed", {})
        if not parsed.get("parsed"):
            all_parsed = False
            continue
        name = str(parsed.get("adapter_name", "")).strip()
        if name and name not in adapters_seen:
            adapters_seen.append(name)
        tier = parsed.get("binding_tier")
        if isinstance(tier, int) and tier not in tiers_seen:
            tiers_seen.append(tier)
        if parsed.get("is_software_adapter"):
            any_software = True

    adapter_report = {
        "reported": all_parsed and bool(adapters_seen),
        "primary_name": adapters_seen[0] if adapters_seen else "unknown",
        "names_observed": adapters_seen,
        "binding_tiers_observed": tiers_seen,
        "is_software_warp": any_software if adapters_seen else None,
        "hardware_gpu_verified": bool(passed and all_parsed and adapters_seen and not any_software),
        "allow_warp": bool(allow_warp),
    }

    return {
        "schema_version": REPORT_SCHEMA_VERSION,
        "passed": bool(passed),
        "execution_status": execution_status,
        "host": host,
        "adapter": adapter_report,
        "stl_checked_files": int(stl_checked_files),
        "stl_violations": len(stl_violations),
        "stl_violation_details": list(stl_violations),
        "sdklayers_path": str(sdklayers_path),
        "sdklayers_version": sdklayers_version,
        "suppression_filters": 0,
        "dxil_shaders": dxil_shaders,
        "runs": runs,
        "failures": list(failures),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="N02 Windows D3D12 5-Dimension Robustness & Recovery Runner")
    parser.add_argument("--output", required=True, help="Out-of-tree output directory")
    parser.add_argument("--build-dir", default="", help="Optional existing out-of-tree CMake build dir to reuse")
    parser.add_argument("--jobs", type=int, default=4, help=f"Parallel build jobs (1..{MAX_JOBS})")
    parser.add_argument("--timeout-scale", type=float, default=1.0, help="Positive multiplier for subprocess timeouts")
    parser.add_argument("--allow-warp", action="store_true", help="Allow software/WARP adapter (reported honestly)")
    parser.add_argument("--vcvars", default="", help="Optional override path to vcvars64.bat")
    parser.add_argument("--slangc", default="", help="Optional override path to slangc.exe")
    parser.add_argument("--spirv-cross", default="", help="Optional override path to spirv-cross.exe")
    parser.add_argument("--dxc", default="", help="Optional override path to dxc.exe")
    args = parser.parse_args(argv)

    try:
        out_dir = validate_out_of_tree_dir(args.output, label="--output")
        build_dir = (
            validate_out_of_tree_dir(args.build_dir, label="--build-dir")
            if args.build_dir.strip()
            else (out_dir / "build")
        )
        jobs = validate_jobs(args.jobs)
        timeout_scale = validate_timeout(args.timeout_scale, label="--timeout-scale")
    except ValueError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 2

    out_dir.mkdir(parents=True, exist_ok=True)
    report_path = out_dir / "d3d12_hardening_report.json"
    host_info = collect_host_info(REPO_ROOT)
    sdklayers = default_sdklayers_path()
    sdklayers_ver = get_file_version(sdklayers)
    file_count = 0
    stl_errs: list[str] = []
    shaders: dict[str, dict[str, object]] = {}
    runs: list[dict[str, Any]] = []
    failures: list[str] = []

    def fail_with_report(message: str, exit_code: int, status: str = "failed") -> int:
        failures.append(message)
        print(f"FAIL {message}", file=sys.stderr)
        report = build_report(
            passed=False,
            execution_status=status,
            host=host_info,
            stl_checked_files=file_count,
            stl_violations=stl_errs,
            sdklayers_path=sdklayers,
            sdklayers_version=sdklayers_ver,
            dxil_shaders=shaders,
            runs=runs,
            failures=failures,
            allow_warp=args.allow_warp,
        )
        write_json_strict(report_path, report)
        return exit_code

    file_count, stl_errs = scan_zero_stl(REPO_ROOT)
    if stl_errs:
        for e in stl_errs:
            print(f"STL VIOLATION: {e}", file=sys.stderr)
        return fail_with_report(f"ADR-0012 zero-STL scan failed ({len(stl_errs)} violation(s))", 1, "stl_scan_failed")
    print(f"PASS ADR-0012 zero-STL scan ({file_count} files)")

    if os.name != "nt":
        return fail_with_report(
            f"Direct3D 12 live runner requires Windows host (current platform={sys.platform})",
            1,
            "unsupported_host",
        )

    if not sdklayers.is_file():
        return fail_with_report(f"missing {sdklayers}", 1, "preflight_failed")
    print(f"PASS d3d12SDKLayers.dll present: {sdklayers} version={sdklayers_ver}")

    slangc = resolve_tool(SLANGC_DEFAULT, "slangc", args.slangc)
    spirv_cross = resolve_tool(SPIRV_CROSS_DEFAULT, "spirv-cross", args.spirv_cross)
    dxc = resolve_tool(DXC_DEFAULT, "dxc", args.dxc)
    vcvars = resolve_tool(VCVARS_DEFAULT, "vcvars64.bat", args.vcvars)
    for label, resolved in (
        ("slangc", slangc),
        ("spirv-cross", spirv_cross),
        ("dxc", dxc),
        ("vcvars64.bat", vcvars),
    ):
        if resolved is None:
            return fail_with_report(f"missing required tool: {label}", 1, "preflight_failed")

    assert slangc is not None and spirv_cross is not None and dxc is not None and vcvars is not None
    try:
        validate_vcvars_path(vcvars)
    except ValueError as exc:
        return fail_with_report(str(exc), 2, "preflight_failed")

    dxil_dir = out_dir / "dxil"
    try:
        shaders = compile_shaders(
            dxil_dir,
            slangc,
            spirv_cross,
            dxc,
            repo_root=REPO_ROOT,
            timeout=TIMEOUT_SHADER_SEC * timeout_scale,
        )
    except RuntimeError as exc:
        return fail_with_report(str(exc), 1, "shader_compile_failed")
    print(f"PASS compiled {len(shaders)} DXIL shaders")

    try:
        env = capture_vcvars_env(vcvars, out_dir, timeout=TIMEOUT_VCVARS_SEC * timeout_scale)
    except RuntimeError as exc:
        return fail_with_report(str(exc), 1, "vcvars_failed")

    if not (build_dir / "build.ninja").is_file():
        cfg = run_step(
            [
                "cmake", "-S", str(REPO_ROOT), "-B", str(build_dir), "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
                "-DNOVA_TARGET=windows", "-DNOVA_BACKEND=D3D12",
                "-DNOVA_BUILD_RHI_BACKENDS=ON", "-DNOVA_BUILD_D3D12_TESTS=ON",
                "-DBUILD_TESTING=OFF",
            ],
            env=env,
            cwd=out_dir,
            timeout=TIMEOUT_CONFIGURE_SEC * timeout_scale,
        )
        if cfg.timed_out or cfg.returncode != 0:
            if cfg.stdout:
                print(cfg.stdout)
            if cfg.stderr:
                print(cfg.stderr, file=sys.stderr)
            return fail_with_report(
                f"CMake configure failed (exit={cfg.returncode}, timed_out={cfg.timed_out})",
                cfg.returncode or 1,
                "configure_failed",
            )

    bld = run_step(
        [
            "cmake", "--build", str(build_dir),
            "--target", "nova_rhi_d3d12_tests", "nova_rhi_d3d12_recovery_tests",
            "--parallel", str(jobs),
        ],
        env=env,
        cwd=out_dir,
        timeout=TIMEOUT_BUILD_SEC * timeout_scale,
    )
    if bld.timed_out or bld.returncode != 0:
        if bld.stdout:
            print(bld.stdout)
        if bld.stderr:
            print(bld.stderr, file=sys.stderr)
        return fail_with_report(
            f"CMake build failed (exit={bld.returncode}, timed_out={bld.timed_out})",
            bld.returncode or 1,
            "build_failed",
        )
    print("PASS built nova_rhi_d3d12_tests + nova_rhi_d3d12_recovery_tests (/W4 /WX /EHs-c- /GR-)")

    test_exe = build_dir / "engine/rendering/rhi/backends/d3d12/rhi_d3d12_tests/nova_rhi_d3d12_tests.exe"
    rec_exe = build_dir / "engine/rendering/rhi/backends/d3d12/rhi_d3d12_tests/nova_rhi_d3d12_recovery_tests.exe"
    for label, exe in (("nova_rhi_d3d12_tests.exe", test_exe), ("nova_rhi_d3d12_recovery_tests.exe", rec_exe)):
        if not exe.is_file():
            return fail_with_report(f"built test binary missing: {label} ({exe})", 1, "build_failed")

    vs_dxil = str(dxil_dir / "mesh_vs.dxil")
    ps_dxil = str(dxil_dir / "mesh_ps.dxil")
    cs_dxil = str(dxil_dir / "compute_cs.dxil")

    run_specs = (
        (
            "d3d12_tests_validation_perf",
            [str(test_exe), "--validation", vs_dxil, ps_dxil, "--compute", cs_dxil, "--perf"],
            True,
            False,
        ),
        (
            "d3d12_recovery_validation",
            [str(rec_exe), "--remove-local-device", "--validation", vs_dxil, ps_dxil, "--compute", cs_dxil],
            False,
            True,
        ),
    )

    for name, cmd, require_perf, require_recovery in run_specs:
        r = run_step(cmd, env=env, cwd=out_dir, timeout=TIMEOUT_TEST_RUN_SEC * timeout_scale)
        stdout_lines = r.stdout.splitlines()
        stderr_lines = r.stderr.splitlines()
        parsed = parse_d3d12_run_output(stdout_lines)
        honest_ok, run_reasons = evaluate_run_honesty(
            name,
            r.returncode,
            r.timed_out,
            parsed,
            require_validation=True,
            require_perf=require_perf,
            require_recovery_phases=require_recovery,
            allow_warp=args.allow_warp,
        )
        print(f"=== {name} (exit={r.returncode}, timed_out={r.timed_out}, duration_ms={r.duration_ms}) ===")
        if r.stdout:
            print(r.stdout, end="" if r.stdout.endswith("\n") else "\n")
        if r.stderr:
            print(r.stderr, file=sys.stderr)
        runs.append(
            {
                "name": name,
                "cmd": cmd,
                "exit_code": r.returncode,
                "timed_out": r.timed_out,
                "timeout_seconds": r.timeout_seconds,
                "duration_ms": r.duration_ms,
                "honest_pass": honest_ok,
                "failure_reasons": run_reasons,
                "parsed": parsed,
                "stdout": stdout_lines,
                "stderr": stderr_lines,
            }
        )
        if not honest_ok:
            for reason in run_reasons:
                failures.append(reason)
            status = "timed_out" if r.timed_out else "test_failed"
            report = build_report(
                passed=False,
                execution_status=status,
                host=host_info,
                stl_checked_files=file_count,
                stl_violations=stl_errs,
                sdklayers_path=sdklayers,
                sdklayers_version=sdklayers_ver,
                dxil_shaders=shaders,
                runs=runs,
                failures=failures,
                allow_warp=args.allow_warp,
            )
            write_json_strict(report_path, report)
            return r.returncode if r.returncode != 0 else 1

    any_warp = any(run["parsed"].get("is_software_adapter") for run in runs)
    exec_status = "passed_warp_software_d3d12" if any_warp else "passed_hardware_d3d12"
    report = build_report(
        passed=True,
        execution_status=exec_status,
        host=host_info,
        stl_checked_files=file_count,
        stl_violations=stl_errs,
        sdklayers_path=sdklayers,
        sdklayers_version=sdklayers_ver,
        dxil_shaders=shaders,
        runs=runs,
        failures=failures,
        allow_warp=args.allow_warp,
    )
    write_json_strict(report_path, report)
    print(
        f"PASS N02 D3D12 5-dimension hardening report "
        f"(status={exec_status}, adapter={report['adapter']['primary_name']!r}) -> {report_path}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
