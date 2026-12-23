#!/usr/bin/env python3
"""Out-of-tree verification script for P14 (Presentation Sprite Extraction).

Checks:
  1. ADR-0012 zero-STL audit across engine/runtime_2d/presentation/sprites/ and tests/presentation/P14/
  2. Real cross-layer P09 Asset Baker NSM1 + NAT2 generation (V05 half-size CW rotated + L-shape tight contour)
  3. Out-of-tree MSVC x64 (/W4 /WX /GR- /EHs-c-) and/or Emscripten WASM + Node.js build & execution
  4. Writes summary.json into the out-of-tree --output directory.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
SPRITES_DIR = REPO_ROOT / "engine/runtime_2d/presentation/sprites"

STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|memory|functional|algorithm|iterator|iostream|sstream|fstream|"
    r"regex|filesystem|optional|variant|any|tuple|array|span)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|array|span|sort)\b)"
)


def audit_zero_stl() -> list[str]:
    violations: list[str] = []
    for root in (SPRITES_DIR, HERE):
        for p in sorted(root.rglob("*")):
            if p.suffix.lower() not in (".hpp", ".h", ".cpp", ".inc"):
                continue
            text = p.read_text(encoding="utf-8")
            for idx, line in enumerate(text.splitlines(), start=1):
                m = STL_FORBIDDEN_RE.search(line)
                if m:
                    violations.append(f"{p.relative_to(REPO_ROOT)}:{idx}: forbidden STL token '{m.group(0)}'")
    return violations


def generate_p09_interop_fixtures(out_dir: Path) -> tuple[Path, Path, str, str]:
    """Use P09's real nova_baker.sprite_map to emit NBL1+NSM1 and NAT2 binaries for cross-layer C++ test."""
    sys.path.insert(0, str(REPO_ROOT / "tools/asset_baker"))
    from nova_baker.sprite_map import bake_sprite_map  # type: ignore

    # Source texture 100x60 RGBA8 wrapped in NRG1
    src_guid = 0x0050000000000099
    src_pixels = bytearray(100 * 60 * 4)
    for y in range(60):
        for x in range(100):
            off = (y * 100 + x) * 4
            src_pixels[off : off + 4] = bytes((255, (x * 2) & 255, (y * 4) & 255, 255))
    nrg1 = struct.pack("<4sHH", b"NRG1", 100, 60) + bytes(src_pixels)

    spec = {
        "schema": 1,
        "atlasGuid": "005000000000aa02",
        "variant": 0,
        "maxSize": 64,
        "maxPages": 4,
        "premultiply": False,
        "extrude": True,
        "allowRotation": True,
        "sprites": [
            {
                "guid": "0050000000000005",
                "sourceTexture": f"{src_guid:016x}",
                "slice": [0, 0, 100, 60],
                "crop": [10, 8, 40, 20],
                "pixelsPerUnit": 1.0,
                "pivot": [0.25, 0.5],
                "scale": [1, 2],
                "forceRotate": True,
            },
            {
                "guid": "0050000000000006",
                "sourceTexture": f"{src_guid:016x}",
                "slice": [0, 0, 8, 8],
                "crop": [0, 0, 8, 8],
                "pixelsPerUnit": 1.0,
                "pivot": [0.0, 0.0],
                "scale": [1, 1],
                "contour": [[0, 0], [8, 0], [8, 2], [2, 2], [2, 8], [0, 8]],
            },
        ],
    }

    baked = bake_sprite_map(spec, {src_guid: nrg1})
    nsm1_path = out_dir / "p09_v05.nsm1"
    nat2_path = out_dir / "p09_v05.nat2"
    assert baked.nat2_bytes is not None
    nsm1_payload = b"NBL1" + baked.nsm1_body
    nsm1_path.write_bytes(nsm1_payload)
    nat2_path.write_bytes(baked.nat2_bytes)
    return (
        nsm1_path,
        nat2_path,
        hashlib.sha256(nsm1_payload).hexdigest(),
        hashlib.sha256(baked.nat2_bytes).hexdigest(),
    )


def run_cmd(cmd: list[str], env: dict[str, str], label: str) -> str:
    res = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"[{label}] failed ({res.returncode}): {' '.join(cmd)}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )
    return res.stdout


