"""Isolated P19 Stateful GPU Compute Particles verification runner (V01, V07, ADR-0012)."""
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMPUTE_DIR = ROOT / "engine/vfx/compute"
SHADER_SRC = COMPUTE_DIR / "shaders/particle_compute_kernels.slang"
SHADER_FRAG = COMPUTE_DIR / "shaders/compute_shader_fragment.json"

FORBIDDEN_STL_RE = re.compile(
    r"#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|forward_list|queue|stack|array|memory|functional|algorithm|iterator|"
    r"iostream|sstream|fstream|optional|variant|tuple|span)\s*>",
    re.MULTILINE,
)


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


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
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
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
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


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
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
    env: dict[str, str],
    cwd: Path | None = None,
    timeout: int | float = 300,
) -> subprocess.CompletedProcess[str]:
    valid_timeout = _validate_timeout(timeout)
    _validate_cmd(cmd)
    run_env = dict(env)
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
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def check_adr0012_zero_stl() -> list[str]:
    violations: list[str] = []
    extra_files = [
        ROOT / "engine/runtime_2d/vfx_canvas_output.hpp",
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
    ]
    files: list[Path] = []
    for base in (COMPUTE_DIR, HERE):
        for p in sorted(base.rglob("*")):
            if p.suffix in (".hpp", ".cpp", ".h"):
                files.append(p)
    files.extend(p for p in extra_files if p.is_file())
    for p in sorted(files, key=lambda item: item.relative_to(ROOT).as_posix()):
        text = p.read_text(encoding="utf-8")
        for m in FORBIDDEN_STL_RE.finditer(text):
            violations.append(f"{p.relative_to(ROOT).as_posix()}:{m.group(0)}")
    return sorted(violations)


def validate_shader_fragment() -> dict:
    data = strict_json_loads(SHADER_FRAG.read_text(encoding="utf-8"))
    if data.get("schemaVersion") != 3:
        raise RuntimeError("compute_shader_fragment.json schemaVersion must be 3")
    if "web/WebGL2" not in data.get("excludedProfiles", []) or "android/GLES3" not in data.get("excludedProfiles", []):
        raise RuntimeError("compute_shader_fragment.json must exclude web/WebGL2 and android/GLES3")
    ref = data.get("referenceCapacity128Bytes", {})
    if ref.get("baseUnaligned") != 7744 or ref.get("baseAligned256") != 7936:
        raise RuntimeError("referenceCapacity128Bytes base mismatch")
    if ref.get("custom12Unaligned") != 11840 or ref.get("custom12Aligned256") != 12032:
        raise RuntimeError("referenceCapacity128Bytes custom12 mismatch")
    return {
        "computeStageCount": len(data.get("computeStages", [])),
        "computeUseCount": len(data.get("computeUses", [])),
        "fragmentSha256": sha256_file(SHADER_FRAG),
        "shaderSourceSha256": sha256_file(SHADER_SRC),
    }


