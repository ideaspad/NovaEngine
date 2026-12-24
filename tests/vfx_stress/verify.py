"""Emscripten wasm32 VFX high-throughput & boundary stress verifier."""
import sys

sys.dont_write_bytecode = True

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
import threading

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-vfx-stress"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off".split()
WASM_LINK_FLAGS = [
    "-O2",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sSTACK_OVERFLOW_CHECK=2",
    "-sEXIT_RUNTIME=1",
    "-sSTACK_SIZE=1048576",
    "-sINITIAL_MEMORY=33554432",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sABORTING_MALLOC=0",
    "--profiling-funcs",
]
STL_SYMBOLS = r"\bstd::(?:__\w+::)?(?:vector|basic_string\w*|map|set|unordered_\w+|function|shared_ptr|unique_ptr|array|span|tuple|list)<"
FORBIDDEN_STL_SRC = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+)\b)|"
    r"#\s*include\s*[<\"](?:vector|map|unordered_map|unordered_set|set|array|string|string_view|memory|"
    r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|deque|list|queue|stack)[>\"]"
)


def require(condition, detail):
    if not condition:
        raise RuntimeError(str(detail))


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output, repo_root: Path = ROOT) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"--output must not use device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                st_cur = os.lstat(cur)
            except (FileNotFoundError, NotADirectoryError):
                st_cur = None
            if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    roots = [repo_root.resolve()]
    if repo_root.parent != repo_root and (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent=2) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False)


def _validate_timeout(timeout) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd) -> list[str]:
    if isinstance(cmd, (str, bytes, bytearray)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    values = [str(item) for item in cmd]
    if not values[0].strip() or "\x00" in values[0]:
        raise ValueError(f"invalid subprocess executable: {values[0]!r}")
    for item in values[1:]:
        if "\x00" in item:
            raise ValueError(f"invalid subprocess argument containing NUL: {item!r}")
    return values


def _child_env(env) -> dict[str, str]:
    child = dict(os.environ if env is None else env)
    child["PYTHONDONTWRITEBYTECODE"] = "1"
    return child


def check_zero_stl_text(text):
    return FORBIDDEN_STL_SRC.search(text) is None


def _discover_dotnet_emscripten():
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None
    sdks = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True)
    for sdk_dir in sdks:
        ver_dirs = sorted([p for p in sdk_dir.iterdir() if p.is_dir()], reverse=True)
        for vdir in ver_dirs:
            em_dir = vdir / "tools/emscripten"
            llvm_dir = vdir / "tools/bin"
            if (em_dir / "em++.bat").is_file() or (em_dir / "em++").is_file():
                base_name = sdk_dir.name.replace(".Sdk.win-x64", "")
                cache_dir = packs_root / f"{base_name}.Cache.win-x64" / vdir.name / "tools/emscripten/cache"
                py_dir = packs_root / f"{base_name}.Python.win-x64" / vdir.name / "tools"
                py_exe = py_dir / "python.exe"
                return {
                    "em_dir": em_dir,
                    "llvm_dir": llvm_dir if llvm_dir.is_dir() else None,
                    "cache_dir": cache_dir if cache_dir.is_dir() else None,
                    "python_exe": py_exe if py_exe.is_file() else None,
                }
    return None


