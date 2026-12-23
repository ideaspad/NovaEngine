"""Emscripten WASM hardening & property regression verifier for NovaEngine Input Action System.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_input/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-8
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
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-8")
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|libnova_(?:kernel|jobs|platform_core|rhi|scene|ui|script|asset|physics|render|save|audio)|godot|webgpu)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "exit",
    "__assert_fail",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str):
    if not cond:
        raise RuntimeError(detail)


def build_env(out_dir: Path) -> dict:
    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    tc_root = Path(env.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    extra_paths = []
    if tc_root.is_dir():
        candidates = [
            tc_root,
            tc_root / "emsdk",
            tc_root / "emsdk" / "upstream" / "emscripten",
            tc_root / "emsdk" / "upstream" / "bin",
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "emsdk" / "node",
        ]
        for cand in candidates:
            if cand.is_dir():
                extra_paths.append(str(cand))
        node_dirs = list((tc_root / "emsdk" / "node").glob("*/bin")) if (tc_root / "emsdk" / "node").is_dir() else []
        for nd in node_dirs:
            extra_paths.append(str(nd))
    if extra_paths:
        # Append fallback toolchain paths so existing PATH tools take precedence if present.
        env["PATH"] = env.get("PATH", "") + os.pathsep + os.pathsep.join(extra_paths)
    if not env.get("EM_CACHE"):
        em_cache = out_dir / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def invoke(log_dir: Path, env: dict, *args, timeout: int = 600):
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
    with LOG_LOCK:
        with (log_dir / "commands.log").open("a", encoding="utf-8") as log:
            print(f"> [{elapsed:.2f}s] {subprocess.list2cmdline(cmd)}", file=log)
            print(f"exit={run.returncode}", file=log)
            if run.stdout:
                print("STDOUT:\n" + run.stdout.rstrip(), file=log)
            if run.stderr:
                print("STDERR:\n" + run.stderr.rstrip(), file=log)
            print("", file=log)
    if run.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{run.stdout[-2500:]}\nSTDERR:\n{run.stderr[-2500:]}"
        )
    return run, elapsed


def check_stl_purity():
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|"
        r"functional|optional|variant|iostream|sstream|fstream|random|deque|list|queue|stack|tuple)>",
        re.M,
    )
    input_dir = ROOT / "engine" / "input"
    r2d_dir = ROOT / "engine" / "runtime_2d"
    sources = sorted(
        [
            *HERE.glob("*.cpp"),
            *HERE.glob("*.hpp"),
            *input_dir.rglob("*.cpp"),
            *input_dir.rglob("*.hpp"),
            r2d_dir / "input_system_2d.hpp",
            r2d_dir / "input_system_2d.cpp",
        ]
    )
    require(len(sources) >= 1, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src}: {hit.group(0) if hit else ''}")


def parse_summary(stdout: str) -> dict:
    lines = [ln.strip() for ln in stdout.replace("\r", "").splitlines() if ln.strip()]
    summary_line = next((ln for ln in lines if ln.startswith("HARDEN_INPUT_SUMMARY ")), None)
    require(summary_line is not None, f"Missing HARDEN_INPUT_SUMMARY in output:\n{stdout}")
    kv = {}
    for token in summary_line.split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            kv[k] = v
    group_hashes = {}
    for ln in lines:
        m = re.match(r"^(HARDEN-[A-Z0-9-]+)\s+ok\b.*\bhash=([0-9a-f]{16})$", ln)
        if m:
            group_hashes[m.group(1)] = m.group(2)
    return {"lines": lines, "summary": kv, "group_hashes": group_hashes}


INPUT_SOURCES = ("key_codes.cpp", "raw_events.cpp", "action_map.cpp", "input_router.cpp")
CAMERA_SOURCES = ("screen_adapter.cpp", "camera2d_controller.cpp", "camera2d_system.cpp")
EXPECTED_GROUPS = 8


def build_and_run(out: Path, env: dict, name: str, sanitizer: str = "") -> dict:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    has_cmake = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))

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

    if has_cmake:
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

        print(f"[{name}] configuring & building (cmake+ninja)...", flush=True)
        invoke(build_dir, env, *cmake_cmd)
        invoke(
            build_dir,
            env,
            "cmake",
            "--build",
            build_dir,
            "--target",
            "harden_input_tests",
            "harden_input_adapter_tests",
            "--parallel",
            "6",
        )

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
        lib_input = build_dir / "input" / "libnova_input.a"
        obj_dir = build_dir / "CMakeFiles" / "harden_input_tests.dir"
    else:
        print(f"[{name}] building (direct em++)...", flush=True)
        obj_dir = build_dir / "obj"
        obj_dir.mkdir(parents=True, exist_ok=True)
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        cc_flags = [*expected_flags, *san_flags]
        base_inc = [
            "-I" + str(ROOT / "engine" / "foundation"),
            "-I" + str(ROOT / "engine" / "camera" / "2d"),
            "-I" + str(ROOT / "engine" / "input"),
        ]
        adapter_inc = [
            *base_inc,
            "-I" + str(ROOT / "engine" / "runtime_2d"),
            "-I" + str(ROOT / "engine" / "rendering" / "rhi"),
        ]
        link_flags = [
            "-O1" if sanitizer else "-O2",
            *san_flags,
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
        ]
        if not sanitizer:
            link_flags.append("-sSTACK_OVERFLOW_CHECK=2")

        input_objs = [obj_dir / (Path(src).stem + ".o") for src in INPUT_SOURCES]
        fnd_obj = obj_dir / "nova_foundation.o"
        cam_objs = [obj_dir / (Path(src).stem + ".o") for src in CAMERA_SOURCES]
        test_obj = obj_dir / "test_harden_input.o"
        adapter_test_obj = obj_dir / "test_harden_input_adapter.o"
        adapter_sys_obj = obj_dir / "input_system_2d.o"

        compile_jobs = [
            *((base_inc, ROOT / "engine" / "input" / src, obj) for src, obj in zip(INPUT_SOURCES, input_objs)),
            (base_inc, ROOT / "engine" / "foundation" / "nova_foundation.cpp", fnd_obj),
            *((base_inc, ROOT / "engine" / "camera" / "2d" / src, obj) for src, obj in zip(CAMERA_SOURCES, cam_objs)),
            (base_inc, HERE / "test_harden_input.cpp", test_obj),
            (adapter_inc, HERE / "test_harden_input_adapter.cpp", adapter_test_obj),
            (adapter_inc, ROOT / "engine" / "runtime_2d" / "input_system_2d.cpp", adapter_sys_obj),
        ]
        with ThreadPoolExecutor(max_workers=4) as pool:
            futs = [pool.submit(invoke, build_dir, env, "em++", *cc_flags, *inc, "-c", src, "-o", obj)
                    for inc, src, obj in compile_jobs]
            for fut in futs:
                fut.result()

        lib_input = build_dir / "libnova_input.a"
        if lib_input.exists():
            lib_input.unlink()
        ar_tool = "emar" if shutil.which("emar", path=env.get("PATH")) else "llvm-ar"
        invoke(build_dir, env, ar_tool, "rcs", lib_input, *input_objs)

        support_objs = [fnd_obj, *cam_objs]
        invoke(build_dir, env, "em++", *link_flags, f"-Wl,-Map={build_dir / 'harden_input_tests.map'}",
               test_obj, lib_input, *support_objs, "-o", build_dir / "harden_input_tests.js")
        invoke(build_dir, env, "em++", *link_flags, f"-Wl,-Map={build_dir / 'harden_input_adapter_tests.map'}",
               adapter_test_obj, adapter_sys_obj, lib_input, *support_objs, "-o",
               build_dir / "harden_input_adapter_tests.js")

    map_path = build_dir / "harden_input_tests.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    imports_info = {}
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_lib, _ = invoke(build_dir, env, nm_tool, "-C", lib_input)
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_lib.stdout),
            "STL symbol detected in libnova_input.a",
        )
        objs = [obj_dir / "test_harden_input.o"] if (obj_dir / "test_harden_input.o").exists() else (
            list(obj_dir.glob("*.o")) + list(obj_dir.glob("*.obj"))
        )
        require(len(objs) >= 1, "Missing harden_input_tests object file")
        nm_obj, _ = invoke(build_dir, env, nm_tool, "-C", objs[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_obj.stdout),
            f"STL symbol detected in {objs[0].name}",
        )
        wasm_file = build_dir / "harden_input_tests.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, env, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        names = sorted({item["name"] for item in imports})
        require(set(names).issubset(ALLOWED_WASM_IMPORTS), f"Unexpected WASM imports: {names}")
        imports_info["wasm_imports"] = names

    exe = build_dir / "harden_input_tests.js"
    print(f"[{name}] running...", flush=True)
    run_res, elapsed = invoke(build_dir, env, "node", exe)
    parsed = parse_summary(run_res.stdout)
    (out / f"{name}_output.log").write_text(run_res.stdout, encoding="utf-8")

    s = parsed["summary"]
    require(s.get("groups") == str(EXPECTED_GROUPS), f"{name}: expected groups={EXPECTED_GROUPS}, got {s}")
    require(s.get("leaks") == "0", f"{name}: expected leaks=0, got {s}")
    require(s.get("active_bytes") == "0" and s.get("active_count") == "0", f"{name}: active memory not 0: {s}")
    require("hot_allocs=0" in run_res.stdout, f"{name}: missing hot_allocs=0")
    require("steady_allocs=0" in run_res.stdout, f"{name}: missing steady_allocs=0")
    require(len(parsed["group_hashes"]) == EXPECTED_GROUPS,
            f"{name}: expected {EXPECTED_GROUPS} group hashes, got {parsed['group_hashes']}")

    adapter_exe = build_dir / "harden_input_adapter_tests.js"
    adapter_run, adapter_elapsed = invoke(build_dir, env, "node", adapter_exe)
    (out / f"{name}_adapter_output.log").write_text(adapter_run.stdout, encoding="utf-8")
    adapter_line = next(
        (ln.strip() for ln in adapter_run.stdout.replace("\r", "").splitlines() if ln.strip().startswith("HARDEN_INPUT_ADAPTER_SUMMARY ")),
        None,
    )
    require(adapter_line is not None, f"{name}: missing HARDEN_INPUT_ADAPTER_SUMMARY:\n{adapter_run.stdout}")
    require("leaks=0" in adapter_line and "hot_allocs=0" in adapter_line, f"{name}: adapter check failed: {adapter_line}")
    adapter_hash = next((tok.split("=", 1)[1] for tok in adapter_line.split()[1:] if tok.startswith("overall_hash=")), "")
    require(len(adapter_hash) == 16, f"{name}: missing adapter overall_hash: {adapter_line}")

    print(
        f"[{name}] PASS elapsed={elapsed + adapter_elapsed:.2f}s groups={s['groups']} checks={s['checks']} "
        f"leaks={s['leaks']} overall_hash={s['overall_hash']} adapter_hash={adapter_hash}",
        flush=True,
    )
    return {
        "name": name,
        "elapsed_sec": round(elapsed + adapter_elapsed, 3),
        "lines": [*parsed["lines"], adapter_line],
        "summary": s,
        "group_hashes": parsed["group_hashes"],
        "adapter_hash": adapter_hash,
        "imports": imports_info,
    }


def main():
    parser = argparse.ArgumentParser(description="Verify NovaEngine Input Action System hardening suite.")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Out-of-tree build & log directory.")
    parser.add_argument("--skip-ubsan", action="store_true", help="Skip optional wasm UBSan target.")
    parser.add_argument("--skip-asan", action="store_true", help="Skip optional wasm ASan target.")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"Refusing in-tree --output directory: {out}")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    check_stl_purity()

    em_ver, _ = invoke(out, env, "em++", "--version")
    node_ver, _ = invoke(out, env, "node", "--version")

    targets = [
        ("wasm", ""),
    ]
    if not args.skip_ubsan:
        targets.append(("wasm_ubsan", "undefined"))
    if not args.skip_asan:
        targets.append(("wasm_asan", "address"))

    results = {}
    for name, san in targets:
        results[name] = build_and_run(out, env, name, san)

    ref_lines = results["wasm"]["lines"]
    ref_hash = results["wasm"]["summary"]["overall_hash"]
    for name, data in results.items():
        require(data["lines"] == ref_lines, f"Cross-profile output mismatch between wasm and {name}!")
        require(data["summary"]["overall_hash"] == ref_hash, f"Cross-profile hash mismatch for {name}!")

    report = {
        "suite": "tests/harden_input",
        "toolchain": {
            "em++": em_ver.stdout.splitlines()[0].strip(),
            "node": node_ver.stdout.strip(),
        },
        "checks": int(results["wasm"]["summary"]["checks"]),
        "groups": int(results["wasm"]["summary"]["groups"]),
        "leaks": int(results["wasm"]["summary"]["leaks"]),
        "overall_hash": ref_hash,
        "group_hashes": results["wasm"]["group_hashes"],
        "targets": {k: {"elapsed_sec": v["elapsed_sec"], "imports": v["imports"]} for k, v in results.items()},
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    print(
        f"PASS tests/harden_input targets={len(results)} groups={report['groups']} "
        f"checks={report['checks']} leaks={report['leaks']} overall_hash={ref_hash} parity=IDENTICAL"
    )


if __name__ == "__main__":
    main()
