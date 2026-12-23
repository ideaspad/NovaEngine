"""M5 CHECK-02 Concurrent Asset Completion, Staging Peak & 4,096-Item Eviction Audit.

Run from GameEngine root with Python 3.11+:
    python -B tests/check02_asset_evict/verify.py

Defaults:
    --output         $TEMP/nova-check02-asset-evict
    --toolchain-root $NOVA_TOOLCHAIN_ROOT (or PATH / host dotnet Emscripten)
"""

from __future__ import annotations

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

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-check02-asset-evict"
DEFAULT_TOOLCHAIN = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = ("-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1")

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|"
    r"nova_(?:physics|render|script|ui))\b",
    re.I,
)

FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|this_thread|mutex|unique_lock|condition_variable)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|"
    r"iostream|fstream|sstream|chrono)\s*>"
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def resolve_toolchain(tc_arg: Path | None) -> dict[str, Path | str | None]:
    raw = tc_arg or Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN)))
    tc = raw.resolve() if raw.exists() else None
    tools: dict[str, Path | str | None] = {"root": tc, "using_dotnet": None, "dotnet_sdk": None, "dotnet_py": None}
    dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
    if tc is not None:
        ninja = tc / "ninja.exe"
        em_dir = tc / "emsdk/install/emscripten"
        em_bin = tc / "emsdk/install/bin"
        llvm_nm = em_bin / "llvm-nm.exe"
        emxx = em_dir / "em++.bat"
        emcmake = em_dir / "emcmake.bat"
        em_config = tc / "emsdk/.emscripten"
        em_cache_seed = em_dir / "cache"
        tools.update(
            llvm_nm=llvm_nm if llvm_nm.is_file() else Path(shutil.which("llvm-nm") or "llvm-nm"),
            ninja=ninja if ninja.is_file() else Path(shutil.which("ninja") or "ninja"),
            emxx=emxx if emxx.is_file() else Path(shutil.which("em++") or "em++"),
            emcmake=emcmake if emcmake.is_file() else Path(shutil.which("emcmake") or "emcmake"),
            em_config=em_config if em_config.is_file() else None,
            em_cache_seed=em_cache_seed if em_cache_seed.is_dir() else None,
        )
    else:
        emxx_path = shutil.which("em++")
        if emxx_path:
            tools.update(
                llvm_nm=Path(shutil.which("llvm-nm") or "llvm-nm"),
                ninja=Path(shutil.which("ninja") or "ninja"),
                emxx=Path(emxx_path),
                emcmake=Path(shutil.which("emcmake") or "emcmake"),
                em_config=None,
                em_cache_seed=None,
            )
        elif (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            tools.update(
                llvm_nm=dotnet_sdk / "bin" / "llvm-nm.exe",
                ninja=Path(shutil.which("ninja") or "ninja"),
                emxx=dotnet_sdk / "emscripten" / "em++.bat",
                emcmake=dotnet_sdk / "emscripten" / "emcmake.bat",
                em_config=None,
                em_cache_seed=dotnet_cache if dotnet_cache.is_dir() else None,
                using_dotnet="1",
                dotnet_sdk=dotnet_sdk,
                dotnet_py=dotnet_py if dotnet_py.is_file() else None,
            )
        else:
            tools.update(
                llvm_nm=Path(shutil.which("llvm-nm") or "llvm-nm"),
                ninja=Path(shutil.which("ninja") or "ninja"),
                emxx=Path(shutil.which("em++") or "em++"),
                emcmake=Path(shutil.which("emcmake") or "emcmake"),
                em_config=None,
                em_cache_seed=None,
            )
    nova_tc_bin = Path.home() / ".nova_toolchains" / "bin"
    if not Path(str(tools["ninja"])).is_file() and (nova_tc_bin / "ninja.exe").is_file():
        tools["ninja"] = nova_tc_bin / "ninja.exe"
    tools["cmake"] = Path(shutil.which("cmake") or "cmake")
    tools["node"] = Path(shutil.which("node") or "node")
    return tools


def prepare_env(out: Path, tools: dict) -> dict[str, str]:
    tmp_dir = out / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env_em_cache = env.get("EM_CACHE", "").strip()
    em_cache_prebuilt_san = bool(
        env_em_cache
        and all(
            (Path(env_em_cache) / "sysroot" / "lib" / "wasm32-emscripten" / lib).is_file()
            for lib in ("libasan_rt.a", "libubsan_rt.a", "libc-asan.a")
        )
    )
    seed = tools.get("em_cache_seed")
    readonly_hint = False
    if em_cache_prebuilt_san:
        em_cache = Path(env_em_cache).resolve()
        require(not em_cache.is_relative_to(ROOT), f"EM_CACHE must be outside repository: {em_cache}")
    else:
        frozen = env.pop("EM_FROZEN_CACHE", None)
        readonly_hint = bool(
            env_em_cache
            and (frozen == "1" or "program files" in env_em_cache.lower() or not os.access(env_em_cache, os.W_OK))
        )
        if env_em_cache and not readonly_hint:
            em_cache = Path(env_em_cache).resolve()
            require(not em_cache.is_relative_to(ROOT), f"EM_CACHE must be outside repository: {em_cache}")
        else:
            if env_em_cache and Path(env_em_cache).is_dir() and seed is None:
                seed = Path(env_em_cache)
            em_cache = out / "em_cache"
        if not (em_cache / "sysroot_install.stamp").is_file():
            em_cache.mkdir(parents=True, exist_ok=True)
            if seed is not None and Path(seed).is_dir():
                for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
                    src_item = Path(seed) / item_name
                    dst_item = em_cache / item_name
                    if src_item.is_dir():
                        shutil.copytree(src_item, dst_item, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
                    elif src_item.is_file():
                        shutil.copy2(src_item, dst_item)

    env["TEMP"] = str(tmp_dir)
    env["TMP"] = str(tmp_dir)
    env["TMPDIR"] = str(tmp_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["EM_CACHE"] = str(em_cache)
    if tools.get("dotnet_py") is not None:
        env["EMSDK_PYTHON"] = str(tools["dotnet_py"])

    # Prepend toolchain bin directories so CMake/Ninja/emcmake find exact binaries.
    extra_paths = []
    for key in ("ninja", "emxx", "llvm_nm"):
        p = tools.get(key)
        if isinstance(p, Path) and p.is_file():
            d = str(p.parent)
            if d not in extra_paths:
                extra_paths.append(d)
    if extra_paths:
        env["PATH"] = os.pathsep.join(extra_paths) + os.pathsep + env.get("PATH", "")

    if tools.get("using_dotnet") and tools.get("dotnet_sdk") is not None:
        dotnet_sdk = Path(tools["dotnet_sdk"])
        node_js = shutil.which("node", path=env.get("PATH")) or "node"
        cfg_path = out / "emconfig_writable.py"
        cfg_path.write_text(
            f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
            f"NODE_JS = r'{node_js}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(cfg_path)
    else:
        em_cfg_src = Path(tools["em_config"]) if tools.get("em_config") is not None else (
            Path(env["EM_CONFIG"]) if env.get("EM_CONFIG", "").strip() else None
        )
        if em_cfg_src is not None and em_cfg_src.is_file():
            cfg_text = em_cfg_src.read_text(encoding="utf-8", errors="replace")
            if "FROZEN_CACHE" in cfg_text or readonly_hint:
                lines = [ln for ln in cfg_text.splitlines() if "FROZEN_CACHE" not in ln and not ln.strip().startswith("CACHE")]
                lines.append(f"CACHE = r'{em_cache}'")
                cfg_path = out / "emconfig_writable.py"
                cfg_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
                env["EM_CONFIG"] = str(cfg_path)
            else:
                env["EM_CONFIG"] = str(em_cfg_src)

    return env


def invoke(log_dir: Path, label: str, *args, cwd=None, check=True, expected_code=0, timeout=300, env=None):
    log_dir.mkdir(parents=True, exist_ok=True)
    exe_raw = str(args[0])
    exe = shutil.which(exe_raw, path=env.get("PATH") if env else None) or exe_raw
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
    if check and res.returncode != expected_code:
        raise RuntimeError(
            f"[{label}] expected exit {expected_code}, got {res.returncode}: {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2500:]}\nSTDERR:\n{res.stderr[-2500:]}"
        )
    return res, elapsed


def check_stl_purity() -> list[str]:
    # Negative self-test proving the scanner catches forbidden STL headers & types.
    for sample in ("#include <vector>\n", "std::string s;\n", "std::sort(a, b);\n", "#include <chrono>\n"):
        require(FORBIDDEN_STL_SRC.search(sample) is not None, f"STL scanner self-test failed for {sample!r}")

    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) >= 2, "expected check02 C++ sources")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def run_sanitizer_selfcheck(out: Path, tools: dict, env: dict) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        san_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_bin = probe_dir / f"{target}_{mode}_defect.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_defect",
            tools["emxx"],
            *PROBE_FLAGS,
            *san_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_bin,
            env=env,
        )

        run_def, _ = invoke(
            probe_dir,
            f"run_{target}_{mode}_defect",
            tools["node"],
            defect_bin,
            check=False,
            env=env,
        )
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"[SAN-CHECK] {target} {mode} failed to catch defect (exit={run_def.returncode}):\n{combined}",
        )

        clean_bin = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_clean",
            tools["emxx"],
            *PROBE_FLAGS,
            *san_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_bin,
            env=env,
        )
        run_clean, _ = invoke(
            probe_dir,
            f"run_{target}_{mode}_clean",
            tools["node"],
            clean_bin,
            env=env,
        )
        diag = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit": run_def.returncode,
            "clean_exit": run_clean.returncode,
            "diagnostic": diag,
        }
        print(f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_def.returncode}, clean_exit=0)", flush=True)
    return results


