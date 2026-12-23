"""Foundation Strings & UTF-8 hardening verifier (String / StringView / StringName / UTF-8).

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_strings/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-3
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
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_harden_strings"

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
STANDALONE_FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

TEXT_HEADERS = (
    "text/utf8.hpp",
    "text/string_view.hpp",
    "text/string.hpp",
    "text/string_name.hpp",
)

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
    tc_root_str = env.get("NOVA_TOOLCHAIN_ROOT", "")
    if not tc_root_str:
        default_tc = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")
        if default_tc.exists() and not shutil.which("em++"):
            tc_root_str = str(default_tc)
    if tc_root_str:
        tc_root = Path(tc_root_str)
        extra_dirs = [
            tc_root / "emsdk" / "upstream" / "emscripten",
            tc_root / "emsdk" / "upstream" / "bin",
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "tools" / "emscripten",
            tc_root / "tools" / "bin",
            tc_root / "emsdk",
            tc_root,
        ]
        existing = [str(p) for p in extra_dirs if p.exists()]
        if existing:
            env["PATH"] = os.pathsep.join([*existing, env.get("PATH", "")])
    if not env.get("EM_CACHE"):
        em_cache = out_dir / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def build_sanitizer_env(base_env: dict, out_dir: Path) -> dict:
    env = dict(base_env)
    em_cache_str = env.get("EM_CACHE", "")
    if em_cache_str:
        lib_dir = Path(em_cache_str) / "sysroot" / "lib" / "wasm32-emscripten"
        if all((lib_dir / lib).is_file() for lib in ("libasan_rt.a", "libubsan_rt.a", "liblsan_common_rt.a", "libc-asan.a")):
            return env
    frozen = env.pop("EM_FROZEN_CACHE", None)
    em_cfg_path = env.get("EM_CONFIG", "")
    needs_writable = bool(frozen)
    if em_cfg_path and Path(em_cfg_path).is_file():
        cfg_text = Path(em_cfg_path).read_text(encoding="utf-8", errors="replace")
        if "FROZEN_CACHE" in cfg_text:
            needs_writable = True
    if not needs_writable:
        return env
    san_cache = out_dir / "em_cache_san"
    san_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(san_cache)
    if em_cfg_path and Path(em_cfg_path).is_file():
        lines = []
        for ln in Path(em_cfg_path).read_text(encoding="utf-8", errors="replace").splitlines():
            stripped = ln.strip()
            if stripped.startswith("FROZEN_CACHE") or stripped.startswith("CACHE"):
                continue
            lines.append(ln)
        lines.append(f"CACHE = r'{san_cache}'")
        san_cfg = out_dir / "emconfig_san.py"
        san_cfg.write_text("\n".join(lines) + "\n", encoding="ascii")
        env["EM_CONFIG"] = str(san_cfg)
    return env


def resolve_exe(name: str, env: dict) -> str:
    found = shutil.which(name, path=env.get("PATH"))
    return found or name


def invoke(log_dir: Path, base_env: dict, *args, check: bool = True, timeout: int = 300):
    env = dict(base_env, TEMP=str(log_dir), TMP=str(log_dir), PYTHONDONTWRITEBYTECODE="1")
    exe = resolve_exe(str(args[0]), env)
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
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_trivially_copyable_v|numeric_limits)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 2, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def run_standalone_header_checks(out: Path, env: dict) -> list:
    hdr_dir = out / "header_standalone"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    foundation_inc = ROOT / "engine" / "foundation"
    checked = []
    for rel in TEXT_HEADERS:
        stem = Path(rel).stem
        tu = hdr_dir / f"standalone_{stem}.cpp"
        tu.write_text(f'#include "{rel}"\nint nova_hdr_probe_{stem}() noexcept {{ return 0; }}\n', encoding="utf-8")
        obj = hdr_dir / f"standalone_{stem}_emscripten_wasm32.o"
        invoke(hdr_dir, env, "em++", *STANDALONE_FLAGS, f"-I{foundation_inc}", "-c", tu, "-o", obj)
        checked.append(rel)
    print(f"[HEADERS] Standalone compile OK ({len(checked)} headers on emscripten_wasm32)", flush=True)
    return checked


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


def has_cmake_ninja(env: dict) -> bool:
    return bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))


def build_config(out: Path, env: dict, name: str, sanitizer: str = "") -> Path:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    expected_flags = ["-std=c++20", "-O1" if sanitizer else "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions"]

    if has_cmake_ninja(env):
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
        invoke(build_dir, env, "cmake", "--build", build_dir, "--target", "harden_strings_runner", "--parallel", "6")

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
        runner_obj_candidates = list((build_dir / "CMakeFiles" / "harden_strings_runner.dir").glob("*.o")) + list(
            (build_dir / "CMakeFiles" / "harden_strings_runner.dir").glob("*.obj")
        )
    else:
        foundation_inc = ROOT / "engine" / "foundation"
        foundation_cpp = foundation_inc / "nova_foundation.cpp"
        runner_cpp = HERE / "harden_strings_runner.cpp"
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        compile_flags = [*expected_flags, *san_flags, f"-I{foundation_inc}"]
        foundation_obj = build_dir / "nova_foundation.o"
        runner_obj = build_dir / "harden_strings_runner.o"
        lib_path = build_dir / "libnova_foundation.a"
        invoke(build_dir, env, "em++", *compile_flags, "-c", foundation_cpp, "-o", foundation_obj)
        ar_tool = "emar" if shutil.which("emar", path=env.get("PATH")) else "llvm-ar"
        invoke(build_dir, env, ar_tool, "rcs", lib_path, foundation_obj)
        invoke(build_dir, env, "em++", *compile_flags, "-c", runner_cpp, "-o", runner_obj)
        link_flags = [
            "-O1" if sanitizer else "-O2",
            *san_flags,
            *NODE_FLAGS,
            *([] if sanitizer else ["-sSTACK_OVERFLOW_CHECK=2"]),
            f"-Wl,-Map={build_dir / 'harden_strings_runner.map'}",
        ]
        invoke(build_dir, env, "em++", runner_obj, lib_path, *link_flags, "-o", build_dir / "harden_strings_runner.js")
        runner_obj_candidates = [runner_obj]

    map_path = build_dir / "harden_strings_runner.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_lib, _ = invoke(build_dir, env, nm_tool, "-C", build_dir / "libnova_foundation.a")
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_lib.stdout),
            "STL symbol detected in libnova_foundation.a",
        )
        require(len(runner_obj_candidates) >= 1, "Missing harden_strings_runner object file")
        nm_runner, _ = invoke(build_dir, env, nm_tool, "-C", runner_obj_candidates[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_runner.stdout),
            f"STL symbol detected in {runner_obj_candidates[0].name}",
        )
        wasm_file = build_dir / "harden_strings_runner.wasm"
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
    parser = argparse.ArgumentParser(description="Foundation Strings & UTF-8 hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--seed", default="0x2026121553545203")
    parser.add_argument("--steps", type=int, default=2000)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    require(args.steps >= 500, "--steps must be >= 500")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)
    san_env = build_sanitizer_env(env, out)

    require(shutil.which("em++", path=env.get("PATH")) is not None, "em++ not found on PATH")
    require(shutil.which("node", path=env.get("PATH")) is not None, "node not found on PATH")

    check_stl_purity()

    versions = {}
    tools_to_check = ("em++", "cmake", "ninja", "node", "python") if has_cmake_ninja(env) else ("em++", "node", "python")
    for tool in tools_to_check:
        r, _ = invoke(out, env, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    checked_headers = run_standalone_header_checks(out, env)
    san_check = run_sanitizer_selfcheck(out, san_env)

    builds = {
        "wasm": {"dir": build_config(out, env, "wasm"), "sanitizer": ""},
    }
    for mode in ("undefined", "address"):
        if san_check["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = {
                "dir": build_config(out, san_env, f"wasm_{mode}", sanitizer=mode),
                "sanitizer": mode,
            }

    require(
        "wasm_address" in builds and "wasm_undefined" in builds,
        "Expected both Emscripten ASan and UBSan builds to be LIVE",
    )

    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    suite_prefixes = (
        "SUITE_UTF8_EXHAUSTIVE",
        "SUITE_UTF8_OFFSETS",
        "SUITE_STRING_VIEW",
        "SUITE_STRING_OWNING",
        "SUITE_STRING_INTERN",
        "SUITE_PROPERTY_FUZZ",
    )

    results = {}
    baseline_hashes = None
    baseline_normalized = None
    baseline_checks = None

    for cfg_name, info in builds.items():
        exe = info["dir"] / "harden_strings_runner.js"
        res, elapsed = invoke(run_dir, env, "node", exe, "--seed", args.seed, "--steps", str(args.steps), timeout=300)
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

        suite_lines = {}
        for prefix in suite_prefixes:
            line = next((ln for ln in lines if ln.startswith(prefix + " ")), None)
            require(line is not None, f"Missing {prefix} in {cfg_name}:\n{res.stdout}")
            suite_lines[prefix] = line

        alloc_line = next((ln for ln in lines if ln.startswith("ALLOC_DETAIL ")), None)
        pass_line = next((ln for ln in lines if ln.startswith("NOVA_HARDEN_STRINGS_PASS ")), None)
        require(alloc_line is not None and pass_line is not None, f"Missing summary lines in {cfg_name}:\n{res.stdout}")

        suites_kv = {k: parse_kv(v) for k, v in suite_lines.items()}
        alloc_kv = parse_kv(alloc_line)
        pass_kv = parse_kv(pass_line)

        require(pass_kv["failures"] == "0", f"Failures in {cfg_name}: {pass_kv}")
        require(pass_kv["leaks"] == "0", f"Leaks in {cfg_name}: {pass_kv}")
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

        hashes = {k: suites_kv[k]["hash"] for k in suite_prefixes}
        hashes["overall_hash"] = pass_kv["overall_hash"]
        normalized = [*(suite_lines[k] for k in suite_prefixes), alloc_line, pass_line]

        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_normalized = normalized
            baseline_checks = int(pass_kv["checks"])
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "suites": suites_kv,
            "alloc": alloc_kv,
            "summary": pass_kv,
        }
        print(
            f"[RUN] {cfg_name}: checks={pass_kv['checks']} failures={pass_kv['failures']} leaks={pass_kv['leaks']} "
            f"allocs={alloc_kv['total_allocs']}/{alloc_kv['total_frees']} "
            f"overall_hash={pass_kv['overall_hash']} ({elapsed:.2f}s)",
            flush=True,
        )

    report = {
        "result": "PASS",
        "suite": "tests/harden_strings",
        "passed": baseline_checks,
        "failed": 0,
        "failures": 0,
        "seed": args.seed,
        "steps": args.steps,
        "checked_headers": checked_headers,
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "checks": baseline_checks,
        "hashes": baseline_hashes,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} checks={baseline_checks} leaks=0 "
        f"overall_hash={baseline_hashes['overall_hash']} identical across all targets",
        flush=True,
    )


if __name__ == "__main__":
    main()
