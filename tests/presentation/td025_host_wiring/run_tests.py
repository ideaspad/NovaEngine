#!/usr/bin/env python3
"""TD-025 + TD-018 + TD-017 Formal Host Cold-Start Wiring Verification Suite.

Runs strictly out-of-tree (--out, default F:/NovaChecks/swarm-70e1620/p23-host-templates/) and verifies:
1. ADR-0012 Zero-STL static audit on all owned C++ templates, Windows D3D12 shell, and test files + check_docs.py.
2. Existing read-only Web Host & Windows DX12 regression tests (test_delivery, test_shader_boot,
   test_td018_recovery, test_verify_windows, tests/web_host/verify.py metadata+check.cjs).
3. Web Host Cold-Start Wiring (Interpreter + NanoAOT) with real project_builder exports:
   - Normal (populated NPAC v1 catalog + 2 Slang-compiled project materials + presentationProfile)
   - Boundary (explicit empty 32B NPAC / 0B payload, TD-017 32 inbound UI events and 64 mapped actions, multi-tab isolation)
   - Failure (corrupt manifest, missing/tampered catalog, digest/profile/material mismatches, WASM rollback,
              first WebGL rebuild failure -> accessible #nova-retry / #nova-reload)
   - Recovery (retry succeeds, committed ticks preserved, first click after full frame works)
   - Real perf (cold-start boot & recovery latency)
4. Windows D3D12 Shell Cold-Start Wiring (MSVC x64 /W4 /WX):
   - Compiles real shells/windows_dx12 static shell (nova_windows_dx12_shell) with D3D12 + Runtime2D + UI
   - Runs nova_td025_windows_wiring_tests.exe against real project_builder Windows D3D12 packages
     (Normal populated + 2 materials + Recovery device-lost rebind, Boundary empty/enhanced/standalone,
      Failure 7 negative cases, Real perf QPC timing, 0 heap leaks).
5. Compiled Web NanoAOT WASM + Real Desktop Chrome WebGL2 E2E (TD-025 cold-start catalog mount +
   TD-018 WEBGL_lose_context -> #nova-retry/#nova-reload -> recovery -> first click + 0 leaks),
   plus read-only tests/web_host/verify.py --compiled --chrome check.

Honesty note: Desktop Chrome WebGL2 and Windows host tests are NOT physical mobile/iOS device acceptance.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from functools import partial
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import runpy
import secrets
import shutil
import struct
import subprocess
import sys
import threading
import time
from typing import Any
import zlib

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
BUILDER_ROOT = REPO_ROOT / "tools" / "project_builder"
if str(BUILDER_ROOT) not in sys.path:
    sys.path.insert(0, str(BUILDER_ROOT))

from nova_builder.crypto import sha256_hex
from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import run_export_pipeline
from nova_builder import prewarm_v2 as prewarm


OWNED_CPP_FILES = [
    "templates/web/runtime2d_main.cpp.tmpl",
    "templates/web/runtime2d_nano_aot_host.hpp.tmpl",
    "templates/web/runtime2d_nano_aot_host.cpp.tmpl",
    "shells/windows_dx12/windows_host.hpp",
    "shells/windows_dx12/windows_host.cpp",
    "shells/windows_dx12/windows_main.cpp",
    "shells/windows_dx12/windows_device.hpp",
    "shells/windows_dx12/windows_device.cpp",
    "shells/windows_dx12/windows_manifest_wiring.hpp",
    "shells/windows_dx12/windows_manifest_wiring.cpp",
    "tests/presentation/td025_host_wiring/test_windows_manifest_wiring.cpp",
]

STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|forward_list|array|span|memory|functional|algorithm|numeric|"
    r"iterator|iostream|sstream|fstream|iomanip|regex|filesystem|optional|variant|any|tuple|"
    r"chrono|thread|mutex|shared_mutex|condition_variable|future)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|array)\b)"
)


def _make_solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw_rows = b"".join(b"\x00" + bytes(rgba) * width for _ in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(raw_rows, 9)) + _chunk(b"IEND", b"")


def _find_dxc_x64() -> Path | None:
    if os.environ.get("NOVA_DXC"):
        p = Path(os.environ["NOVA_DXC"])
        if p.is_file():
            return p
    kits = Path(r"C:\Program Files (x86)\Windows Kits\10\bin")
    if kits.is_dir():
        cands = sorted(kits.glob("*/x64/dxc.exe"), reverse=True)
        for c in cands:
            if c.is_file():
                return c
    which = shutil.which("dxc")
    return Path(which) if which else None


def _slang_env() -> dict[str, str]:
    env = dict(os.environ)
    extra = [
        Path(r"C:\nv41slang\bin"),
        Path(r"C:\nv41slang\vk\Bin"),
        Path(r"C:\nv41slang\slang\bin"),
        Path(r"C:\nv41slang\vulkan-sdk\Bin"),
        Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin"),
    ]
    bins = [str(p) for p in extra if p.is_dir()]
    if bins:
        env["PATH"] = os.pathsep.join([*bins, env.get("PATH", "")])
    slangc = Path(r"C:\nv41slang\bin\slangc.exe")
    if slangc.is_file():
        env.setdefault("NOVA_SLANG", str(slangc))
        env.setdefault("NOVA_SLANGC", str(slangc))
        env.setdefault("SLANGC", str(slangc))
    spirv_cross = Path(r"C:\nv41slang\vk\Bin\spirv-cross.exe")
    if spirv_cross.is_file():
        env.setdefault("NOVA_SPIRV_CROSS", str(spirv_cross))
    spirv_val = Path(r"C:\nv41slang\vk\Bin\spirv-val.exe")
    if spirv_val.is_file():
        env.setdefault("NOVA_SPIRV_VAL", str(spirv_val))
    if Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1").is_dir():
        env.setdefault("VULKAN_SDK", r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1")
    dxc = _find_dxc_x64()
    if dxc:
        env.setdefault("NOVA_DXC", str(dxc))
    return env


@contextmanager
def _temp_env(env: dict[str, str]):
    keys = (
        "PATH", "VULKAN_SDK", "NOVA_DXC",
        "NOVA_SLANG", "NOVA_SLANGC", "SLANGC",
        "NOVA_SPIRV_CROSS", "NOVA_SPIRV_VAL",
    )
    saved = {k: os.environ.get(k) for k in keys}
    try:
        for k in keys:
            if k in env and env[k]:
                os.environ[k] = env[k]
        yield
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def _emsdk_env(out_dir: Path) -> dict[str, str]:
    env = _slang_env()
    sdk = Path(r"C:\nv41sdk")
    em_cache = out_dir / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    seed_cands = [
        Path(env.get("NOVA_EM_CACHE_SEED", "")) if env.get("NOVA_EM_CACHE_SEED") else None,
        sdk / "emsdk" / "install" / "emscripten" / "cache",
        sdk / "emsdk" / "upstream" / "emscripten" / "cache",
    ]
    seed_dir = next((p for p in seed_cands if p is not None and p.is_dir()), None)
    if not (em_cache / "sysroot_install.stamp").is_file() and seed_dir is not None:
        shutil.copytree(seed_dir, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
    env["EM_CACHE"] = str(em_cache)
    for stale_key in ("EM_FROZEN_CACHE", "EMSDK", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "EMSDK_NODE", "EMSCRIPTEN"):
        env.pop(stale_key, None)
    if (sdk / "emsdk").is_dir():
        em_paths = [
            sdk / "emsdk" / "install" / "emscripten",
            sdk / "emsdk" / "install" / "bin",
            sdk,
            sdk / "emsdk",
            sdk / "emsdk" / "upstream" / "emscripten",
            sdk / "emsdk" / "upstream" / "bin",
            sdk / "bin",
            sdk / "cmake" / "bin",
            sdk / "ninja",
        ]
        present = [str(p) for p in em_paths if p.is_dir()]
        if present:
            env["PATH"] = os.pathsep.join([*present, env.get("PATH", "")])
        em_cfg = sdk / "emsdk" / ".emscripten"
        if em_cfg.is_file():
            env["EM_CONFIG"] = str(em_cfg)
        env.setdefault("NOVA_TOOLCHAIN_ROOT", str(sdk))
        env.setdefault("EMSDK_PYTHON", sys.executable)
        env.setdefault("EMCC_CORES", "2")
        env.setdefault("BINARYEN_CORES", "2")
        env.setdefault("CMAKE_BUILD_PARALLEL_LEVEL", "4")
    # Standard vendor locations under C:\nv41sdk
    vendor = sdk / "vendor"
    user_home = Path.home()
    for var, cands in (
        ("RMLUI_SOURCE_DIR", [
            user_home / ".nova_toolchains" / "deps" / "rmlui-58c75153",
            vendor / "rmlui-58c75153",
            Path(r"C:\AA\.temp\NovaEngine\deps\rmlui-58c75153"),
        ]),
        ("DASCRIPT_DIR", [
            Path(r"C:\nr1217\vendor\das"),
            vendor / "dascript-886801f9",
            Path(r"C:\AA\.temp\NovaEngine\deps\dascript-886801f9"),
        ]),
        ("NOVA_DAS_CACHE_DIR", [vendor]),
        ("NOVA_DAS_CACHE", [vendor]),
        ("NOVA_RESTORE_CACHE_DIR", [vendor / "restore"]),
        ("NOVA_DAS_ARCHIVE_DIR", [vendor / "restore"]),
        ("NOVA_DASLANG_HOST", [vendor / "native" / "nova_daslang_host.exe", vendor / "bin" / "nova_daslang_host.exe"]),
        ("NOVA_DAS_NANO_ARCHIVE", [vendor / "wasm" / "libnova_das_nano.a", vendor / "lib" / "libnova_das_nano.a"]),
        ("NOVA_VENDOR_LOCK", [vendor / "artifacts.json"]),
    ):
        if not env.get(var):
            for c in cands:
                if c.exists():
                    env[var] = str(c)
                    break
    return env


def _find_vcvars64() -> Path | None:
    for cand in (
        Path(os.environ.get("VCVARS64_BAT", "")),
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"D:\BuildTools\VS2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
    ):
        if str(cand) and cand.is_file():
            return cand
    return None


def _find_chrome() -> Path | None:
    for cand in (
        Path(os.environ.get("NOVA_CHROME", "")),
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
    ):
        if str(cand) and cand.is_file():
            return cand
    which = shutil.which("chrome")
    return Path(which) if which else None


def _make_td025_project(
    folder: Path,
    *,
    populated_catalog: bool,
    with_custom_materials: bool,
    enhanced_windows: bool = False,
) -> Path:
    host_mod = runpy.run_path(str(REPO_ROOT / "tests/web_host/verify.py"))
    proj = Path(host_mod["host_inputs"](folder))
    cfg = json.loads((proj / "nova.project.json").read_text(encoding="utf-8"))
    cfg["projectName"] = "Td025HostProbe"
    cfg["gameId"] = "td025_host_probe"
    req_files = list(cfg.get("requiredProjectFiles", []))

    if populated_catalog:
        tex_rel = "assets/td025_tex.png"
        tex_dst = proj / tex_rel
        tex_dst.parent.mkdir(parents=True, exist_ok=True)
        tex_dst.write_bytes(_make_solid_png(4, 4, (40, 200, 240, 255)))
        req_files.append(tex_rel)
        cfg["presentationCatalog"] = {
            "enabled": True,
            "explicitEmpty": False,
            "allowSpine": False,
            "roots": ["aa00000000000001"],
            "assets": [
                {"path": tex_rel, "kind": "Texture", "guid": "aa00000000000001"},
            ],
        }
    else:
        cfg["presentationCatalog"] = {
            "enabled": False,
            "explicitEmpty": True,
            "allowSpine": False,
            "assets": [],
        }

    if enhanced_windows:
        cfg["presentationProfile"] = {
            "profileTier": "enhanced",
            "compute": {
                "enabled": True,
                "requestedMode": "Auto",
                "drawMode": "DirectInstanced",
                "requiresStatefulGroups": True,
            },
            "spine": {
                "enabled": True,
                "required": False,
                "runtimeVersion": "4.2.40",
                "officialVendorAdmitted": False,
            },
        }
    else:
        cfg["presentationProfile"] = {
            "profileTier": "common-subset",
            "compute": {
                "enabled": False,
                "requestedMode": "Auto",
                "drawMode": "DirectInstanced",
                "requiresStatefulGroups": False,
            },
            "spine": {
                "enabled": False,
                "required": False,
            },
        }

    if with_custom_materials:
        quad_slang = (REPO_ROOT / "engine/runtime_2d/shaders/quad2d_inst.slang").read_text(encoding="utf-8")
        shader_rel = "shaders/td025_custom_quad.slang"
        shader_dst = proj / shader_rel
        shader_dst.parent.mkdir(parents=True, exist_ok=True)
        shader_dst.write_text(quad_slang, encoding="utf-8", newline="\n")
        req_files.append(shader_rel)
        alpha_state = json.loads(json.dumps(prewarm.read_builtin_passes()[0]["state"]))
        cfg["shaderPasses"] = [
            {
                "materialId": "project.td025_mat_a",
                "passId": "main",
                "vertex": ["Project.Td025A.vertex", shader_rel, "vertexMain"],
                "fragment": ["Project.Td025A.fragment", shader_rel, "fragmentMain"],
                "defines": [["PROJECT_TINT_ID", "1"]],
                "slotCounts": [4],
                "orientations": ["Direct"],
                "usage": [["scene", "arena"]],
                "state": alpha_state,
            },
            {
                "materialId": "project.td025_mat_b",
                "passId": "main",
                "vertex": ["Project.Td025B.vertex", shader_rel, "vertexMain"],
                "fragment": ["Project.Td025B.fragment", shader_rel, "fragmentMain"],
                "defines": [["PROJECT_TINT_ID", "2"]],
                "slotCounts": [4],
                "orientations": ["Direct"],
                "usage": [["scene", "arena"]],
                "state": alpha_state,
            },
        ]

    cfg["requiredProjectFiles"] = req_files
    (proj / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8", newline="\n")
    return proj


def check_zero_stl_and_docs() -> dict[str, Any]:
    violations = []
    for rel in OWNED_CPP_FILES:
        p = REPO_ROOT / rel
        if not p.is_file():
            violations.append({"file": rel, "issue": "missing"})
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in STL_FORBIDDEN_RE.finditer(text):
            line = text.count("\n", 0, m.start()) + 1
            violations.append({"file": f"{rel}:{line}", "issue": m.group(0).strip()})
    # TD-017 UI events and the full input action map have independent capacities.
    nano_das = (REPO_ROOT / "templates/web/runtime2d_nano_aot_module.das").read_text(encoding="utf-8")
    nano_cpp = (REPO_ROOT / "templates/web/runtime2d_nano_aot_host.cpp.tmpl").read_text(encoding="utf-8")
    action_header = (REPO_ROOT / "engine/input/action_map.hpp").read_text(encoding="utf-8")
    actions_ok = (
        "kMaxActions = 64;" in action_header
        and "actions : WorldActionState[64]" in nano_das
        and "declaredActions > FixedArrayLen(wctx.actions)" in nano_cpp
        and "sizeof(wctx.actions) / sizeof(wctx.actions[0]) == 64u" in nano_cpp
    )
    td017_ok = (
        "uiEvents : WorldUiActionEvent[32]" in nano_das
        and "evCount > WorldInputStringScratch::kMaxUiEvents" in nano_cpp
        and "sizeof(wctx.uiEvents) == kScriptMaxUiEventsPerStep * sizeof(wctx.uiEvents[0])" in nano_cpp
    )
    docs_proc = subprocess.run(
        [sys.executable, "-B", "scripts/check_docs.py"],
        cwd=str(REPO_ROOT), capture_output=True, text=True, encoding="utf-8", errors="replace",
    )
    return {
        "ok": (len(violations) == 0 and actions_ok and td017_ok and docs_proc.returncode == 0),
        "checkedCppFiles": len(OWNED_CPP_FILES),
        "stlViolations": violations,
        "td017Nano32ActionsParity": td017_ok,
        "nano64MappedActionsParity": actions_ok,
        "checkDocsRc": docs_proc.returncode,
        "checkDocsOut": docs_proc.stdout.strip(),
    }


def run_existing_regressions(out_dir: Path) -> dict[str, Any]:
    commands = [
        ("web_test_delivery", [sys.executable, "-B", "tests/web_host/test_delivery.py", "-v"]),
        ("web_test_shader_boot", [sys.executable, "-B", "tests/web_host/test_shader_boot.py", "-v"]),
        ("web_test_td018_recovery", [sys.executable, "-B", "tests/web_host/test_td018_recovery.py", "-v"]),
        ("win_test_verify_windows", [sys.executable, "-B", "shells/windows_dx12/tests/test_verify_windows.py", "-v"]),
        ("web_host_verify_metadata", [sys.executable, "-B", "tests/web_host/verify.py", "--output", str(out_dir / "web_host_meta")]),
    ]
    results: dict[str, Any] = {}
    all_ok = True
    for name, cmd in commands:
        t0 = time.monotonic()
        proc = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=240)
        dur = round(time.monotonic() - t0, 2)
        ok = proc.returncode == 0
        all_ok = all_ok and ok
        results[name] = {"ok": ok, "rc": proc.returncode, "seconds": dur}
        if not ok:
            results[name]["tail"] = (proc.stdout + "\n" + proc.stderr)[-2000:]
            print(f"FAIL [{name}] rc={proc.returncode}")
        else:
            print(f"PASS [{name}] ({dur}s)")
    return {"ok": all_ok, "suites": results}


def run_web_cold_start_node_tests(out_dir: Path) -> dict[str, Any]:
    work = out_dir / "web_node_cold_start"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)
    env = _slang_env()
    has_slang = bool(shutil.which("slangc", path=env["PATH"]))
    if not has_slang:
        return {"ok": False, "error": "slangc not found for custom project material export"}

    pop_proj = _make_td025_project(work / "proj_pop", populated_catalog=True, with_custom_materials=True)
    emp_proj = _make_td025_project(work / "proj_emp", populated_catalog=False, with_custom_materials=False)

    modes_res: dict[str, Any] = {}
    all_ok = True
    with _temp_env(env):
        for mode_label, profile, script_profile in (
            ("interpreter", "release-2d-web-source", "interpreter"),
            ("nano_aot", "release-2d-web-static", "nano-aot"),
        ):
            pop_out = work / f"dist_pop_{mode_label}"
            emp_out = work / f"dist_emp_{mode_label}"
            r_pop = run_export_pipeline(
                project_dir=pop_proj, target="web", profile=profile, out_dir=pop_out,
                templates_root=REPO_ROOT / "templates", runtime_mode="runtime-2d",
                web_script_profile=script_profile,
            )
            r_emp = run_export_pipeline(
                project_dir=emp_proj, target="web", profile=profile, out_dir=emp_out,
                templates_root=REPO_ROOT / "templates", runtime_mode="runtime-2d",
                web_script_profile=script_profile,
            )
            if not (r_pop["ok"] and r_emp["ok"]):
                all_ok = False
                modes_res[mode_label] = {"ok": False, "error": "export failed"}
                continue
            val_pop = validate_manifest(pop_out / "build-manifest.json")
            val_emp = validate_manifest(emp_out / "build-manifest.json")
            if not (val_pop["ok"] and val_emp["ok"]):
                all_ok = False
                modes_res[mode_label] = {"ok": False, "valPop": val_pop, "valEmp": val_emp}
                continue
            proc = subprocess.run(
                ["node", str(HERE / "test_web_cold_start.cjs"), str(pop_out), str(emp_out), mode_label],
                cwd=str(REPO_ROOT), capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120,
            )
            ok = proc.returncode == 0 and f"PASS TD025_WEB_COLD_START_{mode_label.upper()}" in proc.stdout
            all_ok = all_ok and ok
            metrics = {}
            for line in proc.stdout.splitlines():
                prefix = f"TD025_WEB_METRICS_{mode_label.upper()} "
                if line.startswith(prefix):
                    metrics = json.loads(line[len(prefix):])
            modes_res[mode_label] = {"ok": ok, "rc": proc.returncode, "metrics": metrics}
            if not ok:
                modes_res[mode_label]["tail"] = (proc.stdout + "\n" + proc.stderr)[-3000:]
                print(f"FAIL [web_cold_start:{mode_label}] rc={proc.returncode}")
            else:
                print(f"PASS [web_cold_start:{mode_label}] {metrics}")
    return {"ok": all_ok, "modes": modes_res}


def run_windows_dx12_cpp_tests(out_dir: Path) -> dict[str, Any]:
    work = out_dir / "win_dx12_wiring"
    work.mkdir(parents=True, exist_ok=True)
    fixtures = work / "fixtures"
    if fixtures.exists():
        shutil.rmtree(fixtures)
    fixtures.mkdir(parents=True, exist_ok=True)

    vcvars = _find_vcvars64()
    env = _emsdk_env(out_dir)
    cmake_exe = shutil.which("cmake", path=env["PATH"])
    ninja_exe = shutil.which("ninja", path=env["PATH"])
    if not (vcvars and cmake_exe and ninja_exe):
        return {"ok": False, "error": f"missing MSVC/cmake/ninja: vcvars={vcvars} cmake={cmake_exe} ninja={ninja_exe}"}

    # Export real Windows D3D12 packages (populated + custom materials, empty, enhanced Spine+Compute).
    with _temp_env(env):
        pop_proj = _make_td025_project(fixtures / "proj_win_pop", populated_catalog=True, with_custom_materials=True)
        emp_proj = _make_td025_project(fixtures / "proj_win_emp", populated_catalog=False, with_custom_materials=False)
        enh_proj = _make_td025_project(fixtures / "proj_win_enh", populated_catalog=False, with_custom_materials=False, enhanced_windows=True)

        pop_dist = fixtures / "win_pop"
        emp_dist = fixtures / "win_emp"
        enh_dist = fixtures / "win_enh"
        for proj_dir, dist_dir in ((pop_proj, pop_dist), (emp_proj, emp_dist), (enh_proj, enh_dist)):
            res = run_export_pipeline(
                project_dir=proj_dir, target="windows", profile="release-2d-windows-static",
                out_dir=dist_dir, templates_root=REPO_ROOT / "templates", runtime_mode="runtime-2d",
            )
            if not res["ok"]:
                return {"ok": False, "error": f"Windows export failed for {proj_dir.name}"}

    pop_manifest = json.loads((pop_dist / "build-manifest.json").read_text(encoding="utf-8"))
    emp_manifest = json.loads((emp_dist / "build-manifest.json").read_text(encoding="utf-8"))
    enh_manifest = json.loads((enh_dist / "build-manifest.json").read_text(encoding="utf-8"))

    # Create 6 deterministic failure fixture directories from real exported package.
    def _clone(name: str) -> Path:
        dst = fixtures / name
        shutil.copytree(pop_dist, dst)
        return dst

    corrupt_dir = _clone("fail_corrupt_manifest")
    (corrupt_dir / "build-manifest.json").write_text("{invalid json", encoding="utf-8")

    tampered_dir = _clone("fail_tampered_npac")
    npac_p = tampered_dir / pop_manifest["presentationCatalog"]["catalogPath"]
    raw_npac = bytearray(npac_p.read_bytes())
    raw_npac[0] ^= 0xFF
    npac_p.write_bytes(bytes(raw_npac))

    missing_dir = _clone("fail_missing_npac")
    (missing_dir / pop_manifest["presentationCatalog"]["catalogPath"]).unlink()

    mismatch_dir = _clone("fail_mismatch")
    m_mis = json.loads((mismatch_dir / "build-manifest.json").read_text(encoding="utf-8"))
    m_mis["presentationCatalog"]["recordCount"] += 1
    (mismatch_dir / "build-manifest.json").write_text(json.dumps(m_mis), encoding="utf-8")

    bad_mat_dir = _clone("fail_bad_material")
    for fn in ("build-manifest.json", "content/bootstrap.pak"):
        doc = json.loads((bad_mat_dir / fn).read_text(encoding="utf-8"))
        doc["projectShaderMaterials"][0]["materialId"] = "Runtime2D.illegal_override"
        (bad_mat_dir / fn).write_text(json.dumps(doc), encoding="utf-8")
    # Recompute bootstrap.pak digest in bad_mat_dir so material validation itself is what triggers rejection.
    bm_boot = (bad_mat_dir / "content/bootstrap.pak").read_bytes()
    bm_man = json.loads((bad_mat_dir / "build-manifest.json").read_text(encoding="utf-8"))
    for a in bm_man["artifacts"]:
        if a["path"] == "content/bootstrap.pak":
            a["sizeBytes"] = len(bm_boot)
            a["sha256"] = sha256_hex(bm_boot)
    (bad_mat_dir / "build-manifest.json").write_text(json.dumps(bm_man), encoding="utf-8")

    bad_prof_dir = _clone("fail_bad_profile")
    for fn in ("build-manifest.json", "content/bootstrap.pak"):
        doc = json.loads((bad_prof_dir / fn).read_text(encoding="utf-8"))
        doc["presentationProfile"]["spine"]["required"] = True
        doc["presentationProfile"]["spine"]["enabled"] = False
        (bad_prof_dir / fn).write_text(json.dumps(doc), encoding="utf-8")
    bp_boot = (bad_prof_dir / "content/bootstrap.pak").read_bytes()
    bp_man = json.loads((bad_prof_dir / "build-manifest.json").read_text(encoding="utf-8"))
    for a in bp_man["artifacts"]:
        if a["path"] == "content/bootstrap.pak":
            a["sizeBytes"] = len(bp_boot)
            a["sha256"] = sha256_hex(bp_boot)
    (bad_prof_dir / "build-manifest.json").write_text(json.dumps(bp_man), encoding="utf-8")

    # Configure & build BOTH real nova_windows_dx12_shell (D3D12 + Runtime2D + UI) AND nova_td025_windows_wiring_tests!
    build_dir = work / "build_msvc"
    rmlui_dir = env.get("RMLUI_SOURCE_DIR", "")
    build_dx12_shell = bool(rmlui_dir and (Path(rmlui_dir) / "CMakeLists.txt").is_file())
    cmd_bat = work / "build_win_td025.cmd"
    cfg_args = [
        f'"{cmake_exe}" -S "{HERE}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release',
        f'-DCMAKE_MAKE_PROGRAM="{ninja_exe}"',
        f'-DNOVA_RUNTIME_2D_ENABLE_UI={"ON" if build_dx12_shell else "OFF"}',
        f'-DNOVA_TD025_BUILD_DX12_SHELL={"ON" if build_dx12_shell else "OFF"}',
    ]
    if build_dx12_shell:
        cfg_args.append(f'-DRMLUI_SOURCE_DIR="{Path(rmlui_dir).as_posix()}"')
    targets = "nova_td025_windows_wiring_tests" + (" nova_windows_dx12_shell" if build_dx12_shell else "")
    bat_lines = [
        "@echo off",
        f'call "{vcvars}" >nul',
        "if errorlevel 1 exit /b 1",
    ]
    if not (build_dir / "build.ninja").is_file():
        bat_lines.append(" ".join(cfg_args))
        bat_lines.append("if errorlevel 1 exit /b 2")
    bat_lines.append(f'"{cmake_exe}" --build "{build_dir}" --target {targets} --parallel 6')
    bat_lines.append("if errorlevel 1 exit /b 3")
    cmd_bat.write_text("\r\n".join(bat_lines) + "\r\n", encoding="ascii")

    t0 = time.monotonic()
    bproc = subprocess.run(["cmd.exe", "/d", "/c", str(cmd_bat)], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=900)
    build_s = round(time.monotonic() - t0, 2)
    if bproc.returncode != 0:
        return {
            "ok": False,
            "step": "msvc_build",
            "rc": bproc.returncode,
            "seconds": build_s,
            "tail": (bproc.stdout + "\n" + bproc.stderr)[-4000:],
        }

    exe = build_dir / "nova_td025_windows_wiring_tests.exe"
    if not exe.is_file():
        matches = list(build_dir.rglob("nova_td025_windows_wiring_tests.exe"))
        exe = matches[0] if matches else exe
    if not exe.is_file():
        return {"ok": False, "step": "locate_exe", "buildDir": str(build_dir)}

    run_proc = subprocess.run(
        [
            str(exe),
            str(pop_dist), pop_manifest["buildId"],
            str(emp_dist), emp_manifest["buildId"],
            str(enh_dist), enh_manifest["buildId"],
            str(corrupt_dir), str(tampered_dir), str(missing_dir),
            str(mismatch_dir), str(bad_mat_dir), str(bad_prof_dir),
        ],
        cwd=str(work), capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120,
    )
    ok = run_proc.returncode == 0 and "PASS TD025_WINDOWS_MANIFEST_WIRING" in run_proc.stdout
    metrics = {}
    for line in run_proc.stdout.splitlines():
        if line.startswith("TD025_WIN_METRICS "):
            metrics = json.loads(line[len("TD025_WIN_METRICS "):])
    if ok:
        print(f"PASS [windows_dx12_manifest_wiring] build={build_s}s dx12ShellCompiled={build_dx12_shell} {metrics}")
    else:
        print(f"FAIL [windows_dx12_manifest_wiring] rc={run_proc.returncode}\n{run_proc.stdout}\n{run_proc.stderr}")
    return {
        "ok": ok,
        "rc": run_proc.returncode,
        "buildSeconds": build_s,
        "dx12ShellTargetCompiled": build_dx12_shell,
        "metrics": metrics,
        "stdout": run_proc.stdout.strip(),
        "stderr": run_proc.stderr.strip(),
    }


class _ChromeResultsHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/wait":
            self.send_response(204 if self.server.finished.wait(60) else 408)
            self.end_headers()
            return
        super().do_GET()

    def do_POST(self):
        self.server.result = self.path
        self.server.trace = self.rfile.read(int(self.headers["Content-Length"])).decode("utf-8", errors="replace")
        self.send_response(204)
        self.end_headers()
        self.server.finished.set()


def run_compiled_web_chrome_e2e(out_dir: Path) -> dict[str, Any]:
    chrome = _find_chrome()
    if chrome is None:
        return {"ok": False, "error": "Chrome executable not found"}
    env = _emsdk_env(out_dir)
    if not shutil.which("em++", path=env["PATH"]):
        return {"ok": False, "error": "em++ not found after C:\\nv41sdk setup"}

    work = out_dir / "web_compiled_chrome"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)
    proj = _make_td025_project(work / "proj", populated_catalog=True, with_custom_materials=True)
    key = work / "key.json"
    key.write_text(json.dumps({"keyId": 1, "seedHex": secrets.token_hex(32)}), encoding="utf-8")
    dist = work / "dist"

    t0 = time.monotonic()
    exp_proc = subprocess.run(
        [
            sys.executable, "-B", str(REPO_ROOT / "tools/project_builder/nova_build.py"),
            "export", "--project", str(proj), "--target", "web",
            "--profile", "release-2d-web-static", "--out", str(dist),
            "--runtime-mode", "runtime-2d", "--web-script-profile", "nano-aot",
            "--signing-key", str(key), "--compile-native",
        ],
        cwd=str(REPO_ROOT), env=env, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=1800,
    )
    compile_s = round(time.monotonic() - t0, 2)
    if exp_proc.returncode != 0:
        return {
            "ok": False,
            "step": "compile_native_export",
            "rc": exp_proc.returncode,
            "seconds": compile_s,
            "tail": (exp_proc.stdout + "\n" + exp_proc.stderr)[-4000:],
        }

    shutil.copyfile(HERE / "td025_chrome_probe.html", dist / "td025_chrome_probe.html")
    handler = partial(_ChromeResultsHandler, directory=str(dist))
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        server.finished = threading.Event()
        server.result = ""
        server.trace = ""
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        url = f"http://127.0.0.1:{server.server_port}/td025_chrome_probe.html"
        try:
            browser = [
                str(chrome), "--headless=new", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
                "--no-first-run", "--disable-background-networking", "--disable-extensions",
                f"--user-data-dir={work / 'chrome_profile'}", "--dump-dom", url,
            ]
            cproc = subprocess.run(browser, capture_output=True, timeout=120, check=False)
        finally:
            server.shutdown()
            thread.join()

    if not server.finished.is_set() or server.result != "/passed" or b'data-result="pass"' not in cproc.stdout:
        return {
            "ok": False,
            "step": "chrome_td025_probe",
            "compileSeconds": compile_s,
            "serverResult": server.result,
            "trace": server.trace,
            "chromeRc": cproc.returncode,
        }
    probe_metrics = json.loads(server.trace)
    print(f"PASS [compiled_web_chrome_td025_td018] compile={compile_s}s {probe_metrics}")

    # Also run unmodified read-only tests/web_host/verify.py --compiled --chrome!
    wh_out = out_dir / "web_host_compiled_chrome"
    if wh_out.exists():
        shutil.rmtree(wh_out)
    wh_proc = subprocess.run(
        [
            sys.executable, "-B", str(REPO_ROOT / "tests/web_host/verify.py"),
            "--compiled", "--chrome", str(chrome), "--output", str(wh_out),
        ],
        cwd=str(REPO_ROOT), env=env, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=1800,
    )
    wh_ok = wh_proc.returncode == 0 and "PASS WEB_HOST runtime-2d backend=WebGL2" in wh_proc.stdout
    if wh_ok:
        print("PASS [web_host_verify_compiled_chrome] read-only check passed")
    else:
        print(f"FAIL [web_host_verify_compiled_chrome] rc={wh_proc.returncode}\n{wh_proc.stdout}\n{wh_proc.stderr}")
    return {
        "ok": wh_ok,
        "compileSeconds": compile_s,
        "td025ChromeProbe": probe_metrics,
        "webHostVerifyCompiledChrome": {
            "ok": wh_ok,
            "rc": wh_proc.returncode,
            "stdout": wh_proc.stdout.strip(),
            "stderr": wh_proc.stderr.strip()[-2000:],
        },
        "physicalMobileOrIosExecuted": False,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--out",
        type=Path,
        default=Path("F:/NovaChecks/swarm-70e1620/p23-host-templates"),
        help="Out-of-tree output directory",
    )
    parser.add_argument("--skip-existing", action="store_true")
    parser.add_argument("--skip-web-node", action="store_true")
    parser.add_argument("--skip-windows-cpp", action="store_true")
    parser.add_argument("--skip-compiled-chrome", action="store_true")
    args = parser.parse_args(argv)

    out_dir = args.out.resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        parser.error("--out must be strictly out-of-tree")
    out_dir.mkdir(parents=True, exist_ok=True)

    report: dict[str, Any] = {
        "suite": "td025_host_wiring",
        "outDir": str(out_dir),
        "physicalMobileOrIosExecuted": False,
        "checks": {},
        "ok": True,
    }

    z = check_zero_stl_and_docs()
    report["checks"]["zeroStlAndDocs"] = z
    if not z["ok"]:
        report["ok"] = False
        print(f"FAIL [zeroStlAndDocs] {z}")
    else:
        print(f"PASS [zeroStlAndDocs] cppFiles={z['checkedCppFiles']} td017=True check_docs=OK")

    if not args.skip_existing:
        ex = run_existing_regressions(out_dir)
        report["checks"]["existingRegressions"] = ex
        if not ex["ok"]:
            report["ok"] = False

    if not args.skip_web_node:
        wn = run_web_cold_start_node_tests(out_dir)
        report["checks"]["webColdStartNode"] = wn
        if not wn["ok"]:
            report["ok"] = False

    if not args.skip_windows_cpp:
        wc = run_windows_dx12_cpp_tests(out_dir)
        report["checks"]["windowsDx12Wiring"] = wc
        if not wc["ok"]:
            report["ok"] = False

    if not args.skip_compiled_chrome:
        cc = run_compiled_web_chrome_e2e(out_dir)
        report["checks"]["compiledWebChromeE2E"] = cc
        if not cc["ok"]:
            report["ok"] = False

    report_path = out_dir / "td025_host_wiring_report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"Report written: {report_path}")
    print("PASS TD025_HOST_WIRING_ALL" if report["ok"] else "FAIL TD025_HOST_WIRING_ALL")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
