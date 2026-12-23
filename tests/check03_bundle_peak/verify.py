#!/usr/bin/env python3
"""M5 CHECK-03 Dual-Bundle Same-Instant Peak Residency & Failure Rollback Suite.

Run from GameEngine root with Python 3.11+:
    python -B tests/check03_bundle_peak/verify.py

Temporary builds, isolated EM_CACHE, and logs are placed in
C:/AA/.temp/NovaEngine/m5_check03/ (or --output).
"""
from __future__ import annotations

import argparse
import hashlib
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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_m5_check03"
DEFAULT_TOOLCHAIN = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sABORTING_MALLOC=0",
)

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
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|numeric_limits|is_\w+)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _dotnet_emscripten_dirs():
    if os.name != "nt":
        return None
    pack_root = Path(r"C:\Program Files\dotnet\packs")
    if not pack_root.is_dir():
        return None
    sdk_dirs = sorted(pack_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"), reverse=True)
    for tools_dir in sdk_dirs:
        em_dir = tools_dir / "emscripten"
        bin_dir = tools_dir / "bin"
        if (em_dir / "em++.bat").is_file() and bin_dir.is_dir():
            ver_name = tools_dir.parent.parent.name
            cache_pack = pack_root / ver_name.replace(".Sdk.", ".Cache.") / tools_dir.parent.name / "tools" / "emscripten" / "cache"
            py_pack = pack_root / ver_name.replace(".Sdk.", ".Python.") / tools_dir.parent.name / "tools" / "python.exe"
            return tools_dir, em_dir, bin_dir, cache_pack, py_pack
    return None


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    dn = _dotnet_emscripten_dirs()
    if os.name == "nt":
        tc_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        home_tc = Path.home() / ".nova_toolchains"
        tc_root = (
            Path(tc_raw)
            if tc_raw
            else (home_tc if home_tc.is_dir() else (DEFAULT_TOOLCHAIN if DEFAULT_TOOLCHAIN.is_dir() else None))
        )
        existing_parts = [p for p in env.get("PATH", "").split(os.pathsep) if p]
        if tc_root and tc_root.is_dir():
            env["NOVA_TOOLCHAIN_ROOT"] = str(tc_root)
            candidates = [
                tc_root / "emsdk" / "install" / "emscripten",
                tc_root / "emsdk" / "install" / "bin",
                tc_root / "emsdk" / "upstream" / "emscripten",
                tc_root / "emsdk" / "upstream" / "bin",
                tc_root / "bin",
                tc_root,
            ]
            em_cfg = tc_root / "emsdk" / ".emscripten"
            if em_cfg.is_file():
                env["EM_CONFIG"] = str(em_cfg)
            tc_parts = [str(p) for p in candidates if p.is_dir()]
            filtered_existing = [p for p in existing_parts if not p.strip(' "').upper().startswith("F:")]
            ordered = [*tc_parts, *filtered_existing]
        else:
            ordered = existing_parts
        seen = set()
        deduped = []
        for entry in ordered:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                deduped.append(entry)
        env["PATH"] = os.pathsep.join(deduped)
        if dn is not None and not env.get("EMSDK_PYTHON") and dn[4].is_file():
            env["EMSDK_PYTHON"] = str(dn[4])
        if not shutil.which("em++", path=env["PATH"]) and dn is not None:
            tools_dir, em_dir, bin_dir, _cache_pack, _py_pack = dn
            env["PATH"] = os.pathsep.join([str(em_dir), str(bin_dir), env["PATH"]])

    # Always use a writable isolated EM_CACHE under out/ when EM_FROZEN_CACHE is set
    # (ASan/UBSan builds may need to compile sanitizer sysroot archives into EM_CACHE).
    frozen_in_env = env.get("EM_FROZEN_CACHE", "").strip() == "1"
    orig_em_cache = env.get("EM_CACHE", "").strip()
    env_em_cache = "" if frozen_in_env else orig_em_cache
    if env_em_cache:
        em_cache = Path(env_em_cache).resolve()
        require(not em_cache.is_relative_to(ROOT), f"EM_CACHE must be outside repository: {em_cache}")
    else:
        em_cache = out / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    # Seed isolated EM_CACHE from prebuilt toolchain sysroot once (excluding lock/build dirs)
    # so concurrent workers never contend on the shared toolchain cache or rebuild libc/libasan.
    if not (em_cache / "sysroot_install.stamp").is_file():
        src_candidates = []
        seed_raw = env.get("NOVA_EM_CACHE_SEED", "").strip()
        if seed_raw:
            src_candidates.append(Path(seed_raw))
        if orig_em_cache:
            src_candidates.append(Path(orig_em_cache))
        tc_raw_seed = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        if tc_raw_seed:
            src_candidates.append(Path(tc_raw_seed) / "emsdk" / "cache")
            src_candidates.append(Path(tc_raw_seed) / "emsdk" / "install" / "emscripten" / "cache")
        if dn is not None and dn[3].is_dir():
            src_candidates.append(dn[3])
        src_cache = next((p for p in src_candidates if p.is_dir() and (p / "sysroot").is_dir()), None)
        if src_cache is not None:
            for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
                src_item = src_cache / item_name
                dst_item = em_cache / item_name
                if src_item.is_dir():
                    shutil.copytree(src_item, dst_item, dirs_exist_ok=True)
                elif src_item.is_file():
                    shutil.copy2(src_item, dst_item)
            if not (em_cache / "sysroot_install.stamp").is_file():
                (em_cache / "sysroot_install.stamp").write_text("seeded\n", encoding="ascii")
    existing_cfg = env.get("EM_CONFIG", "").strip()
    if existing_cfg and Path(existing_cfg).is_file():
        if frozen_in_env:
            # Preserve the active toolchain's LLVM_ROOT/BINARYEN_ROOT/NODE_JS while pointing
            # CACHE to our writable isolated em_cache and disabling FROZEN_CACHE.
            cfg_lines = [
                ln for ln in Path(existing_cfg).read_text(encoding="utf-8", errors="replace").splitlines()
                if not re.match(r"^\s*(?:CACHE|FROZEN_CACHE)\s*=", ln)
            ]
            cfg_lines.append(f"CACHE = r'{em_cache}'")
            cfg_lines.append("FROZEN_CACHE = False")
            cfg_path = out / "emconfig.py"
            cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8", newline="\n")
            env["EM_CONFIG"] = str(cfg_path)
    elif dn is not None:
        tools_dir, _em_dir, bin_dir, _cache_pack, _py_pack = dn
        cfg_path = out / "emconfig.py"
        node_exe = shutil.which("node", path=env["PATH"]) or r"C:\Program Files\nodejs\node.exe"
        cfg_path.write_text(
            f"LLVM_ROOT = r'{bin_dir}'\n"
            f"BINARYEN_ROOT = r'{tools_dir}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
            newline="\n",
        )
        env["EM_CONFIG"] = str(cfg_path)
    env.pop("EM_FROZEN_CACHE", None)
    tmp_dir = out / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    env["EMCC_CORES"] = "2"
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(tmp_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def which_tool(name: str, env: dict[str, str]) -> str:
    return shutil.which(name, path=env.get("PATH")) or name


def invoke(
    log_dir: Path,
    label: str,
    *args,
    cwd: Path | None = None,
    check: bool = True,
    expected_code: int = 0,
    timeout: int = 300,
    env: dict[str, str] | None = None,
):
    log_dir.mkdir(parents=True, exist_ok=True)
    first = str(args[0])
    exe = first if Path(first).is_file() else which_tool(first, env or os.environ)
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=str(cwd or log_dir),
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
        newline="\n",
    )
    if check and res.returncode != expected_code:
        raise RuntimeError(
            f"[{label}] expected exit {expected_code}, got {res.returncode}: {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}"
        )
    return res, elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def check_stl_purity() -> list[str]:
    # Synthetic negative self-check of the STL detector regex
    for bad_sample in ("#include <vector>", "std::string name;", "std::unordered_map<int, int> m;"):
        require(FORBIDDEN_STL_SRC.search(bad_sample) is not None, f"STL regex self-check missed: {bad_sample}")

    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) >= 3, f"expected >= 3 C++ sources in {HERE}, found {len(sources)}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def run_sanitizer_selfcheck(out: Path, env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}

    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        san_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_bin = probe_dir / f"{target}_{mode}_defect.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_defect",
            "em++",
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
            "node",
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
            "em++",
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
            "node",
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

    # Emscripten LSan negative control: intentional 128 B leak MUST fail non-zero!
    leak_bin = probe_dir / "emscripten_wasm32_lsan_defect.js"
    invoke(
        probe_dir,
        "compile_emscripten_wasm32_lsan_defect",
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
        leak_bin,
        env=env,
    )
    run_leak, _ = invoke(
        probe_dir,
        "run_emscripten_wasm32_lsan_defect",
        "node",
        leak_bin,
        check=False,
        env=env,
    )
    leak_text = run_leak.stdout + "\n" + run_leak.stderr
    require(
        run_leak.returncode != 0 and "LeakSanitizer: detected memory leaks" in leak_text,
        f"[SAN-CHECK] emscripten_wasm32 lsan failed to catch 128B leak (exit={run_leak.returncode}):\n{leak_text}",
    )
    diag = next(
        (ln.strip() for ln in leak_text.splitlines() if "LeakSanitizer: detected memory leaks" in ln),
        "LeakSanitizer: detected memory leaks",
    )
    results[target]["leak"] = {"status": "LIVE", "defect_exit": run_leak.returncode, "diagnostic": diag}
    print(f"[SAN-CHECK] emscripten_wasm32 leak (LSan): LIVE (defect_exit={run_leak.returncode})", flush=True)

    return results


