"""Foundation Generational Handles & Pools hardening & property regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_handles/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-4
All temporary builds, logs, and summaries are written out-of-tree under --output.
"""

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

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-4")
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:kernel|jobs|platform_core|rhi|scene|ui|script|asset|input|physics|render|save)|godot|webgpu)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "exit",
    "proc_exit",
    "_abort_js",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "emscripten_notify_memory_growth",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str):
    if not cond:
        raise RuntimeError(detail)


def build_env(out_dir: Path) -> dict:
    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    tc_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    extra_paths = [
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root / "emsdk" / "upstream" / "bin",
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root,
    ]
    current_path = env.get("PATH", "")
    prepend = [str(p) for p in extra_paths if p.is_dir() and str(p).lower() not in current_path.lower()]
    if prepend:
        env["PATH"] = os.pathsep.join([*prepend, current_path])
    if not env.get("EM_CACHE"):
        em_cache = out_dir / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def invoke(log_dir: Path, base_env: dict, *args, check: bool = True, timeout: int = 300):
    env = dict(base_env, TEMP=str(log_dir), TMP=str(log_dir), PYTHONDONTWRITEBYTECODE="1")
    exe = shutil.which(str(args[0]), path=env.get("PATH")) or str(args[0])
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


def parse_kv(line: str) -> dict:
    out = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def check_stl_purity():
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|launder|is_trivially_copyable_v|numeric_limits)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 2, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def run_sanitizer_selfcheck(out: Path, env: dict) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results = {target: {}}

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

    (out / "sanitizer_selfcheck.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def build_config(out: Path, env: dict, name: str, sanitizer: str = "") -> Path:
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

    invoke(build_dir, env, *cmake_cmd)
    invoke(build_dir, env, "cmake", "--build", build_dir, "--target", "harden_handles_runner", "--parallel", "6")

    # Verify compile flags on our own source files.
    expected_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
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

    # Verify link map has zero forbidden dependencies.
    map_path = build_dir / "harden_handles_runner.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Release binary symbol & WASM import checks.
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_fnd, _ = invoke(build_dir, env, nm_tool, "-C", build_dir / "libnova_foundation.a")
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_fnd.stdout),
            "STL symbol detected in libnova_foundation.a",
        )
        obj_dir = build_dir / "CMakeFiles" / "harden_handles_runner.dir"
        obj_candidates = list(obj_dir.glob("*.o")) + list(obj_dir.glob("*.obj"))
        require(len(obj_candidates) >= 1, "Missing harden_handles_runner object file")
        nm_runner, _ = invoke(build_dir, env, nm_tool, "-C", obj_candidates[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_runner.stdout),
            f"STL symbol detected in {obj_candidates[0].name}",
        )
        wasm_file = build_dir / "harden_handles_runner.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, env, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"Unexpected wasm release imports: {imports}",
        )

    print(f"[BUILD] {name}: OK (compile flags, link map, symbols & imports clean)", flush=True)
    return build_dir