def prepare_env(out: Path):
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    extra_paths = []
    tc_candidates = []
    if env.get("NOVA_TOOLCHAIN_ROOT"):
        tc_candidates.append(Path(env["NOVA_TOOLCHAIN_ROOT"]))
    tc_candidates.append(Path.home() / ".nova_toolchains")

    for tc in tc_candidates:
        if not tc.is_dir():
            continue
        for sub in ("bin", "ninja", "ninja-win", "emsdk/install/emscripten", "emsdk/install/bin",
                    "emsdk/upstream/emscripten", "emsdk/upstream/bin"):
            cand = tc / sub
            if cand.is_dir():
                extra_paths.append(str(cand))
        if not env.get("EM_CONFIG") and (tc / "emsdk/.emscripten").is_file():
            env["EM_CONFIG"] = str(tc / "emsdk/.emscripten")
        if not env.get("EM_CACHE") and (tc / "emsdk/cache").is_dir():
            env["EM_CACHE"] = str(tc / "emsdk/cache")

    if extra_paths:
        env["PATH"] = os.pathsep.join([*extra_paths, env.get("PATH", "")])

    if not shutil.which("em++", path=env["PATH"]):
        dotnet = _discover_dotnet_emscripten()
        if dotnet is not None:
            add = [str(dotnet["em_dir"])]
            if dotnet["llvm_dir"] is not None:
                add.append(str(dotnet["llvm_dir"]))
            env["PATH"] = os.pathsep.join([*add, env.get("PATH", "")])
            if dotnet["python_exe"] is not None and not env.get("EMSDK_PYTHON"):
                env["EMSDK_PYTHON"] = str(dotnet["python_exe"])
            if dotnet["cache_dir"] is not None and not env.get("EM_CACHE"):
                env["EM_CACHE"] = str(dotnet["cache_dir"])
                env["EM_FROZEN_CACHE"] = "1"
            if not env.get("EM_CONFIG"):
                node_exe = shutil.which("node", path=env["PATH"]) or "node"
                cfg_path = out / ".emscripten"
                cfg_lines = [
                    f"LLVM_ROOT = r'{dotnet['llvm_dir'] or dotnet['em_dir']}'",
                    f"BINARYEN_ROOT = r'{dotnet['em_dir'].parent}'",
                    f"NODE_JS = r'{node_exe}'",
                ]
                if dotnet["cache_dir"] is not None:
                    cfg_lines.append(f"CACHE = r'{dotnet['cache_dir']}'")
                    cfg_lines.append("FROZEN_CACHE = True")
                cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8")
                env["EM_CONFIG"] = str(cfg_path)

    # Respect EM_FROZEN_CACHE / pre-populated EM_CACHE without copying over read-only packs.
    if not env.get("EM_CACHE") and not env.get("EM_FROZEN_CACHE"):
        em_cache = out / "em-cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def parse_perf(line, label):
    match = re.fullmatch(
        r"STRESS_G4_PERF min_ms=(\d+\.\d+) p50_ms=(\d+\.\d+) p95_ms=(\d+\.\d+) "
        r"p99_ms=(\d+\.\d+) max_ms=(\d+\.\d+) mean_ms=(\d+\.\d+) mpps=(\d+\.\d+)",
        line.strip(),
    )
    require(match is not None, f"{label}: invalid STRESS_G4_PERF line: {line}")
    vals = {
        "min_ms": float(match.group(1)),
        "p50_ms": float(match.group(2)),
        "p95_ms": float(match.group(3)),
        "p99_ms": float(match.group(4)),
        "max_ms": float(match.group(5)),
        "mean_ms": float(match.group(6)),
        "mpps": float(match.group(7)),
    }
    require(vals["min_ms"] > 0.0, f"{label}: non-positive min_ms")
    require(
        vals["min_ms"] <= vals["p50_ms"] <= vals["p95_ms"] <= vals["p99_ms"] <= vals["max_ms"],
        f"{label}: broken percentile ordering: {vals}",
    )
    require(vals["mpps"] > 0.0, f"{label}: non-positive mpps")
    return vals


def _parse_cmake_links():
    vfx_cmake = (ROOT / "engine/vfx/CMakeLists.txt").read_text(encoding="utf-8")
    m_vfx = re.search(r"target_link_libraries\s*\(\s*nova_vfx\s+PUBLIC\s+([^)]+)\)", vfx_cmake)
    require(m_vfx is not None, "could not parse nova_vfx links")
    stress_cmake = (HERE / "CMakeLists.txt").read_text(encoding="utf-8")
    m_st = re.search(r"target_link_libraries\s*\(\s*nova_vfx_stress\s+PRIVATE\s+([^)]+)\)", stress_cmake)
    require(m_st is not None, "could not parse nova_vfx_stress links")
    return ";".join(m_vfx.group(1).split()), ";".join(m_st.group(1).split())


