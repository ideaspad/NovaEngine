"""M1 Job System multi-core determinism, fault drain & 500-round barrier stress driver.

Run from GameEngine root with Python 3.11+:
    python -B tests/job_stress/verify.py
All build trees, link maps, logs, and summary JSON are written under
C:/AA/.temp/NovaEngine/job_stress/ (or --output).
"""

import argparse
from contextlib import ExitStack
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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_job_stress"

ALLOWED_ANGLE_HEADERS = {
    "jobs.hpp",
    "graph.hpp",
    "foundation.hpp",
    "atomic",
    "thread",
    "stddef.h",
    "stdint.h",
    "stdio.h",
    "stdlib.h",
    "string.h",
    "time.h",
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
    r"libgl|nova_(?:kernel|platform_core|scene|physics|render|rhi|script|ui|audio|networking|save|asset)|"
    r"godot|webgpu|metal\.framework)\b",
    re.I,
)

REQUIRED_SIZES = (513, 4096, 65536)
REQUIRED_GRAINS = (1, 7, 64, 256)
REQUIRED_WASM_REQS = (0,)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def scan_zero_stl() -> int:
    files = sorted(
        f
        for f in HERE.rglob("*")
        if f.is_file() and f.suffix in {".hpp", ".cpp", ".h", ".cc", ".cxx", ".inl", ".ipp"}
    )
    require(len(files) >= 1, "No C++ files found under tests/job_stress/")
    for path in files:
        code = path.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SYMBOL.search(code)
        require(hit is None, f"Forbidden STL usage in {path}: {hit.group(0) if hit else ''}")
        for header in re.findall(r"^\s*#\s*include\s*<([^>]+)>", code, re.M):
            require(header in ALLOWED_ANGLE_HEADERS, f"Disallowed header <{header}> in {path}")
    print(f"[ADR-0012] zero-STL scan OK ({len(files)} file(s))", flush=True)
    return len(files)


