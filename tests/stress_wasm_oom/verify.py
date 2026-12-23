"""Strict WASM memory-cap & fault-injection endurance verifier across
Asset + Scene + VFX under Capped WASM Release
and Capped Emscripten WASM ASan + UBSan + LSan.

Run from GameEngine root with Python 3.11+:
    python -B tests/stress_wasm_oom/verify.py --output C:/AA/.temp/NovaEngine/core-2d-stress_wasm_oom/run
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
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/core-2d-stress_wasm_oom/run")
DEFAULT_MIRROR = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

OWN_FLAGS_RELEASE = (
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-rtti",
    "-fno-exceptions",
    "-ffp-contract=off",
)
OWN_FLAGS_SAN = (
    "-std=c++20",
    "-O1",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-rtti",
    "-fno-exceptions",
    "-ffp-contract=off",
)
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_WASM_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=0",
    "-sINITIAL_MEMORY=67108864",
    "-sSTACK_OVERFLOW_CHECK=2",
)

FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+|numeric_limits)\b)"
    r"|#\s*include\s*[<\"](?:vector|map|unordered_map|unordered_set|set|array|string|string_view|memory|"
    r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|deque|list|queue|stack|thread|mutex)[>\"]"
)

STL_SYMBOLS = re.compile(
    r"\bstd::(?:__\w+::)?(?:vector|basic_string\w*|map|set|unordered_\w+|function|shared_ptr|unique_ptr|array|span|tuple|list)<"
)

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|jolt|bulletphysics|physx|rapier|liblua|libv8)\b",
    re.I,
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(str(detail))


def check_zero_stl_text(text: str) -> bool:
    return FORBIDDEN_STL_SRC.search(text) is None


def resolve_toolchain():
    mirror = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    if not mirror and DEFAULT_MIRROR.is_dir():
        mirror = str(DEFAULT_MIRROR)
    if mirror:
        mp = Path(mirror)
        for rel in ("emsdk/install/emscripten", "emsdk/upstream/emscripten"):
            em = mp / rel
            if em.is_dir():
                em_bin = em.parent / "bin"
                em_cfg = mp / "emsdk/.emscripten"
                return mp, em, em_bin if em_bin.is_dir() else None, em_cfg if em_cfg.is_file() else None
    em = Path("F:/emsdk/upstream/emscripten")
    em_bin = Path("F:/emsdk/upstream/bin")
    return None, em, em_bin if em_bin.is_dir() else None, None


def build_env(out: Path):
    mirror, em, em_bin, em_cfg = resolve_toolchain()
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    paths = os.environ.get("PATH", "").split(os.pathsep)
    if mirror is not None:
        paths = [p for p in paths if not p.lstrip('"').upper().startswith("F:")]
        paths.insert(0, str(mirror))
        if em_cfg is not None:
            env["EM_CONFIG"] = str(em_cfg)
    prefix_paths = [str(p) for p in (em, em_bin, Path(sys.executable).parent) if p is not None and p.is_dir()]
    env["PATH"] = os.pathsep.join([*prefix_paths, *paths])

    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em-cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    if not (em_cache / "sysroot").is_dir() and (em / "cache/sysroot").is_dir():
        shutil.copytree(em / "cache", em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("build", "*.lock"))
    env["EM_CACHE"] = str(em_cache)
    return env, em


def invoke(log_dir: Path, label: str, *args, cwd=None, env=None, check=True, timeout=600):
    log_dir.mkdir(parents=True, exist_ok=True)
    search_path = env["PATH"] if env and "PATH" in env else None
    exe = shutil.which(str(args[0]), path=search_path) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    (log_dir / f"{label}.log").write_text(
        f"$ {subprocess.list2cmdline(cmd)}\nexit={res.returncode} elapsed={elapsed:.3f}s\n"
        f"--- STDOUT ---\n{res.stdout}\n--- STDERR ---\n{res.stderr}\n",
        encoding="utf-8",
    )
    if check and res.returncode != 0:
        raise RuntimeError(
            f"[{label}] failed (exit={res.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2500:]}\nSTDERR:\n{res.stderr[-2500:]}"
        )
    return res, elapsed


def parse_kv(line: str) -> dict:
    out = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def audit_zero_stl() -> list[str]:
    require(
        not check_zero_stl_text("#include <vector>")
        and not check_zero_stl_text("#include <string>")
        and not check_zero_stl_text("std::unordered_map<int, int> m;")
        and check_zero_stl_text("std::move(x); std::atomic<uint64_t> n; std::numeric_limits<uint64_t>::max();"),
        "ADR-0012 STL scanner self-control failed",
    )
    sources = sorted(
        p for p in HERE.rglob("*") if p.suffix.lower() in {".h", ".hpp", ".cpp", ".cc", ".cxx", ".inl"}
    )
    require(len(sources) >= 5, f"expected >= 5 C++ files in {HERE}, found {len(sources)}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 forbidden STL usage in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def run_sanitizer_selfchecks(out: Path, env: dict, emxx) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / "sanitizer_selfcheck"
    results = {}

    cases = (
        ("address", "-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
        ("undefined", "-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
        ("leak", "-DNOVA_CHECK_LEAK", "LeakSanitizer: detected memory leaks"),
    )
    san_compile = (
        "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all",
        "-g",
        "-fno-omit-frame-pointer",
        "-Wno-limited-postlink-optimizations",
    )

    for mode, macro, expected in cases:
        defect_js = probe_dir / f"wasm_{mode}_defect.js"
        invoke(
            log_dir,
            f"compile_{mode}_defect",
            emxx,
            *PROBE_FLAGS,
            *san_compile,
            macro,
            HERE / "sanitizer_probe.cpp",
            *PROBE_WASM_FLAGS,
            "-o",
            defect_js,
            env=env,
        )
        res, _ = invoke(log_dir, f"run_{mode}_defect", "node", defect_js, env=env, check=False)
        combined = res.stdout + "\n" + res.stderr
        require(
            res.returncode != 0 and expected in combined,
            f"[SAN-CHECK] wasm {mode} failed to catch defect (exit={res.returncode}):\n{combined}",
        )
        diag = next((ln.strip() for ln in combined.splitlines() if expected in ln), expected)
        results[mode] = {"status": "LIVE", "defect_exit": res.returncode, "diagnostic": diag}
        print(f"[SAN-CHECK] emscripten_wasm32 {mode}: LIVE (defect_exit={res.returncode})", flush=True)

    clean_js = probe_dir / "wasm_clean.js"
    invoke(
        log_dir,
        "compile_clean",
        emxx,
        *PROBE_FLAGS,
        *san_compile,
        "-DNOVA_CHECK_CLEAN",
        HERE / "sanitizer_probe.cpp",
        *PROBE_WASM_FLAGS,
        "-o",
        clean_js,
        env=env,
    )
    res_clean, _ = invoke(log_dir, "run_clean", "node", clean_js, env=env)
    require("ERROR:" not in (res_clean.stdout + res_clean.stderr), "Unexpected sanitizer error on clean probe")
    results["clean"] = {"status": "PASS", "exit": res_clean.returncode}
    print("[SAN-CHECK] emscripten_wasm32 clean+LSan: PASS (exit=0)", flush=True)
    return results


def validate_wasm_glue(cfg_name: str, imports: list[dict], js_text: str) -> None:
    require(
        all(item["module"] in {"env", "wasi_snapshot_preview1"} for item in imports),
        f"{cfg_name}: unexpected wasm imports {imports}",
    )
    require(not re.search(r"\bwasmMemory\s*\.\s*grow\b", js_text),
            f"{cfg_name}: wasmMemory.grow found in JS despite ALLOW_MEMORY_GROWTH=0!")
    # Emscripten 3.1.56 emits an arrow function. Only accept a false return
    # inside the resize stub itself, never one from an unrelated function.
    stub = re.search(
        r"(?:\bfunction\s+_emscripten_resize_heap\s*\([^)]*\)"
        r"|\b_emscripten_resize_heap\s*=\s*(?:\(\s*\w+\s*\)|\w+)\s*=>)"
        r"\s*\{([^{}]*)\}", js_text,
    )
    require(
        stub is not None and re.search(r"\breturn\s+false\s*;?\s*$", stub[1])
        and not re.search(r"\b(?:abort|throw|abortOnCannotGrowMemory)\b", stub[1]),
        f"{cfg_name}: non-growing non-aborting _emscripten_resize_heap stub missing in JS!",
    )


def build_and_audit(
    out: Path,
    cfg_name: str,
    sanitizer: str,
    wasm_cap_bytes: int,
    env: dict,
    emcmake,
) -> dict:
    bdir = out / f"build_{cfg_name}"
    bdir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / cfg_name

    cmake_cmd = [
        str(emcmake),
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        bdir,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        f"-DNOVA_WASM_MEMORY_CAP_BYTES={wasm_cap_bytes}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    invoke(log_dir, "configure", *cmake_cmd, cwd=bdir, env=env)
    invoke(log_dir, "build", "cmake", "--build", bdir, "--target", "nova_stress_wasm_oom", "--parallel", "6", cwd=bdir, env=env)

    # Audit compile_commands.json flags on our own stress sources.
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    own_rows = [r for r in db if Path(r["file"]).resolve().is_relative_to(HERE)]
    require(len(own_rows) == 3, f"{cfg_name}: expected 3 own TUs, got {len(own_rows)}")
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    for row in own_rows:
        tokens = set(row["command"].split())
        missing = expected_flags - tokens
        require(not missing, f"{cfg_name}: missing flags {missing} in {row['file']}")

    # Audit link map for zero forbidden OS/GPU/script/vendor dependencies.
    map_text = (bdir / "nova_stress_wasm_oom.map").read_text(encoding="utf-8", errors="replace")
    bad_link = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(bad_link is None, f"{cfg_name}: forbidden link dependency {bad_link.group(0) if bad_link else ''}")

    # Audit direct link list contains all target subsystems.
    links = (bdir / "links.txt").read_text(encoding="utf-8").strip().split(";")
    for req_lib in (
        "nova_foundation",
        "nova_scene",
        "nova_rhi",
        "nova_asset",
        "nova_vfx",
    ):
        require(req_lib in links, f"{cfg_name}: missing linked subsystem library {req_lib} in {links}")

    # Audit zero STL container symbols in own object files via llvm-nm.
    for obj in sorted((bdir / "CMakeFiles/nova_stress_wasm_oom.dir").glob("*.o")):
        syms, _ = invoke(log_dir, f"nm_{obj.stem}", "llvm-nm", "-C", obj, env=env)
        require(not STL_SYMBOLS.search(syms.stdout), f"{cfg_name}: STL symbol in {obj.name}")

    audit_info = {"wasm": True, "sanitizer": sanitizer, "wasm_cap_bytes": wasm_cap_bytes}
    js_file = bdir / "nova_stress_wasm_oom.js"
    wasm_file = bdir / "nova_stress_wasm_oom.wasm"
    script = (
        "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
    )
    imp_res, _ = invoke(log_dir, "wasm_imports", "node", "-e", script, wasm_file, env=env)
    imports = json.loads(imp_res.stdout)
    import_names = sorted({item["name"] for item in imports})
    # Strictly verify ALLOW_MEMORY_GROWTH=0 + ABORTING_MALLOC=0 in generated JS glue:
    # wasmMemory.grow MUST NOT exist, and _emscripten_resize_heap returns false cleanly.
    js_text = js_file.read_text(encoding="utf-8", errors="replace")
    validate_wasm_glue(cfg_name, imports, js_text)
    audit_info["wasm_import_names"] = import_names
    audit_info["wasm_bytes"] = wasm_file.stat().st_size
    audit_info["exe"] = str(js_file)

    print(f"[BUILD] {cfg_name}: OK (flags, maps, symbols, imports clean)", flush=True)
    return audit_info


def validate_output(path: Path) -> Path:
    out = path.resolve()
    require(not out.is_relative_to(ROOT), f"output must be out-of-tree: {out}")
    return out


def validate_scenarios(cfg_name: str, lines: list[str], summary: dict) -> None:
    expected = {"S1_ASSET_OOM_HYDRATION", "S3_SCENE_OOM_ROLLBACK", "S4_VFX_OOM_PRESSURE",
                "S7_CROSS_SUBSYSTEM_ENDURANCE"}
    names = [line.split()[1] for line in lines]
    require(len(names) == len(expected) and set(names) == expected,
            f"{cfg_name}: missing, duplicate or unexpected scenarios: {names}")
    require(summary.get("scenarios") == str(len(expected))
            and summary.get("failures") == "0" and summary.get("leaks") == "0",
            f"{cfg_name}: summary failure: {summary}")
    totals = {"checks": 0, "injected": 0, "recoveries": 0}
    for line in lines:
        kv = parse_kv(line)
        require(kv.get("status") == "PASS" and kv.get("failures") == "0" and kv.get("leaks") == "0",
                f"{cfg_name}: scenario failure: {line}")
        for field in totals:
            value = kv.get(field, "")
            require(value.isdecimal() and int(value) > 0, f"{cfg_name}: invalid {field}: {line}")
            totals[field] += int(value)
    for field, total in totals.items():
        require(summary.get(field) == str(total), f"{cfg_name}: {field} total differs from scenarios: {summary}")


def validate_cap(cfg_name: str, line: str, lsan_lines: list[str]) -> dict:
    cap = parse_kv(line)
    target = {"wasm_capped_release": "wasm32_capped_release",
              "wasm_asan_ubsan_lsan": "wasm32_asan_ubsan_lsan"}[cfg_name]
    require(cap.get("target") == target and cap.get("ptr_bits") == "32",
            f"{cfg_name}: wrong cap probe target: {line}")
    require(cap.get("huge_rejected") == "1" and cap.get("recovered") == "1" and cap.get("leaks") == "0",
            f"{cfg_name}: linear-memory cap probe failed: {line}")
    if cfg_name == "wasm_capped_release":
        # The fixed 32 MiB heap also holds the stack and allocator metadata.
        blocks = cap.get("exhausted_1mib", "")
        require(blocks.isdecimal() and 16 <= int(blocks) < 32,
                f"{cfg_name}: invalid exhaustion count inside 32MiB cap: {line}")
        require(not lsan_lines, f"{cfg_name}: unexpected sanitizer report")
    else:
        # ASan must keep its stack depot alive. Only the oversized request is exercised here.
        require(cap.get("exhausted_1mib") == "0", f"{cfg_name}: unexpected ASan exhaustion: {line}")
        require(lsan_lines == ["SANITIZER_LSAN_CHECK status=CLEAN"],
                f"{cfg_name}: missing clean LSan check confirmation")
    return cap


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify NovaEngine WASM OOM & Fault-Injection Endurance Suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()

    out = validate_output(args.output)
    out.mkdir(parents=True, exist_ok=True)

    env, em = build_env(out)
    emxx = em / "em++.bat" if (em / "em++.bat").is_file() else "em++"
    emcmake = em / "emcmake.bat" if (em / "emcmake.bat").is_file() else "emcmake"

    # 1. ADR-0012 zero-STL source audit.
    stl_files = audit_zero_stl()
    print(f"[STL] ADR-0012 source audit clean: files={len(stl_files)} {stl_files}", flush=True)

    # 2. Toolchain versions.
    versions = {}
    for label, tool in (
        ("em++", emxx),
        ("llvm-nm", "llvm-nm"),
        ("cmake", "cmake"),
        ("ninja", "ninja"),
        ("node", "node"),
        ("python", sys.executable),
    ):
        r, _ = invoke(out / "logs/versions", f"ver_{label.replace('+', 'p')}", tool, "--version", env=env)
        versions[label] = r.stdout.splitlines()[0].strip() if r.stdout else ""
    print(f"[TOOLS] em++={versions['em++']} | node={versions['node']}", flush=True)

    # 3. Live Emscripten ASan + UBSan + LSan self-checks.
    san_check = run_sanitizer_selfchecks(out, env, emxx)

    # 4. Build & audit both Emscripten WASM targets:
    #    - wasm_capped_release (Emscripten wasm32 -O2, ALLOW_MEMORY_GROWTH=0, ABORTING_MALLOC=0, 32 MiB cap)
    #    - wasm_asan_ubsan_lsan (Emscripten wasm32 -O1 -fsanitize=address,undefined + LSan, ALLOW_MEMORY_GROWTH=0, 128 MiB cap)
    builds = {
        "wasm_capped_release": build_and_audit(
            out, "wasm_capped_release", "", 33554432, env, emcmake
        ),
        "wasm_asan_ubsan_lsan": build_and_audit(
            out, "wasm_asan_ubsan_lsan", "asan_ubsan", 134217728, env, emcmake
        ),
    }

    # 5. Execute all targets and verify 0 traps, 0 leaks, valid recovery & exact cross-config parity.
    run_log_dir = out / "logs" / "runs"
    run_reports = {}
    baseline_det = None
    baseline_summary = None

    for cfg_name, info in builds.items():
        cmd = ["node", info["exe"]]
        res, elapsed = invoke(run_log_dir, cfg_name, *cmd, env=env)
        combined = res.stdout + "\n" + res.stderr
        require(
            "ERROR:" not in combined
            and "runtime error:" not in combined
            and "LeakSanitizer:" not in combined
            and "RuntimeError:" not in combined,
            f"{cfg_name}: sanitizer or WASM trap error detected:\n{combined}",
        )

        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]
        scenario_lines = [ln for ln in lines if ln.startswith("SCENARIO ")]
        cap_lines = [ln for ln in lines if ln.startswith("TARGET_CAP_PROBE ")]
        lsan_lines = [ln for ln in lines if ln.startswith("SANITIZER_LSAN_CHECK ")]
        summary_lines = [ln for ln in lines if ln.startswith("STRESS_WASM_OOM_SUMMARY ")]

        require(len(cap_lines) == 1, f"{cfg_name}: expected 1 TARGET_CAP_PROBE line")
        require(len(summary_lines) == 1, f"{cfg_name}: expected 1 STRESS_WASM_OOM_SUMMARY line")

        sum_kv = parse_kv(summary_lines[0])
        validate_scenarios(cfg_name, scenario_lines, sum_kv)
        cap_kv = validate_cap(cfg_name, cap_lines[0], lsan_lines)

        det_block = "\n".join([*scenario_lines, summary_lines[0]])
        if baseline_det is None:
            baseline_det = det_block
            baseline_summary = sum_kv
        else:
            require(
                det_block == baseline_det,
                f"Cross-target determinism mismatch in {cfg_name}!\n--- BASELINE ---\n{baseline_det}\n--- {cfg_name} ---\n{det_block}",
            )

        run_reports[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "summary": sum_kv,
            "cap_probe": cap_kv,
            "lsan_checked": bool(lsan_lines),
        }
        print(
            f"[RUN] {cfg_name}: checks={sum_kv['checks']} injected={sum_kv['injected']} "
            f"recoveries={sum_kv['recoveries']} leaks=0 digest={sum_kv['digest']} "
            f"cap_probe(huge_rej={cap_kv['huge_rejected']},exhaust_1m={cap_kv['exhausted_1mib']},rec={cap_kv['recovered']}) ({elapsed:.2f}s)",
            flush=True,
        )

    det_sha256 = hashlib.sha256((baseline_det + "\n").encode("utf-8")).hexdigest()
    report = {
        "versions": versions,
        "em_cache": env["EM_CACHE"],
        "stl_audited_files": stl_files,
        "sanitizer_selfcheck": san_check,
        "builds": builds,
        "runs": run_reports,
        "deterministic_sha256": det_sha256,
        "summary": baseline_summary,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(
        f"RESULT PASS targets={len(builds)} scenarios=4 checks={baseline_summary['checks']} "
        f"injected={baseline_summary['injected']} recoveries={baseline_summary['recoveries']} "
        f"leaks=0 digest={baseline_summary['digest']} sha256={det_sha256}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
