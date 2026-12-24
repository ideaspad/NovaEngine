#!/usr/bin/env python3
"""Out-of-tree verification script for P13 (V10 Camera/Parallax & V13 RenderTexture Pool/Readback).

Builds and runs nova_p13_tests, nova_camera_2d_tests, and nova_camera_2d_purity_probe
strictly out-of-tree under --output (default: %TEMP%/nova-swarm-p13), verifies standalone
header compilation for all P13 headers, and runs scripts/check_docs.py (ADR-0012 STL gate).
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P13_DIR = Path(__file__).resolve().parent
VCVARS64 = Path("D:/UnityBuildTools2022/VC/Auxiliary/Build/vcvars64.bat")
EMSDK_PRIVATE_PS1 = Path("C:/nv41sdk/private.ps1")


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


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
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


def run_cmd(
    name: str,
    cmd: list[str],
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    timeout: int | float = 600,
) -> int:
    valid_timeout = _validate_timeout(timeout)
    _validate_cmd(cmd)
    run_env = dict(os.environ if env is None else env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    print(f"RUN  {name}: {' '.join(str(c) for c in cmd)}")
    proc = subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        text=True,
    )
    if proc.returncode != 0:
        print(f"FAIL {name} (exit {proc.returncode})")
    else:
        print(f"PASS {name} (exit 0)")
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(tempfile.gettempdir()) / "nova-swarm-p13",
    )
    parser.add_argument("--skip-wasm", action="store_true")
    parser.add_argument("--with-scripts-tests", action="store_true")
    args = parser.parse_args()

    try:
        out = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out.mkdir(parents=True, exist_ok=True)
    child_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(out), TMP=str(out))
    failures: list[str] = []

    # 1. Native MSVC x64 build & run + standalone header compile probes
    if VCVARS64.is_file():
        msvc_dir = out / "msvc"
        if msvc_dir.exists():
            if _is_reparse_point(msvc_dir):
                raise RuntimeError(f"Refusing to remove symlink/junction: {msvc_dir}")
            shutil.rmtree(msvc_dir)
        msvc_dir.mkdir(parents=True, exist_ok=True)

        headers_dir = msvc_dir / "header_probes"
        headers_dir.mkdir(parents=True, exist_ok=True)
        headers = [
            ("camera2d_director.hpp", [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/camera/2d"]),
            ("parallax2d.hpp", [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/camera/2d"]),
            ("camera2d.hpp", [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/camera/2d"]),
            ("target_types.hpp", [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/runtime_2d/presentation/targets"]),
            (
                "target_graph_preflight.hpp",
                [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/runtime_2d/presentation/targets"],
            ),
            (
                "render_texture_pool.hpp",
                [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/runtime_2d/presentation/targets"],
            ),
            ("targets.hpp", [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/runtime_2d/presentation/targets"]),
        ]

        bat_lines = [
            "@echo off",
            f'call "{VCVARS64}" >nul',
            "if errorlevel 1 exit /b 1",
            f'cmake -S "{P13_DIR.as_posix()}" -B "{(msvc_dir / "build").as_posix()}" -G Ninja -DCMAKE_BUILD_TYPE=Release',
            "if errorlevel 1 exit /b 1",
            f'cmake --build "{(msvc_dir / "build").as_posix()}" --target nova_p13_tests nova_camera_2d_tests nova_camera_2d_purity_probe',
            "if errorlevel 1 exit /b 1",
            f'"{(msvc_dir / "build/bin/nova_p13_tests.exe").as_posix()}"',
            "if errorlevel 1 exit /b 1",
            f'"{(msvc_dir / "build/bin/nova_camera_2d_tests.exe").as_posix()}"',
            "if errorlevel 1 exit /b 1",
            f'"{(msvc_dir / "build/bin/nova_camera_2d_purity_probe.exe").as_posix()}"',
            "if errorlevel 1 exit /b 1",
        ]
        for idx, (hdr, inc_dirs) in enumerate(headers):
            probe = headers_dir / f"probe_{idx:02d}.cpp"
            probe.write_text(f'#include "{hdr}"\nint main() {{ return 0; }}\n', encoding="utf-8")
            incs = " ".join(f'/I"{d.as_posix()}"' for d in inc_dirs)
            bat_lines.append(
                f'cl /nologo /std:c++20 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /Zs {incs} "{probe.as_posix()}"'
            )
            bat_lines.append("if errorlevel 1 exit /b 1")
        bat_lines.append("exit /b 0")

        bat_path = msvc_dir / "verify_msvc.cmd"
        bat_path.write_text("\r\n".join(bat_lines) + "\r\n", encoding="ascii")
        if run_cmd("msvc_build_test_headers", ["cmd", "/c", str(bat_path)], env=child_env, timeout=600) != 0:
            failures.append("msvc_build_test_headers")
    else:
        failures.append(f"missing MSVC vcvars64.bat at {VCVARS64}")

    # 2. Optional Emscripten WASM build & Node run (when C:\nv41sdk\private.ps1 exists)
    wasm_ran = False
    if not args.skip_wasm and EMSDK_PRIVATE_PS1.is_file():
        wasm_ran = True
        wasm_dir = out / "wasm"
        if wasm_dir.exists():
            if _is_reparse_point(wasm_dir):
                raise RuntimeError(f"Refusing to remove symlink/junction: {wasm_dir}")
            shutil.rmtree(wasm_dir)
        wasm_dir.mkdir(parents=True, exist_ok=True)
        em_cache = wasm_dir / "em-cache"
        # Do NOT pre-create em_cache: C:\nv41sdk\private.ps1 refuses an existing path!
        ps_script = wasm_dir / "verify_wasm.ps1"
        ps_script.write_text(
            "\n".join(
                [
                    "$ErrorActionPreference = 'Stop'",
                    f'. "{EMSDK_PRIVATE_PS1}" -Cache "{em_cache}"',
                    f'emcmake cmake -S "{P13_DIR.as_posix()}" -B "{(wasm_dir / "build").as_posix()}" -G Ninja -DCMAKE_BUILD_TYPE=Release',
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                    f'cmake --build "{(wasm_dir / "build").as_posix()}" --target nova_p13_tests nova_camera_2d_tests nova_camera_2d_purity_probe',
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                    f'node "{(wasm_dir / "build/bin/nova_p13_tests.js").as_posix()}"',
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                    f'node "{(wasm_dir / "build/bin/nova_camera_2d_tests.js").as_posix()}"',
                    "if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }",
                    f'node "{(wasm_dir / "build/bin/nova_camera_2d_purity_probe.js").as_posix()}"',
                    "exit $LASTEXITCODE",
                ]
            )
            + "\n",
            encoding="utf-8",
        )
        if run_cmd(
            "wasm_build_test",
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ps_script)],
            env=child_env,
            timeout=900,
        ) != 0:
            failures.append("wasm_build_test")

    # 3. Repository docs & ADR-0012 zero-STL check (+ optional scripts unit tests)
    if run_cmd("check_docs", [sys.executable, "-B", str(REPO_ROOT / "scripts/check_docs.py")], cwd=REPO_ROOT, env=child_env, timeout=300) != 0:
        failures.append("check_docs")
    if args.with_scripts_tests:
        if (
            run_cmd(
                "scripts_unittest",
                [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
                cwd=REPO_ROOT,
                env=child_env,
                timeout=300,
            )
            != 0
        ):
            failures.append("scripts_unittest")

    report = {
        "failures": sorted(failures),
        "package": "P13",
        "skipWasm": bool(args.skip_wasm),
        "status": "FAIL" if failures else "PASS",
        "wasmExecuted": wasm_ran,
        "withScriptsTests": bool(args.with_scripts_tests),
    }
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    (out / "p13_verify_report.json").write_text(report_text, encoding="utf-8")

    if failures:
        print(f"RESULT FAIL: {', '.join(failures)}")
        return 1
    print("RESULT PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
