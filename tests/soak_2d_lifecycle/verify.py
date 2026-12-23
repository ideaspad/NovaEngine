"""Industrial-grade 2D core runtime soak, lifecycle restart, zero-growth, generation-cycling, and fault-recovery verifier.

Links all 12 real NovaEngine core static libraries (zero mocks, strictly zero-STL per ADR-0012):
  nova_foundation, nova_platform_core, nova_jobs, nova_kernel, nova_scene, nova_rhi,
  nova_camera_2d, nova_input, nova_asset, nova_vfx,
  nova_localization, nova_diagnostics.

Verifies 3 Emscripten WASM32 build profiles out-of-tree (ADR-0024 Web WASM32 matrix):
  1. wasm32_release (Emscripten wasm32, -O2)
  2. wasm32_ubsan   (Emscripten wasm32, -O1 -g -fsanitize=undefined)
  3. wasm32_asan    (Emscripten wasm32, -O1 -g -fsanitize=address + LSan)

Covers:
  - S1: 10,000-tick deterministic multi-subsystem soak
  - S2: 100-round full restart monotonic zero-memory-growth soak across all 6 memory domains
  - S3: Hydration device-lost rebuild & stale GPU ticket recovery parity
  - S4: >=70,000-frame external texture view generation cycling (past 65,535 slot gen threshold),
        steady-state zero-rebuild caching, zero stale-handle false hits, and zero ResourceStateTracker leak

Run from GameEngine root with Python 3.11+:
    python -B tests/soak_2d_lifecycle/verify.py --output $env:TEMP/nova-soak-lifecycle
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
import tempfile
import time

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]

sys.path.insert(0, str(REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-soak-2d-lifecycle"
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")
DOTNET_EM_SDK = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
DOTNET_EM_CACHE = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
DOTNET_EM_PYTHON = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

ALLOWED_SYSTEM_HEADERS = {
    "stddef.h",
    "stdint.h",
    "stdlib.h",
    "string.h",
    "stdio.h",
    "math.h",
    "limits.h",
    "time.h",
    "assert.h",
    "limits",
    "type_traits",
    "utility",
    "initializer_list",
    "atomic",
    "new",
    "sanitizer/lsan_interface.h",
}

FORBIDDEN_STL_HEADERS = set(
    """
    algorithm any array bitset chrono deque execution expected filesystem flat_map flat_set
    format forward_list fstream functional generator hive inplace_vector iomanip ios iosfwd
    iostream istream iterator list map mdspan memory memory_resource numeric optional ostream
    print queue random ranges ratio regex scoped_allocator set span spanstream sstream stack
    stacktrace string string_view strstream syncstream thread tuple typeindex unordered_map
    unordered_set valarray variant vector
    """.split()
)

FORBIDDEN_STD_TOKENS = re.compile(
    r"\bstd::(?:vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|"
    r"stack|array|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|span|"
    r"sort|stable_sort|find|find_if|copy|fill|transform|accumulate|chrono|cout|cerr|cin|"
    r"stringstream|ostringstream|istringstream|ifstream|ofstream|fstream|filesystem|regex|"
    r"mt19937|random_device)\b"
)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)

FORBIDDEN_IMPORTS = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl(?:32)?|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|godot|webgpu|metal\.framework)\b",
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
    "emscripten_date_now",
    "fd_write",
    "fd_close",
    "fd_seek",
    "clock_time_get",
}

# Exact source list matching tests/soak_2d_lifecycle/CMakeLists.txt (12 real engine libraries + soak_driver.cpp),
# used for the direct-em++ fallback when cmake/ninja are not installed on the host.
DIRECT_ENGINE_SOURCES = (
    "engine/foundation/nova_foundation.cpp",
    "engine/platform/core/host.cpp",
    "engine/kernel/jobs/graph.cpp",
    "engine/kernel/jobs/jobs.cpp",
    "engine/kernel/core/kernel.cpp",
    "engine/scene/world/entity.cpp",
    "engine/scene/world/world.cpp",
    "engine/scene/world/world_sync.cpp",
    "engine/scene/hierarchy/hierarchy.cpp",
    "engine/scene/tick/timeline.cpp",
    "engine/scene/snapshot/json.cpp",
    "engine/scene/snapshot/binary.cpp",
    "engine/scene/prefab/prefab.cpp",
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
    "engine/camera/2d/screen_adapter.cpp",
    "engine/camera/2d/camera2d_controller.cpp",
    "engine/camera/2d/camera2d_system.cpp",
    "engine/input/key_codes.cpp",
    "engine/input/raw_events.cpp",
    "engine/input/action_map.cpp",
    "engine/input/input_router.cpp",
    "engine/asset/asset_manager.cpp",
    "engine/asset/bundle.cpp",
    "engine/vfx/particle_buffer.cpp",
    "engine/vfx/emitter.cpp",
    "engine/vfx/vfx_system.cpp",
    "engine/localization/locale_id.cpp",
    "engine/localization/message_format.cpp",
    "engine/localization/string_table.cpp",
    "engine/localization/localization_server.cpp",
    "engine/diagnostics/diag_profile.cpp",
    "engine/diagnostics/debug_draw.cpp",
    "engine/diagnostics/telemetry.cpp",
    "engine/diagnostics/memory_pressure.cpp",
    "engine/diagnostics/log_crash.cpp",
)

INCLUDE_DIRS = (
    "engine/foundation",
    "engine/platform/core",
    "engine/kernel/jobs",
    "engine/kernel/core",
    "engine/scene",
    "engine/rendering/rhi",
    "engine/camera/2d",
    "engine/input",
    "engine/asset",
    "engine/vfx",
    "engine/localization",
    "engine/diagnostics",
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def discover_toolchain() -> dict:
    tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    tc_root = Path(tc_env).resolve() if tc_env else DEFAULT_TOOLCHAIN_ROOT
    user_tc = Path.home() / ".nova_toolchains"

    em_candidates = [
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "upstream" / "emscripten",
        user_tc / "emsdk" / "install" / "emscripten",
        user_tc / "emsdk" / "upstream" / "emscripten",
        DOTNET_EM_SDK / "emscripten",
    ]
    em_on_path = shutil.which("em++")
    if em_on_path:
        em_candidates.insert(0, Path(em_on_path).resolve().parent)
    em_dir = next((p for p in em_candidates if (p / "em++.bat").is_file() or (p / "em++").is_file()), None)
    require(em_dir is not None, f"Unable to locate em++ in PATH, NOVA_TOOLCHAIN_ROOT ({tc_root}), or dotnet Emscripten pack")

    bin_candidates = [
        em_dir.parent / "bin",
        tc_root / "emsdk" / "install" / "bin",
        tc_root / "emsdk" / "upstream" / "bin",
        user_tc / "emsdk" / "install" / "bin",
        DOTNET_EM_SDK / "bin",
    ]
    bin_dir = next((p for p in bin_candidates if (p / "llvm-nm.exe").is_file() or (p / "llvm-nm").is_file()), em_dir.parent / "bin")

    cache_candidates = []
    for env_key in ("NOVA_EM_CACHE_SEED", "EM_CACHE"):
        val = os.environ.get(env_key, "").strip()
        if val:
            cache_candidates.append(Path(val).resolve())
    cache_candidates.extend([
        user_tc / "emsdk" / "cache",
        em_dir / "cache",
        tc_root / "emsdk" / "install" / "emscripten" / "cache",
        tc_root / "emsdk" / "upstream" / "emscripten" / "cache",
        user_tc / "emsdk" / "install" / "emscripten" / "cache",
        user_tc / "emsdk" / "upstream" / "emscripten" / "cache",
        DOTNET_EM_CACHE,
    ])
    cache_seed = next((p for p in cache_candidates if (p / "sysroot_install.stamp").is_file()), None)

    cfg_candidates = []
    if os.environ.get("EM_CONFIG", "").strip():
        cfg_candidates.append(Path(os.environ["EM_CONFIG"].strip()).resolve())
    cfg_candidates.extend([
        tc_root / "emsdk" / ".emscripten",
        user_tc / "emsdk" / ".emscripten",
        em_dir.parent / ".emscripten",
        em_dir.parent.parent / ".emscripten",
    ])
    em_config = next((p for p in cfg_candidates if p.is_file()), None)

    return {
        "tc_root": tc_root,
        "em_dir": em_dir,
        "bin_dir": bin_dir,
        "cache_seed": cache_seed,
        "em_config": em_config,
        "is_dotnet": em_dir.resolve() == (DOTNET_EM_SDK / "emscripten").resolve(),
    }


def seed_em_cache(out_root: Path, tc: dict) -> Path:
    # Always use a writable out-of-tree EM_CACHE under out_root so ASan/UBSan sysroot builds
    # never collide with read-only FROZEN_CACHE packs or parallel runs.
    em_cache = (out_root / "em_cache").resolve()
    require(not em_cache.is_relative_to(REPO_ROOT), f"EM_CACHE must be outside repository: {em_cache}")
    stamp = em_cache / "sysroot_install.stamp"
    if not stamp.is_file():
        src = tc.get("cache_seed")
        if src is not None and src.is_dir():
            em_cache.mkdir(parents=True, exist_ok=True)
            shutil.copytree(src, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
            print(f"[EM_CACHE] seeded isolated EM_CACHE from {src} -> {em_cache}", flush=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)
    return em_cache


def build_env(out_root: Path, tc: dict) -> dict:
    em_cache = seed_em_cache(out_root, tc)
    env = dict(
        os.environ,
        TEMP=str(out_root),
        TMP=str(out_root),
        EM_CACHE=str(em_cache),
        PYTHONDONTWRITEBYTECODE="1",
    )
    # Never inherit EM_FROZEN_CACHE=1 when compiling ASan/UBSan into our writable isolated cache.
    env.pop("EM_FROZEN_CACHE", None)

    node_exe = shutil.which("node") or r"C:\Program Files\nodejs\node.exe"
    if tc["is_dotnet"] or tc["em_config"] is None:
        cfg_path = out_root / "emconfig.py"
        if not cfg_path.is_file():
            llvm_root = tc["bin_dir"]
            binaryen_root = tc["em_dir"].parent
            cfg_lines = [
                f"LLVM_ROOT = r'{llvm_root}'",
                f"BINARYEN_ROOT = r'{binaryen_root}'",
                f"NODE_JS = r'{node_exe}'",
                f"CACHE = r'{em_cache}'",
            ]
            cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="ascii")
        env["EM_CONFIG"] = str(cfg_path)
    else:
        env["EM_CONFIG"] = str(tc["em_config"])

    if tc["is_dotnet"] and DOTNET_EM_PYTHON.is_file() and not env.get("EMSDK_PYTHON"):
        env["EMSDK_PYTHON"] = str(DOTNET_EM_PYTHON)

    extra_paths = [tc["em_dir"], tc["bin_dir"], tc["tc_root"]]
    current_path = env.get("PATH", "")
    prepend = [str(p) for p in extra_paths if p and p.is_dir() and str(p).lower() not in current_path.lower()]
    if prepend:
        env["PATH"] = os.pathsep.join([*prepend, current_path])
    return env


def invoke(out_root: Path, log_dir: Path, tc: dict, *args, cwd: Path | None = None, check: bool = True, timeout: int = 1200):
    env = build_env(out_root, tc)
    exe = shutil.which(str(args[0]), path=env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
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
            print("STDOUT:\n" + run.stdout.rstrip()[-4000:], file=log)
        if run.stderr:
            print("STDERR:\n" + run.stderr.rstrip()[-4000:], file=log)
        print("", file=log)
    if check and run.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{run.stdout[-3000:]}\nSTDERR:\n{run.stderr[-3000:]}"
        )
    return run, elapsed


def strip_comments_and_strings(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "/":
                state = "line_comment"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "*":
                state = "block_comment"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "string"
                out.append(" ")
                i += 1
                continue
            if ch == "'":
                state = "char"
                out.append(" ")
                i += 1
                continue
            out.append(ch)
            i += 1
        elif state == "line_comment":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
        else:
            if ch == "\\" and i + 1 < n:
                out.append("  ")
                i += 2
                continue
            if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
                state = "code"
                out.append(" ")
                i += 1
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
    return "".join(out)


def audit_cpp_text(label: str, raw: str) -> list[str]:
    errors = []
    stripped = strip_comments_and_strings(raw)
    for match in INCLUDE_RE.finditer(raw):
        delim, target = match.group(1), match.group(2)
        line = raw.count("\n", 0, match.start()) + 1
        if delim == "<":
            leaf = target.split("/")[-1].lower()
            if leaf in FORBIDDEN_STL_HEADERS:
                errors.append(f"{label}:{line}: forbidden STL header <{target}>")
            elif target not in ALLOWED_SYSTEM_HEADERS and not target.endswith(".hpp"):
                errors.append(f"{label}:{line}: header <{target}> outside ADR-0012 allowlist")
    for match in FORBIDDEN_STD_TOKENS.finditer(stripped):
        line = stripped.count("\n", 0, match.start()) + 1
        errors.append(f"{label}:{line}: forbidden STL token {match.group(0)}")
    return errors


def run_stl_audit() -> dict:
    neg = audit_cpp_text("synthetic.cpp", "#include <vector>\nstd::string s;\n")
    require(len(neg) >= 2, f"STL negative self-test failed: {neg}")
    files = sorted(p for p in HERE.rglob("*") if p.suffix.lower() in {".hpp", ".h", ".cpp"})
    require(len(files) >= 3, f"Expected >=3 C++ files in {HERE}")
    violations = []
    for path in files:
        rel = path.relative_to(REPO_ROOT).as_posix()
        violations.extend(audit_cpp_text(rel, path.read_text(encoding="utf-8-sig")))
    require(not violations, "ADR-0012 STL violations:\n" + "\n".join(violations))
    print(f"[STL] ADR-0012 audit PASS ({len(files)} files clean, negative self-test verified)", flush=True)
    return {"files_checked": [p.relative_to(REPO_ROOT).as_posix() for p in files], "violations": 0}


def run_standalone_header_check(out: Path, tc: dict) -> dict:
    includes = [*(REPO_ROOT / rel for rel in INCLUDE_DIRS), HERE]
    probe = out / "header_check_soak_harness.cpp"
    probe.write_text('#include "soak_harness.hpp"\n', encoding="ascii")
    results = {}
    for label, compiler in (("wasm32", "em++"),):
        obj = out / f"header_check_{label}.o"
        invoke(
            out,
            out,
            tc,
            compiler,
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-exceptions",
            "-fno-rtti",
            "-ffp-contract=off",
            *[f"-I{inc}" for inc in includes],
            "-c",
            probe,
            "-o",
            obj,
        )
        results[label] = "PASS"
    print("[HEADER] soak_harness.hpp standalone compile: wasm32=PASS", flush=True)
    return results


def run_sanitizer_selfcheck(out: Path, tc: dict) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    results = {}

    target = "emscripten_wasm32"
    results[target] = {}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        invoke(
            out,
            probe_dir,
            tc,
            "em++",
            *PROBE_FLAGS,
            *extra,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
        )

        run_def, _ = invoke(out, probe_dir, tc, "node", defect_out, check=False)
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"Sanitizer probe failed to detect {mode} on {target} (exit={run_def.returncode}):\n{combined}",
        )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            out,
            probe_dir,
            tc,
            "em++",
            *PROBE_FLAGS,
            *extra,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(out, probe_dir, tc, "node", clean_out, check=True)
        matched = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit_code": run_def.returncode,
            "clean_exit_code": run_clean.returncode,
            "matched_diagnostic": matched,
        }
        print(
            f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_def.returncode}, clean_exit={run_clean.returncode})",
            flush=True,
        )

    # Also verify LeakSanitizer liveness under Emscripten ASan
    leak_out = probe_dir / "emscripten_wasm32_lsan_defect.js"
    invoke(
        out,
        probe_dir,
        tc,
        "em++",
        *PROBE_FLAGS,
        "-fsanitize=address",
        "-fno-sanitize-recover=all",
        "-g",
        "-Wno-limited-postlink-optimizations",
        "-DNOVA_CHECK_LEAK",
        HERE / "sanitizer_probe.cpp",
        *NODE_FLAGS,
        "-o",
        leak_out,
    )
    run_leak, _ = invoke(out, probe_dir, tc, "node", leak_out, check=False)
    leak_comb = run_leak.stdout + "\n" + run_leak.stderr
    require(
        run_leak.returncode != 0 and "LeakSanitizer: detected memory leaks" in leak_comb,
        f"LSan probe failed on wasm32 (exit={run_leak.returncode}):\n{leak_comb}",
    )
    matched_lsan = next(
        (ln.strip() for ln in leak_comb.splitlines() if "LeakSanitizer: detected memory leaks" in ln),
        "LeakSanitizer: detected memory leaks",
    )
    results[target]["leak"] = {
        "status": "LIVE",
        "defect_exit_code": run_leak.returncode,
        "matched_diagnostic": matched_lsan,
    }
    print(f"[SAN-CHECK] {target} leak (LSan): LIVE (defect_exit={run_leak.returncode})", flush=True)

    (out / "sanitizer_selfcheck.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    return results


def parse_kv(line: str) -> dict:
    kv = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            kv[k] = v
    return kv


def build_profile_direct(out: Path, build_dir: Path, tc: dict, *, sanitizer: str = "") -> tuple[float, Path]:
    """Direct em++ compilation fallback when cmake/ninja are not installed on the host."""
    t0 = time.monotonic()
    obj_dir = build_dir / "CMakeFiles" / "nova_soak_2d_lifecycle.dir"
    obj_dir.mkdir(parents=True, exist_ok=True)
    includes = [f"-I{REPO_ROOT / rel}" for rel in INCLUDE_DIRS] + [f"-I{HERE}"]
    common_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-exceptions",
        "-fno-rtti",
        "-ffp-contract=off",
    ]
    if sanitizer:
        common_flags.extend(["-g", f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-Wno-limited-postlink-optimizations"])

    all_sources = [*(REPO_ROOT / rel for rel in DIRECT_ENGINE_SOURCES), HERE / "soak_driver.cpp"]
    compile_db = []
    objs = []
    driver_obj = None

    def compile_one(idx_src):
        idx, src = idx_src
        is_driver = src.resolve() == (HERE / "soak_driver.cpp").resolve()
        obj_path = (obj_dir / "soak_driver.cpp.o") if is_driver else (build_dir / f"obj_{idx:03d}_{src.stem}.o")
        args = ["em++", *common_flags, *includes, "-c", src, "-o", obj_path]
        invoke(out, build_dir, tc, *args)
        entry = {
            "directory": str(build_dir),
            "command": " ".join(str(a) for a in args),
            "file": str(src.resolve()),
        }
        return obj_path, entry, is_driver

    with ThreadPoolExecutor(max_workers=6) as pool:
        for obj_path, entry, is_driver in pool.map(compile_one, enumerate(all_sources)):
            objs.append(obj_path)
            compile_db.append(entry)
            if is_driver:
                driver_obj = obj_path

    (build_dir / "compile_commands.json").write_text(json.dumps(compile_db, indent=2) + "\n", encoding="utf-8")

    map_path = build_dir / "nova_soak_2d_lifecycle.map"
    link_flags = [
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=134217728",
        "-sSTACK_SIZE=4194304",
        f"-Wl,-Map={map_path}",
    ]
    if sanitizer:
        link_flags.extend(["-O1", "-g", f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-Wno-limited-postlink-optimizations"])
    else:
        link_flags.extend(["-O2", "-sSTACK_OVERFLOW_CHECK=2"])

    invoke(
        out,
        build_dir,
        tc,
        "em++",
        *objs,
        *link_flags,
        "-o",
        build_dir / "nova_soak_2d_lifecycle.js",
    )
    require(driver_obj is not None and driver_obj.is_file(), "Missing soak_driver.cpp.o after direct build")
    return round(time.monotonic() - t0, 3), driver_obj


def build_profile(out: Path, name: str, tc: dict, *, use_cmake: bool, sanitizer: str = "") -> tuple[Path, float]:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    driver_obj = None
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
            f"-DNOVA_ROOT={REPO_ROOT.as_posix()}",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        ]
        if sanitizer:
            cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

        _, t_cfg = invoke(out, build_dir, tc, *cmake_cmd)
        _, t_bld = invoke(out, build_dir, tc, "cmake", "--build", build_dir, "--target", "nova_soak_2d_lifecycle", "--parallel", "6")
        total_build_s = round(t_cfg + t_bld, 3)
    else:
        total_build_s, driver_obj = build_profile_direct(out, build_dir, tc, sanitizer=sanitizer)

    # Verify strict compile flags on our own C++ translation unit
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
    if sanitizer:
        expected_flags.append(f"-fsanitize={sanitizer}")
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

    # Verify link map hygiene
    map_path = build_dir / "nova_soak_2d_lifecycle.map"
    require(map_path.is_file(), f"Missing link map: {map_path}")
    map_lines = [
        ln
        for ln in map_path.read_text(encoding="utf-8", errors="replace").splitlines()
        if not ln.lstrip().upper().startswith("LOAD ")
    ]
    map_filtered = "\n".join(map_lines)
    hit = FORBIDDEN_IMPORTS.search(wasm_link_names(map_filtered))
    if hit:
        snippet = map_filtered[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Release binary symbol & import hygiene checks
    if not sanitizer:
        if driver_obj is None:
            obj_candidates = list((build_dir / "CMakeFiles" / "nova_soak_2d_lifecycle.dir").glob("*.o*"))
            require(len(obj_candidates) >= 1, "Missing nova_soak_2d_lifecycle object file")
            driver_obj = obj_candidates[0]
        nm_own, _ = invoke(out, build_dir, tc, "llvm-nm", "-C", driver_obj)
        require(
            not re.search(r"std::(?:__2::)?(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", nm_own.stdout),
            "STL symbol detected in soak_driver.cpp.o",
        )
        wasm_file = build_dir / "nova_soak_2d_lifecycle.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(out, build_dir, tc, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"Unexpected wasm release imports: {imports}",
        )

    mode = "cmake" if use_cmake else "direct-em++"
    print(f"[BUILD] {name} ({mode}): OK ({total_build_s:.2f}s; flags, map, symbols & imports clean)", flush=True)
    return build_dir, total_build_s


def extract_parity_signature(parsed: dict) -> dict:
    s1 = parsed["suites"]["SUITE_S1_LONG_SOAK"]
    s2 = parsed["suites"]["SUITE_S2_ZERO_GROWTH"]
    s3 = parsed["suites"]["SUITE_S3_FAULT_RECOVERY"]
    s4 = parsed["suites"]["SUITE_S4_EXT_VIEW_GEN_TRACKER"]
    ps = parsed["suites"]["NOVA_SOAK_2D_LIFECYCLE_PASS"]
    return {
        "s1_sha256": s1["sha256"],
        "s2_sha256": s2["sha256"],
        "s3_sha256": s3["sha256"],
        "s4_sha256": s4["sha256"],
        "overall_sha256": ps["overall_sha256"],
        "s1_counters": {
            k: s1[k]
            for k in (
                "ticks",
                "spawns",
                "destroys",
                "final_alive",
                "step_events",
                "input_edges",
                "vfx_extracted",
                "vfx_recycles",
                "tex_reloads",
            )
        },
        "s2_counters": {
            k: s2[k]
            for k in (
                "rounds",
                "total_ticks",
                "scene_switches",
                "locale_switches",
                "locale_rollbacks",
                "delta_steady_bytes",
                "delta_steady_blocks",
                "monotonic_growth_rounds",
                "max_post_teardown_bytes",
                "tracker_leaks",
                "exit_live_bytes",
            )
        },
        "s3_counters": {
            k: s3[k]
            for k in (
                "device_rebuilds",
                "stale_gpu_rejected",
                "rebuild_parity",
                "exit_live_bytes",
            )
        },
        "s4_counters": {
            k: s4[k]
            for k in (
                "frames",
                "steady_rebuilds",
                "explicit_invalidations",
                "max_gen",
                "rollover_cycle",
                "first_slot",
                "post_rollover_slot",
                "stale_checked",
                "stale_rejected",
                "stale_false_hits",
                "cross_epoch_rejected",
                "tracker_churn_iters",
                "tracker_leaks",
                "tracker_delta_bytes",
                "tracker_delta_blocks",
                "exit_live_bytes",
            )
        },
        "checks": ps["checks"],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--seed", default="0x20261215534F414B")
    parser.add_argument("--s1-ticks", type=int, default=10000)
    parser.add_argument("--s2-rounds", type=int, default=100)
    parser.add_argument("--s4-frames", type=int, default=70000)
    args = parser.parse_args()

    require(args.s2_rounds >= 100, f"--s2-rounds must be >= 100 for monotonic restart soak (got {args.s2_rounds})")
    require(args.s4_frames >= 70000, f"--s4-frames must be >= 70000 to cover 65,535 slot gen threshold (got {args.s4_frames})")

    out = args.output.resolve()
    require(not out.is_relative_to(REPO_ROOT), f"Output directory must be outside GameEngine repository: {out}")
    out.mkdir(parents=True, exist_ok=True)

    tc = discover_toolchain()
    env = build_env(out, tc)
    use_cmake = bool(shutil.which("cmake", path=env["PATH"]) and shutil.which("ninja", path=env["PATH"]))

    # 1. Negative dependency scanner self-test
    for injected in ("user32.dll", "vulkan-1.dll", "opengl32", "RmlUi", "WebAudio", "daScript"):
        require(FORBIDDEN_IMPORTS.search(injected) is not None, f"Forbidden import scanner missed {injected}")

    # 2. Zero-STL static audit + standalone header check + tool versions
    stl_audit = run_stl_audit()
    header_checks = run_standalone_header_check(out, tc)

    versions = {"python": sys.version.splitlines()[0].strip(), "build_mode": "cmake" if use_cmake else "direct-em++"}
    tools_to_probe = ("em++", "cmake", "ninja", "node") if use_cmake else ("em++", "node")
    for tool in tools_to_probe:
        r, _ = invoke(out, out, tc, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    # 3. Sanitizer liveness self-check (UBSan + ASan + LSan)
    san_check = run_sanitizer_selfcheck(out, tc)
    require(
        san_check["emscripten_wasm32"]["undefined"]["status"] == "LIVE"
        and san_check["emscripten_wasm32"]["address"]["status"] == "LIVE"
        and san_check["emscripten_wasm32"]["leak"]["status"] == "LIVE",
        "Expected Emscripten UBSan, ASan, and LSan to all be LIVE",
    )

    # 4. Build 3 required WASM32 profiles: Release, UBSan, ASan (+LSan)
    profiles = [
        ("wasm32_release", ""),
        ("wasm32_ubsan", "undefined"),
        ("wasm32_asan", "address"),
    ]
    builds = {}
    for pname, san in profiles:
        bdir, bsec = build_profile(out, pname, tc, use_cmake=use_cmake, sanitizer=san)
        builds[pname] = {"dir": bdir, "wasm": True, "sanitizer": san, "build_sec": bsec}

    # 5. Execute all 3 profiles and verify bit-exact cross-profile determinism + zero growth + gen cycling + zero leaks
    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    expected_prefixes = (
        "SUITE_S1_LONG_SOAK ",
        "SUITE_S2_ZERO_GROWTH ",
        "SUITE_S3_FAULT_RECOVERY ",
        "SUITE_S4_EXT_VIEW_GEN_TRACKER ",
        "NOVA_SOAK_2D_LIFECYCLE_PASS ",
    )

    results = {}
    baseline_sig = None

    for pname, info in builds.items():
        exe = info["dir"] / "nova_soak_2d_lifecycle.js"
        cmd = [
            "node",
            exe,
            "--seed",
            args.seed,
            "--s1-ticks",
            str(args.s1_ticks),
            "--s2-rounds",
            str(args.s2_rounds),
            "--s4-frames",
            str(args.s4_frames),
        ]
        res, elapsed = invoke(out, run_dir, tc, *cmd, timeout=600)
        combined = res.stdout + "\n" + res.stderr
        require(
            "AddressSanitizer" not in combined
            and "LeakSanitizer" not in combined
            and "runtime error:" not in combined,
            f"Sanitizer diagnostic detected in {pname}:\n{combined[-3000:]}",
        )

        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]
        s2_samples = [parse_kv(ln) for ln in lines if ln.startswith("S2_SAMPLE ")]
        require(len(s2_samples) == min(16, args.s2_rounds // 10), f"{pname}: unexpected S2_SAMPLE count: {len(s2_samples)}")

        suites = {}
        for prefix in expected_prefixes:
            tag = prefix.strip()
            line = next((ln for ln in lines if ln.startswith(prefix)), None)
            require(line is not None, f"{pname}: missing {tag} in stdout:\n{res.stdout}")
            suites[tag] = parse_kv(line)

        s1 = suites["SUITE_S1_LONG_SOAK"]
        s2 = suites["SUITE_S2_ZERO_GROWTH"]
        s3 = suites["SUITE_S3_FAULT_RECOVERY"]
        s4 = suites["SUITE_S4_EXT_VIEW_GEN_TRACKER"]
        ps = suites["NOVA_SOAK_2D_LIFECYCLE_PASS"]

        require(int(s1["ticks"]) == args.s1_ticks, f"{pname}: s1 ticks mismatch")
        require(int(s2["rounds"]) == args.s2_rounds and int(s2["rounds"]) >= 100, f"{pname}: s2 rounds mismatch")
        require(s2["delta_steady_bytes"] == "0", f"{pname}: S2 steady bytes leaked: {s2}")
        require(s2["delta_steady_blocks"] == "0", f"{pname}: S2 steady blocks leaked: {s2}")
        require(s2["monotonic_growth_rounds"] == "0", f"{pname}: S2 monotonic memory growth detected: {s2}")
        require(s2["max_post_teardown_bytes"] == "0", f"{pname}: S2 post-teardown leak: {s2}")
        require(s2["tracker_leaks"] == "0", f"{pname}: S2 tracker leak: {s2}")
        require(s2["min_steady_bytes"] == s2["max_steady_bytes"], f"{pname}: S2 steady bytes varied across rounds: {s2}")
        require(all(sample["post_bytes"] == "0" and sample["post_blocks"] == "0" for sample in s2_samples), f"{pname}: S2 post-teardown leak: {s2_samples}")
        require(s2["exit_live_bytes"] == "0", f"{pname}: S2 exit_live_bytes != 0")
        require(s3["rebuild_parity"] == "1", f"{pname}: S3 rebuild parity failed")
        require(s3["device_rebuilds"] == "2" and s3["stale_gpu_rejected"] == "1", f"{pname}: S3 device rebuild counters mismatch: {s3}")
        require(s3["exit_live_bytes"] == "0", f"{pname}: S3 exit_live_bytes != 0")
        require(int(s4["frames"]) == args.s4_frames and int(s4["frames"]) >= 70000, f"{pname}: S4 frames mismatch: {s4}")
        require(s4["steady_rebuilds"] == "0", f"{pname}: S4 steady-state view rebuilds != 0: {s4}")
        require(int(s4["explicit_invalidations"]) == args.s4_frames // 10000, f"{pname}: S4 explicit invalidations mismatch: {s4}")
        require(s4["max_gen"] == "65535" and s4["rollover_cycle"] == "65536", f"{pname}: S4 slot generation rollover mismatch: {s4}")
        require(s4["post_rollover_slot"] != s4["first_slot"], f"{pname}: S4 slot 0 was not quarantined: {s4}")
        require(s4["stale_false_hits"] == "0" and s4["stale_rejected"] == s4["stale_checked"] and int(s4["stale_checked"]) >= 30,
                f"{pname}: S4 stale handle rejection failed: {s4}")
        require(s4["cross_epoch_rejected"] == "1", f"{pname}: S4 cross-epoch rejection failed: {s4}")
        require(int(s4["tracker_churn_iters"]) >= 256 and s4["tracker_leaks"] == "0", f"{pname}: S4 ResourceStateTracker leak: {s4}")
        require(s4["tracker_delta_bytes"] == "0" and s4["tracker_delta_blocks"] == "0", f"{pname}: S4 ResourceStateTracker memory growth: {s4}")
        require(s4["exit_live_bytes"] == "0", f"{pname}: S4 exit_live_bytes != 0")
        require(ps["failures"] == "0" and ps["leaks"] == "0", f"{pname}: failures/leaks != 0: {ps}")

        parsed = {"suites": suites, "s2_samples": s2_samples}
        sig = extract_parity_signature(parsed)
        if baseline_sig is None:
            baseline_sig = sig
        else:
            require(sig == baseline_sig, f"Cross-target parity mismatch in {pname}:\n{sig}\nvs\n{baseline_sig}")

        results[pname] = {
            "build_sec": info["build_sec"],
            "run_sec": round(elapsed, 3),
            "suites": suites,
            "s2_samples": s2_samples,
        }
        print(
            f"[RUN] {pname}: checks={ps['checks']} leaks=0 run={elapsed:.2f}s "
            f"s1={s1['sha256'][:12]} s2_delta={s2['delta_steady_bytes']}B "
            f"s3={s3['sha256'][:12]} s4_frames={s4['frames']} s4_max_gen={s4['max_gen']} "
            f"overall={ps['overall_sha256'][:16]}",
            flush=True,
        )

    report = {
        "status": "PASS",
        "seed": args.seed,
        "s1_ticks": args.s1_ticks,
        "s2_rounds": args.s2_rounds,
        "s4_frames": args.s4_frames,
        "em_cache": str(out / "em_cache"),
        "versions": versions,
        "stl_audit": stl_audit,
        "standalone_headers": header_checks,
        "sanitizer_selfcheck": san_check,
        "cross_target_parity": True,
        "parity_signature": baseline_sig,
        "profiles": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(
        f"PASS soak_2d_lifecycle profiles={len(results)} checks={baseline_sig['checks']} leaks=0 "
        f"s4_frames={args.s4_frames} s4_max_gen={baseline_sig['s4_counters']['max_gen']} "
        f"overall_sha256={baseline_sig['overall_sha256']} cross_target_parity=TRUE",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
