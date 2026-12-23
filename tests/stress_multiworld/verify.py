"""Multi-world Scene+VFX out-of-order teardown stress verifier (Emscripten WASM + ASan/UBSan).

Run from GameEngine root with Python 3.11+:
    python -B tests/stress_multiworld/verify.py --output C:/AA/.temp/NovaEngine/core-2d-stress_multiworld

All temporary builds, logs, and summaries are written out-of-tree under --output.
"""

import argparse
import hashlib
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

sys.path.insert(0, str(REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUTPUT = Path(r"C:\AA\.temp\NovaEngine\core-2d-stress_multiworld")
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
    "time.h",
    "assert.h",
    "limits",
    "type_traits",
    "utility",
    "initializer_list",
    "atomic",
    "new",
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

# Zero GPU/OS-window/audio-device/script/UI/vendor-physics leakage in link maps & imports.
FORBIDDEN_IMPORTS = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl(?:32)?|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|godot|webgpu|metal\.framework)\b",
    re.I,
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
    "clock_time_get",
}

READONLY_ENGINE_DIRS = (
    "engine/foundation",
    "engine/scene",
    "engine/vfx",
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def build_env(out_dir: Path) -> dict:
    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out_dir / "em_cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    tc_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    extra_paths = [
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root / "emsdk" / "upstream" / "bin",
        tc_root,
    ]
    current_path = env.get("PATH", "")
    prepend = [str(p) for p in extra_paths if p.is_dir() and str(p).lower() not in current_path.lower()]
    if prepend:
        env["PATH"] = os.pathsep.join([*prepend, current_path])
    return env


def invoke(log_dir: Path, *args, cwd: Path | None = None, check: bool = True, timeout: int = 300):
    env = build_env(log_dir)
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
    return {"files_checked": [p.relative_to(REPO_ROOT).as_posix() for p in files], "violations": 0}