def _direct_emxx_build(build: Path, run, env):
    emxx = shutil.which("em++", path=env["PATH"]) or "em++"
    emar = shutil.which("emar", path=env["PATH"]) or "emar"
    obj_dir = build / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    (build / "vfx").mkdir(parents=True, exist_ok=True)

    inc_foundation = ["-I" + str(ROOT / "engine/foundation")]
    inc_rhi = [*inc_foundation, "-I" + str(ROOT / "engine/rendering/rhi")]
    inc_vfx = [*inc_rhi, "-I" + str(ROOT / "engine/vfx"), "-I" + str(ROOT / "engine/vfx/data")]
    inc_stress = [*inc_vfx, "-I" + str(HERE)]

    lib_specs = [
        ("nova_foundation", [ROOT / "engine/foundation/nova_foundation.cpp"], inc_foundation),
        (
            "nova_rhi",
            [
                ROOT / "engine/rendering/rhi/device/rhi_types.cpp",
                ROOT / "engine/rendering/rhi/device/device_base.cpp",
                ROOT / "engine/rendering/rhi/device/release_owner.cpp",
                ROOT / "engine/rendering/rhi/resources/format.cpp",
                ROOT / "engine/rendering/rhi/resources/descriptors.cpp",
                ROOT / "engine/rendering/rhi/resources/upload_ring.cpp",
                ROOT / "engine/rendering/rhi/resources/deferred_deletion.cpp",
                ROOT / "engine/rendering/rhi/binding/binding.cpp",
                ROOT / "engine/rendering/rhi/binding/pipeline.cpp",
                ROOT / "engine/rendering/rhi/binding/pipeline_cache.cpp",
                ROOT / "engine/rendering/rhi/commands/command_stream.cpp",
                ROOT / "engine/rendering/rhi/commands/command_encoder.cpp",
                ROOT / "engine/rendering/rhi/sync/barrier_compiler.cpp",
                ROOT / "engine/rendering/rhi/sync/tracker.cpp",
                ROOT / "engine/rendering/rhi/backends/null/null_device.cpp",
            ],
            inc_rhi,
        ),
        (
            "nova_vfx",
            [
                ROOT / "engine/vfx/particle_buffer.cpp",
                ROOT / "engine/vfx/emitter.cpp",
                ROOT / "engine/vfx/vfx_system.cpp",
            ],
            inc_vfx,
        ),
    ]

    jobs = []
    lib_objs = {}
    for lib_name, srcs, incs in lib_specs:
        lib_objs[lib_name] = []
        for idx, src in enumerate(srcs):
            obj = obj_dir / f"{lib_name}_{idx}_{src.stem}.o"
            lib_objs[lib_name].append(obj)
            jobs.append((f"cc_{lib_name}_{src.stem}", [emxx, *FLAGS, *incs, "-c", str(src), "-o", str(obj)]))

    stress_src = HERE / "test_vfx_stress.cpp"
    stress_obj = obj_dir / "test_vfx_stress.cpp.o"
    stress_cmd = [emxx, *FLAGS, *inc_stress, "-c", str(stress_src), "-o", str(stress_obj)]
    jobs.append(("cc_test_vfx_stress", stress_cmd))

    max_workers = max(1, int(env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6")))
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futs = [(label, pool.submit(run, label, *cmd)) for label, cmd in jobs]
        for _, fut in futs:
            fut.result()

    archives = {}
    for lib_name, objs in lib_objs.items():
        arc = (build / "vfx/libnova_vfx.a") if lib_name == "nova_vfx" else (build / f"lib{lib_name}.a")
        if arc.exists():
            arc.unlink()
        run(f"ar_{lib_name}", emar, "rcs", arc, *objs)
        archives[lib_name] = arc

    run(
        "link_vfx_stress",
        emxx,
        *WASM_LINK_FLAGS,
        f"-Wl,-Map={build / 'nova_vfx_stress.map'}",
        stress_obj,
        archives["nova_vfx"],
        archives["nova_rhi"],
        archives["nova_foundation"],
        "-o",
        build / "nova_vfx_stress.js",
    )

    vfx_links, stress_links = _parse_cmake_links()
    (build / "links.txt").write_text(f"{vfx_links}\n{stress_links}\n", encoding="utf-8")
    (build / "compile_commands.json").write_text(
        strict_json_dumps([{"directory": str(build), "file": str(stress_src), "command": " ".join(stress_cmd)}], indent=2),
        encoding="utf-8",
    )


def main():
    parser = argparse.ArgumentParser(description="Verify NovaEngine VFX high-throughput & boundary stress suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--direct-emxx", action="store_true", help="Force direct em++ build instead of emcmake/ninja")
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")

    # 1. ADR-0012 zero-STL source audit with negative & positive self-controls.
    require(
        not check_zero_stl_text("#include <vector>")
        and not check_zero_stl_text("#include <chrono>")
        and not check_zero_stl_text("std::sort(a, b);")
        and check_zero_stl_text("std::move(x); std::atomic<uint64_t> n;"),
        "ADR-0012 scanner self-control failed",
    )
    own_sources = sorted(
        p for p in HERE.rglob("*") if p.suffix.lower() in {".h", ".hpp", ".cpp", ".cc", ".cxx", ".inl"}
    )
    require(len(own_sources) >= 2, f"expected stress sources in {HERE}")
    for src in own_sources:
        require(check_zero_stl_text(src.read_text(encoding="utf-8")), f"forbidden STL usage in {src}")

    # 2. Isolated environment & toolchain discovery.
    env = prepare_env(out)
    commands = []
    cmd_lock = threading.Lock()

    def run(label, *cmd_args):
        cmd = list(map(str, cmd_args))
        cmd[0] = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        cmd = _validate_cmd(cmd)
        valid_timeout = _validate_timeout(600)
        run_env = _child_env(env)
        with cmd_lock:
            commands.append(subprocess.list2cmdline(cmd))
            (out / "commands.txt").write_text("\n".join(commands) + "\n", encoding="utf-8")
        res = subprocess.run(
            cmd,
            cwd=out,
            env=run_env,
            shell=False,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=valid_timeout,
        )
        (out / f"{label}.log").write_bytes(res.stdout)
        text = res.stdout.decode(errors="replace").replace("\r\n", "\n").rstrip("\n")
        if res.returncode:
            print(text[-5000:], flush=True)
        res.check_returncode()
        return text

    print(f"scanned={len(own_sources)} Python={sys.version.split()[0]}", flush=True)
    print("node", run("node", "node", "--version").splitlines()[0], flush=True)

    ver_info = run("wasm_version", "em++", "--version")
    print(ver_info.splitlines()[0], flush=True)
    require("emcc" in ver_info.lower() or "emscripten" in ver_info.lower(), f"unexpected em++ version: {ver_info}")

    build = out / "wasm"
    build.mkdir(parents=True, exist_ok=True)
    has_cmake_ninja = (
        not args.direct_emxx
        and shutil.which("emcmake", path=env["PATH"]) is not None
        and shutil.which("cmake", path=env["PATH"]) is not None
        and shutil.which("ninja", path=env["PATH"]) is not None
    )
    if has_cmake_ninja:
        for tool in ("cmake", "ninja"):
            print(tool, run(tool, tool, "--version").splitlines()[0], flush=True)
        run(
            "wasm_configure",
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE,
            "-B",
            build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        )
        run(
            "wasm_build",
            "cmake",
            "--build",
            build,
            "--target",
            "nova_vfx_stress",
            "--parallel",
            os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"),
            "--verbose",
        )
    else:
        missing = [t for t in ("emcmake", "cmake", "ninja") if shutil.which(t, path=env["PATH"]) is None]
        print(f"Using direct em++ fallback (missing/bypassed: {', '.join(missing) or 'forced'})", flush=True)
        _direct_emxx_build(build, run, env)

    # Audit direct link boundaries.
    link_lines = (build / "links.txt").read_text(encoding="utf-8").splitlines()
    require(len(link_lines) == 2, f"unexpected links.txt: {link_lines}")
    require(link_lines[0] == "nova_foundation;nova_rhi", f"unexpected nova_vfx links: {link_lines[0]}")
    require(link_lines[1] == "nova_vfx;nova_rhi;nova_foundation", f"unexpected stress links: {link_lines[1]}")

    # Audit compile flags on stress test translation unit.
    cc_db = strict_json_loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    stress_units = [u for u in cc_db if Path(u["file"]).resolve().is_relative_to(HERE)]
    require(len(stress_units) == 1, f"expected 1 stress translation unit, got {len(stress_units)}")
    tokens = set(stress_units[0]["command"].split())
    require(set(FLAGS) <= tokens, f"missing required compile flags in {stress_units[0]['file']}")

    # Audit zero-STL symbols in built archives / object files via llvm-nm or emnm.
    nm_tool = shutil.which("llvm-nm", path=env["PATH"]) or shutil.which("emnm", path=env["PATH"])
    if nm_tool:
        for artifact in (
            build / "vfx/libnova_vfx.a",
            *sorted(build.rglob("test_vfx_stress.cpp.*o*")),
        ):
            syms = run(f"wasm_nm_{artifact.stem}", nm_tool, "-C", artifact)
            require(not re.search(STL_SYMBOLS, syms), f"forbidden STL symbol in {artifact}")

    exe = build / "nova_vfx_stress.js"
    wasm_bin = exe.with_suffix(".wasm")
    script = (
        "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
    )
    imports = strict_json_loads(run("wasm_imports", "node", "-e", script, wasm_bin))
    require(
        all(item["module"] in {"env", "wasi_snapshot_preview1"} for item in imports),
        f"unexpected wasm imports: {imports}",
    )

    det_outputs = []
    perf_results = []
    for run_idx in range(2):
        label = f"wasm_run_{run_idx + 1}"
        output = run(label, "node", exe)
        print(f"--- {label} ---\n{output}", flush=True)

        lines = output.splitlines()
        perf_lines = [ln for ln in lines if ln.startswith("STRESS_G4_PERF ")]
        det_lines = [ln for ln in lines if not ln.startswith("STRESS_G4_PERF ")]
        require(len(perf_lines) == 1, f"{label}: expected 1 STRESS_G4_PERF line, got {len(perf_lines)}")
        perf_results.append(parse_perf(perf_lines[0], label))

        det_text = "\n".join(det_lines)
        require(re.search(r"^STRESS_G1 .*hot_allocs=0 oom_cases=3 hash=[0-9a-f]{16}$", det_text, re.M), f"{label} G1 fail")
        require(re.search(r"^STRESS_G2 .*hash2d=[0-9a-f]{16}$", det_text, re.M), f"{label} G2 fail")
        require(
            re.search(
                r"^STRESS_G3 pause_parity=1 ui_isolated=1 ws_ribbon_max_jump=\d+\.\d+ hash=[0-9a-f]{16}$",
                det_text,
                re.M,
            ),
            f"{label} G3 fail",
        )
        require(
            re.search(
                r"^STRESS_G4_STATE particles=100000 steps=60 hot_allocs=0 hot_frees=0 .*hash=[0-9a-f]{16}$",
                det_text,
                re.M,
            ),
            f"{label} G4 state fail",
        )
        require(
            re.search(r"^VFX_STRESS_SUMMARY groups=4 checks=\d+ failures=0 leaks=0$", det_text, re.M),
            f"{label} summary fail",
        )
        det_outputs.append(det_text)

    # 3. Strict deterministic output parity check across repeated Emscripten wasm32 runs.
    require(det_outputs[0] == det_outputs[1], "Emscripten wasm32 repeated run deterministic mismatch!")
    digest = hashlib.sha256(det_outputs[0].encode("utf-8")).hexdigest()
    summary = (
        f"PASS wasm32 deterministic SHA256={digest}\n"
        f"wasm_100k   p50={perf_results[0]['p50_ms']:.3f}ms p95={perf_results[0]['p95_ms']:.3f}ms "
        f"mean={perf_results[0]['mean_ms']:.3f}ms mpps={perf_results[0]['mpps']:.2f}\n"
    )
    (out / "result.txt").write_text(summary, encoding="utf-8")
    print(summary, end="", flush=True)


if __name__ == "__main__":
    main()