def build_config(out: Path, name: str, sanitizer: str, tools: dict, env: dict) -> dict:
    bdir = out / f"build_{name}"
    bdir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / name
    cmake_cmd = [
        tools["emcmake"],
        tools["cmake"],
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        bdir,
        f"-DCMAKE_MAKE_PROGRAM={Path(tools['ninja']).as_posix()}",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
    if not (bdir / "build.ninja").is_file():
        invoke(log_dir, "configure", *cmake_cmd, cwd=bdir, env=env)
    invoke(log_dir, "build", tools["cmake"], "--build", bdir, "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"), cwd=bdir, env=env)

    # Verify compile_commands.json flags on our own TU.
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    own_rows = [row for row in db if Path(row["file"]).resolve().is_relative_to(HERE)]
    require(len(own_rows) == 1, f"{name}: expected 1 own TU in compile_commands, found {len(own_rows)}")
    for row in own_rows:
        tokens = set(row["command"].split())
        missing = expected_flags - tokens
        require(not missing, f"{name}: missing flags {missing} in {row['file']}")

    # Verify link map has zero forbidden dependencies.
    map_text = (bdir / "check02_asset_evict.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(hit is None, f"{name}: forbidden dependency in link map: {hit.group(0) if hit else ''}")

    imports = []
    asset_links = (bdir / "asset" / "asset_links.txt").read_text(encoding="utf-8").strip()
    require(
        asset_links == "nova_foundation",
        f"{name}: nova_asset core dependency inversion regression (expected 'nova_foundation', got {asset_links!r})",
    )
    if not sanitizer:
        for lib_rel in ("asset/libnova_asset.a", "libnova_foundation.a"):
            syms, _ = invoke(log_dir, Path(lib_rel).stem + "_nm", tools["llvm_nm"], "-C", bdir / lib_rel, env=env)
            require(
                not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<", syms.stdout),
                f"{name}: STL symbol leaked into {lib_rel}",
            )

    print(f"[BUILD] {name}: OK (flags, link map, symbols verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer, "imports": imports}


def parse_run_output(text: str, label: str, wasm: bool) -> dict:
    lines = [ln.strip() for ln in text.replace("\r", "").splitlines() if ln.strip()]
    expected_prefixes = (
        "CHECK02_S1_STAGING",
        "CHECK02_S2_EVICT4096_FULL",
        "CHECK02_S2_EVICT4096_CHUNK",
        "CHECK02_S2_EVICT4096_MIXED",
        "CHECK02_S3_BUDGET",
        "CHECK02_S4_GUARD",
        "CHECK02_PASS",
    )
    parsed: dict[str, dict[str, str]] = {}
    for prefix in expected_prefixes:
        hit = next((ln for ln in lines if ln.startswith(prefix + " ")), None)
        require(hit is not None, f"[{label}] missing {prefix} line in output:\n{text}")
        parsed[prefix] = parse_kv(hit)

    s1 = parsed["CHECK02_S1_STAGING"]
    require(s1["pending_limit"] == "65536", f"[{label}] unexpected pending_limit: {s1}")
    require(s1["race_accepted"] == "4" and s1["race_rejected"] == "12", f"[{label}] unexpected race counts: {s1}")
    require(s1["retries_ok"] == "12" and s1["leaks"] == "0", f"[{label}] unexpected s1 retries/leaks: {s1}")
    require(int(s1["natural_transient_delta"]) == 0, f"[{label}] natural_transient_delta != 0: {s1}")
    require(int(s1["sync_transient_delta"]) == 0, f"[{label}] sync_transient_delta != 0: {s1}")
    require(int(s1["race_overshoot"]) == 0, f"[{label}] race_overshoot != 0: {s1}")
    require(int(s1["wasted_allocs"]) == 0, f"[{label}] wasted_allocs != 0: {s1}")
    require(s1["dup_accepted"] == "1" and s1["dup_stale"] == "15", f"[{label}] unexpected dup counts: {s1}")

    s2f = parsed["CHECK02_S2_EVICT4096_FULL"]
    require(s2f["capacity"] == "4096" and s2f["scan_passes"] == "1" and s2f["slot_scans"] == "4096",
            f"[{label}] unexpected 4096 scan counts: {s2f}")
    require(s2f["reused_slots"] == "4096" and s2f["gen_changed"] == "4096",
            f"[{label}] unexpected 4096 reuse counts: {s2f}")

    s2c = parsed["CHECK02_S2_EVICT4096_CHUNK"]
    require(s2c["chunks"] == "64" and s2c["items_per_chunk"] == "64"
            and s2c["scans_per_chunk"] == "64" and s2c["lru_checks"] == "4096",
            f"[{label}] unexpected chunk lru counts: {s2c}")

    s2m = parsed["CHECK02_S2_EVICT4096_MIXED"]
    require(s2m["reclaimable"] == "2048" and s2m["lease_pinned"] == "1024" and s2m["inflight_pinned"] == "1024",
            f"[{label}] unexpected mixed counts: {s2m}")
    require(s2m["scan_passes"] == "1" and s2m["slot_scans"] == "4096",
            f"[{label}] unexpected mixed scan counts: {s2m}")
    require(s2m["lease_evict_violations"] == "0" and s2m["inflight_evict_violations"] == "0",
            f"[{label}] mixed protection violation: {s2m}")

    s3 = parsed["CHECK02_S3_BUDGET"]
    require(s3["final_pending_bytes"] == "0" and s3["leaks"] == "0", f"[{label}] s3 budget leak: {s3}")
    require(int(s3["oom_rej"]) == 2 and int(s3["supersede_credits"]) == 1, f"[{label}] s3 negative coverage: {s3}")

    s4 = parsed["CHECK02_S4_GUARD"]
    require(s4["lease_evict_violations"] == "0" and s4["inflight_evict_violations"] == "0" and s4["leaks"] == "0",
            f"[{label}] s4 guard failure: {s4}")
    require(int(s4["inflight_verified"]) == 384 and int(s4["lease_verified"]) >= 64 and s4["hydration_pin_ok"] == "1",
            f"[{label}] s4 verification counts too low: {s4}")

    done = parsed["CHECK02_PASS"]
    require(done["leaks"] == "0", f"[{label}] final leaks != 0: {done}")
    return parsed


def main() -> None:
    parser = argparse.ArgumentParser(description="M5 CHECK-02 asset concurrency & 4,096 eviction audit")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--toolchain-root", type=Path, default=None)
    parser.add_argument("--wasm-repeats", type=int, default=5)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"Output must be out-of-tree: {out}")
    out.mkdir(parents=True, exist_ok=True)

    tools = resolve_toolchain(args.toolchain_root)
    env = prepare_env(out, tools)

    missing_tools = [
        k for k in ("emxx", "emcmake", "llvm_nm", "cmake", "ninja", "node")
        if not (isinstance(tools.get(k), Path) and tools[k].is_file())
        and shutil.which(str(tools.get(k) or k), path=env.get("PATH")) is None
    ]
    require(
        not missing_tools,
        f"Missing required host tools: {', '.join(missing_tools)} (set NOVA_TOOLCHAIN_ROOT or install tools)",
    )

    # Record tool versions.
    log_meta = out / "logs" / "meta"
    versions = {
        "emxx": invoke(log_meta, "emxx_ver", tools["emxx"], "--version", env=env)[0].stdout.splitlines()[0].strip(),
        "cmake": invoke(log_meta, "cmake_ver", tools["cmake"], "--version", env=env)[0].stdout.splitlines()[0].strip(),
        "ninja": invoke(log_meta, "ninja_ver", tools["ninja"], "--version", env=env)[0].stdout.splitlines()[0].strip(),
        "node": invoke(log_meta, "node_ver", tools["node"], "--version", env=env)[0].stdout.strip(),
        "python": sys.version.split()[0],
        "toolchain_root": str(tools["root"]) if tools["root"] else "PATH",
        "em_cache": env["EM_CACHE"],
    }
    print("[ENV]", json.dumps(versions, ensure_ascii=False), flush=True)

    # 1. ADR-0012 STL purity scan.
    scanned_sources = check_stl_purity()
    print(f"[STL] ADR-0012 purity scan passed ({len(scanned_sources)} files): {scanned_sources}", flush=True)

    # 2. Sanitizer self-check.
    san_selfcheck = run_sanitizer_selfcheck(out, tools, env)
    require(
        san_selfcheck["emscripten_wasm32"]["undefined"]["status"] == "LIVE"
        and san_selfcheck["emscripten_wasm32"]["address"]["status"] == "LIVE",
        "Emscripten UBSan and ASan must both be LIVE",
    )

    # 3. Build 3 Emscripten WASM32 configurations (wasm + wasm_undefined + wasm_address).
    configs = [
        ("wasm", ""),
        ("wasm_undefined", "undefined"),
        ("wasm_address", "address"),
    ]
    builds = {}
    for cfg_name, san in configs:
        builds[cfg_name] = build_config(out, cfg_name, san, tools, env)

    # 4. Run all 3 builds and verify identical deterministic digest + zero leaks.
    run_dir = out / "logs" / "runs"
    runs = {}
    baseline_digest = None
    for cfg_name, info in builds.items():
        cmd = [tools["node"], info["dir"] / "check02_asset_evict.js"]
        res, elapsed = invoke(run_dir, cfg_name, *cmd, env=env)
        parsed = parse_run_output(res.stdout, cfg_name, True)
        digest = parsed["CHECK02_PASS"]["digest"]
        if baseline_digest is None:
            baseline_digest = digest
        else:
            require(digest == baseline_digest, f"digest mismatch for {cfg_name}: {digest} != {baseline_digest}")
        runs[cfg_name] = {
            "elapsed_s": round(elapsed, 3),
            "metrics": parsed,
            "imports": info["imports"],
        }
        print(
            f"[RUN] {cfg_name}: PASS checks={parsed['CHECK02_PASS']['checks']} digest={digest} "
            f"full4096_p50={parsed['CHECK02_S2_EVICT4096_FULL']['p50_us']}us "
            f"p95={parsed['CHECK02_S2_EVICT4096_FULL']['p95_us']}us "
            f"max={parsed['CHECK02_S2_EVICT4096_FULL']['max_us']}us "
            f"sync_delta={parsed['CHECK02_S1_STAGING']['sync_transient_delta']}B "
            f"race_overshoot={parsed['CHECK02_S1_STAGING']['race_overshoot']}B "
            f"wasted_allocs={parsed['CHECK02_S1_STAGING']['wasted_allocs']} ({elapsed:.3f}s)",
            flush=True,
        )

    # 5. WASM repeat runs to prove zero flakiness.
    wasm_repeats = []
    wasm_js = builds["wasm"]["dir"] / "check02_asset_evict.js"
    for r in range(1, args.wasm_repeats + 1):
        res, elapsed = invoke(run_dir, f"wasm_repeat_{r}", tools["node"], wasm_js, env=env)
        parsed = parse_run_output(res.stdout, f"wasm_repeat_{r}", True)
        digest = parsed["CHECK02_PASS"]["digest"]
        require(digest == baseline_digest, f"wasm repeat {r} digest mismatch: {digest} != {baseline_digest}")
        wasm_repeats.append(
            {
                "run": r,
                "elapsed_s": round(elapsed, 3),
                "digest": digest,
                "checks": parsed["CHECK02_PASS"]["checks"],
                "full4096_p50_us": parsed["CHECK02_S2_EVICT4096_FULL"]["p50_us"],
                "full4096_p95_us": parsed["CHECK02_S2_EVICT4096_FULL"]["p95_us"],
                "full4096_max_us": parsed["CHECK02_S2_EVICT4096_FULL"]["max_us"],
                "sync_transient_delta": parsed["CHECK02_S1_STAGING"]["sync_transient_delta"],
                "race_overshoot": parsed["CHECK02_S1_STAGING"]["race_overshoot"],
                "wasted_allocs": parsed["CHECK02_S1_STAGING"]["wasted_allocs"],
                "contention_max_us": parsed["CHECK02_S2_EVICT4096_FULL"]["contention_max_us"],
            }
        )
    print(f"[REPEAT] wasm x{args.wasm_repeats}: ALL PASS digest={baseline_digest}", flush=True)

    summary = {
        "versions": versions,
        "stl_scanned_sources": scanned_sources,
        "sanitizer_selfcheck": san_selfcheck,
        "baseline_digest": baseline_digest,
        "runs": runs,
        "wasm_repeats": wasm_repeats,
    }
    summary_path = out / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"CHECK02_VERIFY_PASS digest={baseline_digest} summary={summary_path}")


if __name__ == "__main__":
    main()
