#!/usr/bin/env python3
"""P17 Analytic GPU Particles & vfx_canvas_output verification harness.

Builds and runs test_p17_analytic.cpp out-of-tree in $TEMP/nova-swarm-p17 (or --output)
using Emscripten (em++) + Node, audits ADR-0012 zero-STL-container compliance on P17 files,
and validates engine/vfx/analytic/shaders/ Slang sources & P08 fragment manifest.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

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

FORBIDDEN_STL_INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*[<"]\s*('
    r"vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|forward_list|deque|queue|stack|flat_map|flat_set|"
    r"memory|functional|algorithm|iterator|numeric|ranges|"
    r"sstream|iostream|fstream|ostream|istream|streambuf|ios|iosfwd|iomanip|strstream|"
    r"optional|variant|any|expected|span|mdspan|array|tuple|regex|bitset|valarray|"
    r"format|print|filesystem|chrono|random|thread|jthread|future|shared_mutex|"
    r"exception|stdexcept|typeinfo|source_location|stacktrace"
    r')\s*[>"]'
)

FORBIDDEN_STL_TOKEN_RE = re.compile(
    r"\busing\s+namespace\s+std\b|"
    r"\bstd\s*::\s*("
    r"vector|string|wstring|u8string|u16string|u32string|string_view|"
    r"map|multimap|unordered_map|unordered_multimap|set|multiset|unordered_set|unordered_multiset|"
    r"list|forward_list|deque|queue|priority_queue|stack|"
    r"unique_ptr|shared_ptr|weak_ptr|make_unique|make_shared|allocator|"
    r"function|bind|optional|variant|any|expected|span|array|tuple|pair|regex|"
    r"cout|cerr|clog|cin|stringstream|ostringstream|istringstream|ifstream|ofstream|fstream|"
    r"sort|stable_sort|find|find_if|transform|accumulate|for_each|copy|fill|"
    r"exception|runtime_error|logic_error|out_of_range|invalid_argument|bad_alloc"
    r")\b"
)

CPP_STRIP_RE = re.compile(
    r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)


def strip_cpp_comments_and_strings(text: str) -> str:
    def _preserve_newlines(match: re.Match[str]) -> str:
        return "\n" * match.group(0).count("\n")

    return CPP_STRIP_RE.sub(_preserve_newlines, text)


def validate_out_of_tree(out: Path) -> None:
    root_norm = os.path.normcase(str(ROOT.resolve()))
    out_norm = os.path.normcase(str(out.resolve()))
    try:
        common = os.path.commonpath([root_norm, out_norm])
    except ValueError:
        return
    if common == root_norm:
        raise ValueError(f"--output must be strictly out-of-tree (outside {ROOT}), got {out}")


def check_no_in_tree_pycache() -> None:
    leaks: list[str] = []
    for p in sorted(HERE.rglob("*")):
        if "__pycache__" in p.parts or p.suffix in (".pyc", ".pyo"):
            leaks.append(str(p.relative_to(ROOT)).replace("\\", "/"))
    if leaks:
        raise RuntimeError(f"in-tree Python bytecode pollution detected under {HERE}: {', '.join(leaks)}")


def load_strict_json(path: Path) -> dict:
    if not path.is_file():
        raise RuntimeError(f"required JSON file missing: {path}")
    raw = path.read_bytes()
    if raw.startswith(b"\xef\xbb\xbf"):
        raise RuntimeError(f"{path}: UTF-8 BOM is forbidden")

    def _reject_dup(pairs: list[tuple[str, object]]) -> dict[str, object]:
        out_obj: dict[str, object] = {}
        for k, v in pairs:
            if k in out_obj:
                raise RuntimeError(f"{path}: duplicate JSON key '{k}'")
            out_obj[k] = v
        return out_obj

    def _reject_non_finite(token: str) -> object:
        raise RuntimeError(f"{path}: non-finite numeric constant '{token}'")

    parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=_reject_dup, parse_constant=_reject_non_finite)
    if not isinstance(parsed, dict):
        raise RuntimeError(f"{path}: top-level JSON value must be an object")
    return parsed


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
    tc_candidates.append(Path(r"C:\nv41sdk"))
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
        if not env.get("EM_CACHE"):
            for cache_sub in ("emsdk/install/emscripten/cache", "emsdk/cache"):
                if (tc / cache_sub).is_dir():
                    env["EM_CACHE"] = str(tc / cache_sub)
                    break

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
    analytic_dir = ROOT / "engine/vfx/analytic"
    if not analytic_dir.is_dir():
        raise RuntimeError(f"missing P17 analytic directory: {analytic_dir}")
    analytic_files = sorted(p for p in analytic_dir.rglob("*") if p.is_file() and p.suffix in (".hpp", ".cpp", ".h"))
    if not analytic_files:
        raise RuntimeError(f"no C++ files discovered under {analytic_dir}")

    required_files = [
        ROOT / "engine/runtime_2d/vfx_canvas_output.hpp",
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
        ROOT / "engine/vfx/vfx_cpu_runtime.hpp",
        ROOT / "engine/vfx/vfx_cpu_runtime.cpp",
        ROOT / "engine/vfx/vfx_plan.hpp",
        ROOT / "engine/vfx/vfx_plan.cpp",
        ROOT / "engine/vfx/data/nef1_format.hpp",
        ROOT / "engine/vfx/data/nef1_reader.cpp",
        HERE / "test_p17_analytic.cpp",
    ]
    missing = [str(p.relative_to(ROOT)).replace("\\", "/") for p in required_files if not p.is_file()]
    if missing:
        raise RuntimeError(f"ADR-0012 scan missing required files: {', '.join(missing)}")

    targets = [*analytic_files, *required_files]
    checked: list[str] = []
    violations: list[str] = []
    for path in targets:
        rel = str(path.relative_to(ROOT)).replace("\\", "/")
        text = path.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), start=1):
            m_inc = FORBIDDEN_STL_INCLUDE_RE.search(line)
            if m_inc:
                violations.append(f"{rel}:{lineno}: forbidden STL include `{m_inc.group(0).strip()}`")
        stripped = strip_cpp_comments_and_strings(text)
        for lineno, line in enumerate(stripped.splitlines(), start=1):
            for m_tok in FORBIDDEN_STL_TOKEN_RE.finditer(line):
                violations.append(f"{rel}:{lineno}: forbidden STL token `{m_tok.group(0).strip()}`")
        checked.append(rel)

    if violations:
        raise RuntimeError("ADR-0012 zero-STL violations detected:\n  " + "\n  ".join(violations))
    return checked


def validate_analytic_shaders(env: dict[str, str], out: Path) -> dict:
    shader_dir = ROOT / "engine/vfx/analytic/shaders"
    manifest_path = shader_dir / "analytic_shader_passes.json"
    manifest = load_strict_json(manifest_path)
    graphics_passes = manifest.get("graphicsPasses")
    if manifest.get("fragmentVersion") != 1 or not isinstance(graphics_passes, list) or not graphics_passes:
        raise RuntimeError("invalid analytic_shader_passes.json fragmentVersion or empty graphicsPasses")

    seen_materials: set[str] = set()
    for p in graphics_passes:
        mat_id = p["materialId"]
        if mat_id in seen_materials:
            raise RuntimeError(f"duplicate materialId in analytic_shader_passes.json: {mat_id}")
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
        raise RuntimeError(f"missing analytic shader passes: {sorted(expected_mats - seen_materials)}")

    # Fail-closed: validate directly via P08 fragment entrypoint (engine/runtime_2d/shaders/compile_shaders.py)
    p08_script = ROOT / "engine/runtime_2d/shaders/compile_shaders.py"
    if not p08_script.is_file():
        raise RuntimeError(f"required P08 shader manifest validator missing: {p08_script}")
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
    es300_checked: list[str] = []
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
            src_slang = shader_dir / fname
            if not src_slang.is_file():
                raise RuntimeError(f"missing Slang shader source: {src_slang}")
            spv_out = spv_dir / f"{Path(fname).stem}_{entry}.spv"
            run_checked(
                [
                    slangc,
                    str(src_slang),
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
        "passCount": len(graphics_passes),
        "materials": sorted(seen_materials),
        "p08FragmentValidation": p08_fragment_status,
        "slangCompile": slang_status,
        "es300Stages": es300_checked,
    }


def _require_source(path: Path) -> Path:
    if not path.is_file():
        raise RuntimeError(f"required C++ source file missing: {path}")
    return path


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
    inc_r2d = [
        *inc_rhi,
        "-I" + str(ROOT / "engine/scene"),
        "-I" + str(ROOT / "engine/camera/2d"),
        "-I" + str(ROOT / "engine/rendering"),
        "-I" + str(ROOT / "engine/rendering/renderer_2d"),
    ]
    inc_all = [*inc_analytic, *inc_r2d, "-I" + str(ROOT / "engine/runtime_2d")]

    engine_sources: list[tuple[Path, list[str]]] = []
    # Foundation sources
    foundation_srcs = [p for p in sorted((ROOT / "engine/foundation").rglob("*.cpp")) if "tests" not in p.parts]
    if not foundation_srcs:
        raise RuntimeError("no foundation C++ sources discovered")
    for p in foundation_srcs:
        engine_sources.append((p, inc_foundation))
    # RHI core + null backend sources
    rhi_root = ROOT / "engine/rendering/rhi"
    rhi_srcs = [
        p
        for p in sorted(rhi_root.rglob("*.cpp"))
        if "tests" not in p.parts and not ("backends" in p.parts and "null" not in p.parts) and "compute" not in p.parts
    ]
    if not rhi_srcs:
        raise RuntimeError("no RHI C++ sources discovered")
    for p in rhi_srcs:
        engine_sources.append((p, inc_rhi))
    # Scene + Camera2D + Renderer2D (needed by vfx_canvas_output.cpp)
    for p in sorted((ROOT / "engine/scene").rglob("*.cpp")):
        if "tests" in p.parts or "presentation" in p.parts:
            continue
        engine_sources.append((p, inc_scene))
    for p in sorted((ROOT / "engine/camera/2d").rglob("*.cpp")):
        if "tests" in p.parts:
            continue
        engine_sources.append((p, inc_cam))
    for name in ("canvas_composer.cpp", "graphics2d.cpp"):
        engine_sources.append((_require_source(ROOT / "engine/rendering/renderer_2d" / name), inc_r2d))

    # VFX core (including vfx_cpu_runtime.cpp + vfx_plan.cpp + data/nef1_reader.cpp so
    # vfx_canvas_output.cpp -> nova::vfx::VfxChannelRngWord always resolves cleanly)
    vfx_core_rel = (
        "particle_buffer.cpp",
        "emitter.cpp",
        "vfx_system.cpp",
        "data/nef1_reader.cpp",
        "vfx_plan.cpp",
        "vfx_cpu_runtime.cpp",
    )
    for rel in vfx_core_rel:
        engine_sources.append((_require_source(ROOT / "engine/vfx" / rel), inc_vfx))

    analytic_srcs = sorted((ROOT / "engine/vfx/analytic").glob("*.cpp"))
    if not analytic_srcs:
        raise RuntimeError("no P17 analytic C++ sources discovered")
    for p in analytic_srcs:
        engine_sources.append((p, inc_analytic))
    engine_sources.append((_require_source(ROOT / "engine/runtime_2d/vfx_canvas_output.cpp"), inc_all))

    test_src = _require_source(HERE / "test_p17_analytic.cpp")
    sources: list[tuple[Path, list[str]]] = [*engine_sources, (test_src, inc_all)]

    p17_always_rebuild = {
        *analytic_srcs,
        ROOT / "engine/vfx/vfx_cpu_runtime.cpp",
        ROOT / "engine/vfx/vfx_plan.cpp",
        ROOT / "engine/vfx/data/nef1_reader.cpp",
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
        test_src,
    }

    def compile_one(item: tuple[int, Path, list[str]]) -> Path:
        idx, src, incs = item
        obj = obj_dir / f"{idx:03d}_{src.stem}.o"
        if obj.is_file() and src not in p17_always_rebuild and obj.stat().st_mtime >= src.stat().st_mtime:
            return obj
        cmd = [emxx, *FLAGS, *incs, "-c", str(src), "-o", str(obj)]
        run_checked(cmd, env=env)
        return obj

    indexed = [(i, src, incs) for i, (src, incs) in enumerate(sources)]
    max_workers = min(8, os.cpu_count() or 4)
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        objs = list(pool.map(compile_one, indexed))

    engine_objs = objs[:-1]
    exe_js = out / "test_p17_analytic.js"
    run_checked([emxx, *WASM_LINK_FLAGS, *[str(o) for o in objs], "-o", str(exe_js)], env=env)
    run_res = run_checked([node, str(exe_js)], env=env)
    stdout_text = run_res.stdout.strip()
    if "PASS: P17 analytic GPU particle tests passed" not in stdout_text or "activeBytes=0" not in stdout_text:
        raise RuntimeError(f"P17 test executable exited 0 without expected PASS/zero-leak marker:\n{stdout_text}")

    # Explicit non-GC link + runtime probe verifying vfx_canvas_output::EvaluateVfxFlipbook ->
    # nova::vfx::VfxChannelRngWord (engine/vfx/vfx_cpu_runtime.cpp) resolves and matches spec vector.
    link_probe_src = out / "p17_vfx_link_probe.cpp"
    link_probe_src.write_text(
        '#include "vfx_canvas_output.hpp"\n'
        '#include "vfx_cpu_runtime.hpp"\n'
        "int main() {\n"
        "    if (nova::vfx::VfxChannelRngWord(1u, 7u, 0u, 1u) != 0x937b451du) return 1;\n"
        "    nova::runtime2d::VfxFlipbookParams fb{};\n"
        "    fb.cols = 4u;\n"
        "    fb.rows = 2u;\n"
        "    fb.frameCount = 8u;\n"
        "    fb.startFrame = 0u;\n"
        "    fb.fps = 10.0f;\n"
        "    fb.useFps = true;\n"
        "    fb.loop = true;\n"
        "    fb.randomStart = true;\n"
        "    const auto ev = nova::runtime2d::EvaluateVfxFlipbook(fb, 0.25f, 0.5f, 1u, 7u, 0u);\n"
        "    return (ev.active && ev.cellIndex < 8u) ? 0 : 2;\n"
        "}\n",
        encoding="utf-8",
    )
    link_probe_obj = obj_dir / "p17_vfx_link_probe.o"
    link_probe_js = out / "p17_vfx_link_probe.js"
    run_checked([emxx, *FLAGS, *inc_all, "-c", str(link_probe_src), "-o", str(link_probe_obj)], env=env)
    run_checked(
        [emxx, *WASM_LINK_FLAGS, *[str(o) for o in engine_objs], str(link_probe_obj), "-o", str(link_probe_js)],
        env=env,
    )
    run_checked([node, str(link_probe_js)], env=env)

    # Standalone header compile check (CPP_STYLE §7) for all P17 public headers + vfx_canvas_output + vfx_cpu_runtime
    hdr_dir = out / "hdr_check"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    analytic_hdrs = sorted((ROOT / "engine/vfx/analytic").glob("*.hpp"))
    if not analytic_hdrs:
        raise RuntimeError("no P17 analytic headers found for standalone compile check")
    standalone_headers: list[tuple[str, list[str]]] = [
        (f"analytic/{h.name}", inc_analytic) for h in analytic_hdrs
    ]
    standalone_headers.append(("vfx_canvas_output.hpp", inc_all))
    standalone_headers.append(("vfx_cpu_runtime.hpp", inc_vfx))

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
        "compiledVfxCoreSources": [f"engine/vfx/{rel}" for rel in vfx_core_rel],
        "vfxChannelRngLinkProbe": "PASS",
        "standaloneHeadersChecked": checked_hdrs,
        "executable": str(exe_js),
        "stdout": stdout_text,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and run P17 Analytic GPU Particle verification")
    default_out = Path(os.environ.get("TEMP", ".")) / "nova-swarm-p17"
    parser.add_argument("--output", type=Path, default=default_out, help="Out-of-tree build & artifact directory")
    args = parser.parse_args()

    out = args.output.resolve()
    try:
        validate_out_of_tree(out)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    out.mkdir(parents=True, exist_ok=True)
    summary_path = out / "summary.json"
    if summary_path.exists():
        summary_path.unlink()

    try:
        check_no_in_tree_pycache()
        env = prepare_env(out)
        stl_checked = check_adr0012_zero_stl()
        shader_info = validate_analytic_shaders(env, out)
        cpp_info = build_and_run_cpp(env, out)
        check_no_in_tree_pycache()

        summary = {
            "package": "P17",
            "status": "PASS",
            "adr0012CheckedFiles": stl_checked,
            "shaders": shader_info,
            "cppTest": cpp_info,
        }
        summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(cpp_info["stdout"])
        print(f"Summary written to: {summary_path}")
        return 0
    except Exception as exc:
        print(f"FAIL: P17 verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