def build_config_direct(bdir: Path, log_dir: Path, sanitizer: str, env: dict[str, str]) -> None:
    inc_foundation = ROOT / "engine" / "foundation"
    inc_scene = ROOT / "engine" / "scene"
    inc_rhi = ROOT / "engine" / "rendering" / "rhi"
    inc_asset = ROOT / "engine" / "asset"

    base_flags = list(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    if sanitizer:
        base_flags.extend([
            f"-fsanitize={sanitizer}",
            "-fno-sanitize-recover=all",
            "-g",
            "-fno-omit-frame-pointer",
            "-Wno-limited-postlink-optimizations",
        ])

    obj_dir = bdir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    compile_db = []

    def compile_tu(label: str, src: Path, includes: list[Path], extra_flags: list[str] | None = None) -> Path:
        obj = obj_dir / f"{label}.o"
        cmd = ["em++", *base_flags, *(extra_flags or []), *[f"-I{inc}" for inc in includes], "-c", src, "-o", obj]
        invoke(log_dir, f"cc_{label}", *cmd, cwd=bdir, env=env)
        compile_db.append({
            "directory": str(bdir),
            "command": " ".join(str(x) for x in cmd),
            "file": str(src),
        })
        return obj

    def make_archive(label: str, archive_path: Path, objs: list[Path]) -> Path:
        archive_path.parent.mkdir(parents=True, exist_ok=True)
        if archive_path.exists():
            archive_path.unlink()
        invoke(log_dir, f"ar_{label}", "llvm-ar", "rcs", archive_path, *objs, cwd=bdir, env=env)
        return archive_path

    f_lib = make_archive(
        "foundation",
        bdir / "libnova_foundation.a",
        [compile_tu("foundation", inc_foundation / "nova_foundation.cpp", [inc_foundation])],
    )

    scene_srcs = [
        inc_scene / "world" / "entity.cpp",
        inc_scene / "world" / "world.cpp",
        inc_scene / "world" / "world_sync.cpp",
        inc_scene / "hierarchy" / "hierarchy.cpp",
        inc_scene / "tick" / "timeline.cpp",
    ]
    scene_objs = [compile_tu(f"scene_{s.stem}", s, [inc_scene, inc_foundation], ["-ffp-contract=off"]) for s in scene_srcs]
    s_lib = make_archive("scene", bdir / "scene" / "libnova_scene.a", scene_objs)

    rhi_srcs = [
        inc_rhi / "device" / "rhi_types.cpp",
        inc_rhi / "device" / "device_base.cpp",
        inc_rhi / "device" / "release_owner.cpp",
        inc_rhi / "resources" / "format.cpp",
        inc_rhi / "resources" / "descriptors.cpp",
        inc_rhi / "resources" / "upload_ring.cpp",
        inc_rhi / "resources" / "deferred_deletion.cpp",
        inc_rhi / "binding" / "binding.cpp",
        inc_rhi / "binding" / "pipeline.cpp",
        inc_rhi / "binding" / "pipeline_cache.cpp",
        inc_rhi / "commands" / "command_stream.cpp",
        inc_rhi / "commands" / "command_encoder.cpp",
        inc_rhi / "sync" / "barrier_compiler.cpp",
        inc_rhi / "sync" / "tracker.cpp",
        inc_rhi / "backends" / "null" / "null_device.cpp",
    ]
    rhi_objs = [compile_tu(f"rhi_{s.stem}", s, [inc_rhi, inc_foundation]) for s in rhi_srcs]
    r_lib = make_archive("rhi", bdir / "rhi" / "libnova_rhi.a", rhi_objs)

    asset_srcs = [
        inc_asset / "asset_manager.cpp",
        inc_asset / "bundle.cpp",
    ]
    asset_objs = [compile_tu(f"asset_{s.stem}", s, [inc_asset, inc_foundation]) for s in asset_srcs]
    a_lib = make_archive("asset", bdir / "asset" / "libnova_asset.a", asset_objs)

    test_obj = compile_tu(
        "test_check03_bundle_peak",
        HERE / "test_check03_bundle_peak.cpp",
        [HERE, inc_asset, inc_rhi, inc_scene, inc_foundation],
    )

    link_cmd = [
        "em++",
        "-O1" if sanitizer else "-O2",
        test_obj,
        a_lib,
        r_lib,
        s_lib,
        f_lib,
        f"-Wl,-Map={bdir / 'check03_bundle_peak.map'}",
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=67108864",
        "-sMAXIMUM_MEMORY=268435456",
        "-sABORTING_MALLOC=0",
    ]
    if sanitizer:
        link_cmd.extend([
            f"-fsanitize={sanitizer}",
            "-fno-sanitize-recover=all",
            "-g",
            "-Wno-limited-postlink-optimizations",
        ])
    else:
        link_cmd.append("-sSTACK_OVERFLOW_CHECK=2")
    link_cmd.extend(["-o", bdir / "check03_bundle_peak.js"])
    invoke(log_dir, "link", *link_cmd, cwd=bdir, env=env)
    (bdir / "compile_commands.json").write_text(json.dumps(compile_db, indent=2) + "\n", encoding="utf-8")


def build_config(out: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    bdir = out / f"build_{name}"
    if bdir.exists():
        shutil.rmtree(bdir)
    bdir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / name

    use_cmake = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))
    if use_cmake:
        cmake_cmd = [
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE,
            "-B",
            bdir,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        ]
        if sanitizer:
            cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

        invoke(log_dir, "configure", *cmake_cmd, cwd=bdir, env=env)
        invoke(log_dir, "build", "cmake", "--build", bdir, "--parallel", "4", cwd=bdir, env=env)
    else:
        build_config_direct(bdir, log_dir, sanitizer, env)

    # Verify compile_commands flags on our own translation unit
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    own_rows = [row for row in db if Path(row["file"]).resolve().is_relative_to(HERE.resolve())]
    require(len(own_rows) == 1, f"{name}: expected 1 own TU in compile_commands, found {len(own_rows)}")
    tokens = set(own_rows[0]["command"].split())
    missing = expected_flags - tokens
    require(not missing, f"{name}: missing compile flags {missing}")

    # Verify link map boundary
    map_text = (bdir / "check03_bundle_peak.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(hit is None, f"{name}: forbidden dependency in link map: {hit.group(0) if hit else ''}")

    # Verify real engine archives were linked
    for expected_lib in ("libnova_asset.a", "libnova_foundation.a", "libnova_scene.a"):
        require(expected_lib in map_text, f"{name}: link map missing required engine archive {expected_lib}")

    imports = []
    if not sanitizer:
        for lib_rel in ("libnova_foundation.a", "scene/libnova_scene.a", "asset/libnova_asset.a"):
            lib_path = bdir / lib_rel
            require(lib_path.is_file(), f"{name}: missing built archive {lib_path}")
            syms, _ = invoke(log_dir, Path(lib_rel).stem + "_nm", "llvm-nm", "-C", lib_path, env=env)
            require(
                not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<", syms.stdout),
                f"{name}: STL symbol leaked into {lib_rel}",
            )

    print(f"[BUILD] {name}: OK (flags, maps, archives, symbols verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer, "imports": imports}


def exe_cmd(info: dict) -> list:
    bdir = info["dir"]
    return ["node", bdir / "check03_bundle_peak.js"]


def run_suite(out: Path, builds: dict, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "runs"
    baseline_bytes: bytes | None = None
    baseline_sha: str | None = None
    baseline_digest: str | None = None
    run_reports: dict = {}

    required_prefixes = (
        "CHECK03-S1 PASS ",
        "CHECK03-S2 PASS ",
        "CHECK03-S3 PASS ",
        "CHECK03-S4 PASS ",
        "CHECK03_SUMMARY ",
    )

    for cfg_name, info in builds.items():
        res, elapsed = invoke(log_dir, f"run_{cfg_name}", *exe_cmd(info), env=env)
        norm_text = res.stdout.replace("\r\n", "\n").replace("\r", "\n").strip() + "\n"
        norm_bytes = norm_text.encode("utf-8")
        out_sha = sha256_bytes(norm_bytes)
        lines = norm_text.strip().splitlines()
        require(len(lines) == 5, f"{cfg_name}: expected 5 deterministic output lines, got {len(lines)}:\n{norm_text}")
        for idx, prefix in enumerate(required_prefixes):
            require(lines[idx].startswith(prefix), f"{cfg_name}: line {idx} mismatch: {lines[idx]}")

        summary_kv = parse_kv(lines[-1])
        require(
            summary_kv.get("status") == "PASS"
            and summary_kv.get("failures") == "0"
            and summary_kv.get("leaks") == "0",
            f"{cfg_name}: summary failure: {summary_kv}",
        )

        if baseline_bytes is None:
            baseline_bytes = norm_bytes
            baseline_sha = out_sha
            baseline_digest = summary_kv["digest"]
        else:
            require(
                norm_bytes == baseline_bytes and out_sha == baseline_sha,
                f"Cross-target byte-for-byte parity mismatch in {cfg_name}!\n"
                f"Expected sha={baseline_sha}\nGot sha={out_sha}\n"
                f"--- BASELINE ---\n{baseline_bytes.decode('utf-8')}\n--- {cfg_name} ---\n{norm_text}",
            )

        run_reports[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "stdout_sha256": out_sha,
            "checks": int(summary_kv["checks"]),
            "failures": int(summary_kv["failures"]),
            "leaks": int(summary_kv["leaks"]),
            "digest": summary_kv["digest"],
            "s1": parse_kv(lines[0]),
            "s2": parse_kv(lines[1]),
            "s3": parse_kv(lines[2]),
            "s4": parse_kv(lines[3]),
        }
        print(
            f"[RUN] {cfg_name}: PASS checks={summary_kv['checks']} leaks=0 "
            f"digest={summary_kv['digest']} stdout_sha256={out_sha[:16]}.. ({elapsed:.2f}s)",
            flush=True,
        )

    # Architecture-specific MemoryAccounting byte telemetry run (--arch-metrics)
    arch_metrics: dict = {}
    for cfg_name in ("wasm", "wasm_address"):
        if cfg_name not in builds:
            continue
        res, _ = invoke(log_dir, f"arch_metrics_{cfg_name}", *exe_cmd(builds[cfg_name]), "--arch-metrics", env=env)
        norm = res.stdout.replace("\r\n", "\n").replace("\r", "\n")
        arch_s1_ln = next((ln for ln in norm.splitlines() if ln.startswith("ARCH_S1 ")), None)
        arch_s3_ln = next((ln for ln in norm.splitlines() if ln.startswith("ARCH_S3 ")), None)
        require(arch_s1_ln is not None and arch_s3_ln is not None, f"{cfg_name}: missing ARCH_S1/ARCH_S3 lines")
        s1_m = {k: int(v) for k, v in parse_kv(arch_s1_ln).items()}
        s3_m = {k: int(v) for k, v in parse_kv(arch_s3_ln).items()}

        # Independent Python verification of MemoryAccounting byte equations!
        require(
            s1_m["peak_bundles"] == s1_m["peak_a_at_max"] + s1_m["peak_b_at_max"] + s1_m["peak_scratch_at_max"],
            f"{cfg_name}: S1 same-instant peak sum mismatch: {s1_m}",
        )
        require(
            s1_m["peak_bundles"] < s1_m["indep_peak_sum"],
            f"{cfg_name}: S1 peak_bundles must be < indep_peak_sum: {s1_m}",
        )
        require(
            s1_m["after_dup"] == s1_m["retained_after_commit"]
            and s1_m["after_large"] < s1_m["after_dup"]
            and s1_m["after_tex"] < s1_m["after_large"]
            and s1_m["after_snap"] == 0,
            f"{cfg_name}: S1 staged lease reclaim sequence mismatch: {s1_m}",
        )
        require(
            s3_m["a_before_reclaim"] < s3_m["fixed_cap"]
            and s3_m["retry_peak_bundles"] <= s3_m["fixed_cap"]
            and s3_m["reclaimed"] == 262144
            and s3_m["a_before_reclaim"] - s3_m["a_after_reclaim"] >= 262144
            and s3_m["failure_records"] >= 1,
            f"{cfg_name}: S3 fixed-cap budget recovery invariant mismatch: {s3_m}",
        )
        arch_metrics[cfg_name] = {"s1": s1_m, "s3": s3_m}

    # Verify wasm release and wasm_address report identical wasm32 MemoryAccounting bytes!
    if "wasm" in arch_metrics and "wasm_address" in arch_metrics:
        require(
            arch_metrics["wasm"] == arch_metrics["wasm_address"],
            f"wasm vs wasm_address MemoryAccounting byte metrics diverged!\n"
            f"wasm={arch_metrics['wasm']}\nwasm_address={arch_metrics['wasm_address']}",
        )

    return {
        "parity_byte_identical": True,
        "parity_stdout_sha256": baseline_sha,
        "parity_digest": baseline_digest,
        "canonical_stdout": baseline_bytes.decode("utf-8") if baseline_bytes else "",
        "configs": run_reports,
        "arch_metrics": arch_metrics,
    }


def run_repo_gates(out: Path, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "repo_gates"
    docs_res, _ = invoke(log_dir, "check_docs", sys.executable, "-B", "scripts/check_docs.py", cwd=ROOT, env=env)
    docs_line = docs_res.stdout.strip().splitlines()[-1] if docs_res.stdout.strip() else ""
    require(docs_line.startswith("OK "), f"check_docs unexpected output: {docs_res.stdout}")

    unit_res, _ = invoke(
        log_dir,
        "scripts_unittest",
        sys.executable,
        "-B",
        "-m",
        "unittest",
        "discover",
        "-s",
        "scripts",
        "-p",
        "test_*.py",
        cwd=ROOT,
        timeout=600,
        env=env,
    )
    unit_text = (unit_res.stdout + "\n" + unit_res.stderr).strip()
    m = re.search(r"Ran (\d+) tests?", unit_text)
    ran = int(m.group(1)) if m else 0
    unit_last = unit_text.splitlines()[-1].strip() if unit_text.splitlines() else ""
    require(ran > 0 and (unit_last == "OK" or unit_last.startswith("OK (")), f"scripts unittest failed:\n{unit_text}")
    print(f"[GATES] check_docs: {docs_line} | scripts unittest: {ran}/{ran} OK", flush=True)
    return {"check_docs": docs_line, "scripts_unittest_ran": ran, "scripts_unittest_ok": True}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "--output must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    versions = {}
    for tool in ("em++", "cmake", "ninja", "node", "python"):
        if tool in ("cmake", "ninja") and not shutil.which(tool, path=env.get("PATH")):
            versions[tool] = "absent (using direct em++ fallback)"
            continue
        r, _ = invoke(out / "logs", f"ver_{tool.replace('+', 'p')}", tool, "--version", env=env)
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    stl_checked = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {stl_checked}", flush=True)

    san = run_sanitizer_selfcheck(out, env)

    builds = {
        "wasm": build_config(out, "wasm", sanitizer="", env=env),
    }
    for mode in ("address", "undefined"):
        if san["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = build_config(out, f"wasm_{mode}", sanitizer=mode, env=env)

    require(
        "wasm_address" in builds and "wasm_undefined" in builds and san["emscripten_wasm32"]["leak"]["status"] == "LIVE",
        "Emscripten ASan, UBSan, and LSan must all be LIVE",
    )

    suite_report = run_suite(out, builds, env)
    gates_report = None if args.skip_repo_checks else run_repo_gates(out, env)

    summary = {
        "versions": versions,
        "toolchain_root": env.get("NOVA_TOOLCHAIN_ROOT", ""),
        "em_cache": env.get("EM_CACHE", ""),
        "stl_checked_sources": stl_checked,
        "sanitizer_selfcheck": san,
        "builds": {k: {"wasm": v["wasm"], "sanitizer": v["sanitizer"], "imports": v["imports"]} for k, v in builds.items()},
        "suite": suite_report,
        "repo_gates": gates_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(f"ALL PASS: summary written to {out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    main()
