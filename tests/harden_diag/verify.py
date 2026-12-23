"""Diagnostics & Profiler hardening and property regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_diag/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-14
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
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

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-14")

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:kernel|jobs|platform_core|rhi|scene|ui|script|asset|input|physics|render|save)|godot|webgpu)\b",
    re.I,
)

FORBIDDEN_ALLOC_SYMS = re.compile(
    r"^(?:_)?(?:malloc|calloc|realloc|free|_Znw[jm]|_Zna[jm]|_ZdlPv|_ZdaPv)$"
)

ALLOWED_WASM_IMPORTS = {
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def build_env(out: Path) -> tuple[dict, str]:
    path_parts = []
    tc_root = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root:
        home_tc = Path.home() / ".nova_toolchains"
        if (home_tc / "emsdk" / "install" / "emscripten").is_dir() or (home_tc / "emsdk" / "upstream" / "emscripten").is_dir():
            tc_root = str(home_tc)
    candidates = [
        "F:/emsdk/upstream/emscripten",
        "F:/emsdk/upstream/bin",
        r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\emscripten",
        r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\bin",
    ]
    if tc_root:
        candidates = [
            str(Path(tc_root) / "emsdk/install/emscripten"),
            str(Path(tc_root) / "emsdk/install/bin"),
            str(Path(tc_root) / "emsdk/upstream/emscripten"),
            str(Path(tc_root) / "emsdk/upstream/bin"),
            str(Path(tc_root) / "bin"),
            *candidates,
        ]
    for candidate in candidates:
        if Path(candidate).is_dir() and candidate not in path_parts:
            path_parts.append(candidate)
    existing_path = os.environ.get("PATH", "")
    full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    env = dict(os.environ, PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    tc_emsdk = Path(tc_root) / "emsdk" if tc_root else None
    tc_install = tc_emsdk / "install" if tc_emsdk else None
    tc_cache = tc_emsdk / "cache" if tc_emsdk else None
    dn_base = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dn_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dn_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
    if not env.get("EM_CONFIG") and tc_install and (tc_install / "emscripten" / "em++.bat").is_file():
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        if tc_cache and tc_cache.is_dir() and not (em_cache / "sysroot_install.stamp").exists():
            shutil.copytree(
                tc_cache,
                em_cache,
                ignore=shutil.ignore_patterns("build", "*.lock"),
                dirs_exist_ok=True,
            )
            sanity_file = em_cache / "sanity.txt"
            if sanity_file.is_file():
                sanity_file.write_text(f"3.1.56|{tc_install / 'bin'}\n", encoding="ascii")
        node_exe = shutil.which("node", path=full_path) or r"C:\Program Files\nodejs\node.exe"
        em_cfg = out / "emconfig.py"
        em_cfg.write_text(
            f"LLVM_ROOT = r'{tc_install / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{tc_install}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(em_cfg)
        env["EM_CACHE"] = str(em_cache)
    elif not env.get("EM_CONFIG") and (dn_base / "emscripten" / "em++.bat").is_file():
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        if dn_cache.is_dir() and not (em_cache / "sysroot_install.stamp").exists():
            shutil.copytree(
                dn_cache,
                em_cache,
                ignore=shutil.ignore_patterns("build", "*.lock"),
                dirs_exist_ok=True,
            )
            sanity_file = em_cache / "sanity.txt"
            if sanity_file.is_file():
                sanity_file.write_text(f"3.1.56|{dn_base / 'bin'}\n", encoding="ascii")
        node_exe = shutil.which("node", path=full_path) or r"C:\Program Files\nodejs\node.exe"
        em_cfg = out / "emconfig.py"
        em_cfg.write_text(
            f"LLVM_ROOT = r'{dn_base / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_base}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(em_cfg)
        env["EM_CACHE"] = str(em_cache)
        if dn_py.is_file() and not env.get("EMSDK_PYTHON"):
            env["EMSDK_PYTHON"] = str(dn_py)
    elif not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env, full_path


def invoke(log_dir: Path, env: dict, full_path: str, *args, check: bool = True, timeout: int = 600):
    exe = shutil.which(str(args[0]), path=full_path) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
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


def extract_symbol_lines(nm_output: str) -> list[tuple[str, str]]:
    out = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            out.append((m.group(1), m.group(2)))
    return out


def parse_kv(line: str) -> dict[str, str]:
    out = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def check_stl_purity() -> None:
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|"
        r"algorithm|span|functional|optional|variant|tuple|iostream|sstream|fstream|random|chrono|thread|mutex)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 1, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def build_and_run_config(
    out: Path, env: dict, full_path: str, name: str, profile: str, sanitizer: str = ""
) -> dict:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    has_cmake_ninja = bool(shutil.which("cmake", path=full_path) and shutil.which("ninja", path=full_path))
    if has_cmake_ninja:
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
            f"-DNOVA_DIAG_PROFILE_MODE={profile}",
        ]
        if sanitizer:
            cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

        invoke(build_dir, env, full_path, *cmake_cmd)
        invoke(build_dir, env, full_path, "cmake", "--build", build_dir, "--target", "harden_diag_runner", "--parallel", "6")
    else:
        opt_flag = "-O1" if sanitizer else "-O2"
        profile_def = {
            "SHIPPING": "-DNOVA_DIAG_SHIPPING=1",
            "DEBUG": "-DNOVA_DIAG_DEBUG=1",
            "DEVELOPMENT": "-DNOVA_DIAG_PROFILE=1",
        }[profile]
        san_flags = [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"] if sanitizer else []
        cc_flags = ["-std=c++20", opt_flag, "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off", *san_flags]
        diag_dir = ROOT / "engine" / "diagnostics"
        found_dir = ROOT / "engine" / "foundation"
        inc_flags = [f"-I{diag_dir}", f"-I{found_dir}"]

        diag_out = build_dir / "diagnostics"
        obj_dir = build_dir / "CMakeFiles" / "harden_diag_runner.dir"
        diag_out.mkdir(parents=True, exist_ok=True)
        obj_dir.mkdir(parents=True, exist_ok=True)

        ar_tool = "llvm-ar" if shutil.which("llvm-ar", path=full_path) else "emar"
        found_obj = build_dir / "nova_foundation.cpp.o"
        diag_srcs = sorted(diag_dir.glob("*.cpp"))
        diag_objs = [diag_out / (src.name + ".o") for src in diag_srcs]
        runner_src = HERE / "harden_diag_runner.cpp"
        runner_obj = obj_dir / "harden_diag_runner.cpp.o"
        runner_cmd = ["em++", *cc_flags, profile_def, *inc_flags, "-c", str(runner_src), "-o", str(runner_obj)]

        cc_jobs = [
            ["em++", *cc_flags, f"-I{found_dir}", "-c", str(found_dir / "nova_foundation.cpp"), "-o", str(found_obj)],
            *[
                ["em++", *cc_flags, profile_def, *inc_flags, "-c", str(src), "-o", str(obj)]
                for src, obj in zip(diag_srcs, diag_objs)
            ],
            runner_cmd,
        ]
        with ThreadPoolExecutor(max_workers=6) as pool:
            list(pool.map(lambda cmd: invoke(build_dir, env, full_path, *cmd), cc_jobs))

        found_lib = build_dir / "libnova_foundation.a"
        diag_lib = diag_out / "libnova_diagnostics.a"
        invoke(build_dir, env, full_path, ar_tool, "rcs", found_lib, found_obj)
        invoke(build_dir, env, full_path, ar_tool, "rcs", diag_lib, *diag_objs)
        (build_dir / "compile_commands.json").write_text(
            json.dumps([{"directory": str(build_dir), "file": str(runner_src), "command": " ".join(runner_cmd)}], indent=2),
            encoding="utf-8",
        )
        link_cmd = [
            "em++",
            opt_flag,
            *san_flags,
            f"-Wl,-Map={build_dir / 'harden_diag_runner.map'}",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
        ]
        if not sanitizer:
            link_cmd.append("-sSTACK_OVERFLOW_CHECK=2")
        link_cmd.extend([str(runner_obj), str(diag_lib), str(found_lib), "-o", str(build_dir / "harden_diag_runner.js")])
        invoke(build_dir, env, full_path, *link_cmd)

    # Verify compile flags on our own runner source.
    expected_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
        "-ffp-contract=off",
    ]
    commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    checked_own = 0
    for item in commands:
        src_path = Path(item["file"]).resolve()
        if src_path.is_relative_to(HERE):
            tokens = item["command"].split()
            for flag in expected_flags:
                require(flag in tokens, f"Missing {flag} for {src_path} in {name}")
            checked_own += 1
    require(checked_own >= 1, f"No own source entries in compile_commands.json for {name}")

    # Link map purity check.
    map_path = build_dir / "harden_diag_runner.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Static symbol & import audits on non-sanitizer builds.
    zero_alloc_lib_audit = "skipped_sanitizer"
    shipping_dd_syms = None
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=full_path) else "emnm"
        diag_lib = build_dir / "diagnostics" / "libnova_diagnostics.a"
        require(diag_lib.is_file(), f"Missing {diag_lib}")

        # 1) Zero STL symbols & Shipping zero DebugDraw symbols in libnova_diagnostics.a
        nm_lib, _ = invoke(build_dir, env, full_path, nm_tool, "-C", diag_lib)
        lib_syms = extract_symbol_lines(nm_lib.stdout)
        require(
            not any(
                re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", sym)
                for _, sym in lib_syms
            ),
            f"Forbidden STL symbol in {diag_lib}",
        )

        # 2) Zero-alloc static audit: libnova_diagnostics.a must NEVER reference malloc/calloc/realloc/free/new/delete!
        nm_undef, _ = invoke(build_dir, env, full_path, nm_tool, "-u", diag_lib)
        undef_syms = [sym for _, sym in extract_symbol_lines(nm_undef.stdout)]
        bad_alloc = [s for s in undef_syms if FORBIDDEN_ALLOC_SYMS.match(s)]
        require(not bad_alloc, f"Direct heap allocation symbol in {diag_lib}: {bad_alloc}")
        zero_alloc_lib_audit = "0_direct_heap_refs"

        # 3) Runner object STL check + Shipping zero DebugDraw check.
        obj_dir = build_dir / "CMakeFiles" / "harden_diag_runner.dir"
        objs = list(obj_dir.glob("*.obj")) + list(obj_dir.glob("*.o"))
        require(len(objs) >= 1, f"Missing runner object file in {obj_dir}")
        nm_obj, _ = invoke(build_dir, env, full_path, nm_tool, "-C", objs[0])
        obj_syms = [sym for _, sym in extract_symbol_lines(nm_obj.stdout)]
        require(
            not any(
                re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", sym)
                for sym in obj_syms
            ),
            f"Forbidden STL symbol in {objs[0]}",
        )

        if profile == "SHIPPING":
            bad_dd_lib = [sym for _, sym in lib_syms if re.search(r"DebugDraw|ScopedCpuZone|WebDevConsole", sym, re.I)]
            bad_dd_obj = [sym for sym in obj_syms if re.search(r"DebugDraw|ScopedCpuZone|WebDevConsole", sym, re.I)]
            require(
                not bad_dd_lib and not bad_dd_obj,
                f"Shipping leaked DebugDraw/ScopedCpuZone/WebDevConsole symbols: {bad_dd_lib + bad_dd_obj}",
            )
            shipping_dd_syms = 0

        wasm_file = build_dir / "harden_diag_runner.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, env, full_path, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        bad_imp = [item for item in imports if item["name"] not in ALLOWED_WASM_IMPORTS]
        require(not bad_imp, f"{name} unexpected wasm imports: {bad_imp}")

    # Run the test binary.
    exe_path = build_dir / "harden_diag_runner.js"
    run_res, elapsed = invoke(build_dir, env, full_path, "node", exe_path, check=True)

    hash_line = next((ln for ln in run_res.stdout.splitlines() if ln.startswith("HARDEN_DIAG_HASHES ")), None)
    sum_line = next((ln for ln in run_res.stdout.splitlines() if ln.startswith("HARDEN_DIAG_SUMMARY ")), None)
    require(hash_line is not None and sum_line is not None, f"{name} missing output lines:\n{run_res.stdout}")

    hashes = parse_kv(hash_line)
    summary = parse_kv(sum_line)
    require(summary.get("failures") == "0", f"{name} reported failures: {sum_line}")
    require(summary.get("leaks") == "0", f"{name} reported leaks: {sum_line}")
    require(summary.get("hot_allocs") == "0", f"{name} reported hot_allocs: {sum_line}")
    require(summary.get("hot_frees") == "0", f"{name} reported hot_frees: {sum_line}")
    require(summary.get("profile") == profile.title(), f"{name} profile mismatch: {sum_line}")

    print(
        f"[{name}] profile={profile} checks={summary['checks']} failures={summary['failures']} "
        f"leaks={summary['leaks']} hot_allocs={summary['hot_allocs']} overall={hashes['overall']} ({elapsed:.2f}s)",
        flush=True,
    )
    return {
        "name": name,
        "wasm": True,
        "profile": profile,
        "sanitizer": sanitizer or "none",
        "elapsed_sec": round(elapsed, 3),
        "checks": int(summary["checks"]),
        "failures": int(summary["failures"]),
        "leaks": int(summary["leaks"]),
        "hot_allocs": int(summary["hot_allocs"]),
        "hot_frees": int(summary["hot_frees"]),
        "hashes": hashes,
        "zero_alloc_lib_audit": zero_alloc_lib_audit,
        "shipping_debug_draw_symbols": shipping_dd_syms,
    }


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT), "use an out-of-tree --output directory outside GameEngine")
    out.mkdir(parents=True, exist_ok=True)

    check_stl_purity()
    env, full_path = build_env(out)

    configs = [
        ("wasm_dev", "DEVELOPMENT", ""),
        ("wasm_ship", "SHIPPING", ""),
        ("wasm_dev_ubsan", "DEVELOPMENT", "undefined"),
        ("wasm_dev_asan", "DEVELOPMENT", "address"),
    ]

    results = {}
    for name, profile, san in configs:
        results[name] = build_and_run_config(out, env, full_path, name, profile, san)

    # Cross-profile & sanitizer exact fingerprint parity checks.
    dev_ref = results["wasm_dev"]
    for peer in ("wasm_dev_ubsan", "wasm_dev_asan"):
        require(
            results[peer]["hashes"] == dev_ref["hashes"],
            f"DEVELOPMENT hash mismatch between wasm_dev and {peer}: {dev_ref['hashes']} vs {results[peer]['hashes']}",
        )
        require(
            results[peer]["checks"] == dev_ref["checks"],
            f"DEVELOPMENT checks count mismatch between wasm_dev and {peer}",
        )

    ship_ref = results["wasm_ship"]

    summary_path = out / "summary.json"
    summary_path.write_text(
        json.dumps(
            {
                "targets": results,
                "dev_overall_hash": dev_ref["hashes"]["overall"],
                "ship_overall_hash": ship_ref["hashes"]["overall"],
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    print(
        f"PASS configs={len(configs)} dev_checks={dev_ref['checks']} ship_checks={ship_ref['checks']} "
        f"leaks=0 hot_allocs=0 dev_hash={dev_ref['hashes']['overall']} ship_hash={ship_ref['hashes']['overall']}",
        flush=True,
    )


if __name__ == "__main__":
    main()
