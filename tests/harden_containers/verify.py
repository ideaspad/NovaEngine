"""Foundation Containers & SparseSet hardening verifier (Emscripten wasm32 Release + ASan + UBSan).

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_containers/verify.py
All temporary builds, logs, and reports are written out-of-tree under:
    C:/AA/.temp/NovaEngine/unit-harden-2/ (or --output).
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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-harden-containers"
DOTNET_EMSDK_BASE = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
DOTNET_EMSDK_CACHE = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
DOTNET_EMSDK_PYTHON = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK_FOUNDATION = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:kernel|jobs|platform_core|rhi|scene|ui|script|asset|input|physics|render|save|audio)|godot|webgpu)\b",
    re.I,
)

FORBIDDEN_LINK_SPARSESET = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:kernel|jobs|platform_core|rhi|ui|script|asset|input|physics|render|save|audio)|godot|webgpu)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "exit",
    "_abort_js",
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


def _is_writable_dir(path: Path) -> bool:
    try:
        path.mkdir(parents=True, exist_ok=True)
        probe = path / ".nova_write_probe"
        probe.write_text("ok", encoding="ascii")
        probe.unlink(missing_ok=True)
        return True
    except OSError:
        return False


def _seed_em_cache(em_cache: Path, inherited_cache: str = "") -> None:
    # Preserve the SDK fingerprint verbatim. Emscripten validates it and invalidates incompatible caches.
    if not (em_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file():
        candidates = [DOTNET_EMSDK_CACHE]
        if inherited_cache:
            candidates.insert(0, Path(inherited_cache))
        src = next((c for c in candidates if (c / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file()), None)
        if src is not None and src.resolve() != em_cache.resolve():
            em_cache.mkdir(parents=True, exist_ok=True)
            for name in ("sanity.txt", "sysroot_install.stamp"):
                f = src / name
                if f.is_file():
                    shutil.copy2(f, em_cache / name)
            for dirname in ("sysroot", "symbol_lists"):
                d = src / dirname
                if d.is_dir():
                    shutil.copytree(d, em_cache / dirname, dirs_exist_ok=True)


def build_env(out: Path) -> dict:
    sys_temp = tempfile.gettempdir()
    env = dict(os.environ, TEMP=sys_temp, TMP=sys_temp, TMPDIR=sys_temp, PYTHONDONTWRITEBYTECODE="1")
    # ASan/UBSan builds compile sanitizer sysroot libs on demand and require a writable cache.
    env.pop("EM_FROZEN_CACHE", None)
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
    if not (shutil.which("em++", path=env.get("PATH")) or shutil.which("em++.bat", path=env.get("PATH"))):
        if (DOTNET_EMSDK_BASE / "emscripten" / "em++.bat").is_file():
            extra = [str(DOTNET_EMSDK_BASE / "emscripten"), str(DOTNET_EMSDK_BASE / "bin")]
            existing = env.get("PATH", "")
            env["PATH"] = os.pathsep.join(extra) + (os.pathsep + existing if existing else "")
            if not env.get("EMSDK_PYTHON") and DOTNET_EMSDK_PYTHON.is_file():
                env["EMSDK_PYTHON"] = str(DOTNET_EMSDK_PYTHON)
    inherited_cache = env.get("EM_CACHE", "").strip()
    if inherited_cache and _is_writable_dir(Path(inherited_cache)):
        em_cache = Path(inherited_cache).resolve()
        require(not em_cache.is_relative_to(ROOT), "EM_CACHE must be outside GameEngine repository")
    else:
        em_cache = out / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)

    emxx = shutil.which("em++.bat", path=env.get("PATH")) or shutil.which("em++", path=env.get("PATH"))
    emxx_dir = Path(emxx).resolve().parent if emxx else (DOTNET_EMSDK_BASE / "emscripten")
    llvm_root = emxx_dir.parent / "bin"
    if not llvm_root.is_dir():
        llvm_root = DOTNET_EMSDK_BASE / "bin"
    _seed_em_cache(em_cache, inherited_cache)

    em_cfg = env.get("EM_CONFIG", "").strip()
    need_unfrozen_cfg = False
    if em_cfg and Path(em_cfg).is_file():
        if "FROZEN_CACHE" in Path(em_cfg).read_text(encoding="utf-8", errors="replace"):
            need_unfrozen_cfg = True
    elif not em_cfg and (DOTNET_EMSDK_BASE / "bin").is_dir():
        need_unfrozen_cfg = True
    if need_unfrozen_cfg:
        node = shutil.which("node", path=env.get("PATH")) or "node"
        cfg_path = out / "emconfig_harden.py"
        cfg_path.write_text(
            f"LLVM_ROOT = r'{llvm_root}'\n"
            f"BINARYEN_ROOT = r'{emxx_dir.parent}'\n"
            f"NODE_JS = r'{Path(node).resolve() if Path(node).is_file() else node}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(cfg_path)
    return env


def invoke(log_dir: Path, base_env: dict, *args, check: bool = True, timeout: int = 300):
    exe = shutil.which(str(args[0]), path=base_env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    env = dict(base_env, PYTHONDONTWRITEBYTECODE="1")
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
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|launder|numeric_limits|"
        r"is_copy_constructible_v|is_copy_assignable_v|is_move_constructible_v|"
        r"is_nothrow_move_constructible_v|is_nothrow_move_assignable_v|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|"
        r"memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random|deque|list|queue)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 3, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def run_queue_compile_rejection_check(out: Path, env: dict) -> dict:
    probe_dir = out / "queue_compile_reject"
    probe_dir.mkdir(parents=True, exist_ok=True)
    cases = [
        ("zero_capacity", "Queue<uint8_t, 0u> q;"),
        ("above_2p31", "Queue<uint8_t, UINT32_C(0x80000001)> q;"),
        ("uint32_max", "Queue<uint8_t, UINT32_MAX> q;"),
        ("wasm32_byte_overflow", "Queue<uint32_t, UINT32_C(0x80000000)> q;"),
    ]
    results = {}
    for name, decl in cases:
        src = probe_dir / f"reject_{name}.cpp"
        obj = probe_dir / f"reject_{name}.o"
        src.write_text(
            "#include <stdint.h>\n"
            '#include "sequence/queue.hpp"\n'
            f"void instantiate() {{ nova::{decl} (void)q; }}\n",
            encoding="utf-8",
        )
        comp, _ = invoke(
            probe_dir,
            env,
            "em++",
            *PROBE_FLAGS,
            f"-I{ROOT / 'engine/foundation'}",
            "-c",
            src,
            "-o",
            obj,
            check=False,
        )
        combined = (comp.stdout + "\n" + comp.stderr).strip()
        require(
            comp.returncode != 0 and "static assertion failed" in combined,
            f"Queue compile-time rejection failed for {name} (exit={comp.returncode}):\n{combined}",
        )
        matched = next((ln.strip() for ln in combined.splitlines() if "static assertion failed" in ln), "")
        results[name] = {"rejected": True, "exit_code": comp.returncode, "diagnostic": matched}
    print(f"[QUEUE-STATIC] compile-time rejection OK ({len(cases)}/{len(cases)} rejected)", flush=True)
    return results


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


def _has_cmake_ninja(env: dict) -> bool:
    path = env.get("PATH")
    return bool(
        shutil.which("cmake", path=path)
        and shutil.which("ninja", path=path)
        and (shutil.which("emcmake", path=path) or shutil.which("emcmake.bat", path=path))
    )


def _build_config_direct_emxx(build_dir: Path, env: dict, sanitizer: str) -> None:
    opt = "-O1" if sanitizer else "-O2"
    san_flags = (
        [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
        if sanitizer
        else ["-DNDEBUG"]
    )
    own_flags = ["-std=c++20", opt, "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", *san_flags]
    link_common = [*NODE_FLAGS, opt]
    if sanitizer:
        link_common.extend(san_flags)
    else:
        link_common.append("-sSTACK_OVERFLOW_CHECK=2")

    inc_foundation = f"-I{ROOT / 'engine/foundation'}"
    inc_scene = f"-I{ROOT / 'engine/scene'}"
    inc_here = f"-I{HERE}"

    compile_db = []

    def compile_obj(src: Path, obj: Path, extra_inc: list[str]) -> None:
        obj.parent.mkdir(parents=True, exist_ok=True)
        cmd = ["em++", *own_flags, *extra_inc, "-c", str(src), "-o", str(obj)]
        invoke(build_dir, env, *cmd)
        compile_db.append(
            {
                "directory": str(build_dir),
                "command": " ".join(cmd),
                "file": str(src),
            }
        )

    found_obj = build_dir / "CMakeFiles" / "nova_foundation.dir" / "nova_foundation.o"
    compile_obj(ROOT / "engine/foundation/nova_foundation.cpp", found_obj, [inc_foundation])
    lib_foundation = build_dir / "libnova_foundation.a"
    invoke(build_dir, env, "emar", "rcs", lib_foundation, found_obj)

    hc_obj = build_dir / "CMakeFiles" / "harden_containers.dir" / "test_harden_containers.o"
    compile_obj(HERE / "test_harden_containers.cpp", hc_obj, [inc_foundation, inc_here])
    invoke(
        build_dir,
        env,
        "em++",
        hc_obj,
        lib_foundation,
        *link_common,
        f"-Wl,-Map={build_dir / 'harden_containers.map'}",
        "-o",
        build_dir / "harden_containers.js",
    )

    hs_obj = build_dir / "CMakeFiles" / "harden_sparseset.dir" / "test_harden_sparseset.o"
    ent_obj = build_dir / "CMakeFiles" / "harden_sparseset.dir" / "entity.o"
    compile_obj(HERE / "test_harden_sparseset.cpp", hs_obj, [inc_foundation, inc_scene, inc_here])
    compile_obj(ROOT / "engine/scene/world/entity.cpp", ent_obj, [inc_foundation, inc_scene])
    invoke(
        build_dir,
        env,
        "em++",
        hs_obj,
        ent_obj,
        lib_foundation,
        *link_common,
        f"-Wl,-Map={build_dir / 'harden_sparseset.map'}",
        "-o",
        build_dir / "harden_sparseset.js",
    )

    (build_dir / "compile_commands.json").write_text(json.dumps(compile_db, indent=2), encoding="utf-8")


def build_config(out: Path, env: dict, name: str, sanitizer: str = "") -> Path:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    if _has_cmake_ninja(env):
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
        invoke(
            build_dir,
            env,
            "cmake",
            "--build",
            build_dir,
            "--target",
            "harden_containers",
            "harden_sparseset",
            "--parallel",
            "6",
        )
    else:
        _build_config_direct_emxx(build_dir, env, sanitizer)

    expected_flags = ["-std=c++20", "-O1" if sanitizer else "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions"]
    commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    checked_own = 0
    for item in commands:
        src_path = Path(item["file"]).resolve()
        if src_path.is_relative_to(HERE):
            tokens = item["command"].split()
            for flag in expected_flags:
                require(flag in tokens, f"Missing {flag} for {src_path} in {name}")
            checked_own += 1
    require(checked_own >= 2, f"Expected >=2 own source entries in compile_commands.json for {name}, got {checked_own}")

    for target_name, forbidden_re in (
        ("harden_containers", FORBIDDEN_LINK_FOUNDATION),
        ("harden_sparseset", FORBIDDEN_LINK_SPARSESET),
    ):
        map_path = build_dir / f"{target_name}.map"
        map_text = map_path.read_text(encoding="utf-8", errors="replace")
        hit = forbidden_re.search(wasm_link_names(map_text))
        if hit:
            snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
            raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    stl_sym_re = re.compile(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|deque|list)<")
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_found, _ = invoke(build_dir, env, nm_tool, "-C", build_dir / "libnova_foundation.a")
        require(not stl_sym_re.search(nm_found.stdout), "STL symbol detected in libnova_foundation.a")
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        for target_name in ("harden_containers", "harden_sparseset"):
            tdir = build_dir / "CMakeFiles" / f"{target_name}.dir"
            objs = list(tdir.rglob("*.o")) + list(tdir.rglob("*.obj"))
            require(len(objs) >= 1, f"Missing object files for {target_name}")
            for obj in objs:
                nm_obj, _ = invoke(build_dir, env, nm_tool, "-C", obj)
                require(not stl_sym_re.search(nm_obj.stdout), f"STL symbol detected in {obj.name}")
            wasm_file = build_dir / f"{target_name}.wasm"
            imp_run, _ = invoke(build_dir, env, "node", "-e", script, wasm_file)
            imports = json.loads(imp_run.stdout)
            require(
                all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
                f"Unexpected wasm release imports for {target_name}: {imports}",
            )

    print(f"[BUILD] {name}: OK (compile flags, link maps, symbols & imports clean)", flush=True)
    return build_dir


def run_binary(run_dir: Path, env: dict, build_dir: Path, target_name: str, expected_prefixes: list[str], pass_prefix: str):
    exe = build_dir / f"{target_name}.js"
    res, elapsed = invoke(run_dir, env, "node", exe, timeout=300)
    lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

    parsed = {}
    normalized = []
    for prefix in expected_prefixes:
        line = next((ln for ln in lines if ln.startswith(prefix + " ")), None)
        require(line is not None, f"Missing {prefix} line in {target_name}:\n{res.stdout}")
        parsed[prefix] = parse_kv(line)
        normalized.append(line)

    alloc_line = next((ln for ln in lines if ln.startswith("ALLOC_DETAIL ")), None)
    pass_line = next((ln for ln in lines if ln.startswith(pass_prefix + " ")), None)
    require(alloc_line is not None and pass_line is not None, f"Missing summary lines in {target_name}:\n{res.stdout}")
    normalized.append(pass_line)

    alloc_kv = parse_kv(alloc_line)
    pass_kv = parse_kv(pass_line)

    require(pass_kv["failures"] == "0", f"Failures in {target_name}: {pass_kv}\n{res.stdout}")
    require(pass_kv["alloc_balanced"] == "1", f"Allocator unbalanced in {target_name}: {pass_kv} {alloc_kv}")
    require(
        alloc_kv["active_count"] == "0"
        and alloc_kv["active_bytes"] == "0"
        and alloc_kv["invalid_deallocs"] == "0"
        and alloc_kv["cross_deallocs"] == "0"
        and alloc_kv["align_violations"] == "0"
        and alloc_kv["total_allocs"] == alloc_kv["total_frees"]
        and int(alloc_kv["total_allocs"]) > 0,
        f"Leak or invalid dealloc in {target_name}: {alloc_kv}",
    )
    return {
        "elapsed_sec": round(elapsed, 3),
        "suites": parsed,
        "summary": pass_kv,
        "alloc": alloc_kv,
        "normalized": normalized,
    }


def main():
    parser = argparse.ArgumentParser(description="Foundation Containers & SparseSet hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    check_stl_purity()

    versions = {}
    for tool in ("em++", "node", "python"):
        r, _ = invoke(out, env, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""
    for opt_tool in ("cmake", "ninja"):
        if shutil.which(opt_tool, path=env.get("PATH")):
            r, _ = invoke(out, env, opt_tool, "--version")
            versions[opt_tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""
        else:
            versions[opt_tool] = "absent (direct-em++ fallback)"

    san_check = run_sanitizer_selfcheck(out, env)
    queue_static = run_queue_compile_rejection_check(out, env)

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
    total_checks = 0

    for cfg_name, info in builds.items():
        c_res = run_binary(
            run_dir,
            env,
            info["dir"],
            "harden_containers",
            ["SUITE_ARRAY", "SUITE_HASHMAP", "SUITE_RINGBUFFER", "SUITE_PAGEDPOOL"],
            "HARDEN_CONTAINERS_PASS",
        )
        s_res = run_binary(
            run_dir,
            env,
            info["dir"],
            "harden_sparseset",
            ["SUITE_SPARSESET"],
            "HARDEN_SPARSESET_PASS",
        )
        cfg_checks = int(c_res["summary"]["checks"]) + int(s_res["summary"]["checks"])
        cfg_allocs = int(c_res["alloc"]["total_allocs"]) + int(s_res["alloc"]["total_allocs"])
        cfg_frees = int(c_res["alloc"]["total_frees"]) + int(s_res["alloc"]["total_frees"])
        require(cfg_allocs == cfg_frees and cfg_allocs > 0, f"Combined alloc mismatch in {cfg_name}")

        hashes = {
            "array_hash": c_res["suites"]["SUITE_ARRAY"]["hash"],
            "hashmap_hash": c_res["suites"]["SUITE_HASHMAP"]["hash"],
            "ringbuffer_hash": c_res["suites"]["SUITE_RINGBUFFER"]["hash"],
            "pagedpool_hash": c_res["suites"]["SUITE_PAGEDPOOL"]["hash"],
            "containers_overall_hash": c_res["summary"]["overall_hash"],
            "sparseset_hash": s_res["suites"]["SUITE_SPARSESET"]["hash"],
        }
        normalized = c_res["normalized"] + s_res["normalized"]

        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_normalized = normalized
            total_checks = cfg_checks
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "checks": cfg_checks,
            "total_allocs": cfg_allocs,
            "total_frees": cfg_frees,
            "harden_containers": {k: v for k, v in c_res.items() if k != "normalized"},
            "harden_sparseset": {k: v for k, v in s_res.items() if k != "normalized"},
        }
        print(
            f"[RUN] {cfg_name}: checks={cfg_checks} failures=0 leaks=0 "
            f"allocs={cfg_allocs}/{cfg_frees} "
            f"containers_hash={hashes['containers_overall_hash']} sparseset_hash={hashes['sparseset_hash']} "
            f"({c_res['elapsed_sec'] + s_res['elapsed_sec']:.2f}s)",
            flush=True,
        )

    report = {
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "queue_compile_rejection": queue_static,
        "total_checks": total_checks,
        "hashes": baseline_hashes,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} checks={total_checks} leaks=0 "
        f"containers_hash={baseline_hashes['containers_overall_hash']} "
        f"sparseset_hash={baseline_hashes['sparseset_hash']} (identical across all targets)",
        flush=True,
    )


if __name__ == "__main__":
    main()
