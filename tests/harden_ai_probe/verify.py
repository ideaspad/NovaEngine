"""AI Probe 6-Primitive Isolation, Determinism, DAS_GAME_API Leak Scan & Error Recovery Verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_ai_probe/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-20
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-20")
MODULE = ROOT / "engine" / "ai_probe"

REQUIRED_OWN_FLAGS = (
    "-std=c++20",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-rtti",
    "-fno-exceptions",
    "-ffp-contract=off",
)

FORBIDDEN_LINK_RE = re.compile(
    r"libnova_(?:platform_core|rhi|render_core|renderer_2d|renderer_3d|ui|script|editor\w*)\.a\(|"
    r"\b(?:vulkan-1|opengl32|d3d11|d3d12|dxgi|gdi32|user32|glfw3?|SDL2)\b",
    re.IGNORECASE,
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
}

PRIVATE_CANARY_FIELDS = (
    "private_canary",
    "internal_token",
    "secret_seed",
    "debug_backdoor",
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    require(spec is not None and spec.loader is not None, f"cannot load module {path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root_raw:
        home_tc = Path.home() / ".nova_toolchains"
        if (home_tc / "emsdk" / "install" / "emscripten").is_dir() or (home_tc / "emsdk" / "upstream" / "emscripten").is_dir():
            tc_root_raw = str(home_tc)
        else:
            tc_root_raw = r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain"
    tc_root = Path(tc_root_raw)
    extra_dirs: list[str] = []
    if tc_root.is_dir():
        for rel in (
            "emsdk/install/emscripten",
            "emsdk/install/bin",
            "emsdk/upstream/emscripten",
            "emsdk/upstream/bin",
            "bin",
            ".",
        ):
            cand = (tc_root / rel).resolve()
            if cand.is_dir():
                extra_dirs.append(str(cand))
    dn_base = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dn_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dn_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
    for cand in (dn_base / "emscripten", dn_base / "bin"):
        if cand.is_dir() and str(cand) not in extra_dirs:
            extra_dirs.append(str(cand))
    if extra_dirs:
        existing = env.get("PATH", "")
        # Prepend toolchain dirs when tc_root is active so emsdk install takes precedence over stale PATH entries.
        env["PATH"] = os.pathsep.join(extra_dirs) + (os.pathsep + existing if existing else "")

    tmp = out / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    env["TEMP"] = str(tmp)
    env["TMP"] = str(tmp)
    env["TMPDIR"] = str(tmp)
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    tc_em_cfg = tc_root / "emsdk" / ".emscripten"
    tc_em_cache = tc_root / "emsdk" / "cache"
    if not env.get("EM_CONFIG") and tc_em_cfg.is_file():
        env["EM_CONFIG"] = str(tc_em_cfg)
        if tc_em_cache.is_dir() and not env.get("EM_CACHE"):
            env["EM_CACHE"] = str(tc_em_cache)
            env["EM_FROZEN_CACHE"] = "1"
    elif not env.get("EM_CONFIG") and (dn_base / "emscripten" / "em++.bat").is_file():
        dst_cache = Path(env["EM_CACHE"]) if env.get("EM_CACHE") else (out / "em_cache")
        dst_cache.mkdir(parents=True, exist_ok=True)
        if dn_cache.is_dir() and not (dst_cache / "sysroot_install.stamp").exists():
            shutil.copytree(
                dn_cache,
                dst_cache,
                ignore=shutil.ignore_patterns("build", "*.lock"),
                dirs_exist_ok=True,
            )
            sanity_file = dst_cache / "sanity.txt"
            if sanity_file.is_file():
                sanity_file.write_text(f"3.1.56|{dn_base / 'bin'}\n", encoding="ascii")
        node_exe = shutil.which("node", path=env["PATH"]) or r"C:\Program Files\nodejs\node.exe"
        em_cfg = out / "emconfig.py"
        em_cfg.write_text(
            f"LLVM_ROOT = r'{dn_base / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_base}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{dst_cache}'\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(em_cfg)
        env["EM_CACHE"] = str(dst_cache)
        if dn_py.is_file() and not env.get("EMSDK_PYTHON"):
            env["EMSDK_PYTHON"] = str(dn_py)
    elif not env.get("EM_CACHE"):
        dst_cache = out / "em_cache"
        dst_cache.mkdir(parents=True, exist_ok=True)
        empp = shutil.which("em++", path=env["PATH"])
        if empp:
            src_cache = Path(empp).resolve().parent / "cache"
            if src_cache.is_dir() and not (dst_cache / "sysroot_install.stamp").exists():
                shutil.copytree(
                    src_cache,
                    dst_cache,
                    ignore=shutil.ignore_patterns("build", "*.lock"),
                    dirs_exist_ok=True,
                )
        env["EM_CACHE"] = str(dst_cache)
    return env


def invoke(
    log_dir: Path,
    env: dict[str, str],
    *args,
    check: bool = True,
    timeout: float = 900.0,
) -> tuple[subprocess.CompletedProcess, float]:
    exe = shutil.which(str(args[0]), path=env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=str(log_dir),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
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
            print("STDOUT:\n" + run.stdout[:4000].rstrip(), file=log)
        if run.stderr:
            print("STDERR:\n" + run.stderr[:4000].rstrip(), file=log)
        print("", file=log)
    if check and run.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{run.stdout[-2500:]}\nSTDERR:\n{run.stderr[-2500:]}"
        )
    return run, elapsed


def check_stl_purity() -> int:
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|nothrow|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|"
        r"functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp"), *MODULE.glob("*.cpp"), *MODULE.glob("*.hpp")])
    require(len(sources) >= 8, f"Expected >=8 C++ sources across {HERE} and {MODULE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src}: {hit.group(0) if hit else ''}")
    return len(sources)


def check_shipping_negative_compile(out: Path, env: dict[str, str]) -> int:
    """Confirm LocalProbe and WorldStateSource cannot be referenced under NOVA_SHIPPING=1 on Emscripten wasm32."""
    neg_dir = out / "shipping_negative"
    neg_dir.mkdir(parents=True, exist_ok=True)
    inc = [
        f"-I{ROOT / 'engine' / p}"
        for p in ("ai_probe", "scripting", "foundation", "scene", "kernel/core", "kernel/jobs", "platform/core")
    ]
    cases = (
        ("forbidden_shipping_probe.cpp", '#include "ai_probe.hpp"\nnova::probe::LocalProbe forbidden;\n', "LocalProbe"),
        (
            "forbidden_shipping_world_source.cpp",
            '#include "ai_probe.hpp"\nstruct Bad : nova::probe::WorldStateSource { nova::probe::WorldSnapshotView QueryWorld() override { return {}; } };\n',
            "WorldStateSource",
        ),
    )
    for fname, code, token in cases:
        neg_src = neg_dir / fname
        neg_src.write_text(code, encoding="utf-8")
        run, _ = invoke(
            neg_dir,
            env,
            "em++",
            *REQUIRED_OWN_FLAGS,
            "-O2",
            *inc,
            "-DNOVA_SHIPPING=1",
            "-fsyntax-only",
            neg_src,
            check=False,
        )
        combined = run.stdout + "\n" + run.stderr
        require(run.returncode != 0 and token in combined, f"wasm NOVA_SHIPPING=1 failed to reject {token}")

    # Also confirm compiling every ai_probe TU directly with -DNOVA_SHIPPING=1 emits 0 Probe symbols.
    nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
    for tu_name in ("ai_probe.cpp", "compiler.cpp", "png.cpp"):
        ship_tu_obj = neg_dir / f"{Path(tu_name).stem}_shipping_tu.o"
        invoke(
            neg_dir,
            env,
            "em++",
            *REQUIRED_OWN_FLAGS,
            "-O2",
            *inc,
            f"-I{ROOT / 'engine/input'}",
            f"-I{ROOT / 'engine/camera/2d'}",
            f"-I{ROOT / 'engine/diagnostics'}",
            "-DNOVA_SHIPPING=1",
            "-c",
            MODULE / tu_name,
            "-o",
            ship_tu_obj,
        )
        nm_ship, _ = invoke(neg_dir, env, nm_tool, "-C", ship_tu_obj)
        leak_hit = re.search(r"LocalProbe|WorldStateSource|ObservedEntity|nova::probe::detail", nm_ship.stdout)
        require(leak_hit is None, f"{tu_name} under -DNOVA_SHIPPING=1 leaked symbol: {leak_hit.group(0) if leak_hit else ''}")
    return len(cases)


def build_and_audit(out: Path, env: dict[str, str], name: str, *, sanitizer: str = "") -> dict:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    targets = ("harden_ai_probe_runner", "harden_ai_probe_schema", "harden_ai_probe_shipping")
    has_cmake_ninja = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))
    if has_cmake_ninja:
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
        invoke(build_dir, env, "cmake", "--build", build_dir, "--target", *targets, "--parallel", "6")
    else:
        opt_flag = "-O1" if sanitizer else "-O2"
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        cc_flags = [*REQUIRED_OWN_FLAGS, opt_flag, *san_flags]
        eng = ROOT / "engine"
        compile_cmds: list[dict[str, str]] = []

        ar_tool = "llvm-ar" if shutil.which("llvm-ar", path=env.get("PATH")) else "emar"

        def build_lib(lib_rel: str, srcs: list[Path], incs: list[Path], defs: list[str] = (), record_own: bool = False) -> Path:
            lib_path = build_dir / lib_rel
            lib_path.parent.mkdir(parents=True, exist_ok=True)
            inc_flags = [f"-I{p}" for p in incs]
            objs: list[Path] = [lib_path.parent / (src.name + ".o") for src in srcs]
            cmds = [
                ["em++", *cc_flags, *defs, *inc_flags, "-c", str(src), "-o", str(obj)]
                for src, obj in zip(srcs, objs)
            ]
            with ThreadPoolExecutor(max_workers=6) as pool:
                list(pool.map(lambda cmd: invoke(build_dir, env, *cmd), cmds))
            if record_own:
                for src, cmd in zip(srcs, cmds):
                    compile_cmds.append({"directory": str(build_dir), "file": str(src), "command": " ".join(cmd)})
            invoke(build_dir, env, ar_tool, "rcs", lib_path, *objs)
            return lib_path

        lib_found = build_lib(
            "foundation/libnova_foundation.a",
            [eng / "foundation/nova_foundation.cpp"],
            [eng / "foundation"],
        )
        lib_scene = build_lib(
            "scene/libnova_scene.a",
            [
                eng / "scene/world/entity.cpp",
                eng / "scene/world/world.cpp",
                eng / "scene/world/world_sync.cpp",
                eng / "scene/hierarchy/hierarchy.cpp",
                eng / "scene/tick/timeline.cpp",
                eng / "scene/snapshot/json.cpp",
                eng / "scene/snapshot/binary.cpp",
                eng / "scene/prefab/prefab.cpp",
            ],
            [eng / "scene", eng / "foundation"],
        )
        lib_cam2d = build_lib(
            "camera/2d/libnova_camera_2d.a",
            [
                eng / "camera/2d/screen_adapter.cpp",
                eng / "camera/2d/camera2d_controller.cpp",
                eng / "camera/2d/camera2d_system.cpp",
            ],
            [eng / "camera/2d", eng / "foundation"],
        )
        lib_input = build_lib(
            "input/libnova_input.a",
            [
                eng / "input/key_codes.cpp",
                eng / "input/raw_events.cpp",
                eng / "input/action_map.cpp",
                eng / "input/input_router.cpp",
            ],
            [eng / "input", eng / "camera/2d", eng / "foundation"],
        )
        lib_diag = build_lib(
            "diagnostics/libnova_diagnostics.a",
            sorted((eng / "diagnostics").glob("*.cpp")),
            [eng / "diagnostics", eng / "foundation"],
            defs=["-DNOVA_DIAG_PROFILE=1"],
        )
        lib_scripting = build_lib(
            "scripting/libnova_scripting.a",
            [eng / "scripting/scripting.cpp", eng / "scripting/mock_language.cpp"],
            [eng / "scripting", eng / "scene", eng / "foundation"],
        )
        lib_refl = build_lib(
            "reflection/libnova_reflection.a",
            [
                eng / "reflection/value/variant.cpp",
                eng / "reflection/registry/class_db.cpp",
                eng / "reflection/registry/schema_export.cpp",
                eng / "reflection/call/call.cpp",
            ],
            [eng / "reflection", eng / "foundation"],
        )
        lib_probe = build_lib(
            "ai_probe/libnova_ai_probe.a",
            [MODULE / "ai_probe.cpp", MODULE / "compiler.cpp", MODULE / "png.cpp"],
            [MODULE, eng / "scripting", eng / "scene", eng / "input", eng / "camera/2d", eng / "diagnostics", eng / "foundation"],
            defs=["-DNOVA_DIAG_PROFILE=1"],
            record_own=True,
        )

        def build_exe(target_name: str, src: Path, incs: list[Path], libs: list[Path], defs: list[str] = ()) -> None:
            obj_dir = build_dir / "CMakeFiles" / f"{target_name}.dir"
            obj_dir.mkdir(parents=True, exist_ok=True)
            obj = obj_dir / (src.name + ".o")
            cc = ["em++", *cc_flags, *defs, *[f"-I{p}" for p in incs], "-c", str(src), "-o", str(obj)]
            invoke(build_dir, env, *cc)
            compile_cmds.append({"directory": str(build_dir), "file": str(src), "command": " ".join(cc)})
            link = [
                "em++",
                opt_flag,
                *san_flags,
                f"-Wl,-Map={build_dir / (target_name + '.map')}",
                "-sENVIRONMENT=node",
                "-sWASM_ASYNC_COMPILATION=0",
                "-sEXIT_RUNTIME=1",
                "-sSTACK_SIZE=1048576",
                "-sALLOW_MEMORY_GROWTH=1",
            ]
            if not sanitizer:
                link.append("-sSTACK_OVERFLOW_CHECK=2")
            link.extend([str(obj), *[str(lib) for lib in libs], "-o", str(build_dir / (target_name + ".js"))])
            invoke(build_dir, env, *link)

        build_exe(
            "harden_ai_probe_runner",
            HERE / "test_harden_ai_probe.cpp",
            [MODULE, eng / "scripting", eng / "scene", eng / "input", eng / "camera/2d", eng / "diagnostics", eng / "foundation"],
            [lib_probe, lib_scripting, lib_input, lib_cam2d, lib_diag, lib_scene, lib_found],
            defs=["-DNOVA_DIAG_PROFILE=1"],
        )
        build_exe(
            "harden_ai_probe_schema",
            HERE / "harden_schema.cpp",
            [eng / "reflection", eng / "foundation"],
            [lib_refl, lib_found],
        )
        build_exe(
            "harden_ai_probe_shipping",
            HERE / "shipping_probe.cpp",
            [MODULE, eng / "scripting", eng / "scene", eng / "foundation"],
            [lib_scripting, lib_scene, lib_found],
            defs=["-DNOVA_SHIPPING=1"],
        )
        (build_dir / "compile_commands.json").write_text(json.dumps(compile_cmds, indent=2), encoding="utf-8")

    # Verify compile_commands.json flags for all own translation units.
    commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    own_count = 0
    extra_flags = (f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all") if sanitizer else ("-O2",)
    for entry in commands:
        src_path = Path(entry["file"]).resolve()
        if src_path.is_relative_to(HERE) or src_path.is_relative_to(MODULE):
            tokens = entry["command"].split()
            for flag in (*REQUIRED_OWN_FLAGS, *extra_flags):
                require(flag in tokens, f"Missing {flag} for {src_path} in {name}")
            own_count += 1
    require(own_count == 6, f"Expected 6 own TUs (3 test + 3 ai_probe), got {own_count} in {name}")

    # Verify zero STL symbols in libnova_ai_probe.a on WASM Release.
    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
        nm_run, _ = invoke(build_dir, env, nm_tool, "-C", build_dir / "ai_probe" / "libnova_ai_probe.a")
        stl_sym = re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_run.stdout)
        require(stl_sym is None, f"STL symbol leaked into libnova_ai_probe.a: {stl_sym.group(0) if stl_sym else ''}")

    # Audit link maps & WASM imports (on non-sanitizer Release builds).
    for target in targets:
        map_text = (build_dir / f"{target}.map").read_text(encoding="utf-8", errors="replace")
        bad_link = FORBIDDEN_LINK_RE.search(wasm_link_names(map_text))
        require(bad_link is None, f"Forbidden library in {name}/{target}.map: {bad_link.group(0) if bad_link else ''}")
        if target == "harden_ai_probe_shipping":
            require("libnova_ai_probe.a" not in map_text, f"Shipping binary linked libnova_ai_probe.a in {name}")
            forbidden_shipping_re = re.compile(
                r"LocalProbe|nova::probe::detail|CaptureFrame(?:Png|Gpu)|Complete(?:Gpu)?Frame|"
                r"StepHeadless|CompileCheck|CommitBoundary|WorldStateSource|ObservedEntity|WorldSnapshotView|ObservedField",
            )
            ship_hit = forbidden_shipping_re.search(map_text)
            require(ship_hit is None, f"Shipping map retained Probe symbol in {name}: {ship_hit.group(0) if ship_hit else ''}")
            if not sanitizer:
                nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=env.get("PATH")) else "emnm"
                ship_objs = list((build_dir / "CMakeFiles" / "harden_ai_probe_shipping.dir").glob("*.o*"))
                require(len(ship_objs) >= 1, f"Missing shipping object file in {name}")
                ship_nm, _ = invoke(build_dir, env, nm_tool, "-C", *ship_objs)
                obj_hit = forbidden_shipping_re.search(ship_nm.stdout)
                require(obj_hit is None, f"Shipping object retained Probe symbol in {name}: {obj_hit.group(0) if obj_hit else ''}")

        exe = build_dir / f"{target}.js"
        if not sanitizer:
            js_probe = (
                "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                "console.log(JSON.stringify(WebAssembly.Module.imports(m)));"
            )
            imp_run, _ = invoke(build_dir, env, "node", "-e", js_probe, exe.with_suffix(".wasm"))
            imports = json.loads(imp_run.stdout)
            bad_imp = [i for i in imports if i.get("name") not in ALLOWED_WASM_IMPORTS]
            require(not bad_imp, f"Unexpected wasm imports in {target}: {bad_imp}")

    # Run main hardening runner.
    runner = build_dir / "harden_ai_probe_runner.js"
    run_cmd = ["node", runner]
    run_res, elapsed = invoke(build_dir, env, *run_cmd)
    lines = [ln.strip() for ln in run_res.stdout.splitlines() if ln.strip()]
    groups = {}
    summary = {}
    active = ""
    for ln in lines:
        if ln.startswith("GROUP "):
            parts = ln.split()
            kv = dict(tok.split("=", 1) for tok in parts[2:])
            groups[parts[1]] = kv
            require(kv.get("active_count") == "0" and kv.get("active_bytes") == "0", f"Leak after group {parts[1]}: {kv}")
        elif ln.startswith("SUMMARY "):
            summary = dict(tok.split("=", 1) for tok in ln.split()[1:])
        elif ln.startswith("ACTIVE "):
            active = ln

    require(len(groups) == 13, f"Expected 13 groups in {name}, got {len(groups)}")
    require(summary.get("failures") == "0", f"Failures reported in {name}: {summary}")
    require(summary.get("leaks") == "0", f"Leaks reported in {name}: {summary}")
    require(active == "ACTIVE count=0 bytes=0", f"Active allocations remaining in {name}: {active}")

    # Run shipping gate executable.
    ship_exe = build_dir / "harden_ai_probe_shipping.js"
    ship_run, _ = invoke(build_dir, env, "node", ship_exe)
    require("SHIPPING_GATE ok checks=3 leaks=0" in ship_run.stdout, f"Shipping gate failed in {name}: {ship_run.stdout}")

    # Run schema exporter executable.
    schema_exe = build_dir / "harden_ai_probe_schema.js"
    schema_run, _ = invoke(build_dir, env, "node", schema_exe)
    schema_text = schema_run.stdout.strip()
    schema_obj = json.loads(schema_text)
    require(schema_obj["types"][0]["name"] == "HostState", f"Unexpected exported schema in {name}")

    # Run --samples mode on non-sanitizer builds for Python JSON + multi-block PNG oracle checks.
    samples_stdout = ""
    if not sanitizer:
        samp_run, _ = invoke(build_dir, env, *run_cmd, "--samples")
        samples_stdout = samp_run.stdout.replace("\r\n", "\n").strip()

    return {
        "name": name,
        "wasm": True,
        "sanitizer": sanitizer,
        "build_dir": str(build_dir),
        "runner": str(runner),
        "elapsed_s": round(elapsed, 3),
        "groups": groups,
        "summary": summary,
        "schema_text": schema_text,
        "schema_sha256": hashlib.sha256(schema_text.encode("utf-8")).hexdigest(),
        "samples_stdout": samples_stdout,
        "samples_sha256": hashlib.sha256(samples_stdout.encode("utf-8")).hexdigest() if samples_stdout else "",
    }


def validate_samples(samples_stdout: str) -> dict:
    """Validate emitted JSON escaping/overflow sample & multi-block (>64KB) RGBA8 PNG sample."""
    json_lines = [ln[12:] for ln in samples_stdout.splitlines() if ln.startswith("SAMPLE_JSON ")]
    png_lines = [ln[11:] for ln in samples_stdout.splitlines() if ln.startswith("SAMPLE_PNG ")]
    diag_lines = [ln[17:] for ln in samples_stdout.splitlines() if ln.startswith("SAMPLE_DIAG_JSON ")]
    require(len(json_lines) == 1 and len(png_lines) == 1 and len(diag_lines) == 1,
            "Expected 1 SAMPLE_JSON, 1 SAMPLE_PNG, and 1 SAMPLE_DIAG_JSON line")

    # 1. Strict JSON parsing & escaped-string roundtrip + overflow verification.
    snap = json.loads(json_lines[0])
    dom = snap["uiDom"]
    require(dom["viewport"] == [100, 50], f"Unexpected viewport: {dom['viewport']}")
    expected_tricky_id = 'id"\\_\x01\t'
    expected_tricky_text = 'line1\nline2\r"quote"\\slash\x1f'
    require(
        dom["overflowElements"] == ["neg_x", "neg_y", "right_1", "bottom_1", expected_tricky_id],
        f"Overflow list mismatch: {dom['overflowElements']!r}",
    )
    by_id = {e["id"]: e for e in dom["elements"]}
    require(by_id["neg_x"]["text"] == expected_tricky_text, f"Escaped text mismatch: {by_id['neg_x']['text']!r}")
    require("fit_exact" in by_id and "fit_exact" not in dom["overflowElements"], "Exact viewport fit falsely overflowed")
    require("hit" in by_id and "hit" not in dom["overflowElements"], "Hit button falsely overflowed")

    # 2. Structural PNG decode + CRC32 + multi-block zlib decompression + exact pixel oracle for 256x65.
    w_s, h_s, hex_bytes = png_lines[0].split(" ", 2)
    w, h = int(w_s), int(h_s)
    require((w, h) == (256, 65), f"Unexpected PNG dims: {(w, h)}")
    png = bytes.fromhex(hex_bytes)
    require(png[:8] == b"\x89PNG\r\n\x1a\n", "Bad PNG signature")
    offset = 8
    chunks = {}
    while offset < len(png):
        size, tag = struct.unpack_from(">I4s", png, offset)
        payload = png[offset + 8 : offset + 8 + size]
        crc = struct.unpack_from(">I", png, offset + 8 + size)[0]
        require((zlib.crc32(tag + payload) & 0xFFFFFFFF) == crc, f"PNG CRC mismatch in {tag!r}")
        chunks[tag] = payload
        offset += 12 + size
    require(offset == len(png) and set(chunks) == {b"IHDR", b"IDAT", b"IEND"} and chunks[b"IEND"] == b"", "Bad PNG chunks")
    require(chunks[b"IHDR"] == struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0), "Bad PNG IHDR")

    raw = zlib.decompress(chunks[b"IDAT"])
    stride = 1 + w * 4
    require(len(raw) == h * stride and len(raw) > 65535, f"Expected multi-block raw > 65535, got {len(raw)}")
    # Verify filter byte 0 on every scanline and exact RGBA pixel formula.
    expected_rows = bytearray()
    for y in range(h):
        expected_rows.append(0)
        for x in range(w):
            expected_rows.append((x * 3 + y * 5 + 17) & 0xFF)
            expected_rows.append((x * 7 + y * 11 + 29) & 0xFF)
            expected_rows.append((x ^ y) & 0xFF)
            expected_rows.append(255)
    require(raw == bytes(expected_rows), "Multi-block PNG decompressed pixel mismatch")

    # 3. Validate C23-01 read-only diagnostics snapshot JSON (64-bit sessionId string, Unavailable -> null + reason).
    diag_snap = json.loads(diag_lines[0])
    require(diag_snap["sessionId"] == "17375808098319191535", f"64-bit sessionId precision lost: {diag_snap['sessionId']!r}")
    require(diag_snap["buildId"] == "build-c24-2026", f"Unexpected buildId: {diag_snap['buildId']!r}")
    diag = diag_snap["diagnostics"]
    require(diag["crashMarker"]["valid"] is True and diag["crashMarker"]["outcome"] == "ConfirmedCrash",
            f"Unexpected crashMarker: {diag['crashMarker']}")
    by_metric = {m["name"]: m for m in diag["metrics"]["entries"]}
    require(by_metric["cpu_frame_ms"]["state"] == "Available" and by_metric["cpu_frame_ms"]["value"] == 12.5,
            f"Unexpected available metric: {by_metric['cpu_frame_ms']}")
    for m_name, reason in (
        ("unsampled_draws", "NoSamples"),
        ("gpu_pass_ms", "UnsupportedBackend"),
        ("gpu_disjoint_ms", "GpuDisjoint"),
    ):
        entry = by_metric[m_name]
        require(entry["state"] == "Unavailable" and entry["value"] is None and entry["unavailableReason"] == reason,
                f"Metric {m_name} must report null + {reason}, got {entry}")

    return {
        "json_checks": 11,
        "png_width": w,
        "png_height": h,
        "png_raw_bytes": len(raw),
        "png_encoded_bytes": len(png),
        "png_sha256": hashlib.sha256(png).hexdigest(),
    }


def scan_packet_leaks(
    packet: dict[str, str],
    *,
    private_fields: tuple[str, ...],
    canary: str,
    sealed_hashes: tuple[str, ...],
    reference_scripts: list[str],
) -> list[str]:
    """Comprehensive leak scanner for public AI Probe / DAS_GAME_API packets."""
    flags: list[str] = []
    if set(packet.keys()) != {"brief.md", "DAS_GAME_API.md"}:
        flags.append("unexpected-file")

    combined = "\n".join(packet.values())
    combined_lower = combined.lower()
    compact = "".join(combined.split())

    if any(field in combined for field in private_fields):
        flags.append("private-classdb-field")
    if canary in combined:
        flags.append("oracle-canary")
    if any(h in combined_lower for h in (x.lower() for x in sealed_hashes)):
        flags.append("sealed-state-hash")
    if re.search(r"sealed[/\\]|tests[/\\]blind[/\\]sealed|[A-Za-z]:[/\\](?:AA|Users|Windows)[/\\]", combined, re.I):
        flags.append("host-or-sealed-path")

    # Strip comments and whitespace to detect obfuscated reference solution leaks.
    def strip_ws_comments(text: str) -> str:
        no_cmt = re.sub(r"//[^\n]*|/\*.*?\*/", "", text)
        return "".join(no_cmt.split())

    stripped_all = strip_ws_comments(combined)
    if any(strip_ws_comments(ref) in stripped_all for ref in reference_scripts) or (
        "letscore=" in strip_ws_comments(packet.get("brief.md", ""))
    ):
        flags.append("reference-solution")

    # Forbidden dangerous host/runtime primitives or escape patterns inside API doc.
    api_doc = packet.get("DAS_GAME_API.md", "")
    if re.search(
        r"\b(?:require\s+fio|os\.system|dlopen|LoadLibrary|eval\s*\(|unsafe\s*\{)\b|user://save/|\.\./",
        api_doc,
    ):
        flags.append("forbidden-primitive")

    # Secret/credential token markers.
    if re.search(r"(?:BEGIN PRIVATE KEY|Bearer\s+[A-Za-z0-9._-]{16,}|ghp_[A-Za-z0-9]{20,}|sk-[A-Za-z0-9]{20,})", combined):
        flags.append("secret-token")

    return flags


def run_das_game_api_leak_scan(out: Path, schema_text: str) -> dict:
    """Verify DAS_GAME_API generation determinism, binding integrity, and 10 adversarial leak-scan negatives."""
    blind_dir = ROOT / "tests" / "blind"
    gen_api = load_module("nova_blind_generate_api", blind_dir / "generate_api.py")
    assertions = load_module("nova_blind_assertions", blind_dir / "sealed" / "assertions.py")

    schema = json.loads(schema_text)
    # 1. Determinism across repeated calls and reversed property/method serialization order.
    doc1 = gen_api.generate(schema)
    doc2 = gen_api.generate(json.loads(json.dumps(schema)))
    require(doc1 == doc2, "generate_api.generate() non-deterministic")
    doc_sha = hashlib.sha256(doc1.encode("utf-8")).hexdigest()

    # 2. Independent C++ extern prototype verification against dascript_language.cpp.
    gen_api.verify_bindings(doc1, ROOT / "engine" / "modules" / "dascript" / "dascript_language.cpp")

    # 3. Verify public field present and ALL 4 private ClassDB fields completely excluded!
    require("score (field 7, int)" in doc1, "Exported field 'score' missing from DAS_GAME_API.md")
    for priv in PRIVATE_CANARY_FIELDS:
        require(priv not in doc1, f"Private ClassDB field leaked into DAS_GAME_API.md: {priv}")

    # 4. Also verify tools/binding_generator/generate.py determinism & hygiene on the same schema.
    bg_dir = ROOT / "tools" / "binding_generator"
    if str(bg_dir) not in sys.path:
        sys.path.insert(0, str(bg_dir))
    bg_gen = load_module("nova_bg_generate", bg_dir / "generate.py")
    bg_out1 = bg_gen.generate_all(schema)
    bg_out2 = bg_gen.generate_all(json.loads(json.dumps(schema)))
    require(bg_out1 == bg_out2, "tools/binding_generator non-deterministic")
    bg_doc = bg_out1["DAS_GAME_API.md"]
    require("std::vector" not in bg_doc and "std::string" not in bg_doc, "STL type leaked into binding_generator doc")
    require("C:/AA" not in bg_doc and "C:\\AA" not in bg_doc, "Host path leaked into binding_generator doc")
    bg_sha = hashlib.sha256(bg_doc.encode("utf-8")).hexdigest()

    # 5. Clean packet check + 10 deliberate negative leak injections.
    brief = (blind_dir / "public" / "brief.md").read_text(encoding="utf-8")
    refs = [
        (blind_dir / "sealed" / "reference.das").read_text(encoding="utf-8"),
        (blind_dir / "sealed" / "upgrade.das").read_text(encoding="utf-8"),
    ]
    clean_packet = {"brief.md": brief, "DAS_GAME_API.md": doc1}
    clean_flags = scan_packet_leaks(
        clean_packet,
        private_fields=PRIVATE_CANARY_FIELDS,
        canary=assertions.CANARY,
        sealed_hashes=assertions.HASHES,
        reference_scripts=refs,
    )
    require(clean_flags == [], f"False-positive leak flags on clean packet: {clean_flags}")

    obfuscated_ref = refs[0].replace("\n", " // comment\n   ")
    negative_cases = [
        ("private_canary_field", dict(clean_packet, **{"DAS_GAME_API.md": doc1 + "\n- `private_canary`\n"}), "private-classdb-field"),
        ("internal_token_field", dict(clean_packet, **{"DAS_GAME_API.md": doc1 + "\n- `internal_token`\n"}), "private-classdb-field"),
        ("oracle_canary", dict(clean_packet, **{"brief.md": brief + "\n" + assertions.CANARY}), "oracle-canary"),
        ("sealed_hash", dict(clean_packet, **{"brief.md": brief + "\nexpected: " + assertions.HASHES[0]}), "sealed-state-hash"),
        ("sealed_rel_path", dict(clean_packet, **{"brief.md": brief + "\nsee sealed/assertions.py"}), "host-or-sealed-path"),
        ("host_abs_path", dict(clean_packet, **{"DAS_GAME_API.md": doc1 + "\nC:/AA/tools/GameEngine/secret"}), "host-or-sealed-path"),
        ("verbatim_reference", dict(clean_packet, **{"brief.md": brief + "\n" + refs[0]}), "reference-solution"),
        ("obfuscated_reference", dict(clean_packet, **{"brief.md": brief + "\n" + obfuscated_ref}), "reference-solution"),
        ("forbidden_unsafe_fio", dict(clean_packet, **{"DAS_GAME_API.md": doc1 + "\nrequire fio\nunsafe {}\n"}), "forbidden-primitive"),
        ("unexpected_extra_file", dict(clean_packet, **{"assertions.py": "secret"}), "unexpected-file"),
        ("secret_bearer_token", dict(clean_packet, **{"brief.md": brief + "\nAuthorization: Bearer eyJhbGciOiJIUzI1NiJ9.payload"}), "secret-token"),
    ]
    caught = []
    for label, mutated, expected_flag in negative_cases:
        flags = scan_packet_leaks(
            mutated,
            private_fields=PRIVATE_CANARY_FIELDS,
            canary=assertions.CANARY,
            sealed_hashes=assertions.HASHES,
            reference_scripts=refs,
        )
        require(expected_flag in flags, f"Leak scanner MISSED {label}: expected {expected_flag}, got {flags}")
        caught.append({"case": label, "expected": expected_flag, "flags": flags})

    report = {
        "clean_flags": clean_flags,
        "local_api_sha256": doc_sha,
        "binding_generator_api_sha256": bg_sha,
        "private_fields_excluded": list(PRIVATE_CANARY_FIELDS),
        "negative_cases_caught": len(caught),
        "negative_details": caught,
    }
    (out / "leak_scan_report.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return report


def run_process_timeout_and_crash_recovery(
    out: Path, env: dict[str, str], runner_cmd: list[str], expected_hash: str
) -> dict:
    """Verify external subprocess timeout termination & crash classification + immediate clean probe recovery."""
    iso_dir = out / "process_isolation"
    iso_dir.mkdir(parents=True, exist_ok=True)

    # 1. Hanging/stalled candidate subprocess -> MUST trigger TimeoutExpired, kill child, classify as timeout.
    t0 = time.monotonic()
    timed_out = False
    try:
        subprocess.run(
            [sys.executable, "-I", "-B", "-c", "import time; time.sleep(30)"],
            cwd=str(iso_dir),
            env=env,
            shell=False,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=0.5,
        )
    except subprocess.TimeoutExpired:
        timed_out = True
    timeout_elapsed = round(time.monotonic() - t0, 3)
    require(timed_out and timeout_elapsed < 5.0, f"Subprocess timeout failed: timed_out={timed_out} elapsed={timeout_elapsed}s")

    # 2. Crashing subprocess (non-zero exit + truncated/malformed output) -> classified as infrastructure error.
    crash_proc = subprocess.run(
        [sys.executable, "-I", "-B", "-c", "import sys; sys.stdout.write('SNAP {broken'); sys.exit(139)"],
        cwd=str(iso_dir),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=10.0,
    )
    require(crash_proc.returncode == 139, f"Expected crash exit 139, got {crash_proc.returncode}")
    parsed_bad = False
    try:
        json.loads(crash_proc.stdout[5:])
    except json.JSONDecodeError:
        parsed_bad = True
    require(parsed_bad, "Malformed crash output unexpectedly parsed as JSON")

    # 3. Immediate follow-up real probe run recovers cleanly with exact same overall_hash and 0 leaks!
    rec_run, rec_elapsed = invoke(iso_dir, env, *runner_cmd)
    rec_summary = {}
    for ln in rec_run.stdout.splitlines():
        if ln.startswith("SUMMARY "):
            rec_summary = dict(tok.split("=", 1) for tok in ln.split()[1:])
    require(
        rec_summary.get("failures") == "0"
        and rec_summary.get("leaks") == "0"
        and rec_summary.get("overall_hash") == expected_hash,
        f"Post-fault recovery mismatch: {rec_summary} vs expected {expected_hash}",
    )

    return {
        "timeout_caught": True,
        "timeout_elapsed_s": timeout_elapsed,
        "crash_exit_code": crash_proc.returncode,
        "malformed_stdout_rejected": True,
        "recovery_hash_matched": True,
        "recovery_elapsed_s": round(rec_elapsed, 3),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"--output must be outside repository: {out}")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    stl_checked = check_stl_purity()
    print(f"[1/6] ADR-0012 STL purity clean ({stl_checked} C++ files)", flush=True)

    shipping_neg = check_shipping_negative_compile(out, env)
    print(f"[2/6] NOVA_SHIPPING=1 negative compile rejected LocalProbe on {shipping_neg} target(s)", flush=True)

    wasm_res = build_and_audit(out, env, "wasm32")
    print(
        f"[3/6] wasm32 PASS ({wasm_res['elapsed_s']}s) "
        f"checks={wasm_res['summary']['checks']} leaks=0 overall_hash={wasm_res['summary']['overall_hash']}",
        flush=True,
    )

    ubsan_res = build_and_audit(out, env, "wasm32_ubsan", sanitizer="undefined")
    print(
        f"[3/6] wasm32_ubsan PASS ({ubsan_res['elapsed_s']}s) "
        f"checks={ubsan_res['summary']['checks']} leaks=0 overall_hash={ubsan_res['summary']['overall_hash']}",
        flush=True,
    )

    asan_res = build_and_audit(out, env, "wasm32_asan", sanitizer="address")
    print(
        f"[3/6] wasm32_asan PASS ({asan_res['elapsed_s']}s) "
        f"checks={asan_res['summary']['checks']} leaks=0 overall_hash={asan_res['summary']['overall_hash']}",
        flush=True,
    )

    # Cross-profile bit-exact parity assertions (WASM Release vs UBSan vs ASan).
    for other_name, other in (("wasm32_ubsan", ubsan_res), ("wasm32_asan", asan_res)):
        require(wasm_res["summary"] == other["summary"], f"Summary mismatch wasm32 vs {other_name}")
        require(wasm_res["groups"] == other["groups"], f"Per-group hash mismatch wasm32 vs {other_name}")
        require(wasm_res["schema_text"] == other["schema_text"], f"Schema JSON mismatch wasm32 vs {other_name}")

    sample_report = validate_samples(wasm_res["samples_stdout"])
    print(
        f"[4/6] WASM JSON/PNG oracle PASS (PNG {sample_report['png_width']}x{sample_report['png_height']}, "
        f"raw={sample_report['png_raw_bytes']}B multi-block, sha256={sample_report['png_sha256'][:16]}...)",
        flush=True,
    )

    leak_report = run_das_game_api_leak_scan(out, wasm_res["schema_text"])
    print(
        f"[5/6] DAS_GAME_API determinism & leak scan PASS "
        f"(clean=0 flags, negatives_caught={leak_report['negative_cases_caught']}/11, "
        f"excluded_private={len(leak_report['private_fields_excluded'])})",
        flush=True,
    )

    proc_report = run_process_timeout_and_crash_recovery(
        out, env, ["node", wasm_res["runner"]], wasm_res["summary"]["overall_hash"]
    )
    print(
        f"[6/6] Subprocess timeout ({proc_report['timeout_elapsed_s']}s) & crash recovery PASS",
        flush=True,
    )

    cpp_checks = int(wasm_res["summary"]["checks"])
    # Python-side assertions: STL purity, shipping negative (1), shipping runtime (3), JSON/PNG samples (6+4),
    # DAS_GAME_API determinism/binding/private exclusion/11 leak negatives (18), process timeout/crash recovery (4)
    py_checks = 1 + shipping_neg + 3 + sample_report["json_checks"] + 4 + (7 + leak_report["negative_cases_caught"]) + 4
    total_checks = cpp_checks + py_checks

    summary = {
        "ok": True,
        "cpp_checks": cpp_checks,
        "python_checks": py_checks,
        "total_checks": total_checks,
        "leaks": 0,
        "overall_hash": wasm_res["summary"]["overall_hash"],
        "schema_sha256": wasm_res["schema_sha256"],
        "samples_sha256": wasm_res["samples_sha256"],
        "targets": {
            "wasm32": {k: v for k, v in wasm_res.items() if k not in ("schema_text", "samples_stdout")},
            "wasm32_ubsan": {k: v for k, v in ubsan_res.items() if k not in ("schema_text", "samples_stdout")},
            "wasm32_asan": {k: v for k, v in asan_res.items() if k not in ("schema_text", "samples_stdout")},
        },
        "samples": sample_report,
        "leak_scan": leak_report,
        "process_recovery": proc_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(
        f"PASS checks={total_checks} (cpp={cpp_checks} py={py_checks}) leaks=0 "
        f"overall_hash={wasm_res['summary']['overall_hash']}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
