#!/usr/bin/env python3
"""Out-of-tree verification script for P13 (V10 Camera/Parallax & V13 RenderTexture Pool/Readback).

Builds and runs nova_p13_tests, nova_camera_2d_tests, and nova_camera_2d_purity_probe
strictly out-of-tree under --output (default: %TEMP%/nova-swarm-p13), verifies standalone
header compilation for all P13 headers, and runs scripts/check_docs.py (ADR-0012 STL gate).
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P13_DIR = Path(__file__).resolve().parent
VCVARS64 = Path("D:/UnityBuildTools2022/VC/Auxiliary/Build/vcvars64.bat")
EMSDK_PRIVATE_PS1 = Path("C:/nv41sdk/private.ps1")


def run_cmd(name: str, cmd: list[str], cwd: Path | None = None) -> int:
    print(f"RUN  {name}: {' '.join(str(c) for c in cmd)}")
    proc = subprocess.run(cmd, cwd=str(cwd) if cwd else None, text=True)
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
        default=Path(os.environ.get("TEMP", ".")) / "nova-swarm-p13",
    )
    parser.add_argument("--skip-wasm", action="store_true")
    parser.add_argument("--with-scripts-tests", action="store_true")
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    failures: list[str] = []

    # 1. Native MSVC x64 build & run + standalone header compile probes
    if VCVARS64.is_file():
        msvc_dir = out / "msvc"
        if msvc_dir.exists():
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
        if run_cmd("msvc_build_test_headers", ["cmd", "/c", str(bat_path)]) != 0:
            failures.append("msvc_build_test_headers")
    else:
        failures.append(f"missing MSVC vcvars64.bat at {VCVARS64}")

    # 2. Optional Emscripten WASM build & Node run (when C:\nv41sdk\private.ps1 exists)
    if not args.skip_wasm and EMSDK_PRIVATE_PS1.is_file():
        wasm_dir = out / "wasm"
        if wasm_dir.exists():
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
        if run_cmd("wasm_build_test", ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ps_script)]) != 0:
            failures.append("wasm_build_test")

    # 3. Repository docs & ADR-0012 zero-STL check (+ optional scripts unit tests)
    if run_cmd("check_docs", [sys.executable, "-B", str(REPO_ROOT / "scripts/check_docs.py")], cwd=REPO_ROOT) != 0:
        failures.append("check_docs")
    if args.with_scripts_tests:
        if (
            run_cmd(
                "scripts_unittest",
                [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
                cwd=REPO_ROOT,
            )
            != 0
        ):
            failures.append("scripts_unittest")

    if failures:
        print(f"RESULT FAIL: {', '.join(failures)}")
        return 1
    print("RESULT PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