def main():
    parser = argparse.ArgumentParser(description="Foundation Generational Handles & Pools hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--seed", default="0x20261215484E444C")
    parser.add_argument("--cycles", type=int, default=100000)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    require(args.cycles >= 100000, "--cycles must be >= 100000")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    check_stl_purity()

    versions = {}
    for tool in ("em++", "cmake", "ninja", "node", "python"):
        r, _ = invoke(out, env, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    san_check = run_sanitizer_selfcheck(out, env)

    builds = {
        "wasm": {"dir": build_config(out, env, "wasm"), "sanitizer": ""},
    }
    for mode in ("undefined", "address"):
        if san_check["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = {
                "dir": build_config(out, env, f"wasm_{mode}", sanitizer=mode),
                "sanitizer": mode,
            }

    require(
        "wasm_address" in builds and "wasm_undefined" in builds,
        "Expected both Emscripten ASan and UBSan builds to be LIVE",
    )

    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    results = {}
    baseline_hashes = None
    baseline_normalized = None
    total_checks_verified = 0

    for cfg_name, info in builds.items():
        exe = info["dir"] / "harden_handles_runner.js"
        res, elapsed = invoke(run_dir, env, "node", exe, "--seed", args.seed, "--cycles", str(args.cycles), timeout=300)
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

        suite_prefixes = (
            "SUITE_CYCLES_100K ",
            "SUITE_GEN_WRAP ",
            "SUITE_ABA_STALE ",
            "SUITE_LEASE_SLAB ",
            "SUITE_OWNERSHIP ",
        )
        suite_lines = {}
        for prefix in suite_prefixes:
            line = next((ln for ln in lines if ln.startswith(prefix)), None)
            require(line is not None, f"Missing {prefix.strip()} output in {cfg_name}:\n{res.stdout}")
            suite_lines[prefix.strip()] = line

        alloc_line = next((ln for ln in lines if ln.startswith("ALLOC_DETAIL ")), None)
        pass_line = next((ln for ln in lines if ln.startswith("NOVA_HARDEN_HANDLES_PASS ")), None)
        require(alloc_line is not None and pass_line is not None, f"Missing summary lines in {cfg_name}:\n{res.stdout}")

        suite_kvs = {k: parse_kv(v) for k, v in suite_lines.items()}
        alloc_kv = parse_kv(alloc_line)
        pass_kv = parse_kv(pass_line)

        require(pass_kv["failures"] == "0", f"Failures in {cfg_name}: {pass_kv}")
        require(int(pass_kv["cycles"]) == args.cycles, f"Cycle count mismatch in {cfg_name}: {pass_kv}")
        require(pass_kv["alloc_balanced"] == "1", f"Allocator unbalanced in {cfg_name}: {pass_kv}")
        require(
            pass_kv["active_count"] == "0"
            and pass_kv["active_bytes"] == "0"
            and pass_kv["invalid_deallocs"] == "0"
            and pass_kv["cross_deallocs"] == "0",
            f"Leak or invalid dealloc in {cfg_name}: {pass_kv}",
        )
        require(
            alloc_kv["total_allocs"] == alloc_kv["total_frees"] and int(alloc_kv["total_allocs"]) > 0,
            f"Allocation count mismatch in {cfg_name}: {alloc_kv}",
        )

        hashes = {
            "cycles_hash": suite_kvs["SUITE_CYCLES_100K"]["hash"],
            "wrap_hash": suite_kvs["SUITE_GEN_WRAP"]["hash"],
            "aba_hash": suite_kvs["SUITE_ABA_STALE"]["hash"],
            "lease_slab_hash": suite_kvs["SUITE_LEASE_SLAB"]["hash"],
            "ownership_hash": suite_kvs["SUITE_OWNERSHIP"]["hash"],
            "overall_hash": pass_kv["overall_hash"],
        }
        normalized = [
            suite_lines["SUITE_CYCLES_100K"],
            suite_lines["SUITE_GEN_WRAP"],
            suite_lines["SUITE_ABA_STALE"],
            suite_lines["SUITE_LEASE_SLAB"],
            suite_lines["SUITE_OWNERSHIP"],
            pass_line,
        ]
        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_normalized = normalized
            total_checks_verified = int(pass_kv["checks"])
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "suites": suite_kvs,
            "summary": pass_kv,
            "alloc": alloc_kv,
        }
        print(
            f"[RUN] {cfg_name}: cycles={pass_kv['cycles']} checks={pass_kv['checks']} failures={pass_kv['failures']} "
            f"allocs={alloc_kv['total_allocs']}/{alloc_kv['total_frees']} "
            f"overall_hash={pass_kv['overall_hash']} ({elapsed:.2f}s)",
            flush=True,
        )

    report = {
        "seed": args.seed,
        "cycles": args.cycles,
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "hashes": baseline_hashes,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} cycles={args.cycles} checks={total_checks_verified} leaks=0 "
        f"overall_hash={baseline_hashes['overall_hash']} identical hashes across all targets",
        flush=True,
    )


if __name__ == "__main__":
    main()
