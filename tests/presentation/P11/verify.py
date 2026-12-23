#!/usr/bin/env python3
"""Standalone verification runner for P11 (Renderer2D sorting groups, materials, masking, dual streams, TD-020)."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P11_ROOT = Path(__file__).resolve().parent

STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)


def wrap_cmd(cmd):
    values = [str(c) for c in cmd]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def run_step(label: str, cmd, cwd=None, timeout=300):
    values = wrap_cmd(cmd)
    print(f"RUN  {label}: {' '.join(values)}")
    proc = subprocess.run(
        values,
        cwd=str(cwd) if cwd else None,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    if proc.stdout.strip():
        print(proc.stdout.strip())
    if proc.returncode != 0:
        if proc.stderr.strip():
            print(proc.stderr.strip(), file=sys.stderr)
        raise RuntimeError(f"{label} failed with exit code {proc.returncode}")
    print(f"PASS {label}")
    return proc


def configure_emscripten(output: Path):
    if shutil.which("em++") is not None and os.environ.get("EM_CACHE"):
        return
    cache = (output / "em_cache").resolve()
    if cache.is_relative_to(REPO_ROOT):
        raise ValueError("EM_CACHE must be outside repository")
    # Prefer prebuilt frozen dotnet Emscripten pack if em++ is not already configured in environment.
    if shutil.which("em++") is None:
        dotnet_root = Path("C:/Program Files/dotnet/packs")
        sdk_candidates = sorted(dotnet_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"))
        cache_candidates = sorted(dotnet_root.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64/*/tools/emscripten/cache"))
        py_candidates = sorted(dotnet_root.glob("Microsoft.NET.Runtime.Emscripten.*.Python.win-x64/*/tools/python.exe"))
        if sdk_candidates and cache_candidates:
            dn_base = sdk_candidates[-1]
            dn_cache = cache_candidates[-1]
            em_cfg = output / "emconfig.py"
            em_cfg.write_text(
                f"LLVM_ROOT = r'{dn_base / 'bin'}'\n"
                f"BINARYEN_ROOT = r'{dn_base}'\n"
                f"NODE_JS = r'{shutil.which('node') or 'node'}'\n"
                f"CACHE = r'{dn_cache}'\n"
                "FROZEN_CACHE = True\n",
                encoding="ascii",
                newline="\n",
            )
            os.environ["EM_CONFIG"] = str(em_cfg)
            os.environ["EM_CACHE"] = str(dn_cache)
            os.environ["EM_FROZEN_CACHE"] = "1"
            if py_candidates:
                os.environ["EMSDK_PYTHON"] = str(py_candidates[-1])
            os.environ["PATH"] = os.pathsep.join(
                [str(dn_base / "emscripten"), str(dn_base / "bin"), os.environ.get("PATH", "")]
            )
            return
    cache.mkdir(parents=True, exist_ok=True)
    os.environ["EM_CACHE"] = str(cache)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--skip-existing-r2d", action="store_true")
    parser.add_argument("--include-scripts-unittest", action="store_true")
    args = parser.parse_args(argv)

    output = args.output.resolve()
    if output.is_relative_to(REPO_ROOT):
        parser.error("--output must be outside the repository")
    output.mkdir(parents=True, exist_ok=True)
    configure_emscripten(output)

    emxx = shutil.which("em++")
    nm = shutil.which("llvm-nm") or shutil.which("emnm")
    node = shutil.which("node")
    if not emxx or not nm or not node:
        raise RuntimeError(f"Missing required tools: em++={emxx}, nm={nm}, node={node}")

    obj_dir = output / "p11_obj"
    bin_dir = output / "p11_bin"
    obj_dir.mkdir(parents=True, exist_ok=True)
    bin_dir.mkdir(parents=True, exist_ok=True)

    inc_flags = [
        f"-I{REPO_ROOT / d}"
        for d in (
            "engine/foundation",
            "engine/platform/core",
            "engine/kernel/core",
            "engine/kernel/jobs",
            "engine/scene",
            "engine/camera/2d",
            "engine/rendering/rhi",
            "engine/rendering",
            "engine/rendering/renderer_2d",
        )
    ]
    compile_flags = [
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-exceptions",
        "-fno-rtti",
        "-ffp-contract=off",
    ]
    dep_sources = [
        "engine/foundation/nova_foundation.cpp",
        "engine/scene/world/entity.cpp",
        "engine/scene/world/world.cpp",
        "engine/scene/world/world_sync.cpp",
        "engine/scene/hierarchy/hierarchy.cpp",
        "engine/camera/2d/screen_adapter.cpp",
        "engine/camera/2d/camera2d_controller.cpp",
        "engine/camera/2d/camera2d_system.cpp",
        "engine/rendering/rhi/device/rhi_types.cpp",
        "engine/rendering/rhi/device/device_base.cpp",
        "engine/rendering/rhi/device/release_owner.cpp",
        "engine/rendering/rhi/resources/format.cpp",
        "engine/rendering/rhi/resources/descriptors.cpp",
        "engine/rendering/rhi/resources/upload_ring.cpp",
        "engine/rendering/rhi/resources/deferred_deletion.cpp",
        "engine/rendering/rhi/binding/binding.cpp",
        "engine/rendering/rhi/binding/pipeline.cpp",
        "engine/rendering/rhi/binding/pipeline_cache.cpp",
        "engine/rendering/rhi/commands/command_stream.cpp",
        "engine/rendering/rhi/commands/command_encoder.cpp",
        "engine/rendering/rhi/sync/barrier_compiler.cpp",
        "engine/rendering/rhi/sync/tracker.cpp",
        "engine/rendering/rhi/backends/null/null_device.cpp",
        "engine/rendering/core/viewport.cpp",
        "engine/rendering/core/canvas.cpp",
        "engine/rendering/core/render_target.cpp",
        "engine/rendering/core/pipeline_cache.cpp",
        "engine/rendering/core/render_pipeline.cpp",
    ]
    r2d_sources = [
        "engine/rendering/renderer_2d/graphics2d.cpp",
        "engine/rendering/renderer_2d/canvas_composer.cpp",
        "engine/rendering/renderer_2d/batcher2d.cpp",
        "engine/rendering/renderer_2d/batch_frames2d.cpp",
        "engine/rendering/renderer_2d/debug_draw2d.cpp",
        "engine/rendering/renderer_2d/material_slots2d.cpp",
        "engine/rendering/renderer_2d/material_params2d.cpp",
        "engine/rendering/renderer_2d/sorting_group2d.cpp",
        "engine/rendering/renderer_2d/mask_clip2d.cpp",
        "engine/rendering/renderer_2d/texture_view_cache2d.cpp",
    ]
    p11_test_src = "tests/presentation/P11/test_p11_renderer2d.cpp"

    all_srcs = dep_sources + r2d_sources + [p11_test_src]
    all_objs = [obj_dir / f"{idx:02d}_{Path(rel).stem}.cpp.o" for idx, rel in enumerate(all_srcs)]
    own_objs = [all_objs[idx] for idx, rel in enumerate(all_srcs) if rel in r2d_sources or rel == p11_test_src]

    def compile_one(idx_rel):
        idx, rel = idx_rel
        obj = all_objs[idx]
        # A .cpp timestamp alone cannot validate the included headers or toolchain.
        run_step(f"compile_{idx:02d}_{Path(rel).stem}", [emxx, *compile_flags, *inc_flags, "-c", REPO_ROOT / rel, "-o", obj])

    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(compile_one, enumerate(all_srcs)))

    js_out = bin_dir / "nova_p11_renderer2d_tests.js"
    run_step(
        "link_p11_tests",
        [
            emxx,
            "-O2",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sSTACK_OVERFLOW_CHECK=2",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sSTACK_SIZE=262144",
            *all_objs,
            "-o",
            js_out,
        ],
    )

    test_proc = run_step("run_p11_tests", [node, js_out])
    if "failures=0 failed_cases=0" not in test_proc.stdout:
        raise RuntimeError("P11 tests did not report zero failures")

    # ADR-0012 STL zero-container symbol check on all Renderer2D + P11 test objects.
    nm_proc = run_step("nm_stl_check", [nm, "-C", *own_objs])
    if STL_CONTAINER_SYMBOL_PATTERN.search(nm_proc.stdout):
        raise RuntimeError("Forbidden STL container symbol detected in Renderer2D or P11 test objects!")
    print("PASS ADR-0012 zero-STL container check on Renderer2D + P11 objects")

    # Compile & run existing Renderer2D test suite & purity probe reusing compiled objects.
    if not args.skip_existing_r2d:
        base_objs = all_objs[:-1]  # dep_sources + r2d_sources (excluding test_p11_renderer2d.cpp.o)
        # Match nova_scene_extract_2d in the regular build. The bridge is a
        # private test dependency, not part of Renderer2D or its purity probe.
        bridge_dir = REPO_ROOT / "engine/runtime_2d/scene_extract"
        bridge_obj = obj_dir / "scene_extract.cpp.o"
        run_step("compile_scene_extract", [emxx, *compile_flags, *inc_flags, "-c",
                                           bridge_dir / "scene_extract.cpp", "-o", bridge_obj])
        r2d_test_srcs = [
            ("nova_renderer_2d_tests", "engine/rendering/renderer_2d/tests/test_renderer2d.cpp",
             [f"-I{bridge_dir}"], ["-sSTACK_SIZE=131072", bridge_obj]),
            ("nova_renderer_2d_purity_probe", "engine/rendering/renderer_2d/tests/purity_probe.cpp", [], []),
        ]
        for target_name, rel_src, extra_inc, extra_link in r2d_test_srcs:
            t_obj = obj_dir / f"{target_name}.cpp.o"
            run_step(f"compile_{target_name}", [emxx, *compile_flags, *inc_flags, *extra_inc,
                                                "-c", REPO_ROOT / rel_src, "-o", t_obj])
            objects = [t_obj, bridge_obj] if extra_inc else [t_obj]
            symbols = run_step(f"nm_{target_name}", [nm, "-C", *objects])
            if STL_CONTAINER_SYMBOL_PATTERN.search(symbols.stdout):
                raise RuntimeError(f"Forbidden STL container symbol detected in {target_name} or its bridge")
            t_js = bin_dir / f"{target_name}.js"
            run_step(
                f"link_{target_name}",
                [
                    emxx,
                    "-O2",
                    "-sENVIRONMENT=node",
                    "-sWASM_ASYNC_COMPILATION=0",
                    "-sEXIT_RUNTIME=1",
                    "-sSTACK_OVERFLOW_CHECK=2",
                    "-sALLOW_MEMORY_GROWTH=1",
                    *extra_link,
                    *base_objs,
                    t_obj,
                    "-o",
                    t_js,
                ],
            )
            t_run = run_step(f"run_{target_name}", [node, t_js])
            if target_name == "nova_renderer_2d_tests" and "failures=0 failed_cases=0" not in t_run.stdout:
                raise RuntimeError("Existing nova_renderer_2d_tests reported failures!")

        # Standalone public header compilation check for all P11-owned renderer_2d headers.
        r2d_dir = REPO_ROOT / "engine/rendering/renderer_2d"
        probes_dir = output / "header_probes"
        probes_dir.mkdir(parents=True, exist_ok=True)
        headers = sorted(
            p.name for p in r2d_dir.glob("*.hpp")
        )

        def check_header(hdr_idx):
            idx, hdr = hdr_idx
            probe = probes_dir / f"hdr_{idx:02d}_{Path(hdr).stem}.cpp"
            probe.write_text(f'#include "{hdr}"\nint main() {{ return 0; }}\n', encoding="utf-8")
            run_step(f"standalone_header_{hdr}", [emxx, *compile_flags, *inc_flags, "-fsyntax-only", probe])

        with ThreadPoolExecutor(max_workers=6) as pool:
            list(pool.map(check_header, enumerate(headers)))

        # Repo-wide docs regression check (always) and optional scripts unittest.
        run_step("check_docs", [sys.executable, "-B", REPO_ROOT / "scripts/check_docs.py"], cwd=REPO_ROOT)
        if args.include_scripts_unittest:
            run_step(
                "scripts_unittest",
                [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
                cwd=REPO_ROOT,
            )

    print("RESULT PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
