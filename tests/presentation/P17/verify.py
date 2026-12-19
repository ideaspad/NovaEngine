#!/usr/bin/env python3
"""P17 Analytic GPU Particles & vfx_canvas_output verification harness.

Builds and runs test_p17_analytic.cpp out-of-tree in $TEMP/nova-swarm-p17 (or --output)
using Emscripten (em++) + Node, audits ADR-0012 zero-STL-container compliance on P17 files,
and validates engine/vfx/analytic/shaders/ Slang sources & P08 fragment manifest.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
WASM_LINK_FLAGS = [
    "-O2",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sSTACK_OVERFLOW_CHECK=2",
    "-sALLOW_MEMORY_GROWTH=1",
]

FORBIDDEN_STL_RE = re.compile(
    r"#\s*include\s*<(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|memory|functional|algorithm|iterator|sstream|iostream|fstream|"
    r"optional|variant|any|span|array|tuple|regex)>"
)


def _discover_dotnet_emscripten():
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None
    sdks = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True)
    for sdk_dir in sdks:
        ver_dirs = sorted([p for p in sdk_dir.iterdir() if p.is_dir()], reverse=True)
        for vdir in ver_dirs:
            em_dir = vdir / "tools/emscripten"
            llvm_dir = vdir / "tools/bin"
            if (em_dir / "em++.bat").is_file() or (em_dir / "em++").is_file():
                base_name = sdk_dir.name.replace(".Sdk.win-x64", "")
                cache_dir = packs_root / f"{base_name}.Cache.win-x64" / vdir.name / "tools/emscripten/cache"
                py_dir = packs_root / f"{base_name}.Python.win-x64" / vdir.name / "tools"
                py_exe = py_dir / "python.exe"
                return {
                    "em_dir": em_dir,
                    "llvm_dir": llvm_dir if llvm_dir.is_dir() else None,
                    "cache_dir": cache_dir if cache_dir.is_dir() else None,
                    "python_exe": py_exe if py_exe.is_file() else None,
                }
    return None


def prepare_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    extra_paths = []
    tc_candidates = []
    if env.get("NOVA_TOOLCHAIN_ROOT"):
        tc_candidates.append(Path(env["NOVA_TOOLCHAIN_ROOT"]))
    tc_candidates.append(Path.home() / ".nova_toolchains")

    for tc in tc_candidates:
        if not tc.is_dir():
            continue
        for sub in (
            "bin",
            "ninja",
            "ninja-win",
            "emsdk/install/emscripten",
            "emsdk/install/bin",
            "emsdk/upstream/emscripten",
            "emsdk/upstream/bin",
        ):
            cand = tc / sub
            if cand.is_dir():
                extra_paths.append(str(cand))
        if not env.get("EM_CONFIG") and (tc / "emsdk/.emscripten").is_file():
            env["EM_CONFIG"] = str(tc / "emsdk/.emscripten")
        if not env.get("EM_CACHE") and (tc / "emsdk/cache").is_dir():
            env["EM_CACHE"] = str(tc / "emsdk/cache")

    for slang_dir in (Path(r"C:\nv41slang\bin"), Path(r"C:\nv41slang\vk\Bin")):
        if slang_dir.is_dir():
            extra_paths.append(str(slang_dir))

    if extra_paths:
        env["PATH"] = os.pathsep.join([*extra_paths, env.get("PATH", "")])

    if not shutil.which("em++", path=env.get("PATH", "")):
        dotnet = _discover_dotnet_emscripten()
        if dotnet is not None:
            add = [str(dotnet["em_dir"])]
            if dotnet["llvm_dir"] is not None:
                add.append(str(dotnet["llvm_dir"]))
            env["PATH"] = os.pathsep.join([*add, env.get("PATH", "")])
            if dotnet["python_exe"] is not None and not env.get("EMSDK_PYTHON"):
                env["EMSDK_PYTHON"] = str(dotnet["python_exe"])
            if dotnet["cache_dir"] is not None and not env.get("EM_CACHE"):
                env["EM_CACHE"] = str(dotnet["cache_dir"])
                env["EM_FROZEN_CACHE"] = "1"
            if not env.get("EM_CONFIG"):
                node_exe = shutil.which("node", path=env["PATH"]) or "node"
                cfg_path = out / ".emscripten"
                cfg_lines = [
                    f"LLVM_ROOT = r'{dotnet['llvm_dir'] or dotnet['em_dir']}'",
                    f"BINARYEN_ROOT = r'{dotnet['em_dir'].parent}'",
                    f"NODE_JS = r'{node_exe}'",
                ]
                if dotnet["cache_dir"] is not None:
                    cfg_lines.append(f"CACHE = r'{dotnet['cache_dir']}'")
                    cfg_lines.append("FROZEN_CACHE = True")
                cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8")
                env["EM_CONFIG"] = str(cfg_path)
    return env


def run_checked(cmd: list[str], env: dict[str, str], cwd: Path | None = None) -> subprocess.CompletedProcess:
    res = subprocess.run(cmd, env=env, cwd=cwd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"command failed ({res.returncode}): {' '.join(cmd)}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )
    return res


def check_adr0012_zero_stl() -> list[str]:
    checked = []
    targets = [
        *sorted((ROOT / "engine/vfx/analytic").glob("*.hpp")),
        *sorted((ROOT / "engine/vfx/analytic").glob("*.cpp")),
        ROOT / "engine/runtime_2d/vfx_canvas_output.hpp",
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
        HERE / "test_p17_analytic.cpp",
    ]
    for path in targets:
        text = path.read_text(encoding="utf-8")
        m = FORBIDDEN_STL_RE.search(text)
        if m:
            raise RuntimeError(f"ADR-0012 STL violation in {path}: {m.group(0)}")
        checked.append(str(path.relative_to(ROOT)).replace("\\", "/"))
    return checked


def validate_analytic_shaders(env: dict[str, str], out: Path) -> dict:
    shader_dir = ROOT / "engine/vfx/analytic/shaders"
    manifest_path = shader_dir / "analytic_shader_passes.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("fragmentVersion") != 1 or not manifest.get("graphicsPasses"):
        raise RuntimeError("invalid analytic_shader_passes.json fragmentVersion or empty graphicsPasses")

    seen_materials = set()
    for p in manifest["graphicsPasses"]:
        mat_id = p["materialId"]
        seen_materials.add(mat_id)
        vl = p["state"]["vertexLayout"]
        if vl["buffers"] != [[0, 20, False], [1, 64, True]]:
            raise RuntimeError(f"{mat_id}: unexpected dual-stream buffer layout {vl['buffers']}")
        attrs = {a[0]: a for a in vl["attributes"]}
        for loc in (6, 7, 8, 9):
            if loc not in attrs or attrs[loc][2] != "Uint32":
                raise RuntimeError(f"{mat_id}: loc {loc} must be Uint32")
        for stage_key in ("vertex", "fragment"):
            src_file = shader_dir / p[stage_key][1]
            if not src_file.is_file():
                raise RuntimeError(f"{mat_id}: missing shader source {src_file}")

    expected_mats = {
        "VfxAnalytic.QuadAlpha",
        "VfxAnalytic.QuadAdditive",
        "VfxAnalytic.QuadDiagnostic",
        "VfxAnalytic.MeshAlpha",
    }
    if not expected_mats.issubset(seen_materials):
        raise RuntimeError(f"missing analytic shader passes: {expected_mats - seen_materials}")

    # Validate directly via P08 fragment entrypoint (engine/runtime_2d/shaders/compile_shaders.py)
    p08_script = ROOT / "engine/runtime_2d/shaders/compile_shaders.py"
    p08_fragment_status = "p08_compile_shaders_missing"
    if p08_script.is_file():
        run_checked(
            [sys.executable, "-B", str(p08_script), "--validate-manifests", "--fragment", str(manifest_path)],
            env=env,
            cwd=ROOT,
        )
        p08_fragment_status = "validated_via_p08_fragment_entry"

    # Compile & validate Slang shaders -> SPIR-V 1.3 (spirv-val vulkan1.1) -> GLSL ES 3.00 (spirv-cross)
    slangc = shutil.which("slangc", path=env.get("PATH", ""))
    spirv_val = shutil.which("spirv-val", path=env.get("PATH", ""))
    spirv_cross = shutil.which("spirv-cross", path=env.get("PATH", ""))
    slang_status = "slangc_not_found_skipped"
    es300_checked = []
    if slangc:
        spv_dir = out / "spv"
        spv_dir.mkdir(parents=True, exist_ok=True)
        for fname, entry, stage in (
            ("particle_analytic_quad.slang", "vertexMain", "vertex"),
            ("particle_analytic_quad.slang", "fragmentMain", "fragment"),
            ("particle_analytic_quad.slang", "diagnosticFragmentMain", "fragment"),
            ("particle_analytic_mesh.slang", "vertexMain", "vertex"),
            ("particle_analytic_mesh.slang", "fragmentMain", "fragment"),
        ):
            spv_out = spv_dir / f"{Path(fname).stem}_{entry}.spv"
            run_checked(
                [
                    slangc,
                    str(shader_dir / fname),
                    "-target",
                    "spirv",
                    "-profile",
                    "spirv_1_3",
                    "-entry",
                    entry,
                    "-stage",
                    stage,
                    "-fvk-use-entrypoint-name",
                    "-o",
                    str(spv_out),
                ],
                env=env,
            )
            if spirv_val:
                run_checked([spirv_val, "--target-env", "vulkan1.1", str(spv_out)], env=env)
            if spirv_cross:
                es_out = spv_dir / f"{Path(fname).stem}_{entry}.es300.glsl"
                run_checked(
                    [spirv_cross, str(spv_out), "--es", "--version", "300", "--remove-unused-variables", "--output", str(es_out)],
                    env=env,
                )
                es_text = es_out.read_text(encoding="utf-8")
                if "#version 300 es" not in es_text:
                    raise RuntimeError(f"GLSL ES 3.00 missing version header for {fname}:{entry}")
                es300_checked.append(f"{fname}:{entry}")
        slang_status = "compiled_spirv13_validated_and_es300_ok" if (spirv_val and spirv_cross) else "compiled_spirv_1_3_ok"

    return {
        "manifest": str(manifest_path.relative_to(ROOT)).replace("\\", "/"),
        "passCount": len(manifest["graphicsPasses"]),
        "materials": sorted(seen_materials),
        "p08FragmentValidation": p08_fragment_status,
        "slangCompile": slang_status,
        "es300Stages": es300_checked,
    }


def build_and_run_cpp(env: dict[str, str], out: Path) -> dict:
    emxx = shutil.which("em++", path=env.get("PATH", ""))
    node = shutil.which("node", path=env.get("PATH", ""))
    if not emxx:
        raise RuntimeError("em++ not found in PATH or toolchain roots")
    if not node:
        raise RuntimeError("node not found in PATH")

    obj_dir = out / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    inc_foundation = ["-I" + str(ROOT / "engine/foundation")]
    inc_rhi = [*inc_foundation, "-I" + str(ROOT / "engine/rendering/rhi")]
    inc_vfx = [*inc_rhi, "-I" + str(ROOT / "engine/vfx"), "-I" + str(ROOT / "engine/vfx/data")]
    inc_analytic = [*inc_vfx, "-I" + str(ROOT / "engine/vfx/analytic")]
    inc_scene = [*inc_foundation, "-I" + str(ROOT / "engine/scene")]
    inc_cam = [*inc_foundation, "-I" + str(ROOT / "engine/camera/2d")]
    inc_rcore = [*inc_rhi, "-I" + str(ROOT / "engine/rendering")]
    inc_r2d = [
        *inc_rhi,
        "-I" + str(ROOT / "engine/scene"),
        "-I" + str(ROOT / "engine/camera/2d"),
        "-I" + str(ROOT / "engine/rendering"),
        "-I" + str(ROOT / "engine/rendering/renderer_2d"),
    ]
    inc_all = [*inc_analytic, *inc_r2d, "-I" + str(ROOT / "engine/runtime_2d")]

    sources: list[tuple[Path, list[str]]] = []
    # Foundation sources
    for p in sorted((ROOT / "engine/foundation").rglob("*.cpp")):
        if "tests" in p.parts:
            continue
        sources.append((p, inc_foundation))
    # RHI core + null backend sources
    rhi_root = ROOT / "engine/rendering/rhi"
    for p in sorted(rhi_root.rglob("*.cpp")):
        if "tests" in p.parts:
            continue
        if "backends" in p.parts and "null" not in p.parts:
            continue
        if "compute" in p.parts:
            continue
        sources.append((p, inc_rhi))
    # Scene + Camera2D + Renderer2D (needed by vfx_canvas_output.cpp)
    for p in sorted((ROOT / "engine/scene").rglob("*.cpp")):
        if "tests" in p.parts or "presentation" in p.parts:
            continue
        sources.append((p, inc_scene))
    for p in sorted((ROOT / "engine/camera/2d").rglob("*.cpp")):
        if "tests" in p.parts:
            continue
        sources.append((p, inc_cam))
    for name in ("canvas_composer.cpp", "graphics2d.cpp"):
        p = ROOT / "engine/rendering/renderer_2d" / name
        if p.is_file():
            sources.append((p, inc_r2d))
    # VFX core + P17 analytic + vfx_canvas_output + P17 test
    for name in ("particle_buffer.cpp", "emitter.cpp", "vfx_system.cpp"):
        sources.append((ROOT / "engine/vfx" / name, inc_vfx))
    for p in sorted((ROOT / "engine/vfx/analytic").glob("*.cpp")):
        sources.append((p, inc_analytic))
    sources.append((ROOT / "engine/runtime_2d/vfx_canvas_output.cpp", inc_all))
    sources.append((HERE / "test_p17_analytic.cpp", inc_all))

    p17_sources = {
        *(ROOT / "engine/vfx/analytic").glob("*.cpp"),
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
        HERE / "test_p17_analytic.cpp",
    }

    def compile_one(item: tuple[int, Path, list[str]]) -> Path:
        idx, src, incs = item
        obj = obj_dir / f"{idx:03d}_{src.stem}.o"
        if obj.is_file() and src not in p17_sources and obj.stat().st_mtime >= src.stat().st_mtime:
            return obj
        cmd = [emxx, *FLAGS, *incs, "-c", str(src), "-o", str(obj)]
        run_checked(cmd, env=env)
        return obj

    indexed = [(i, src, incs) for i, (src, incs) in enumerate(sources)]
    max_workers = min(8, os.cpu_count() or 4)
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        objs = list(pool.map(compile_one, indexed))

    exe_js = out / "test_p17_analytic.js"
    run_checked([emxx, *WASM_LINK_FLAGS, *[str(o) for o in objs], "-o", str(exe_js)], env=env)
    run_res = run_checked([node, str(exe_js)], env=env)

    # Standalone header compile check (CPP_STYLE §7) for all P17 public headers
    hdr_dir = out / "hdr_check"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    standalone_headers = [
        ("analytic/analytic_types.hpp", inc_analytic),
        ("analytic/analytic_curve_table.hpp", inc_analytic),
        ("analytic/analytic_eval.hpp", inc_analytic),
        ("analytic/analytic_birth_page.hpp", inc_analytic),
        ("analytic/analytic_runtime.hpp", inc_analytic),
        ("vfx_canvas_output.hpp", inc_all),
    ]
    def check_header(item: tuple[int, str, list[str]]) -> str:
        idx, hdr, incs = item
        src = hdr_dir / f"hdr_{idx}.cpp"
        src.write_text(f'#include "{hdr}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        run_checked([emxx, *FLAGS, *incs, "-fsyntax-only", str(src)], env=env)
        return hdr

    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        checked_hdrs = list(pool.map(check_header, [(i, h, inc) for i, (h, inc) in enumerate(standalone_headers)]))

    return {
        "compiler": emxx,
        "node": node,
        "objectCount": len(objs),
        "standaloneHeadersChecked": checked_hdrs,
        "executable": str(exe_js),
        "stdout": run_res.stdout.strip(),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and run P17 Analytic GPU Particle verification")
    default_out = Path(os.environ.get("TEMP", ".")) / "nova-swarm-p17"
    parser.add_argument("--output", type=Path, default=default_out, help="Out-of-tree build & artifact directory")
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = prepare_env(out)

    stl_checked = check_adr0012_zero_stl()
    shader_info = validate_analytic_shaders(env, out)
    cpp_info = build_and_run_cpp(env, out)

    summary = {
        "package": "P17",
        "status": "PASS",
        "adr0012CheckedFiles": stl_checked,
        "shaders": shader_info,
        "cppTest": cpp_info,
    }
    summary_path = out / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(cpp_info["stdout"])
    print(f"Summary written to: {summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