def run_msvc_build(out_dir: Path, timeout: int | float = 600) -> dict:
    vcvars = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
    if not vcvars.is_file():
        return {"status": "SKIPPED", "reason": "vcvars64.bat not found"}

    build_dir = out_dir / "msvc-build"
    cmd_file = out_dir / "run_msvc.cmd"
    cmd_file.write_text(
        "@echo off\r\n"
        f'call "{vcvars}" >nul\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'cmake -S "{HERE}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'cmake --build "{build_dir}" --target nova_p19_vfx_compute_tests nova_p19_integration_tests\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'"{build_dir}\\nova_p19_vfx_compute_tests.exe"\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'"{build_dir}\\nova_p19_integration_tests.exe"\r\n',
        encoding="ascii",
    )
    run_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(out_dir), TMP=str(out_dir))
    proc = _run_checked(["cmd.exe", "/c", str(cmd_file)], env=run_env, cwd=out_dir, timeout=timeout)
    if proc.returncode != 0:
        raise RuntimeError(f"MSVC build/test failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    return {"status": "PASS", "stdout": proc.stdout.strip()}


COMPUTE_SHADER_ENTRIES = [
    "cs_age_and_mark",
    "cs_prefix_scan_local",
    "cs_prefix_add_back",
    "cs_stable_compact",
    "cs_normal_emit",
    "cs_write_indirect_args",
    "cs_write_drain_summary",
]


def _resolve_slang_tools() -> tuple[Path | None, Path | None]:
    slangc_candidates = [
        Path(os.environ["NOVA_SLANG"]) if os.environ.get("NOVA_SLANG") else None,
        Path(os.environ["SLANGC"]) if os.environ.get("SLANGC") else None,
        Path(r"C:\nv41slang\bin\slangc.exe"),
        Path(shutil.which("slangc")) if shutil.which("slangc") else None,
    ]
    spirv_val_candidates = [
        Path(os.environ["NOVA_SPIRV_VAL"]) if os.environ.get("NOVA_SPIRV_VAL") else None,
        Path(r"C:\nv41slang\vk\Bin\spirv-val.exe"),
        Path(r"C:\nv41slang\bin\spirv-val.exe"),
        Path(shutil.which("spirv-val")) if shutil.which("spirv-val") else None,
    ]
    slangc = next((p for p in slangc_candidates if p is not None and p.is_file()), None)
    spirv_val = next((p for p in spirv_val_candidates if p is not None and p.is_file()), None)
    return slangc, spirv_val


def run_slang_check(out_dir: Path, timeout: int | float = 120) -> dict:
    dxc_exe = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
    slang_out = out_dir / "slang-spv"
    dxil_out = out_dir / "dxil-cs60"
    slang_out.mkdir(parents=True, exist_ok=True)
    dxil_out.mkdir(parents=True, exist_ok=True)

    slangc, spirv_val = _resolve_slang_tools()
    if slangc is None or spirv_val is None:
        return {"status": "SKIPPED", "reason": "slangc or spirv-val not found"}

    run_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(out_dir), TMP=str(out_dir))

    # 1. Compile to SPIR-V and validate against Vulkan 1.1 target environment.
    spv_info: dict[str, dict[str, object]] = {}
    for ep in COMPUTE_SHADER_ENTRIES:
        spv_path = slang_out / f"{ep}.spv"
        proc_spv = _run_checked(
            [str(slangc), str(SHADER_SRC), "-target", "spirv", "-profile", "sm_6_0", "-stage", "compute", "-entry", ep, "-o", str(spv_path)],
            env=run_env,
            cwd=out_dir,
            timeout=timeout,
        )
        if proc_spv.returncode != 0:
            raise RuntimeError(f"Slang SPIR-V compile failed for {ep} (rc={proc_spv.returncode}):\n{proc_spv.stdout}\n{proc_spv.stderr}")
        proc_val = _run_checked(
            [str(spirv_val), "--target-env", "vulkan1.1", str(spv_path)],
            env=run_env,
            cwd=out_dir,
            timeout=timeout,
        )
        if proc_val.returncode != 0:
            raise RuntimeError(f"spirv-val failed for {ep} (rc={proc_val.returncode}):\n{proc_val.stdout}\n{proc_val.stderr}")
        spv_info[ep] = {"bytes": spv_path.stat().st_size, "sha256": sha256_file(spv_path)}

    # 2. Emit HLSL via Slang and compile to DXIL cs_6_0 via Windows SDK dxc.exe.
    dxil_result: dict = {"status": "SKIPPED", "reason": "dxc.exe not found"}
    if dxc_exe.is_file():
        dxil_entries: dict[str, dict[str, object]] = {}
        for ep in COMPUTE_SHADER_ENTRIES:
            hlsl_path = dxil_out / f"{ep}.hlsl"
            dxil_path = dxil_out / f"{ep}.dxil"
            proc_hlsl = _run_checked(
                [str(slangc), str(SHADER_SRC), "-target", "hlsl", "-profile", "cs_6_0", "-stage", "compute", "-entry", ep, "-o", str(hlsl_path)],
                env=run_env,
                cwd=out_dir,
                timeout=timeout,
            )
            if proc_hlsl.returncode != 0:
                raise RuntimeError(f"Slang HLSL emit failed for {ep} (rc={proc_hlsl.returncode}):\n{proc_hlsl.stdout}\n{proc_hlsl.stderr}")
            proc_dxil = _run_checked(
                [str(dxc_exe), "-T", "cs_6_0", "-E", ep, "-Fo", str(dxil_path), str(hlsl_path)],
                env=run_env,
                cwd=out_dir,
                timeout=timeout,
            )
            if proc_dxil.returncode != 0:
                raise RuntimeError(
                    f"Slang+DXC DXIL cs_6_0 failed for {ep} (rc={proc_dxil.returncode}):\n{proc_dxil.stdout}\n{proc_dxil.stderr}"
                )
            blob = dxil_path.read_bytes()
            if len(blob) < 32 or blob[:4] != b"DXBC":
                raise RuntimeError(f"Invalid DXIL container magic for {ep}")
            dxil_entries[ep] = {"bytes": len(blob), "sha256": hashlib.sha256(blob).hexdigest()}
        dxil_result = {"dxc": str(dxc_exe), "entries": dict(sorted(dxil_entries.items())), "profile": "cs_6_0", "status": "PASS"}

    return {
        "dxilCs60": dxil_result,
        "spirvVulkan11": dict(sorted(spv_info.items())),
        "status": "PASS" if dxil_result.get("status") in ("PASS", "SKIPPED") else "FAIL",
        "validatedEntries": sorted(COMPUTE_SHADER_ENTRIES),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P19 Stateful GPU Compute Particles")
    parser.add_argument("--output", required=True, help="Out-of-tree output directory")
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)

    stl_violations = check_adr0012_zero_stl()
    if stl_violations:
        raise RuntimeError(f"ADR-0012 STL violations found: {stl_violations}")

    frag_info = validate_shader_fragment()
    msvc_info = run_msvc_build(out_dir)
    slang_info = run_slang_check(out_dir)

    report = {
        "adr0012ZeroStlViolations": stl_violations,
        "msvcNativeTests": msvc_info,
        "package": "P19",
        "shaderFragment": frag_info,
        "slangSpirvValidation": slang_info,
        "status": "PASS" if msvc_info.get("status") == "PASS" else "FAIL",
    }
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    report_path = out_dir / "p19_verify_report.json"
    report_path.write_text(report_text, encoding="utf-8")
    print(report_text, end="")
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
