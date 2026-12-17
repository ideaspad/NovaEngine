"""Industrial-grade 2D core runtime soak, lifecycle restart, zero-growth, and fault-recovery verifier.

Links all 12 real NovaEngine core static libraries (zero mocks, strictly zero-STL per ADR-0012):
  nova_foundation, nova_platform_core, nova_jobs, nova_kernel, nova_scene, nova_rhi,
  nova_camera_2d, nova_input, nova_asset, nova_vfx,
  nova_localization, nova_diagnostics.

Verifies 3 Emscripten WASM32 build profiles out-of-tree (ADR-0021: Native Windows MinGW retired):
  1. wasm32_release (Emscripten wasm32, -O2)
  2. wasm32_ubsan   (Emscripten wasm32, -O1 -g -fsanitize=undefined)
  3. wasm32_asan    (Emscripten wasm32, -O1 -g -fsanitize=address + LSan)

Run from GameEngine root with Python 3.11+:
    python -B tests/soak_2d_lifecycle/verify.py --output C:/AA/.temp/NovaEngine/p0-soak-lifecycle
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

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path(r"C:\AA\.temp\NovaEngine\p0-soak-lifecycle")
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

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
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
    "clock_time_get",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def seed_em_cache(out_root: Path, tc_root: Path) -> Path:
    env_em_cache = os.environ.get("EM_CACHE", "").strip()
    if env_em_cache:
        em_cache = Path(env_em_cache).resolve()
        require(not em_cache.is_relative_to(REPO_ROOT), f"EM_CACHE must be outside repository: {em_cache}")
    else:
        em_cache = out_root / "em_cache"
    stamp = em_cache / "sysroot_install.stamp"
    if not stamp.is_file():
        candidates = [
            tc_root / "emsdk" / "install" / "emscripten" / "cache",
            tc_root / "emsdk" / "upstream" / "emscripten" / "cache",
        ]
        src = next((p for p in candidates if (p / "sysroot_install.stamp").is_file()), None)
        if src is not None:
            em_cache.mkdir(parents=True, exist_ok=True)
            shutil.copytree(src, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
            print(f"[EM_CACHE] seeded isolated EM_CACHE from {src} -> {em_cache}", flush=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)
    return em_cache


def build_env(out_root: Path) -> dict:
    tc_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    em_cache = seed_em_cache(out_root, tc_root)
    env = dict(
        os.environ,
        TEMP=str(out_root),
        TMP=str(out_root),
        EM_CACHE=str(em_cache),
        PYTHONDONTWRITEBYTECODE="1",
    )
    em_cfg = tc_root / "emsdk" / ".emscripten"
    if em_cfg.is_file():
        env["EM_CONFIG"] = str(em_cfg)
    extra_paths = [
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root,
    ]
    current_path = env.get("PATH", "")
    prepend = [str(p) for p in extra_paths if p.is_dir() and str(p).lower() not in current_path.lower()]
    if prepend:
        env["PATH"] = os.pathsep.join([*prepend, current_path])
    return env


def invoke(out_root: Path, log_dir: Path, *args, cwd: Path | None = None, check: bool = True, timeout: int = 600):
    env = build_env(out_root)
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


def run_standalone_header_check(out: Path) -> dict:
    includes = [
        REPO_ROOT / "engine/foundation",
        REPO_ROOT / "engine/platform/core",
        REPO_ROOT / "engine/kernel/jobs",
        REPO_ROOT / "engine/kernel/core",
        REPO_ROOT / "engine/scene",
        REPO_ROOT / "engine/rendering/rhi",
        REPO_ROOT / "engine/camera/2d",
        REPO_ROOT / "engine/input",
        REPO_ROOT / "engine/asset",
        REPO_ROOT / "engine/vfx",
        REPO_ROOT / "engine/localization",
        REPO_ROOT / "engine/diagnostics",
        HERE,
    ]
    probe = out / "header_check_soak_harness.cpp"
    probe.write_text('#include "soak_harness.hpp"\n', encoding="ascii")
    results = {}
    for label, compiler in (("wasm32", "em++"),):
        obj = out / f"header_check_{label}.o"
        invoke(
            out,
            out,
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


def run_sanitizer_selfcheck(out: Path) -> dict:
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
            "em++",
            *PROBE_FLAGS,
            *extra,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
        )

        run_def, _ = invoke(out, probe_dir, "node", defect_out, check=False)
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"Sanitizer probe failed to detect {mode} on {target} (exit={run_def.returncode}):\n{combined}",
        )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            out,
            probe_dir,
            "em++",
            *PROBE_FLAGS,
            *extra,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(out, probe_dir, "node", clean_out, check=True)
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
    run_leak, _ = invoke(out, probe_dir, "node", leak_out, check=False)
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


def build_profile(out: Path, name: str, *, sanitizer: str = "") -> tuple[Path, float]:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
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
        f"-DNOVA_ROOT={REPO_ROOT.as_posix()}",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    _, t_cfg = invoke(out, build_dir, *cmake_cmd)
    _, t_bld = invoke(out, build_dir, "cmake", "--build", build_dir, "--target", "nova_soak_2d_lifecycle", "--parallel", "6")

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
    hit = FORBIDDEN_IMPORTS.search(map_filtered)
    if hit:
        snippet = map_filtered[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Release binary symbol & import hygiene checks
    if not sanitizer:
        obj_candidates = list((build_dir / "CMakeFiles" / "nova_soak_2d_lifecycle.dir").glob("*.o*"))
        require(len(obj_candidates) >= 1, "Missing nova_soak_2d_lifecycle object file")
        nm_own, _ = invoke(out, build_dir, "llvm-nm", "-C", obj_candidates[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", nm_own.stdout),
            "STL symbol detected in soak_driver.cpp.o",
        )
        wasm_file = build_dir / "nova_soak_2d_lifecycle.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(out, build_dir, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"Unexpected wasm release imports: {imports}",
        )

    total_build_s = round(t_cfg + t_bld, 3)
    print(f"[BUILD] {name}: OK ({total_build_s:.2f}s; flags, map, symbols & imports clean)", flush=True)
    return build_dir, total_build_s


def extract_parity_signature(parsed: dict) -> dict:
    s1 = parsed["suites"]["SUITE_S1_LONG_SOAK"]
    s2 = parsed["suites"]["SUITE_S2_ZERO_GROWTH"]
    s3 = parsed["suites"]["SUITE_S3_FAULT_RECOVERY"]
    ps = parsed["suites"]["NOVA_SOAK_2D_LIFECYCLE_PASS"]
    return {
        "s1_sha256": s1["sha256"],
        "s2_sha256": s2["sha256"],
        "s3_sha256": s3["sha256"],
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
        "checks": ps["checks"],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--seed", default="0x20261215534F414B")
    parser.add_argument("--s1-ticks", type=int, default=10000)
    parser.add_argument("--s2-rounds", type=int, default=100)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(REPO_ROOT), f"Output directory must be outside GameEngine repository: {out}")
    out.mkdir(parents=True, exist_ok=True)

    # 1. Negative dependency scanner self-test
    for injected in ("user32.dll", "vulkan-1.dll", "opengl32", "RmlUi", "WebAudio", "daScript"):
        require(FORBIDDEN_IMPORTS.search(injected) is not None, f"Forbidden import scanner missed {injected}")

    # 2. Zero-STL static audit + standalone header check + tool versions
    stl_audit = run_stl_audit()
    header_checks = run_standalone_header_check(out)

    versions = {"python": sys.version.splitlines()[0].strip()}
    for tool in ("em++", "cmake", "ninja", "node"):
        r, _ = invoke(out, out, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    # 3. Sanitizer liveness self-check (UBSan + ASan + LSan)
    san_check = run_sanitizer_selfcheck(out)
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
        bdir, bsec = build_profile(out, pname, sanitizer=san)
        builds[pname] = {"dir": bdir, "wasm": True, "sanitizer": san, "build_sec": bsec}

    # 5. Execute all 3 profiles and verify bit-exact cross-profile determinism + zero growth + zero leaks
    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    expected_prefixes = (
        "SUITE_S1_LONG_SOAK ",
        "SUITE_S2_ZERO_GROWTH ",
        "SUITE_S3_FAULT_RECOVERY ",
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
        ]
        res, elapsed = invoke(out, run_dir, *cmd, timeout=600)
        combined = res.stdout + "\n" + res.stderr
        require(
            "AddressSanitizer" not in combined
            and "LeakSanitizer" not in combined
            and "runtime error:" not in combined,
            f"Sanitizer diagnostic detected in {pname}:\n{combined[-3000:]}",
        )

        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]
        s2_samples = [parse_kv(ln) for ln in lines if ln.startswith("S2_SAMPLE ")]
        require(len(s2_samples) == args.s2_rounds // 10, f"{pname}: expected {args.s2_rounds // 10} S2_SAMPLE lines, got {len(s2_samples)}")

        suites = {}
        for prefix in expected_prefixes:
            tag = prefix.strip()
            line = next((ln for ln in lines if ln.startswith(prefix)), None)
            require(line is not None, f"{pname}: missing {tag} in stdout:\n{res.stdout}")
            suites[tag] = parse_kv(line)

        s1 = suites["SUITE_S1_LONG_SOAK"]
        s2 = suites["SUITE_S2_ZERO_GROWTH"]
        s3 = suites["SUITE_S3_FAULT_RECOVERY"]
        ps = suites["NOVA_SOAK_2D_LIFECYCLE_PASS"]

        require(int(s1["ticks"]) == args.s1_ticks, f"{pname}: s1 ticks mismatch")
        require(int(s2["rounds"]) == args.s2_rounds, f"{pname}: s2 rounds mismatch")
        require(s2["delta_steady_bytes"] == "0", f"{pname}: S2 steady bytes leaked: {s2}")
        require(s2["delta_steady_blocks"] == "0", f"{pname}: S2 steady blocks leaked: {s2}")
        require(all(sample["post_bytes"] == "0" and sample["post_blocks"] == "0" for sample in s2_samples), f"{pname}: S2 post-teardown leak: {s2_samples}")
        require(s2["exit_live_bytes"] == "0", f"{pname}: S2 exit_live_bytes != 0")
        require(s3["rebuild_parity"] == "1", f"{pname}: S3 rebuild parity failed")
        require(s3["device_rebuilds"] == "2" and s3["stale_gpu_rejected"] == "1", f"{pname}: S3 device rebuild counters mismatch: {s3}")
        require(s3["exit_live_bytes"] == "0", f"{pname}: S3 exit_live_bytes != 0")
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
            f"s3={s3['sha256'][:12]} overall={ps['overall_sha256'][:16]}",
            flush=True,
        )

    report = {
        "status": "PASS",
        "seed": args.seed,
        "s1_ticks": args.s1_ticks,
        "s2_rounds": args.s2_rounds,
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
        f"overall_sha256={baseline_sig['overall_sha256']} cross_target_parity=TRUE",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