def make_env(out: Path, scratch: ExitStack, writable_cache: bool = False) -> dict:
    env = dict(os.environ)
    env["TEMP"] = str(out)
    env["TMP"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    candidates = []
    if env.get("NOVA_EMSCRIPTEN_BIN", "").strip():
        candidates.append(Path(env["NOVA_EMSCRIPTEN_BIN"].strip()))
    found_empp = shutil.which("em++", path=env.get("PATH", ""))
    if found_empp:
        candidates.append(Path(found_empp).resolve().parent)
    dotnet_packs = Path("C:/Program Files/dotnet/packs")
    if dotnet_packs.is_dir():
        for sdk_dir in sorted(dotnet_packs.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools/emscripten"), reverse=True):
            candidates.append(sdk_dir)
    candidates.append(Path("F:/emsdk/upstream/emscripten"))

    emscripten = next((p for p in candidates if p.is_dir()), Path("F:/emsdk/upstream/emscripten"))
    llvm_bin = emscripten.parent / "bin"
    extra = [str(p) for p in (emscripten, llvm_bin) if p.is_dir()]
    if extra:
        env["PATH"] = os.pathsep.join([*extra, env.get("PATH", "")])

    # Auto-configure dotnet Emscripten SDK pack if EM_CONFIG is unset and dotnet pack was selected.
    if not env.get("EM_CONFIG", "").strip() and "Microsoft.NET.Runtime.Emscripten" in str(emscripten):
        tools_dir = emscripten.parent
        node_path = shutil.which("node", path=env["PATH"]) or "node"
        cache_matches = sorted(
            dotnet_packs.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64/*/tools/emscripten/cache"),
            reverse=True,
        )
        if writable_cache:
            em_cache = out / "em_cache_san"
            # Emscripten builds missing sanitizer libraries using relpath()
            # between the SDK sources and EM_CACHE. Windows needs a common drive.
            if os.name == "nt" and out.drive.lower() != tools_dir.drive.lower():
                root = Path(tempfile.gettempdir())
                if root.drive.lower() != tools_dir.drive.lower():
                    root = Path(os.environ["LOCALAPPDATA"]) / "Temp"
                require(root.drive.lower() == tools_dir.drive.lower(), "Use TEMP on the Emscripten SDK drive")
                em_cache = Path(scratch.enter_context(tempfile.TemporaryDirectory(prefix="nj-", dir=root)))
            if cache_matches and not (em_cache / "sysroot").exists():
                shutil.copytree(cache_matches[0], em_cache, dirs_exist_ok=True)
                sanity_file = em_cache / "sanity.txt"
                if sanity_file.is_file():
                    em_ver = sanity_file.read_text(encoding="utf-8").strip().split("|", 1)[0]
                    sanity_file.write_text(f"{em_ver}|{tools_dir / 'bin'}", encoding="ascii")
            else:
                em_cache.mkdir(parents=True, exist_ok=True)
            cfg_path = out / "emconfig_san.py"
            cfg_path.write_text(
                f"LLVM_ROOT = r'{tools_dir / 'bin'}'\n"
                f"BINARYEN_ROOT = r'{tools_dir}'\n"
                f"NODE_JS = r'{node_path}'\n"
                f"CACHE = r'{em_cache}'\n",
                encoding="ascii",
            )
            env["EM_CONFIG"] = str(cfg_path)
            env["EM_CACHE"] = str(em_cache)
            env.pop("EM_FROZEN_CACHE", None)
        else:
            em_cache = cache_matches[0] if cache_matches else (out / "em_cache")
            if not cache_matches:
                em_cache.mkdir(parents=True, exist_ok=True)
            cfg_path = out / "emconfig_rel.py"
            frozen_line = "FROZEN_CACHE = True\n" if cache_matches else ""
            cfg_path.write_text(
                f"LLVM_ROOT = r'{tools_dir / 'bin'}'\n"
                f"BINARYEN_ROOT = r'{tools_dir}'\n"
                f"NODE_JS = r'{node_path}'\n"
                f"CACHE = r'{em_cache}'\n"
                f"{frozen_line}",
                encoding="ascii",
            )
            env["EM_CONFIG"] = str(cfg_path)
            env["EM_CACHE"] = str(em_cache)
            if cache_matches:
                env["EM_FROZEN_CACHE"] = "1"
        if not env.get("EMSDK_PYTHON", "").strip():
            py_matches = sorted(dotnet_packs.glob("Microsoft.NET.Runtime.Emscripten.*.Python.win-x64/*/tools/python.exe"), reverse=True)
            if py_matches:
                env["EMSDK_PYTHON"] = str(py_matches[0])
    else:
        em_cache_raw = env.get("EM_CACHE", "").strip()
        if writable_cache and (not em_cache_raw or env.get("EM_FROZEN_CACHE", "").strip() == "1"):
            san_ready = False
            if em_cache_raw:
                lib_dir = Path(em_cache_raw) / "sysroot" / "lib" / "wasm32-emscripten"
                san_ready = all(
                    (lib_dir / lib).is_file()
                    for lib in ("libasan_rt.a", "libubsan_rt.a", "libc-asan.a", "libsanitizer_common_rt.a")
                )
            if san_ready:
                env["EM_CACHE"] = str(Path(em_cache_raw))
            else:
                em_cache = out / "em_cache_san"
                if em_cache_raw and Path(em_cache_raw).is_dir() and not (em_cache / "sysroot").exists():
                    shutil.copytree(Path(em_cache_raw), em_cache, dirs_exist_ok=True)
                else:
                    em_cache.mkdir(parents=True, exist_ok=True)
                env["EM_CACHE"] = str(em_cache)
                env.pop("EM_FROZEN_CACHE", None)
        else:
            em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em_cache")
            if not em_cache.exists():
                em_cache.mkdir(parents=True, exist_ok=True)
            env["EM_CACHE"] = str(em_cache)
    return env


def run_cmd(out: Path, env: dict, label: str, *args, timeout: int = 900) -> tuple[str, float]:
    cmd = [str(a) for a in args]
    resolved = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
    cmd[0] = resolved
    if cmd[0].lower().endswith((".cmd", ".bat")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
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
        log.write(f"exit={res.returncode}\n")
        if res.stdout:
            log.write("STDOUT:\n" + res.stdout.rstrip() + "\n")
        if res.stderr:
            log.write("STDERR:\n" + res.stderr.rstrip() + "\n")
        log.write("\n")
    (out / f"{label}.log").write_text(
        (res.stdout or "") + ("\n--- STDERR ---\n" + res.stderr if res.stderr else ""),
        encoding="utf-8",
    )
    if res.returncode != 0:
        raise RuntimeError(
            f"[{label}] failed (exit {res.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-3000:]}\nSTDERR:\n{res.stderr[-3000:]}"
        )
    return res.stdout.replace("\r\n", "\n"), elapsed


def parse_kv(line: str) -> dict:
    out = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def build_target(out: Path, env: dict, name: str, sanitizer: str = "", use_cmake: bool = True) -> Path:
    bdir = out / f"build_{name}"
    bdir.mkdir(parents=True, exist_ok=True)
    if use_cmake:
        cfg_cmd = [
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE,
            "-B",
            bdir,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        ]
        if sanitizer:
            cfg_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
        run_cmd(out, env, f"{name}_configure", *cfg_cmd)
        run_cmd(out, env, f"{name}_build", "cmake", "--build", bdir, "--target", "nova_job_stress",
                "-j", env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "4")

        # Verify direct links: nova_job_stress -> nova_jobs -> nova_foundation.
        links = [ln.strip() for ln in (bdir / "links.txt").read_text(encoding="utf-8").splitlines() if ln.strip()]
        require(links == ["nova_jobs", "nova_foundation"], f"[{name}] unexpected links.txt: {links}")

        # Verify compile flags on our own source.
        compile_db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
        own_entries = [e for e in compile_db if Path(e["file"]).resolve().is_relative_to(HERE)]
        require(len(own_entries) == 1, f"[{name}] expected 1 own TU in compile_commands.json, got {len(own_entries)}")
        flags = set(own_entries[0]["command"].split())
        for req_flag in ("-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions"):
            require(req_flag in flags, f"[{name}] missing compile flag {req_flag}")
        jobs_archive = bdir / "kernel/libnova_jobs.a"
    else:
        opt = "-O1" if sanitizer else "-O2"
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        base_flags = [
            "-std=c++20",
            opt,
            *san_flags,
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-rtti",
            "-fno-exceptions",
            "-ffp-contract=off",
            f"-I{ROOT / 'engine/foundation'}",
            f"-I{ROOT / 'engine/kernel/jobs'}",
        ]
        run_cmd(out, env, f"{name}_cc_graph", "em++", *base_flags, "-DNOVA_SINGLE_THREADED=1", "-c",
                ROOT / "engine/kernel/jobs/graph.cpp", "-o", bdir / "graph.o")
        run_cmd(out, env, f"{name}_cc_jobs", "em++", *base_flags, "-DNOVA_SINGLE_THREADED=1", "-c",
                ROOT / "engine/kernel/jobs/jobs.cpp", "-o", bdir / "jobs.o")
        jobs_archive = bdir / "libnova_jobs.a"
        run_cmd(out, env, f"{name}_ar_jobs", "emar", "rcs", jobs_archive, bdir / "graph.o", bdir / "jobs.o")
        run_cmd(out, env, f"{name}_cc_foundation", "em++", *base_flags, "-c",
                ROOT / "engine/foundation/nova_foundation.cpp", "-o", bdir / "foundation.o")
        run_cmd(out, env, f"{name}_cc_stress", "em++", *base_flags, "-c",
                HERE / "job_stress.cpp", "-o", bdir / "job_stress.o")
        link_flags = [
            opt,
            *san_flags,
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
            f"-Wl,-Map={bdir / 'nova_job_stress.map'}",
        ]
        if not sanitizer:
            link_flags.append("-sSTACK_OVERFLOW_CHECK=2")
        run_cmd(out, env, f"{name}_link", "em++", *link_flags,
                bdir / "job_stress.o", jobs_archive, bdir / "foundation.o",
                "-o", bdir / "nova_job_stress.js")

    # Verify link map has zero forbidden engine/platform/GUI dependencies.
    map_text = (bdir / "nova_job_stress.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(
        hit is None,
        f"[{name}] forbidden dependency in link map: "
        f"{map_text[max(0, hit.start() - 60) : hit.end() + 60] if hit else ''}",
    )

    exe = bdir / "nova_job_stress.js"
    require(exe.is_file(), f"[{name}] missing executable {exe}")

    nm_jobs, _ = run_cmd(out, env, f"{name}_nm_jobs", "llvm-nm", "-C", jobs_archive)
    forbidden_sym = re.compile(
        r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|set|unordered_set|deque|list|function|shared_ptr)<"
        r"|std::(?:__\w+::)?unique_ptr<(?!std::(?:__\w+::)?thread::_State\b)"
    )
    sym_hit = forbidden_sym.search(nm_jobs)
    require(sym_hit is None, f"[{name}] forbidden STL symbol in libnova_jobs.a: {sym_hit.group(0) if sym_hit else ''}")

    script = (
        "const fs=require('fs');"
        "const m=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)));"
    )
    imp_out, _ = run_cmd(out, env, f"{name}_wasm_imports", "node", "-e", script, exe.with_suffix(".wasm"))
    require(not re.search(r"(?:webgl|audio|window|canvas|glfw|sdl)", imp_out, re.I), f"[{name}] bad wasm imports")

    print(f"[BUILD] {name}: OK (mode={'cmake' if use_cmake else 'direct-em++'}, map, symbols, imports clean)", flush=True)
    return bdir


def parse_and_verify_run(name: str, stdout: str, elapsed: float) -> dict:
    lines = [ln.strip() for ln in stdout.splitlines() if ln.strip()]
    require("WAVES_PASS n=65536 req=0 slots=17 leaks=0" in lines, f"[{name}] missing waves req=0")
    require("JOB_STRESS_ALL_PASS leaks=0" in lines, f"[{name}] missing JOB_STRESS_ALL_PASS leaks=0")
    require(any(ln.startswith("SUITE1_PASS ") and "leaks=0" in ln for ln in lines), f"[{name}] missing SUITE1_PASS")
    require(any(ln.startswith("SUITE2_PASS ") and "leaks=0" in ln for ln in lines), f"[{name}] missing SUITE2_PASS")
    require(
        any(ln.startswith("SUITE3_PASS rounds=500 leaks=0") for ln in lines),
        f"[{name}] missing SUITE3_PASS rounds=500 leaks=0",
    )
    require(
        "SUITE4_CE8_PASS count=8 leaks=0" in lines,
        f"[{name}] missing SUITE4_CE8_PASS count=8 leaks=0",
    )
    require(
        "SUITE5_WP02_PASS leaks=0" in lines,
        f"[{name}] missing SUITE5_WP02_PASS leaks=0",
    )

    counterexamples = {}
    for idx in range(1, 9):
        prefix = f"CE{idx}_PASS "
        ce_line = next((ln for ln in lines if ln.startswith(prefix)), None)
        require(ce_line is not None, f"[{name}] missing {prefix.strip()}")
        kv = parse_kv(ce_line)
        require(kv.get("next_ok") == "1", f"[{name}] CE{idx} next_ok != 1: {kv}")
        counterexamples[f"CE{idx}"] = kv

    bench_rows = [parse_kv(ln) for ln in lines if ln.startswith("BENCH_SERIAL_MERGE ")]
    require(len(bench_rows) == 4, f"[{name}] expected 4 BENCH_SERIAL_MERGE rows, got {len(bench_rows)}")
    for row in bench_rows:
        require(row.get("workers") == "0", f"[{name}] expected workers=0 in inline bench: {row}")
        require(row.get("speedup_claimed") == "0", f"[{name}] speedup_claimed must be 0 when workers=0: {row}")
        require(row.get("warm_allocs") == "0", f"[{name}] warm_allocs != 0 on persistent Batch: {row}")

    env_line = next((ln for ln in lines if ln.startswith("JOB_STRESS_ENV ")), None)
    require(env_line is not None, f"[{name}] missing JOB_STRESS_ENV")
    env_info = parse_kv(env_line)

    refs = {}
    for ln in lines:
        if ln.startswith("MATRIX_REF "):
            kv = parse_kv(ln)
            refs[int(kv["n"])] = {"val_hash": kv["val_hash"], "fact_hash": kv["fact_hash"]}
    require(set(refs.keys()) == set(REQUIRED_SIZES), f"[{name}] incomplete MATRIX_REF sizes: {refs.keys()}")

    cells = []
    seen_cells = set()
    for ln in lines:
        if ln.startswith("MATRIX_CELL "):
            kv = parse_kv(ln)
            n = int(kv["n"])
            grain = int(kv["grain"])
            req = int(kv["req"])
            require(kv["val_hash"] == refs[n]["val_hash"], f"[{name}] val_hash mismatch in {ln}")
            require(kv["fact_hash"] == refs[n]["fact_hash"], f"[{name}] fact_hash mismatch in {ln}")
            seen_cells.add((n, grain, req))
            cells.append(kv)

    expected_reqs = REQUIRED_WASM_REQS
    expected_cells = {(n, g, r) for n in REQUIRED_SIZES for g in REQUIRED_GRAINS for r in expected_reqs}
    require(seen_cells == expected_cells, f"[{name}] missing matrix cells: {expected_cells - seen_cells}")

    forced_ooo = [parse_kv(ln) for ln in lines if ln.startswith("FORCED_OOO ")]
    fault_orders = [parse_kv(ln) for ln in lines if ln.startswith("FAULT_ORDER ")]

    stress_rows = {}
    for ln in lines:
        if ln.startswith("STRESS_500 "):
            kv = parse_kv(ln)
            req = int(kv["req"])
            workers = int(kv["workers"])
            require(int(kv["rounds"]) == 500, f"[{name}] expected 500 rounds: {kv}")
            require(kv["claimed"] == kv["returned"], f"[{name}] claimed != returned: {kv}")
            require(kv["allocs"] == kv["frees"] and int(kv["allocs"]) > 0, f"[{name}] alloc/free mismatch: {kv}")
            require(kv["leaks"] == "0", f"[{name}] leaks != 0: {kv}")
            if workers > 0:
                require(int(kv["sleeps"]) > 0, f"[{name}] expected sleeps > 0 for workers={workers}: {kv}")
            if workers >= 2:
                require(int(kv["stolen"]) > 0, f"[{name}] expected stolen > 0 for workers={workers}: {kv}")
            stress_rows[req] = kv
    require(set(stress_rows.keys()) == set(expected_reqs), f"[{name}] missing STRESS_500 reqs: {stress_rows.keys()}")

    dag_xors = {kv["dag_xor"] for kv in stress_rows.values()}
    require(len(dag_xors) == 1, f"[{name}] dag_xor diverged across worker counts: {dag_xors}")

    print(
        f"[RUN] {name}: PASS ({len(cells)} matrix cells, 500-round stress x {len(stress_rows)} configs, "
        f"dag_xor={next(iter(dag_xors))}, leaks=0, {elapsed:.2f}s)",
        flush=True,
    )
    return {
        "env": env_info,
        "elapsed_sec": round(elapsed, 3),
        "matrix_refs": refs,
        "matrix_cell_count": len(cells),
        "matrix_cells": cells,
        "forced_ooo": forced_ooo,
        "fault_orders": fault_orders,
        "stress_500": stress_rows,
        "counterexamples": counterexamples,
        "serial_merge_bench": bench_rows,
        "dag_xor": next(iter(dag_xors)),
    }


def main(scratch: ExitStack) -> None:
    parser = argparse.ArgumentParser(description="NovaEngine M1 Job System stress & determinism verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("Output directory must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    cmd_log = out / "commands.log"
    if cmd_log.exists():
        cmd_log.unlink()

    env_rel = make_env(out, scratch, writable_cache=False)
    env_san = make_env(out, scratch, writable_cache=True)
    scanned = scan_zero_stl()

    use_cmake = bool(
        shutil.which("emcmake", path=env_rel["PATH"])
        and shutil.which("cmake", path=env_rel["PATH"])
        and shutil.which("ninja", path=env_rel["PATH"])
    )
    tools = ("em++", "llvm-nm", "cmake", "ninja", "node", "python") if use_cmake else ("em++", "llvm-nm", "node", "python")
    versions = {}
    for tool in tools:
        ver_out, _ = run_cmd(out, env_rel, f"ver_{tool.replace('+', 'p')}", tool, "--version")
        versions[tool] = ver_out.splitlines()[0].strip() if ver_out else ""

    configs = (
        ("wasm", "", env_rel),
        ("wasm_undefined", "undefined", env_san),
        ("wasm_address", "address", env_san),
    )

    runs = {}
    for name, sanitizer, cfg_env in configs:
        bdir = build_target(out, cfg_env, name, sanitizer=sanitizer, use_cmake=use_cmake)
        exe = bdir / "nova_job_stress.js"
        stdout, elapsed = run_cmd(out, cfg_env, f"run_{name}", "node", exe, timeout=240)
        runs[name] = parse_and_verify_run(name, stdout=stdout, elapsed=elapsed)

    # Cross-configuration determinism check: Emscripten wasm32 Release == UBSan == ASan.
    base_refs = runs["wasm"]["matrix_refs"]
    base_dag_xor = runs["wasm"]["dag_xor"]
    for name in ("wasm_undefined", "wasm_address"):
        require(
            runs[name]["matrix_refs"] == base_refs,
            f"Cross-config MATRIX_REF mismatch between wasm and {name}: {runs[name]['matrix_refs']} vs {base_refs}",
        )
        require(
            runs[name]["dag_xor"] == base_dag_xor,
            f"Cross-config dag_xor mismatch between wasm and {name}: {runs[name]['dag_xor']} vs {base_dag_xor}",
        )
        for ce_key in [f"CE{i}" for i in range(1, 9)]:
            for hash_field in ("out_hash", "val_hash", "fact_hash"):
                if hash_field in runs["wasm"]["counterexamples"][ce_key]:
                    require(
                        runs[name]["counterexamples"][ce_key].get(hash_field)
                        == runs["wasm"]["counterexamples"][ce_key][hash_field],
                        f"Cross-config {ce_key} {hash_field} mismatch between wasm and {name}",
                    )

    canonical_digest = hashlib.sha256(
        json.dumps({"matrix_refs": base_refs, "dag_xor": base_dag_xor}, sort_keys=True).encode("utf-8")
    ).hexdigest()

    summary = {
        "scanned_cpp_files": scanned,
        "build_mode": "cmake" if use_cmake else "direct-em++",
        "versions": versions,
        "em_cache": env_rel["EM_CACHE"],
        "canonical_wasm_sha256": canonical_digest,
        "matrix_refs": base_refs,
        "dag_xor": base_dag_xor,
        "runs": runs,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"ALL PASS: wasm_sha256={canonical_digest} summary={out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    with ExitStack() as scratch:
        main(scratch)
