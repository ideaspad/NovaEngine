"""Out-of-tree MSVC /W4 /WX builder and runner for N03-M06/M07/M08 host contract tests.

Explicitly HOST CONTRACT ONLY: verifies C++20 standalone header compilation and all
5 contract dimensions (Normal, Boundary, Failure, Recovery, Real host perf / 0 leaks).
Real Apple Metal shader compilation and iOS GPU execution remain MAC-HANDOFF-REQUIRED.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

DEFAULT_VCVARS_CANDIDATES = (
    Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
)


def find_vcvars64() -> Path | None:
    env_override = os.environ.get("NOVA_VCVARS64")
    if env_override:
        p = Path(env_override)
        if p.is_file():
            return p
    for candidate in DEFAULT_VCVARS_CANDIDATES:
        if candidate.is_file():
            return candidate
    return None


def load_msvc_env(vcvars: Path | None) -> dict[str, str]:
    env = os.environ.copy()
    if shutil.which("cl.exe", path=env.get("PATH")):
        return env
    if vcvars is None:
        raise RuntimeError(
            "cl.exe not found in PATH and vcvars64.bat not found. "
            "Set NOVA_VCVARS64 or run from an MSVC x64 Developer Command Prompt."
        )
    proc = subprocess.run(
        f'call "{vcvars}" >nul && set',
        shell=True,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"Failed to initialize MSVC environment via {vcvars}:\n{proc.stderr}")
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k:
                env[k] = v
    return env


def run_msvc_command(args: list[str], cwd: Path, msvc_env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    cl_path = shutil.which(args[0], path=msvc_env.get("PATH"))
    resolved = [cl_path if cl_path else args[0], *args[1:]]
    return subprocess.run(resolved, cwd=str(cwd), env=msvc_env, capture_output=True, text=True, check=False)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build & run Metal N03-M06/M07/M08 host contract tests")
    parser.add_argument(
        "--output",
        type=Path,
        default=None,
        help="Out-of-tree build & report output directory (recommended: F:/NovaChecks/...)",
    )
    args = parser.parse_args()

    script_dir = Path(__file__).resolve().parent
    metal_dir = script_dir.parent
    repo_root = metal_dir.parents[4]
    rhi_include = repo_root / "engine" / "rendering" / "rhi"
    foundation_include = repo_root / "engine" / "foundation"
    shells_ios_include = repo_root / "shells" / "ios"

    out_dir = args.output
    if out_dir is None:
        out_dir = Path(tempfile.mkdtemp(prefix="nova-metal-compute-contract-"))
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    # Guard against accidentally writing build artifacts inside the Git repo.
    try:
        out_dir.relative_to(repo_root)
        print(f"[ERROR] --output must be out-of-tree (outside {repo_root}), got: {out_dir}", file=sys.stderr)
        return 2
    except ValueError:
        pass

    vcvars = find_vcvars64()
    msvc_env = load_msvc_env(vcvars)
    common_flags = [
        "cl.exe",
        "/nologo",
        "/std:c++20",
        "/O2",
        "/W4",
        "/WX",
        "/EHs-c-",
        "/GR-",
        "/utf-8",
        f"/I{rhi_include}",
        f"/I{foundation_include}",
        f"/I{metal_dir}",
    ]

    steps: list[dict[str, object]] = []

    # Step 1 & 2: Standalone header compilation checks (CPP_STYLE.md §2.2).
    for header_name in (
        "metal_contract.hpp",
        "metal_compute_contract.hpp",
        "metal_compute_draw.hpp",
        "metal_enhancement_policy.hpp",
        "metal_player_contract.hpp",
    ):
        stub_cpp = out_dir / f"standalone_{header_name.replace('.hpp', '')}.cpp"
        stub_obj = out_dir / f"standalone_{header_name.replace('.hpp', '')}.obj"
        stub_cpp.write_text(f'#include "{header_name}"\nint StandaloneHeaderOk_{header_name.replace(".hpp", "")}() noexcept {{ return 0; }}\n', encoding="utf-8")
        cmd = [*common_flags, "/c", str(stub_cpp), f"/Fo{stub_obj}"]
        t0 = time.perf_counter()
        proc = run_msvc_command(cmd, out_dir, msvc_env)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        steps.append(
            {
                "name": f"standalone_header:{header_name}",
                "returncode": proc.returncode,
                "elapsed_ms": round(elapsed_ms, 2),
                "stdout": proc.stdout,
                "stderr": proc.stderr,
            }
        )
        if proc.returncode != 0:
            print(f"[FAIL] Standalone compile failed for {header_name}:\n{proc.stdout}\n{proc.stderr}", file=sys.stderr)
            return proc.returncode
        print(f"[PASS] Standalone header compile: {header_name} ({elapsed_ms:.1f} ms)")

    # Step 2b: Standalone zero-STL / zero-ObjC++ compile check for shells/ios/ios_host_manifest.hpp.
    ios_stub_cpp = out_dir / "standalone_ios_host_manifest.cpp"
    ios_stub_obj = out_dir / "standalone_ios_host_manifest.obj"
    ios_stub_cpp.write_text(
        '#include "ios_host_manifest.hpp"\nint StandaloneHeaderOk_ios_host_manifest() noexcept { return 0; }\n',
        encoding="utf-8",
    )
    ios_cmd = [*common_flags, f"/I{shells_ios_include}", "/c", str(ios_stub_cpp), f"/Fo{ios_stub_obj}"]
    t0 = time.perf_counter()
    ios_proc = run_msvc_command(ios_cmd, out_dir, msvc_env)
    ios_elapsed_ms = (time.perf_counter() - t0) * 1000.0
    steps.append(
        {
            "name": "standalone_header:ios_host_manifest.hpp",
            "returncode": ios_proc.returncode,
            "elapsed_ms": round(ios_elapsed_ms, 2),
            "stdout": ios_proc.stdout,
            "stderr": ios_proc.stderr,
        }
    )
    if ios_proc.returncode != 0:
        print(
            f"[FAIL] Standalone compile failed for ios_host_manifest.hpp:\n{ios_proc.stdout}\n{ios_proc.stderr}",
            file=sys.stderr,
        )
        return ios_proc.returncode
    print(f"[PASS] Standalone header compile: ios_host_manifest.hpp ({ios_elapsed_ms:.1f} ms)")

    # Step 3: Build test executable.
    test_src = script_dir / "test_metal_compute_and_enhancements.cpp"
    test_exe = out_dir / "test_metal_compute_and_enhancements.exe"
    test_obj = out_dir / "test_metal_compute_and_enhancements.obj"
    build_cmd = [*common_flags, f"/I{shells_ios_include}", str(test_src), f"/Fo{test_obj}", f"/Fe{test_exe}"]
    t0 = time.perf_counter()
    build_proc = run_msvc_command(build_cmd, out_dir, msvc_env)
    build_ms = (time.perf_counter() - t0) * 1000.0
    steps.append(
        {
            "name": "build:test_metal_compute_and_enhancements",
            "returncode": build_proc.returncode,
            "elapsed_ms": round(build_ms, 2),
            "stdout": build_proc.stdout,
            "stderr": build_proc.stderr,
        }
    )
    if build_proc.returncode != 0:
        print(f"[FAIL] Build failed:\n{build_proc.stdout}\n{build_proc.stderr}", file=sys.stderr)
        return build_proc.returncode
    print(f"[PASS] Built {test_exe} ({build_ms:.1f} ms)")

    # Step 4: Execute test executable.
    t0 = time.perf_counter()
    run_proc = subprocess.run([str(test_exe)], cwd=str(out_dir), capture_output=True, text=True, check=False)
    run_ms = (time.perf_counter() - t0) * 1000.0
    steps.append(
        {
            "name": "run:test_metal_compute_and_enhancements",
            "returncode": run_proc.returncode,
            "elapsed_ms": round(run_ms, 2),
            "stdout": run_proc.stdout,
            "stderr": run_proc.stderr,
        }
    )
    print(run_proc.stdout, end="")
    if run_proc.stderr:
        print(run_proc.stderr, end="", file=sys.stderr)

    report = {
        "scope": "HOST_CONTRACT_ONLY",
        "verified_on_windows": [
            "Standalone C++20 zero-STL compilation (/W4 /WX /EHs-c- /GR-) of metal_contract.hpp, metal_compute_contract.hpp, metal_compute_draw.hpp, metal_enhancement_policy.hpp, metal_player_contract.hpp, and shells/ios/ios_host_manifest.hpp",
            "Wave 6 iOS host manifest parity (runtime.workerThreads clamping, ui.defaultTheme + ui/themes.json validation, static-only App Store plugin policy rejecting .dylib/.so/.dll fail-closed with UnsupportedPlatform, and Metal Player auto-mount preflight)",
            "Single-node & multi-node VFX compute dispatch, cross-node RAW/WAW hazard rejection, threadgroup memory cap & 16-byte alignment validation (Apple3=16KiB, Apple4+=32KiB, live-queried enforcement)",
            "Direct instanced & single indexed indirect argument buffer validation (20-byte layout, disjoint multi-node slices, compute write coverage, multi-indirect rejection)",
            "Classic Baseline & Enhanced Compute Metal Player auto-mount (Auto/CpuOnly/ForceGpu), mount ordering, and bounded 3-attempt device-lost recovery without catalog remount",
            "N03-M07 deterministic compaction + drain-latch async receipt state machine and N03-M08 enhancement gating policies",
        ],
        "mac_handoff_required": True,
        "mac_handoff_items": [
            "Objective-C++ compilation of metal_device.mm and shells/ios/core_text.mm under Xcode 27 Apple Clang (-fobjc-arc -fno-exceptions -fno-rtti)",
            "Real MSL 2.4 compute kernel compilation via Xcode 27 xcrun metal/metallib",
            "Physical iOS/iPadOS 15.0+ Apple3+ GPU compute dispatch, sentinel readback, direct & single indirect draw pixel verification, and CoreText real-device BiDi/emoji rendering",
            "Physical iOS Memoryless / TextureArray / MSAA resolve / Argument Buffers GPU validation, Metal Player signed IPA auto-mount/recovery, & timing/memory profiling",
        ],
        "output_dir": str(out_dir),
        "vcvars64": str(vcvars) if vcvars else "PATH",
        "passed": run_proc.returncode == 0,
        "steps": steps,
    }
    report_path = out_dir / "report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"[INFO] Report written to: {report_path}")
    return run_proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