def snapshot_readonly_sources() -> dict[str, str]:
    digests = {}
    for rel_dir in READONLY_ENGINE_DIRS:
        base = REPO_ROOT / rel_dir
        for path in sorted(base.rglob("*")):
            if path.is_file() and (
                path.suffix.lower() in {".cpp", ".hpp", ".h", ".py"} or path.name == "CMakeLists.txt"
            ):
                digests[path.relative_to(REPO_ROOT).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return digests


def run_standalone_header_check(out: Path) -> dict:
    includes = [
        REPO_ROOT / "engine/foundation",
        REPO_ROOT / "engine/scene",
        REPO_ROOT / "engine/rendering/rhi",
        REPO_ROOT / "engine/vfx",
        HERE,
    ]
    probe = out / "header_check_multiworld_harness.cpp"
    probe.write_text('#include "multiworld_harness.hpp"\n', encoding="ascii")
    results = {}
    for label, compiler in (("wasm32", "em++"),):
        obj = out / f"header_check_{label}.o"
        invoke(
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
    print("[HEADER] multiworld_harness.hpp standalone compile: wasm32=PASS", flush=True)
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

        run_def, _ = invoke(probe_dir, "node", defect_out, check=False)
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"Sanitizer probe failed to detect {mode} on {target} (exit={run_def.returncode}):\n{combined}",
        )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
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
        run_clean, _ = invoke(probe_dir, "node", clean_out, check=True)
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

    (out / "sanitizer_selfcheck.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def parse_kv(line: str) -> dict:
    kv = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            kv[k] = v
    return kv


def build_config(out: Path, name: str, *, sanitizer: str = "") -> Path:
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

    invoke(build_dir, *cmake_cmd)
    jobs = os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6"
    invoke(build_dir, "cmake", "--build", build_dir, "--target", "nova_stress_multiworld", "--parallel", jobs)

    # Verify compile flags on our own C++ sources.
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

    # Verify link map hygiene (zero forbidden GPU/OS-window/audio-device/script/UI libs).
    map_path = build_dir / "nova_stress_multiworld.map"
    require(map_path.is_file(), f"Missing link map: {map_path}")
    map_lines = [
        ln for ln in map_path.read_text(encoding="utf-8", errors="replace").splitlines()
        if not ln.lstrip().upper().startswith("LOAD ")
    ]
    map_filtered = "\n".join(map_lines)
    hit = FORBIDDEN_IMPORTS.search(wasm_link_names(map_filtered))
    if hit:
        snippet = map_filtered[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    # Release binary symbol & import hygiene checks.
    if not sanitizer:
        obj_candidates = list((build_dir / "CMakeFiles" / "nova_stress_multiworld.dir").glob("*.o"))
        require(len(obj_candidates) >= 1, "Missing nova_stress_multiworld object file")
        nm_own, _ = invoke(build_dir, "llvm-nm", "-C", obj_candidates[0])
        require(
            not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_own.stdout),
            "STL symbol detected in test_stress_multiworld.cpp.o",
        )
        wasm_file = build_dir / "nova_stress_multiworld.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, "node", "-e", script, wasm_file)
        imports = json.loads(imp_run.stdout)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"Unexpected wasm release imports: {imports}",
        )

    print(f"[BUILD] {name}: OK (compile flags, link map, symbols & imports clean)", flush=True)
    return build_dir


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--seed", default="0x202612154D574C44")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(REPO_ROOT), "Output directory must be outside GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    if not os.environ.get("EM_CACHE", "").strip():
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        os.environ["EM_CACHE"] = str(em_cache)

    # 1. Negative dependency scanner self-test.
    for injected in ("user32.dll", "vulkan-1.dll", "opengl32", "RmlUi", "WebAudio", "daScript"):
        require(FORBIDDEN_IMPORTS.search(injected) is not None, f"Forbidden import scanner missed {injected}")

    # 2. Read-only engine source immutability snapshot before run.
    before_sources = snapshot_readonly_sources()

    # 3. Zero-STL static audit + standalone header check + toolchain versions.
    stl_audit = run_stl_audit()
    header_checks = run_standalone_header_check(out)

    versions = {"python": sys.version.splitlines()[0].strip()}
    for tool in ("em++", "llvm-nm", "cmake", "ninja", "node"):
        r, _ = invoke(out, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    # 4. Sanitizer live self-check.
    san_check = run_sanitizer_selfcheck(out)

    # 5. Build matrix: wasm32_release + live sanitizers.
    builds = {
        "wasm32_release": {"dir": build_config(out, "wasm32_release"), "wasm": True, "sanitizer": ""},
    }
    for mode in ("undefined", "address"):
        if san_check["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm32_{mode}"] = {
                "dir": build_config(out, f"wasm32_{mode}", sanitizer=mode),
                "wasm": True,
                "sanitizer": mode,
            }

    require(
        "wasm32_address" in builds and "wasm32_undefined" in builds,
        "Expected both Emscripten ASan and UBSan builds to be LIVE",
    )

    # 6. Run all targets and verify byte-for-byte deterministic parity + 0 leaks.
    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    results = {}
    baseline_normalized = None
    baseline_hashes = None
    total_checks = 0
    total_stale = 0

    expected_prefixes = (
        "SUITE_PRIMARY_500 ",
        "SUITE_MUTANT_SENSITIVITY ",
        "SUITE_PERMUTED_VFX ",
        "SUITE_CROSS_MATRIX ",
        "NOVA_STRESS_MULTIWORLD_PASS ",
    )

    for cfg_name, info in builds.items():
        exe = info["dir"] / "nova_stress_multiworld.js"
        cmd = ["node", exe, "--seed", args.seed]
        res, elapsed = invoke(run_dir, *cmd, timeout=300)
        require(
            "AddressSanitizer" not in res.stderr
            and "LeakSanitizer" not in res.stderr
            and "runtime error:" not in res.stderr,
            f"Sanitizer diagnostic in {cfg_name}:\n{res.stderr[-2500:]}",
        )
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]
        found = {}
        for prefix in expected_prefixes:
            line = next((ln for ln in lines if ln.startswith(prefix)), None)
            require(line is not None, f"Missing {prefix.strip()} line in {cfg_name}:\n{res.stdout}")
            found[prefix.strip()] = line

        kvs = {k: parse_kv(v) for k, v in found.items()}
        p1 = kvs["SUITE_PRIMARY_500"]
        pm = kvs["SUITE_MUTANT_SENSITIVITY"]
        p2 = kvs["SUITE_PERMUTED_VFX"]
        p3 = kvs["SUITE_CROSS_MATRIX"]
        ps = kvs["NOVA_STRESS_MULTIWORLD_PASS"]

        require(ps["failures"] == "0", f"Failures in {cfg_name}: {ps}")
        require(ps["leaks"] == "0", f"Leaks in {cfg_name}: {ps}")
        require(int(p1["post_teardown_ticks"]) >= 500, f"Post-teardown ticks < 500 in {cfg_name}: {p1}")
        require(pm["repeat_match"] == "1" and pm["mutant_diverged"] == "1", f"Determinism sensitivity failed: {pm}")
        require(int(p1["teardowns"]) == 5 and int(p2["teardowns"]) == 4 and int(p3["teardowns"]) == 4, "Teardown count mismatch")

        normalized = [found[p.strip()] for p in expected_prefixes]
        hashes = {
            "primary_500_sha256": p1["sha256"],
            "mutant_sha256": pm["mutant_sha256"],
            "permuted_vfx_sha256": p2["sha256"],
            "cross_matrix_sha256": p3["sha256"],
            "overall_sha256": ps["overall_sha256"],
        }

        if baseline_normalized is None:
            baseline_normalized = normalized
            baseline_hashes = hashes
            total_checks = int(ps["checks"])
            total_stale = int(ps["stale_rejected"])
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "suites": kvs,
        }
        print(
            f"[RUN] {cfg_name}: checks={ps['checks']} failures={ps['failures']} leaks={ps['leaks']} "
            f"stale_rejected={ps['stale_rejected']} overall_sha256={ps['overall_sha256'][:16]} ({elapsed:.2f}s)",
            flush=True,
        )

    # 7. Verify zero drift in read-only engine sources.
    after_sources = snapshot_readonly_sources()
    require(before_sources == after_sources, "Read-only engine source drift detected!")

    report = {
        "status": "PASS",
        "seed": args.seed,
        "versions": versions,
        "stl_audit": stl_audit,
        "standalone_headers": header_checks,
        "readonly_files_verified": len(before_sources),
        "sanitizer_selfcheck": san_check,
        "hashes": baseline_hashes,
        "total_checks": total_checks,
        "total_stale_rejected": total_stale,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS targets={len(results)} checks={total_checks} leaks=0 stale_rejected={total_stale} "
        f"overall_sha256={baseline_hashes['overall_sha256']} identical across all targets",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