def build_wasm_env(sdk_root: Path, em_cache: Path) -> tuple[dict[str, str], Path]:
    env = os.environ.copy()
    em_dir = sdk_root / "emsdk/install/emscripten"
    em_bin = sdk_root / "emsdk/install/bin"
    if not em_dir.is_dir():
        em_dir = sdk_root / "emsdk/upstream/emscripten"
        em_bin = sdk_root / "emsdk/upstream/bin"
    if not em_dir.is_dir():
        raise RuntimeError(f"Emscripten SDK not found under {sdk_root}")

    src_cache = em_dir / "cache"
    if not em_cache.exists() or not any(em_cache.iterdir()):
        if src_cache.is_dir():
            shutil.copytree(src_cache, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    env["EM_CONFIG"] = str(sdk_root / "emsdk/.emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PATH"] = os.pathsep.join([str(em_dir), str(em_bin), str(sdk_root), env.get("PATH", "")])
    for key in ("EM_FROZEN_CACHE", "EMSDK", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "EMSDK_NODE", "EMSCRIPTEN"):
        env.pop(key, None)
    toolchain = em_dir / "cmake/Modules/Platform/Emscripten.cmake"
    return env, toolchain


def load_msvc_env(vcvars: Path) -> dict[str, str]:
    res = subprocess.run(
        f'call "{vcvars}" >nul && set',
        shell=True,
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise RuntimeError(f"vcvars64 failed: {res.stdout}\n{res.stderr}")
    env: dict[str, str] = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            # vcvars may emit Path. A plain dict, unlike os.environ on Windows, is case sensitive.
            env["PATH" if k.upper() == "PATH" else k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    # Ensure ninja.exe from C:\nv41sdk is reachable if not already on PATH
    if Path("C:/nv41sdk/ninja.exe").exists():
        env["PATH"] = f"C:\\nv41sdk;{env.get('PATH', '')}"
    return env


def run_wasm(out_dir: Path, sdk_root: Path, nsm1_path: Path, nat2_path: Path) -> dict[str, str]:
    build_dir = out_dir / "build-wasm"
    em_cache = out_dir / "em-cache"
    build_dir.mkdir(parents=True, exist_ok=True)

    env, toolchain = build_wasm_env(sdk_root, em_cache)
    cmake_exe = shutil.which("cmake", path=env["PATH"])
    node_exe = shutil.which("node", path=env["PATH"])
    if not cmake_exe or not node_exe:
        raise RuntimeError("cmake or node not found in PATH")

    run_cmd(
        [
            cmake_exe,
            "-S",
            str(HERE),
            "-B",
            str(build_dir),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
        ],
        env=env,
        label="wasm_configure",
    )
    run_cmd([cmake_exe, "--build", str(build_dir), "--parallel", "4"], env=env, label="wasm_build")

    purity_out = run_cmd([node_exe, str(build_dir / "bin/nova_p14_sprites_purity_probe.js")], env=env, label="wasm_purity")
    tests_out = run_cmd(
        [
            node_exe,
            str(build_dir / "bin/nova_p14_sprites_tests.js"),
            "--p09-interop",
            str(nsm1_path),
            str(nat2_path),
        ],
        env=env,
        label="wasm_tests",
    )
    return {"status": "PASS", "purity": purity_out.strip(), "tests": tests_out.strip(), "buildDir": str(build_dir)}


def run_msvc(out_dir: Path, vcvars: Path, nsm1_path: Path, nat2_path: Path) -> dict[str, str]:
    build_dir = out_dir / "build-msvc"
    build_dir.mkdir(parents=True, exist_ok=True)
    env = load_msvc_env(vcvars)
    cmake_exe = shutil.which("cmake", path=env["PATH"])
    if not cmake_exe:
        raise RuntimeError("cmake not found in MSVC PATH")

    run_cmd(
        [
            cmake_exe,
            "-S",
            str(HERE),
            "-B",
            str(build_dir),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl",
            "-DCMAKE_CXX_COMPILER=cl",
        ],
        env=env,
        label="msvc_configure",
    )
    run_cmd([cmake_exe, "--build", str(build_dir), "--parallel", "4"], env=env, label="msvc_build")

    purity_out = run_cmd([str(build_dir / "bin/nova_p14_sprites_purity_probe.exe")], env=env, label="msvc_purity")
    tests_out = run_cmd(
        [
            str(build_dir / "bin/nova_p14_sprites_tests.exe"),
            "--p09-interop",
            str(nsm1_path),
            str(nat2_path),
        ],
        env=env,
        label="msvc_tests",
    )
    return {"status": "PASS", "purity": purity_out.strip(), "tests": tests_out.strip(), "buildDir": str(build_dir)}


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P14 sprite extraction library and V05/V06 tests.")
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(os.environ.get("TEMP", ".")) / "nova-swarm-p14",
        help="Out-of-tree build and report directory.",
    )
    parser.add_argument(
        "--mode",
        choices=("wasm", "msvc", "both"),
        default="both",
        help="Target toolchain(s) to compile and run.",
    )
    parser.add_argument(
        "--sdk-root",
        type=Path,
        default=Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", "C:/nv41sdk")),
        help="Nova Emscripten SDK root.",
    )
    parser.add_argument(
        "--vcvars",
        type=Path,
        default=Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        help="Path to MSVC x64 vcvars64.bat.",
    )
    args = parser.parse_args()

    out_dir: Path = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    violations = audit_zero_stl()
    if violations:
        for v in violations:
            print(f"STL VIOLATION: {v}", file=sys.stderr)
        return 1

    nsm1_path, nat2_path, nsm1_sha, nat2_sha = generate_p09_interop_fixtures(out_dir)

    summary: dict[str, object] = {
        "package": "P14",
        "status": "PASS",
        "stlViolations": 0,
        "p09Interop": {
            "nsm1Sha256": nsm1_sha,
            "nat2Sha256": nat2_sha,
        },
        "runs": {},
    }

    runs: dict[str, object] = {}
    if args.mode in ("msvc", "both"):
        runs["msvc"] = run_msvc(out_dir, args.vcvars, nsm1_path, nat2_path)
        print(f"[MSVC] {runs['msvc']['purity']}")
        print(f"[MSVC] {runs['msvc']['tests']}")
    if args.mode in ("wasm", "both"):
        runs["wasm"] = run_wasm(out_dir, args.sdk_root, nsm1_path, nat2_path)
        print(f"[WASM] {runs['wasm']['purity']}")
        print(f"[WASM] {runs['wasm']['tests']}")

    summary["runs"] = runs
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
