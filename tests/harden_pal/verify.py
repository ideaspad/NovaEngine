"""PAL Clock/Input/FileTicket/Lifecycle hardening & property-regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_pal/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-6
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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_harden_pal"

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
STANDALONE_FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:rhi|scene|ui|script|asset|input|physics|render|save|audio)|godot|webgpu)\b",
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
    "emscripten_notify_memory_growth",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str):
    if not cond:
        raise RuntimeError(detail)


def _discover_dotnet_emscripten() -> tuple[list[Path], Path | None, Path | None]:
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return [], None, None
    sdk_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"))
    if not sdk_dirs:
        return [], None, None
    sdk_tools = sdk_dirs[-1]
    extra = [p for p in (sdk_tools / "emscripten", sdk_tools / "bin") if p.is_dir()]
    cache_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64/*/tools/emscripten/cache"))
    py_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Python.win-x64/*/tools/python.exe"))
    return extra, (cache_dirs[-1] if cache_dirs else None), (py_dirs[-1] if py_dirs else None)


def build_env(out_dir: Path) -> dict:
    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    tc_root = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    if tc_root:
        tc = Path(tc_root)
        extra = [
            tc,
            tc / "emsdk" / "upstream" / "emscripten",
            tc / "emsdk" / "upstream" / "bin",
            tc / "emsdk" / "install" / "emscripten",
            tc / "emsdk" / "install" / "bin",
            tc / "emsdk" / "node",
            tc / "emscripten",
            tc / "bin",
        ]
        existing = [str(p) for p in extra if p.is_dir()]
        if existing:
            env["PATH"] = os.pathsep.join(existing) + os.pathsep + env.get("PATH", "")

    seed_cache: Path | None = None
    if not shutil.which("em++", path=env.get("PATH")):
        dn_paths, dn_cache, dn_py = _discover_dotnet_emscripten()
        if dn_paths:
            env["PATH"] = os.pathsep.join(str(p) for p in dn_paths) + os.pathsep + env.get("PATH", "")
            seed_cache = dn_cache
            if dn_py and not env.get("EMSDK_PYTHON"):
                env["EMSDK_PYTHON"] = str(dn_py)

    # Always use a writable out-of-tree EM_CACHE with EM_FROZEN_CACHE unset so ASan/UBSan builds
    # can compile libc-asan.a/libc-ubsan.a cleanly even when caller passed a frozen Release cache.
    env.pop("EM_FROZEN_CACHE", None)
    writable_cache = out_dir / "em_cache"
    writable_cache.mkdir(parents=True, exist_ok=True)
    stale_lock = writable_cache / "cache.lock"
    if stale_lock.exists():
        try:
            stale_lock.unlink()
        except OSError:
            pass
    prior_cache = Path(env["EM_CACHE"]) if env.get("EM_CACHE") else seed_cache
    if prior_cache and prior_cache.is_dir() and prior_cache.resolve() != writable_cache.resolve():
        if not (writable_cache / "sysroot").is_dir():
            shutil.copytree(prior_cache, writable_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
    env["EM_CACHE"] = str(writable_cache)
    em_bin = shutil.which("em++", path=env.get("PATH"))
    node_bin = shutil.which("node", path=env.get("PATH"))
    require(bool(em_bin), "em++ not found on PATH (set NOVA_TOOLCHAIN_ROOT or install Emscripten)")
    require(bool(node_bin), "node not found on PATH")
    em_tools = Path(em_bin).resolve().parent.parent
    llvm_bin = em_tools / "bin"
    if not llvm_bin.is_dir():
        llvm_bin = Path(em_bin).resolve().parent
    em_cfg = out_dir / "emconfig.py"
    em_cfg.write_text(
        f"LLVM_ROOT = r'{llvm_bin}'\n"
        f"BINARYEN_ROOT = r'{em_tools}'\n"
        f"NODE_JS = r'{node_bin}'\n"
        f"CACHE = r'{writable_cache}'\n",
        encoding="ascii",
    )
    env["EM_CONFIG"] = str(em_cfg)
    return env


def has_cmake_ninja(env: dict) -> bool:
    return bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))


def build_config_direct_emxx(out: Path, build_dir: Path, env: dict, name: str, sanitizer: str = "") -> Path:
    opt_flag = "-O1" if sanitizer else "-O2"
    san_flags = [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"] if sanitizer else []
    common_cxx = ["-std=c++20", opt_flag, "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", *san_flags]
    inc_flags = [
        f"-I{(ROOT / 'engine' / 'foundation').as_posix()}",
        f"-I{(ROOT / 'engine' / 'platform' / 'core').as_posix()}",
        f"-I{(ROOT / 'engine' / 'kernel' / 'jobs').as_posix()}",
        f"-I{(ROOT / 'engine' / 'kernel' / 'core').as_posix()}",
    ]
    obj_dir = build_dir / "CMakeFiles" / "pal_harden_runner.dir"
    pal_dir = build_dir / "platform_core"
    obj_dir.mkdir(parents=True, exist_ok=True)
    pal_dir.mkdir(parents=True, exist_ok=True)

    units = [
        (ROOT / "engine" / "foundation" / "nova_foundation.cpp", build_dir / "nova_foundation.o", []),
        (ROOT / "engine" / "platform" / "core" / "host.cpp", pal_dir / "host.o", []),
        (ROOT / "engine" / "platform" / "core" / "haptics.cpp", pal_dir / "haptics.o", []),
        (ROOT / "engine" / "platform" / "core" / "display_metrics.cpp", pal_dir / "display_metrics.o", []),
        (ROOT / "engine" / "kernel" / "jobs" / "graph.cpp", build_dir / "graph.o", ["-DNOVA_SINGLE_THREADED=1"]),
        (ROOT / "engine" / "kernel" / "jobs" / "jobs.cpp", build_dir / "jobs.o", ["-DNOVA_SINGLE_THREADED=1"]),
        (ROOT / "engine" / "kernel" / "core" / "kernel.cpp", build_dir / "kernel.o", []),
        (HERE / "pal_harden_runner.cpp", obj_dir / "pal_harden_runner.o", []),
    ]
    compile_db = []
    for src, obj, extra_defs in units:
        argv = ["em++", *common_cxx, *extra_defs, *inc_flags, "-c", src.as_posix(), "-o", obj.as_posix()]
        invoke(build_dir, env, *argv)
        compile_db.append({"directory": build_dir.as_posix(), "command": " ".join(argv), "file": src.as_posix()})

    (build_dir / "compile_commands.json").write_text(json.dumps(compile_db, indent=2), encoding="utf-8")
    ar_tool = "emar" if shutil.which("emar", path=env.get("PATH")) else "llvm-ar"
    invoke(
        build_dir,
        env,
        ar_tool,
        "rcs",
        (pal_dir / "libnova_platform_core.a").as_posix(),
        (pal_dir / "host.o").as_posix(),
        (pal_dir / "haptics.o").as_posix(),
        (pal_dir / "display_metrics.o").as_posix(),
    )

    link_flags = [
        opt_flag,
        *san_flags,
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sALLOW_MEMORY_GROWTH=1",
        f"-Wl,-Map={(build_dir / 'pal_harden_runner.map').as_posix()}",
    ]
    if not sanitizer:
        link_flags.append("-sSTACK_OVERFLOW_CHECK=2")
    invoke(
        build_dir,
        env,
        "em++",
        *(obj.as_posix() for _, obj, _ in units),
        *link_flags,
        "-o",
        (build_dir / "pal_harden_runner.js").as_posix(),
    )
    if not sanitizer:
        # Keep the real capture/resize regression out of the PAL purity binary.
        camera = ROOT / "engine/camera/2d"
        inputs = ROOT / "engine/input"
        sources = (camera / "screen_adapter.cpp", camera / "camera2d_controller.cpp",
                   camera / "camera2d_system.cpp", camera / "camera2d_director.cpp",
                   camera / "parallax2d.cpp", inputs / "key_codes.cpp", inputs / "raw_events.cpp",
                   inputs / "action_map.cpp", inputs / "input_router.cpp", HERE / "test_resume.cpp")
        invoke(build_dir, env, "em++", *common_cxx, "-ffp-contract=off", *inc_flags,
               f"-I{camera.as_posix()}", f"-I{inputs.as_posix()}", *sources,
               build_dir / "nova_foundation.o", pal_dir / "host.o",
               *(flag for flag in link_flags if not flag.startswith("-Wl,-Map=")),
               "-o", build_dir / "pal_resume_test.js")
    return build_dir


def invoke(log_dir: Path, base_env: dict, *args, check: bool = True, timeout: int = 900):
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
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|"
        r"functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    pal_core = ROOT / "engine" / "platform" / "core"
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp"), *pal_core.glob("*.cpp"), *pal_core.glob("*.hpp")])
    require(len(sources) >= 4, f"Expected C++ sources in {HERE} and {pal_core}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def check_standalone_pal_header(out: Path, env: dict):
    hdr_dir = out / "standalone_header"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    inc = [f"-I{(ROOT / 'engine' / 'foundation').as_posix()}", f"-I{(ROOT / 'engine' / 'platform' / 'core').as_posix()}"]
    for hdr_name in ("host.hpp", "haptics.hpp", "display_metrics.hpp"):
        header = ROOT / "engine" / "platform" / "core" / hdr_name
        stem = hdr_name.replace(".hpp", "")
        unit = hdr_dir / f"{stem}_standalone.cpp"
        unit.write_text(f'#include "{header.as_posix()}"\n', encoding="utf-8")
        obj = hdr_dir / f"{stem}_standalone_wasm.o"
        invoke(hdr_dir, env, "em++", *STANDALONE_FLAGS, *inc, "-c", unit, "-o", obj)
        print(f"[HEADER] engine/platform/core/{hdr_name} standalone compile: OK (wasm)", flush=True)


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
        targets = ["pal_harden_runner"]
        if not sanitizer:
            targets.append("pal_resume_test")
        invoke(build_dir, env, "cmake", "--build", build_dir, "--target", *targets, "--parallel", "6")
    else:
        build_config_direct_emxx(out, build_dir, env, name, sanitizer)

    if not sanitizer:
        run, _ = invoke(build_dir, env, "node", build_dir / "pal_resume_test.js")
        require("PAL_RESUME_PASS failed_cancellations=4 cancellations=1 stale_clicks=0 first_clicks=1"
                in run.stdout, "PAL + input cancellation/first-interaction test failed")
        (build_dir / "pal_resume.log").write_text(run.stdout, encoding="utf-8")

    # Verify compile flags on our own source files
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

    # Verify link map has zero forbidden dependencies
    map_path = build_dir / "pal_harden_runner.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Release binary import & symbol checks
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_pal, _ = invoke(build_dir, env, nm_tool, "-C", build_dir / "platform_core" / "libnova_platform_core.a")
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_pal.stdout),
            "STL symbol detected in libnova_platform_core.a",
        )
        obj_dir = build_dir / "CMakeFiles" / "pal_harden_runner.dir"
        obj_candidates = list(obj_dir.glob("*.o")) + list(obj_dir.glob("*.obj"))
        require(len(obj_candidates) >= 1, "Missing pal_harden_runner object file")
        nm_runner, _ = invoke(build_dir, env, nm_tool, "-C", obj_candidates[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_runner.stdout),
            f"STL symbol detected in {obj_candidates[0].name}",
        )
        wasm_file = build_dir / "pal_harden_runner.wasm"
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
    parser = argparse.ArgumentParser(description="PAL Clock/Input/FileTicket/Lifecycle hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--seed", default="0x202612159A100006")
    parser.add_argument("--iters", type=int, default=2000)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    require(args.iters >= 500, "--iters must be >= 500")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    check_stl_purity()

    versions = {}
    version_tools = ("em++", "cmake", "ninja", "node", "python") if has_cmake_ninja(env) else ("em++", "node", "python")
    for tool in version_tools:
        r, _ = invoke(out, env, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    check_standalone_pal_header(out, env)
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

    prefixes = (
        "SUITE_CLOCK ",
        "SUITE_LIFECYCLE ",
        "SUITE_INPUT ",
        "SUITE_VFS ",
        "SUITE_TICKET ",
        "SUITE_FUZZ ",
        "SUITE_REASON_MERGE ",
        "SUITE_ASYNC_SLOTS ",
        "SUITE_HAPTICS ",
        "SUITE_DISPLAY_METRICS ",
        "ALLOC_DETAIL ",
        "NOVA_PAL_HARDEN_PASS ",
    )

    for cfg_name, info in builds.items():
        exe = info["dir"] / "pal_harden_runner.js"
        res, elapsed = invoke(run_dir, env, "node", exe, "--seed", args.seed, "--iters", str(args.iters), timeout=300)
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

        found = {}
        for pfx in prefixes:
            match = next((ln for ln in lines if ln.startswith(pfx)), None)
            require(match is not None, f"Missing {pfx.strip()} line in {cfg_name}:\n{res.stdout}")
            found[pfx.strip()] = (match, parse_kv(match))

        pass_kv = found["NOVA_PAL_HARDEN_PASS"][1]
        alloc_kv = found["ALLOC_DETAIL"][1]

        require(pass_kv["failures"] == "0", f"Failures in {cfg_name}: {pass_kv}")
        require(int(pass_kv["iters"]) == args.iters, f"Iter count mismatch in {cfg_name}: {pass_kv}")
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
            "clock_hash": found["SUITE_CLOCK"][1]["hash"],
            "lifecycle_hash": found["SUITE_LIFECYCLE"][1]["hash"],
            "input_hash": found["SUITE_INPUT"][1]["hash"],
            "vfs_hash": found["SUITE_VFS"][1]["hash"],
            "ticket_hash": found["SUITE_TICKET"][1]["hash"],
            "fuzz_hash": found["SUITE_FUZZ"][1]["hash"],
            "reason_merge_hash": found["SUITE_REASON_MERGE"][1]["hash"],
            "async_slots_hash": found["SUITE_ASYNC_SLOTS"][1]["hash"],
            "haptics_hash": found["SUITE_HAPTICS"][1]["hash"],
            "display_metrics_hash": found["SUITE_DISPLAY_METRICS"][1]["hash"],
            "overall_hash": pass_kv["overall_hash"],
        }
        normalized = [found[pfx.strip()][0] for pfx in prefixes if pfx != "ALLOC_DETAIL "]
        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_normalized = normalized
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "clock": found["SUITE_CLOCK"][1],
            "lifecycle": found["SUITE_LIFECYCLE"][1],
            "input": found["SUITE_INPUT"][1],
            "vfs": found["SUITE_VFS"][1],
            "ticket": found["SUITE_TICKET"][1],
            "fuzz": found["SUITE_FUZZ"][1],
            "reason_merge": found["SUITE_REASON_MERGE"][1],
            "async_slots": found["SUITE_ASYNC_SLOTS"][1],
            "haptics": found["SUITE_HAPTICS"][1],
            "display_metrics": found["SUITE_DISPLAY_METRICS"][1],
            "summary": pass_kv,
            "alloc": alloc_kv,
        }
        print(
            f"[RUN] {cfg_name}: checks={pass_kv['checks']} failures={pass_kv['failures']} "
            f"allocs={alloc_kv['total_allocs']}/{alloc_kv['total_frees']} "
            f"overall_hash={pass_kv['overall_hash']} ({elapsed:.2f}s)",
            flush=True,
        )

    report = {
        "seed": args.seed,
        "iters": args.iters,
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "hashes": baseline_hashes,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} checks={results['wasm']['summary']['checks']} "
        f"leaks=0 overall_hash={baseline_hashes['overall_hash']} identical across all targets",
        flush=True,
    )


if __name__ == "__main__":
    main()
