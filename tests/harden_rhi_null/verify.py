#!/usr/bin/env python3
"""RHI NullDevice Validation Guards hardening & property regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_rhi_null/verify.py --output "$env:TEMP\\nova-g02"
All temporary builds and logs are written strictly out-of-tree.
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
import tempfile
import threading
import time

LOG_LOCK = threading.Lock()

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_harden_rhi_null"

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
    "_abort_js",
    "exit",
    "proc_exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}

DIRECT_SOURCES = [
    "engine/foundation/nova_foundation.cpp",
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
    "tests/harden_rhi_null/harden_rhi_null.cpp",
]

SHIPPING_CORE_SOURCES = [
    "engine/foundation/nova_foundation.cpp",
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
]


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def _discover_dotnet_emscripten() -> tuple[Path | None, Path | None, Path | None]:
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None, None, None
    sdk_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"))
    if not sdk_dirs:
        return None, None, None
    sdk = sdk_dirs[-1]
    cache_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64/*/tools/emscripten/cache"))
    py_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Python.win-x64/*/tools/python.exe"))
    return sdk, (cache_dirs[-1] if cache_dirs else None), (py_dirs[-1] if py_dirs else None)


def build_env(out: Path) -> tuple[dict[str, str], dict[str, str]]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    extra: list[str] = []
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_root:
        tc = Path(tc_root)
        for p in (
            tc / "emsdk" / "upstream" / "emscripten",
            tc / "emsdk" / "upstream" / "bin",
            tc / "emsdk" / "install" / "emscripten",
            tc / "emsdk" / "install" / "bin",
            tc / "tools" / "emscripten",
            tc / "tools" / "bin",
            tc,
        ):
            if p.is_dir():
                extra.append(str(p))

    dotnet_sdk, dotnet_cache, dotnet_py = _discover_dotnet_emscripten()
    if shutil.which("em++", path=env.get("PATH")) is None and dotnet_sdk is not None:
        for p in (dotnet_sdk / "emscripten", dotnet_sdk / "bin"):
            if p.is_dir():
                extra.append(str(p))
        if dotnet_py is not None and not env.get("EMSDK_PYTHON"):
            env["EMSDK_PYTHON"] = str(dotnet_py)

    if extra:
        existing = env.get("PATH", "")
        env["PATH"] = os.pathsep.join(extra) + (os.pathsep + existing if existing else "")

    release_env = dict(env)
    san_env = dict(env)

    # Release can use a prebuilt frozen cache if configured or discovered via dotnet SDK.
    if not release_env.get("EM_CONFIG") and dotnet_sdk is not None and dotnet_cache is not None:
        node_exe = shutil.which("node", path=release_env.get("PATH")) or r"C:\Program Files\nodejs\node.exe"
        rel_cfg = out / "emconfig_release.py"
        rel_cfg.write_text(
            f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{dotnet_cache}'\n"
            f"FROZEN_CACHE = True\n",
            encoding="ascii",
        )
        release_env["EM_CONFIG"] = str(rel_cfg)
        release_env["EM_CACHE"] = str(dotnet_cache)
        release_env["EM_FROZEN_CACHE"] = "1"
    elif not release_env.get("EM_CACHE"):
        em_cache = out / "em_cache_release"
        em_cache.mkdir(parents=True, exist_ok=True)
        release_env["EM_CACHE"] = str(em_cache)

    # If the configured/seeded EM_CACHE already contains prebuilt ASan + UBSan runtime archives,
    # reuse it directly (even when EM_FROZEN_CACHE=1) with zero syslib rebuilds.
    prebuilt_san_cache: Path | None = None
    for cand_str in (
        release_env.get("EM_CACHE", "").strip(),
        release_env.get("NOVA_EM_CACHE_SEED", "").strip(),
        str(Path.home() / ".nova_toolchains" / "emsdk" / "cache"),
    ):
        if not cand_str:
            continue
        cand = Path(cand_str)
        lib_dir = cand / "sysroot" / "lib" / "wasm32-emscripten"
        if (
            (lib_dir / "libasan_rt.a").is_file()
            and (lib_dir / "libubsan_rt.a").is_file()
            and (lib_dir / "libc-asan.a").is_file()
        ):
            prebuilt_san_cache = cand
            break

    if prebuilt_san_cache is not None:
        san_env = dict(release_env)
        san_env["EM_CACHE"] = str(prebuilt_san_cache)
    else:
        # Sanitizers require a writable cache when runtime archives are not prebuilt.
        san_cache = out / "em_cache_san"
        san_cache.mkdir(parents=True, exist_ok=True)
        seed_cache: Path | None = None
        for cand in (
            Path.home() / ".nova_toolchains" / "emsdk" / "cache",
            dotnet_cache,
        ):
            if cand is not None and (cand / "sysroot_install.stamp").is_file():
                seed_cache = cand
                break
        if seed_cache is not None and not (san_cache / "sysroot_install.stamp").is_file():
            shutil.copytree(seed_cache, san_cache, dirs_exist_ok=True)
        san_env.pop("EM_FROZEN_CACHE", None)
        san_env["EM_CACHE"] = str(san_cache)
        if dotnet_sdk is not None and (not env.get("EM_CONFIG") or env.get("EM_FROZEN_CACHE") == "1"):
            node_exe = shutil.which("node", path=san_env.get("PATH")) or r"C:\Program Files\nodejs\node.exe"
            san_cfg = out / "emconfig_san.py"
            san_cfg.write_text(
                f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                f"NODE_JS = r'{node_exe}'\n"
                f"CACHE = r'{san_cache}'\n",
                encoding="ascii",
            )
            san_env["EM_CONFIG"] = str(san_cfg)

    return release_env, san_env


def invoke(log_dir: Path, base_env: dict[str, str], *args, check: bool = True, timeout: int = 600):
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
    with LOG_LOCK:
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
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_trivially_copyable_v|launder)\b)|"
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


def run_sanitizer_selfcheck(out: Path, san_env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}

    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
            probe_dir,
            san_env,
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

        run_defect, _ = invoke(probe_dir, san_env, "node", defect_out, check=False)
        combined = run_defect.stdout + "\n" + run_defect.stderr
        if run_defect.returncode == 0 or expected_msg not in combined:
            raise RuntimeError(
                f"Sanitizer probe failed to detect {mode} on {target} (exit={run_defect.returncode}):\n{combined}"
            )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            san_env,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(probe_dir, san_env, "node", clean_out, check=True)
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


def build_config_cmake(out: Path, env: dict[str, str], name: str, sanitizer: str = "") -> Path:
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


def build_config_direct(out: Path, env: dict[str, str], name: str, sanitizer: str = "") -> Path:
    build_dir = out / f"build_{name}"
    obj_dir = build_dir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    opt_flag = "-O1" if sanitizer else "-O2"
    cflags = [
        "-std=c++20",
        opt_flag,
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
        f"-I{ROOT / 'engine' / 'foundation'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'rhi'}",
    ]
    lflags = [*NODE_FLAGS, opt_flag, f"-Wl,-Map={build_dir / 'harden_rhi_null.map'}"]
    if sanitizer:
        san_flags = [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
        cflags.extend(san_flags)
        lflags.extend(san_flags)
    else:
        lflags.append("-sSTACK_OVERFLOW_CHECK=2")

    jobs = [(ROOT / rel, obj_dir / (Path(rel).name + ".o")) for rel in DIRECT_SOURCES]
    workers = max(1, min(8, os.cpu_count() or 4))

    def _compile_one(item: tuple[Path, Path]) -> Path:
        src, obj = item
        invoke(out, env, "em++", *cflags, "-c", src, "-o", obj)
        return obj

    with ThreadPoolExecutor(max_workers=workers) as pool:
        objs = list(pool.map(_compile_one, jobs))

    invoke(out, env, "em++", *objs, *lflags, "-o", build_dir / "harden_rhi_null.js")
    return build_dir


def check_shipping_purity(out: Path, release_env: dict[str, str]) -> dict:
    ship_dir = out / "shipping_probe"
    ship_dir.mkdir(parents=True, exist_ok=True)
    probe_cpp = ship_dir / "shipping_rhi_probe.cpp"
    probe_cpp.write_text(
        '#include "rhi.hpp"\n'
        '#if NOVA_RHI_ENABLE_TEST_HOOKS\n'
        '#error "NOVA_RHI_ENABLE_TEST_HOOKS must be 0 under NOVA_SHIPPING=1"\n'
        '#endif\n'
        "int main() {\n"
        "    nova::rhi::Limits lim{};\n"
        "    nova::rhi::RenderPipelineDesc d{};\n"
        "    (void)nova::rhi::ComputeCanonicalPipelineKey(d);\n"
        "    (void)nova::rhi::IsValidVertexFormat(nova::rhi::VertexFormat::Unorm8x4);\n"
        "    (void)lim;\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    cflags = [
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
        "-DNOVA_SHIPPING=1",
        f"-I{ROOT / 'engine' / 'foundation'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'rhi'}",
    ]
    map_path = ship_dir / "shipping_probe.map"
    ship_jobs = [(ROOT / rel, ship_dir / (Path(rel).name + ".o")) for rel in SHIPPING_CORE_SOURCES]
    ship_jobs.append((probe_cpp, ship_dir / "shipping_rhi_probe.cpp.o"))
    workers = max(1, min(8, os.cpu_count() or 4))

    def _compile_ship(item: tuple[Path, Path]) -> Path:
        src, obj = item
        invoke(ship_dir, release_env, "em++", *cflags, "-c", src, "-o", obj)
        return obj

    with ThreadPoolExecutor(max_workers=workers) as pool:
        objs = list(pool.map(_compile_ship, ship_jobs))
    invoke(
        ship_dir,
        release_env,
        "em++",
        *objs,
        *NODE_FLAGS,
        "-O2",
        f"-Wl,-Map={map_path}",
        "-o",
        ship_dir / "shipping_probe.js",
    )
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    forbidden_shipping = re.findall(r"\b(?:NullDevice|ForTest)\b", map_text)
    require(not forbidden_shipping, f"Forbidden Shipping symbols in shipping_probe.map: {sorted(set(forbidden_shipping))}")
    return {"status": "PASS", "shipping_forbidden_hits": 0}


def check_binary_purity(out: Path, env: dict[str, str], build_dir: Path, name: str, sanitizer: str = "") -> dict:
    info: dict = {}
    map_path = build_dir / "harden_rhi_null.map"
    require(map_path.is_file(), f"Missing link map: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    forbidden_hits = sorted(set(m.group(0) for m in FORBIDDEN_LINK.finditer(wasm_link_names(map_text))))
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
    parser.add_argument("--direct-emxx", action="store_true", help="Compile directly with em++ instead of emcmake/cmake/ninja")
    args = parser.parse_args(argv)

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"Output directory must be outside repository: {out}")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    release_env, san_env = build_env(out)

    for tool in ("em++", "node"):
        require(
            shutil.which(tool, path=release_env.get("PATH")) is not None,
            f"Required tool missing from PATH: {tool} (set NOVA_TOOLCHAIN_ROOT or EM_CONFIG)",
        )

    has_cmake_ninja = all(
        shutil.which(t, path=release_env.get("PATH")) is not None for t in ("cmake", "ninja", "emcmake")
    )
    use_direct = args.direct_emxx or not has_cmake_ninja
    build_mode = "direct_emxx" if use_direct else "cmake_ninja"
    print(f"[MODE] build_mode={build_mode}", flush=True)

    check_stl_purity()
    print("[PURITY] Source ADR-0012 zero-STL check passed", flush=True)

    shipping_info = check_shipping_purity(out, release_env)
    print("[PURITY] NOVA_SHIPPING=1 probe passed (0 NullDevice/ForTest symbols)", flush=True)

    san_results = {}
    if not args.skip_sanitizers:
        san_results = run_sanitizer_selfcheck(out, san_env)

    configs = [
        ("wasm", "", release_env),
    ]
    if not args.skip_sanitizers:
        if san_results.get("emscripten_wasm32", {}).get("undefined", {}).get("status") == "LIVE":
            configs.append(("wasm_undefined", "undefined", san_env))
        if san_results.get("emscripten_wasm32", {}).get("address", {}).get("status") == "LIVE":
            configs.append(("wasm_address", "address", san_env))

    runs: dict = {}
    baseline_lines = None
    baseline_summary = None

    for name, sanitizer, cfg_env in configs:
        build_dir = (
            build_config_direct(out, cfg_env, name, sanitizer)
            if use_direct
            else build_config_cmake(out, cfg_env, name, sanitizer)
        )
        purity_info = check_binary_purity(out, cfg_env, build_dir, name, sanitizer)
        bin_path = build_dir / "harden_rhi_null.js"
        run_res, elapsed = invoke(out, cfg_env, "node", bin_path, check=True)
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
        "build_mode": build_mode,
        "shipping_probe": shipping_info,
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
