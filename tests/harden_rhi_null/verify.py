#!/usr/bin/env python3
"""RHI NullDevice Validation Guards hardening & property regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_rhi_null/verify.py
All temporary builds and logs are written out-of-tree under:
    C:/AA/.temp/NovaEngine/unit-harden-12/ (or --output).
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-12")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl32|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|libegl|libgles|nova_(?:kernel|jobs|platform_core|scene|ui|script|asset|input|physics|save)|godot|webgpu)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "abort",
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_root:
        tc = Path(tc_root)
        extra = [
            str(p)
            for p in (
                tc / "emsdk" / "upstream" / "emscripten",
                tc / "emsdk" / "upstream" / "bin",
                tc / "emsdk" / "install" / "emscripten",
                tc / "emsdk" / "install" / "bin",
                tc,
            )
            if p.is_dir()
        ]
        if extra:
            existing = env.get("PATH", "")
            env["PATH"] = existing + (os.pathsep if existing else "") + os.pathsep.join(extra)
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def invoke(log_dir: Path, base_env: dict[str, str], *args, check: bool = True, timeout: int = 300):
    exe = shutil.which(str(args[0]), path=base_env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    env = dict(base_env, TEMP=str(log_dir), TMP=str(log_dir), PYTHONDONTWRITEBYTECODE="1")
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=log_dir,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    with (log_dir / "commands.log").open("a", encoding="utf-8") as log:
        print(f"> [{elapsed:.2f}s] {subprocess.list2cmdline(cmd)}", file=log)
        print(f"exit={run.returncode}", file=log)
        if run.stdout:
            print("STDOUT:\n" + run.stdout.rstrip(), file=log)
        if run.stderr:
            print("STDERR:\n" + run.stderr.rstrip(), file=log)
        print("", file=log)
    if check and run.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{run.stdout[-2500:]}\nSTDERR:\n{run.stderr[-2500:]}"
        )
    return run, elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def normalize_lines(text: str) -> list[str]:
    return text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines()


def check_stl_purity() -> None:
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|"
        r"algorithm|span|functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 2, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def run_sanitizer_selfcheck(out: Path, env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}

    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
            probe_dir,
            env,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
            check=False,
        )
        if comp.returncode != 0:
            err = (comp.stderr or comp.stdout).strip()
            raise RuntimeError(f"Unexpected sanitizer probe compile failure ({target} {mode}):\n{err}")

        run_defect, _ = invoke(probe_dir, env, "node", defect_out, check=False)
        combined = run_defect.stdout + "\n" + run_defect.stderr
        if run_defect.returncode == 0 or expected_msg not in combined:
            raise RuntimeError(
                f"Sanitizer probe failed to detect {mode} on {target} (exit={run_defect.returncode}):\n{combined}"
            )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            env,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(probe_dir, env, "node", clean_out, check=True)
        matched = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit_code": run_defect.returncode,
            "clean_exit_code": run_clean.returncode,
            "matched_diagnostic": matched,
        }
        print(
            f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_defect.returncode}, clean_exit={run_clean.returncode})",
            flush=True,
        )

    (out / "sanitizer_selfcheck.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    return results


def build_config(out: Path, env: dict[str, str], name: str, sanitizer: str = "") -> Path:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    cmake_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        build_dir,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
    invoke(out, env, *cmake_cmd)
    invoke(out, env, "cmake", "--build", build_dir)
    return build_dir


def check_binary_purity(out: Path, env: dict[str, str], build_dir: Path, name: str, sanitizer: str = "") -> dict:
    info: dict = {}
    map_path = build_dir / "harden_rhi_null.map"
    require(map_path.is_file(), f"Missing link map: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    forbidden_hits = sorted(set(m.group(0) for m in FORBIDDEN_LINK.finditer(map_text)))
    require(not forbidden_hits, f"Forbidden link references in {name}.map: {forbidden_hits}")
    info["map_bytes"] = len(map_text)
    info["forbidden_map_hits"] = forbidden_hits

    if not sanitizer:
        wasm_file = build_dir / "harden_rhi_null.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(out, env, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        names = sorted({item["name"] for item in imports})
        require(set(names).issubset(ALLOWED_WASM_IMPORTS), f"Unexpected WASM imports in {name}: {names}")
        info["wasm_imports"] = names

        nm_tool = shutil.which("llvm-nm", path=env.get("PATH")) or shutil.which("emnm", path=env.get("PATH"))
        obj_files = list(build_dir.rglob("harden_rhi_null.cpp.o")) + list(build_dir.rglob("harden_rhi_null.cpp.obj"))
        if nm_tool and obj_files:
            nm_run, _ = invoke(out, env, nm_tool, "-C", obj_files[0])
            stl_syms = [
                ln.strip()
                for ln in nm_run.stdout.splitlines()
                if re.search(r"\bstd::(?:__cxx11::)?(?:basic_string|vector|map|unordered_map|set|shared_ptr|unique_ptr|function)\b", ln)
            ]
            require(not stl_syms, f"Unexpected STL symbols in {obj_files[0]}: {stl_syms[:5]}")
            info["stl_symbol_hits"] = len(stl_syms)
    return info


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-sanitizers", action="store_true")
    args = parser.parse_args(argv)

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"Output directory must be outside repository: {out}")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    for tool in ("cmake", "ninja", "emcmake", "em++", "node"):
        require(shutil.which(tool, path=env.get("PATH")) is not None, f"Required tool missing from PATH: {tool}")

    check_stl_purity()
    print("[PURITY] Source ADR-0012 zero-STL check passed", flush=True)

    san_results = {}
    if not args.skip_sanitizers:
        san_results = run_sanitizer_selfcheck(out, env)

    configs = [
        ("wasm", ""),
    ]
    if not args.skip_sanitizers:
        if san_results.get("emscripten_wasm32", {}).get("undefined", {}).get("status") == "LIVE":
            configs.append(("wasm_undefined", "undefined"))
        if san_results.get("emscripten_wasm32", {}).get("address", {}).get("status") == "LIVE":
            configs.append(("wasm_address", "address"))

    runs: dict = {}
    baseline_lines = None
    baseline_summary = None

    for name, sanitizer in configs:
        build_dir = build_config(out, env, name, sanitizer)
        purity_info = check_binary_purity(out, env, build_dir, name, sanitizer)
        bin_path = build_dir / "harden_rhi_null.js"
        run_res, elapsed = invoke(out, env, "node", bin_path, check=True)
        lines = normalize_lines(run_res.stdout)
        summary_lines = [ln for ln in lines if ln.startswith("SUMMARY ")]
        require(len(summary_lines) == 1, f"{name}: expected 1 SUMMARY line, got {len(summary_lines)}")
        kv = parse_kv(summary_lines[0])
        require(int(kv["failures"]) == 0, f"{name}: failures={kv['failures']}")
        require(int(kv["failed_cases"]) == 0, f"{name}: failed_cases={kv['failed_cases']}")
        require(int(kv["leaks"]) == 0, f"{name}: leaks={kv['leaks']}")
        require(int(kv["allocs"]) == int(kv["frees"]) and int(kv["allocs"]) > 0, f"{name}: alloc/free mismatch {kv}")

        if baseline_lines is None:
            baseline_lines = lines
            baseline_summary = kv
        else:
            require(lines == baseline_lines, f"Cross-profile output mismatch between wasm and {name}")
            for key in ("cases", "checks", "failures", "leaks", "uninit_hash", "format_hash", "handle_hash", "defer_hash", "overall_hash"):
                require(kv[key] == baseline_summary[key], f"Cross-profile {key} mismatch ({name}: {kv[key]} vs {baseline_summary[key]})")

        runs[name] = {
            "elapsed_sec": round(elapsed, 3),
            "summary": kv,
            "purity": purity_info,
        }
        print(
            f"[RUN] {name:14s} PASS ({elapsed:.2f}s) cases={kv['cases']} checks={kv['checks']} "
            f"leaks={kv['leaks']} allocs={kv['allocs']}/{kv['frees']} overall_hash={kv['overall_hash']}",
            flush=True,
        )

    report = {
        "output": str(out),
        "sanitizers": san_results,
        "runs": runs,
        "cross_target_parity": "IDENTICAL",
        "result": "PASS",
    }
    (out / "verification_summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"[DONE] All {len(runs)} targets passed with identical fingerprints. Summary: {out / 'verification_summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
