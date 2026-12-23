"""Kernel Module DAG & Lifecycle hardening and property regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_kernel/verify.py
All temporary builds, link maps, logs, and summary JSON are written out-of-tree under:
    C:/AA/.temp/NovaEngine/unit-harden-5/ (or --output).
"""

import argparse
from contextlib import ExitStack
import ctypes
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
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/unit-harden-5")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

ALLOWED_ANGLE_HEADERS = {
    "kernel.hpp",
    "graph.hpp",
    "jobs.hpp",
    "host.hpp",
    "foundation.hpp",
    "atomic",
    "limits",
    "limits.h",
    "math.h",
    "new",
    "stddef.h",
    "stdint.h",
    "stdio.h",
    "stdlib.h",
    "string.h",
    "utility",
}

FORBIDDEN_STL_SYMBOL = re.compile(
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|queue|stack|array|function|shared_ptr|unique_ptr|weak_ptr|optional|variant|"
    r"any|tuple|pair|span|sort|stable_sort|find|for_each|transform|accumulate|cout|cerr|cin|"
    r"stringstream|fstream|regex|mt19937|random_device)\b"
)

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:scene|physics|render|rhi|script|ui|audio|networking|save|asset|input|vfx|nav|anim)|"
    r"godot|webgpu|metal\.framework)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "abort",
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
    "proc_exit",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def make_env(out: Path, scratch: ExitStack) -> dict:
    env = dict(os.environ)
    env["TEMP"] = str(out)
    env["TMP"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    extra_paths = []
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "")
    if tc_root:
        tc = Path(tc_root)
        for cand in (
            tc,
            tc / "emsdk" / "upstream" / "emscripten",
            tc / "emsdk" / "upstream" / "bin",
            tc / "emsdk" / "install" / "emscripten",
            tc / "emsdk" / "install" / "bin",
        ):
            if cand.is_dir():
                extra_paths.append(str(cand))
    for fallback in (
        env.get("NOVA_EMSCRIPTEN_BIN", "F:/emsdk/upstream/emscripten"),
        "F:/emsdk/upstream/bin",
    ):
        if fallback and Path(fallback).is_dir() and fallback not in extra_paths:
            extra_paths.append(fallback)

    # Discover .NET Emscripten SDK pack if em++ is not yet available on PATH.
    has_empp = shutil.which("em++", path=os.pathsep.join([*extra_paths, env.get("PATH", "")])) is not None
    dn_base = None
    dn_cache = None
    if not has_empp:
        packs_dir = Path("C:/Program Files/dotnet/packs")
        if packs_dir.is_dir():
            for sdk_dir in sorted(packs_dir.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True):
                for ver_dir in sorted(sdk_dir.iterdir(), reverse=True):
                    cand = ver_dir / "tools"
                    if (cand / "emscripten" / "em++.bat").is_file():
                        dn_base = cand
                        break
                if dn_base is not None:
                    break
            for cache_dir in sorted(packs_dir.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64"), reverse=True):
                for ver_dir in sorted(cache_dir.iterdir(), reverse=True):
                    cand = ver_dir / "tools" / "emscripten" / "cache"
                    if cand.is_dir():
                        dn_cache = cand
                        break
                if dn_cache is not None:
                    break
        if dn_base is not None:
            if os.name == "nt":
                buf = ctypes.create_unicode_buffer(512)
                if ctypes.windll.kernel32.GetShortPathNameW(str(dn_base), buf, 512) > 0:
                    dn_base = Path(buf.value)
            extra_paths.append(str(dn_base / "emscripten"))
            extra_paths.append(str(dn_base / "bin"))
            if not env.get("EMSDK_PYTHON"):
                for py_pack in sorted(packs_dir.glob("Microsoft.NET.Runtime.Emscripten.*.Python.win-x64"), reverse=True):
                    for ver_dir in sorted(py_pack.iterdir(), reverse=True):
                        py_exe = ver_dir / "tools" / "python.exe"
                        if py_exe.is_file():
                            env["EMSDK_PYTHON"] = str(py_exe)
                            break
                    if env.get("EMSDK_PYTHON"):
                        break

    if extra_paths:
        env["PATH"] = os.pathsep.join([*extra_paths, env.get("PATH", "")])

    if not env.get("EM_CACHE"):
        if dn_base is not None:
            # Keep EM_CACHE and TEMP short inside system temp so Emscripten's system_libs.py relative paths
            # stay safely under the 260-char Windows MAX_PATH limit.
            # Do not share a mutable cache across simultaneous test runs. Missing
            # sanitizer libraries require EM_CACHE on the same drive as the SDK.
            root = Path(tempfile.gettempdir())
            if os.name == "nt" and root.drive.lower() != dn_base.drive.lower():
                root = Path(os.environ["LOCALAPPDATA"]) / "Temp"
                require(root.drive.lower() == dn_base.drive.lower(), "Use TEMP on the Emscripten SDK drive")
            work = Path(scratch.enter_context(tempfile.TemporaryDirectory(prefix="nk-", dir=root)))
            em_cache = work / "c"
            em_tmp = work / "t"
            em_tmp.mkdir(parents=True, exist_ok=True)
            env["TEMP"] = str(em_tmp)
            env["TMP"] = str(em_tmp)
        else:
            em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)

    # When using the .NET Emscripten pack without a user EM_CONFIG, seed a writable out-of-tree EM_CACHE
    # from the prebuilt Cache pack so prebuilt sysroot libs (e.g. libGL-getprocaddr.a, libc-asan-debug.a)
    # are reused while missing sanitizer runtimes (e.g. libubsan_rt.a) can compile cleanly on demand.
    if dn_base is not None and not env.get("EM_CONFIG"):
        node_exe = shutil.which("node", path=env.get("PATH", "")) or "C:/Program Files/nodejs/node.exe"
        em_cache_path = Path(env["EM_CACHE"])
        em_cache_path.mkdir(parents=True, exist_ok=True)
        if dn_cache is not None and em_cache_path.resolve() != dn_cache.resolve():
            if not (em_cache_path / "sysroot_install.stamp").is_file():
                shutil.copytree(dn_cache, em_cache_path, dirs_exist_ok=True)
            # Align sanity.txt with the local LLVM_ROOT so Emscripten reuses prebuilt sysroot libs
            # instead of wiping the seeded cache (and still compiles missing sanitizer runtimes on demand).
            orig_sanity = (dn_cache / "sanity.txt").read_text(encoding="utf-8").strip() if (dn_cache / "sanity.txt").is_file() else ""
            em_ver = orig_sanity.split("|", 1)[0] if "|" in orig_sanity else ""
            if em_ver:
                (em_cache_path / "sanity.txt").write_text(f"{em_ver}|{dn_base / 'bin'}\n", encoding="utf-8")
        cfg_path = out / "emconfig.py"
        cfg_path.write_text(
            f"LLVM_ROOT = r'{dn_base / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_base}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{em_cache_path}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(cfg_path)
        env.pop("EM_FROZEN_CACHE", None)

    return env


def invoke(out: Path, env: dict, label: str, *args, check: bool = True, timeout: int = 300):
    raw_exe = str(args[0])
    resolved = shutil.which(raw_exe, path=env.get("PATH", "")) or raw_exe
    cmd = [resolved, *[str(a) for a in args[1:]]]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=out,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    with (out / "commands.log").open("a", encoding="utf-8") as log:
        log.write(f"> [{label} {elapsed:.3f}s] {subprocess.list2cmdline(cmd)}\n")
        log.write(f"exit={run.returncode}\n")
        if run.stdout:
            log.write("STDOUT:\n" + run.stdout.rstrip() + "\n")
        if run.stderr:
            log.write("STDERR:\n" + run.stderr.rstrip() + "\n")
        log.write("\n")
    if check and run.returncode != 0:
        raise RuntimeError(
            f"[{label}] failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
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


def check_stl_purity() -> int:
    scan_dirs = [HERE, ROOT / "engine" / "kernel" / "core"]
    sources = sorted(
        f
        for d in scan_dirs
        for f in d.rglob("*")
        if f.is_file() and f.suffix in {".cpp", ".hpp", ".h", ".cc", ".cxx"}
    )
    require(len(sources) >= 4, f"Expected C++ sources in {scan_dirs}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SYMBOL.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
        for hdr in re.findall(r"^\s*#\s*include\s*<([^>]+)>", text, re.M):
            require(hdr in ALLOWED_ANGLE_HEADERS, f"Disallowed header <{hdr}> in {src.name}")
    print(f"[ADR-0012] zero-STL scan OK ({len(sources)} files)", flush=True)
    return len(sources)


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
            f"san_{target}_{mode}_build_defect",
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

        run_defect, _ = invoke(
            probe_dir,
            env,
            f"san_{target}_{mode}_run_defect",
            "node",
            defect_out,
            check=False,
        )
        combined = run_defect.stdout + "\n" + run_defect.stderr
        if run_defect.returncode == 0 or expected_msg not in combined:
            raise RuntimeError(
                f"Sanitizer probe failed to detect {mode} on {target} (exit={run_defect.returncode}):\n{combined}"
            )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            env,
            f"san_{target}_{mode}_build_clean",
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(
            probe_dir,
            env,
            f"san_{target}_{mode}_run_clean",
            "node",
            clean_out,
            check=True,
        )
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
    use_cmake = (
        shutil.which("cmake", path=env.get("PATH", "")) is not None
        and shutil.which("ninja", path=env.get("PATH", "")) is not None
        and shutil.which("emcmake", path=env.get("PATH", "")) is not None
    )

    if use_cmake:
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

        invoke(build_dir, env, f"{name}_configure", *cmake_cmd)
        invoke(build_dir, env, f"{name}_build", "cmake", "--build", build_dir, "--target", "harden_kernel", "-j", "4")

        # Verify direct target link graph
        links = [ln.strip() for ln in (build_dir / "links.txt").read_text(encoding="utf-8").splitlines() if ln.strip()]
        require(
            links == ["nova_kernel", "nova_jobs;nova_platform_core", "nova_foundation", "nova_foundation"],
            f"[{name}] unexpected links.txt: {links}",
        )

        # Verify compile flags on our own source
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
                    require(flag in tokens, f"[{name}] missing {flag} for {src_path}")
                checked_own += 1
        require(checked_own == 1, f"[{name}] expected 1 own TU in compile_commands.json, got {checked_own}")
        obj_dir = build_dir / "CMakeFiles" / "harden_kernel.dir"
        obj_candidates = list(obj_dir.glob("*.o")) + list(obj_dir.glob("*.obj"))
        kernel_lib = build_dir / "kernel" / "libnova_kernel.a"
        jobs_lib = build_dir / "kernel" / "libnova_jobs.a"
    else:
        opt_flag = "-O1" if sanitizer else "-O2"
        own_flags = [
            "-std=c++20",
            opt_flag,
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-rtti",
            "-fno-exceptions",
            "-ffp-contract=off",
        ]
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        inc_foundation = f"-I{ROOT / 'engine' / 'foundation'}"
        inc_pal = f"-I{ROOT / 'engine' / 'platform' / 'core'}"
        inc_jobs = f"-I{ROOT / 'engine' / 'kernel' / 'jobs'}"
        inc_kernel = f"-I{ROOT / 'engine' / 'kernel' / 'core'}"

        obj_root = build_dir / "obj"
        obj_root.mkdir(parents=True, exist_ok=True)
        kernel_dir = build_dir / "kernel"
        kernel_dir.mkdir(parents=True, exist_ok=True)

        tus = [
            ("foundation", ROOT / "engine" / "foundation" / "nova_foundation.cpp", [inc_foundation]),
            ("host", ROOT / "engine" / "platform" / "core" / "host.cpp", [inc_pal, inc_foundation]),
            ("graph", ROOT / "engine" / "kernel" / "jobs" / "graph.cpp", [inc_jobs, inc_foundation, "-DNOVA_SINGLE_THREADED=1"]),
            ("jobs", ROOT / "engine" / "kernel" / "jobs" / "jobs.cpp", [inc_jobs, inc_foundation, "-DNOVA_SINGLE_THREADED=1"]),
            ("kernel", ROOT / "engine" / "kernel" / "core" / "kernel.cpp", [inc_kernel, inc_jobs, inc_pal, inc_foundation]),
            ("harden_kernel", HERE / "harden_kernel.cpp", [inc_kernel, inc_jobs, inc_pal, inc_foundation]),
        ]
        objs = {}
        for label, src, extra in tus:
            obj = obj_root / f"{label}.o"
            invoke(build_dir, env, f"{name}_cc_{label}", "em++", *own_flags, *san_flags, *extra, "-c", src, "-o", obj)
            objs[label] = obj

        foundation_lib = build_dir / "libnova_foundation.a"
        pal_lib = build_dir / "libnova_platform_core.a"
        jobs_lib = kernel_dir / "libnova_jobs.a"
        kernel_lib = kernel_dir / "libnova_kernel.a"
        ar_tool = "emar" if shutil.which("emar", path=env.get("PATH", "")) else "llvm-ar"
        invoke(build_dir, env, f"{name}_ar_foundation", ar_tool, "rcs", foundation_lib, objs["foundation"])
        invoke(build_dir, env, f"{name}_ar_pal", ar_tool, "rcs", pal_lib, objs["host"])
        invoke(build_dir, env, f"{name}_ar_jobs", ar_tool, "rcs", jobs_lib, objs["graph"], objs["jobs"])
        invoke(build_dir, env, f"{name}_ar_kernel", ar_tool, "rcs", kernel_lib, objs["kernel"])

        link_flags = [
            opt_flag,
            *san_flags,
            *NODE_FLAGS,
            *([] if sanitizer else ["-sSTACK_OVERFLOW_CHECK=2"]),
            f"-Wl,-Map={build_dir / 'harden_kernel.map'}",
        ]
        invoke(
            build_dir,
            env,
            f"{name}_link",
            "em++",
            objs["harden_kernel"],
            kernel_lib,
            jobs_lib,
            pal_lib,
            foundation_lib,
            *link_flags,
            "-o",
            build_dir / "harden_kernel.js",
        )
        obj_candidates = [objs["harden_kernel"]]

    # Verify link map has zero forbidden dependencies
    map_path = build_dir / "harden_kernel.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"[{name}] forbidden link dependency in {map_path}: {snippet}")

    # Release binary import & symbol purity checks
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        forbidden_sym = re.compile(
            r"std::(?:vector|basic_string|map|unordered_map|set|unordered_set|deque|list|function|shared_ptr)<"
            r"|std::unique_ptr<(?!std::thread::_State\b)"
        )
        require(len(obj_candidates) >= 1, f"[{name}] missing harden_kernel object file")
        for sym_label, target_path in (
            ("libnova_kernel.a", kernel_lib),
            ("libnova_jobs.a", jobs_lib),
            (obj_candidates[0].name, obj_candidates[0]),
        ):
            nm_out, _ = invoke(build_dir, env, f"{name}_nm_{sym_label}", nm_tool, "-C", target_path)
            sym_hit = forbidden_sym.search(nm_out.stdout)
            require(sym_hit is None, f"[{name}] forbidden STL symbol in {sym_label}: {sym_hit.group(0) if sym_hit else ''}")
        wasm_file = build_dir / "harden_kernel.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, env, f"{name}_wasm_imports", "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"[{name}] unexpected wasm release imports: {imports}",
        )

    print(f"[BUILD] {name}: OK (mode={'cmake' if use_cmake else 'direct_em++'}, map, symbols, imports clean)", flush=True)
    return build_dir


def main(scratch: ExitStack) -> None:
    parser = argparse.ArgumentParser(description="Kernel Module DAG & Lifecycle hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    cmd_log = out / "commands.log"
    if cmd_log.exists():
        cmd_log.unlink()

    env = make_env(out, scratch)
    scanned_files = check_stl_purity()

    versions = {}
    for tool in ("em++", "cmake", "ninja", "node", "python"):
        if tool in ("cmake", "ninja") and shutil.which(tool, path=env.get("PATH", "")) is None:
            versions[tool] = "missing (direct em++ mode)"
            continue
        r, _ = invoke(out, env, f"ver_{tool.replace('+', 'p')}", tool, "--version")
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
    baseline_checks = None

    for cfg_name, info in builds.items():
        exe = info["dir"] / "harden_kernel.js"
        res, elapsed = invoke(run_dir, env, f"run_{cfg_name}", "node", exe, timeout=300)
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

        dag_line = next((ln for ln in lines if ln.startswith("SUITE_DAG_TOPOLOGY ")), None)
        mal_line = next((ln for ln in lines if ln.startswith("SUITE_DAG_MALFORMED ")), None)
        rb_line = next((ln for ln in lines if ln.startswith("SUITE_MID_INIT_ROLLBACK ")), None)
        grd_line = next((ln for ln in lines if ln.startswith("SUITE_CONTRACT_GUARDS ")), None)
        rel_line = next((ln for ln in lines if ln.startswith("SUITE_RELOAD_200X ")), None)
        fsa_line = next((ln for ln in lines if ln.startswith("SUITE_FIXED_STEP_ACCOUNTING ")), None)
        alloc_line = next((ln for ln in lines if ln.startswith("ALLOC_DETAIL ")), None)
        pass_line = next((ln for ln in lines if ln.startswith("NOVA_HARDEN_KERNEL_PASS ")), None)
        require(
            all([dag_line, mal_line, rb_line, grd_line, rel_line, fsa_line, alloc_line, pass_line]),
            f"[{cfg_name}] missing required output lines:\n{res.stdout}",
        )

        dag_kv = parse_kv(dag_line)
        mal_kv = parse_kv(mal_line)
        rb_kv = parse_kv(rb_line)
        grd_kv = parse_kv(grd_line)
        rel_kv = parse_kv(rel_line)
        fsa_kv = parse_kv(fsa_line)
        alloc_kv = parse_kv(alloc_line)
        pass_kv = parse_kv(pass_line)

        require(pass_kv["failures"] == "0", f"[{cfg_name}] failures != 0: {pass_kv}")
        require(pass_kv["leaks"] == "0", f"[{cfg_name}] leaks != 0: {pass_kv}")
        require(int(pass_kv["reload_cycles"]) == 200, f"[{cfg_name}] expected 200 reload cycles: {pass_kv}")
        require(
            alloc_kv["active_count"] == "0"
            and alloc_kv["active_bytes"] == "0"
            and alloc_kv["invalid_deallocs"] == "0"
            and alloc_kv["cross_deallocs"] == "0"
            and alloc_kv["total_allocs"] == alloc_kv["total_frees"]
            and int(alloc_kv["total_allocs"]) > 0
            and int(alloc_kv["injected_ooms"]) > 0,
            f"[{cfg_name}] allocator leak or imbalance: {alloc_kv}",
        )
        require(
            int(rel_kv["peak_w1"]) > 0 and int(rel_kv["peak_w2"]) <= int(rel_kv["peak_w1"]),
            f"[{cfg_name}] reload peak memory grew: {rel_kv}",
        )

        hashes = {
            "dag_hash": dag_kv["hash"],
            "malformed_hash": mal_kv["hash"],
            "rollback_hash": rb_kv["hash"],
            "guards_hash": grd_kv["hash"],
            "reload_hash": rel_kv["hash"],
            "fixed_step_hash": fsa_kv["hash"],
            "overall_hash": pass_kv["overall_hash"],
        }
        checks = int(pass_kv["checks"])
        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_checks = checks
        else:
            require(hashes == baseline_hashes, f"[{cfg_name}] cross-target hash mismatch: {hashes} vs {baseline_hashes}")
            require(checks == baseline_checks, f"[{cfg_name}] cross-target checks mismatch: {checks} vs {baseline_checks}")

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "dag_topology": dag_kv,
            "dag_malformed": mal_kv,
            "mid_init_rollback": rb_kv,
            "contract_guards": grd_kv,
            "reload_200x": rel_kv,
            "fixed_step_accounting": fsa_kv,
            "alloc": alloc_kv,
            "summary": pass_kv,
        }
        print(
            f"[RUN] {cfg_name}: checks={checks} failures=0 leaks=0 "
            f"allocs={alloc_kv['total_allocs']}/{alloc_kv['total_frees']} "
            f"overall_hash={pass_kv['overall_hash']} ({elapsed:.2f}s)",
            flush=True,
        )

    report = {
        "scanned_cpp_files": scanned_files,
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "checks": baseline_checks,
        "hashes": baseline_hashes,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} checks={baseline_checks} leaks=0 "
        f"overall_hash={baseline_hashes['overall_hash']} (identical across all targets)",
        flush=True,
    )


if __name__ == "__main__":
    with ExitStack() as scratch:
        main(scratch)
