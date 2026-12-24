"""Isolated Emscripten WASM acceptance for TASK-005-08 / WP-07 (FX-01..05, ADR-0024)."""
import sys

sys.dont_write_bytecode = True

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/vfx"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_vfx2d_tests", "nova_vfx_purity_probe")
WASM_LINK_FLAGS = [
    "-O2",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sSTACK_OVERFLOW_CHECK=2",
    "-sALLOW_MEMORY_GROWTH=1",
]
FORBIDDEN_WASM_IMPORT_RE = re.compile(
    r"gl[A-Z]|webgl|emscripten_set_main_loop|emscripten_webgl|canvas|dom|window|document|fetch|socket|dlopen",
    re.I,
)


def require(value, detail):
    if not value:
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


def parse_semver(text):
    m = re.search(r"(\d+)\.(\d+)\.(\d+)", text)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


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

    em_found = shutil.which("em++", path=env.get("PATH", ""))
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
        em_found = shutil.which("em++", path=env["PATH"])

    if not em_found:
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
    return env


def _parse_vfx_cmake_links():
    cmake_text = (MODULE / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"target_link_libraries\s*\(\s*nova_vfx\s+PUBLIC\s+([^)]+)\)", cmake_text)
    require(m is not None, "could not parse nova_vfx target_link_libraries from engine/vfx/CMakeLists.txt")
    return ";".join(m.group(1).split())


def _direct_emxx_build(build: Path, run, env):
    """Direct em++ + emar build fallback when cmake or ninja is absent."""
    emxx = shutil.which("em++", path=env["PATH"]) or "em++"
    emar = shutil.which("emar", path=env["PATH"]) or "emar"
    obj_dir = build / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    inc_foundation = ["-I" + str(ROOT / "engine/foundation")]
    inc_rhi = [*inc_foundation, "-I" + str(ROOT / "engine/rendering/rhi")]
    inc_vfx = [*inc_rhi, "-I" + str(ROOT / "engine/vfx"), "-I" + str(ROOT / "engine/vfx/data")]
    inc_scene = [*inc_foundation, "-I" + str(ROOT / "engine/scene")]
    inc_cam = [*inc_foundation, "-I" + str(ROOT / "engine/camera/2d")]
    inc_rcore = [*inc_rhi, "-I" + str(ROOT / "engine/rendering")]
    inc_r2d = [
        *inc_rhi,
        "-I" + str(ROOT / "engine/scene"),
        "-I" + str(ROOT / "engine/camera/2d"),
        "-I" + str(ROOT / "engine/rendering"),
        "-I" + str(ROOT / "engine/rendering/renderer_2d"),
    ]
    inc_vfx2d = [*inc_vfx, *inc_r2d, "-I" + str(HERE), "-I" + str(ROOT / "engine/runtime_2d")]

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
                MODULE / "particle_buffer.cpp",
                MODULE / "emitter.cpp",
                MODULE / "vfx_system.cpp",
                MODULE / "data/nef1_reader.cpp",
                MODULE / "vfx_plan.cpp",
                MODULE / "vfx_cpu_runtime.cpp",
            ],
            inc_vfx,
        ),
        (
            "nova_scene",
            [
                ROOT / "engine/scene/world/entity.cpp",
                ROOT / "engine/scene/world/world.cpp",
                ROOT / "engine/scene/world/world_sync.cpp",
                ROOT / "engine/scene/hierarchy/hierarchy.cpp",
            ],
            inc_scene,
        ),
        (
            "nova_camera_2d",
            [
                ROOT / "engine/camera/2d/screen_adapter.cpp",
                ROOT / "engine/camera/2d/camera2d_controller.cpp",
                ROOT / "engine/camera/2d/camera2d_system.cpp",
            ],
            inc_cam,
        ),
        (
            "nova_render_core",
            [
                ROOT / "engine/rendering/core/viewport.cpp",
                ROOT / "engine/rendering/core/canvas.cpp",
                ROOT / "engine/rendering/core/render_target.cpp",
                ROOT / "engine/rendering/core/pipeline_cache.cpp",
                ROOT / "engine/rendering/core/render_pipeline.cpp",
            ],
            inc_rcore,
        ),
        (
            "nova_renderer_2d",
            [
                ROOT / "engine/rendering/renderer_2d/graphics2d.cpp",
                ROOT / "engine/rendering/renderer_2d/canvas_composer.cpp",
                ROOT / "engine/rendering/renderer_2d/batcher2d.cpp",
                ROOT / "engine/rendering/renderer_2d/batch_frames2d.cpp",
                ROOT / "engine/rendering/renderer_2d/debug_draw2d.cpp",
                ROOT / "engine/rendering/renderer_2d/material_slots2d.cpp",
                ROOT / "engine/rendering/renderer_2d/texture_view_cache2d.cpp",
            ],
            inc_r2d,
        ),
        ("nova_vfx_2d_adapter", [HERE / "canvas_output_2d.cpp"], inc_vfx2d),
    ]

    extra_tus = [
        ("purity_probe", HERE / "purity_probe.cpp", inc_vfx),
        ("test_vfx2d", HERE / "test_vfx2d.cpp", inc_vfx2d),
        ("vfx_canvas_output", ROOT / "engine/runtime_2d/vfx_canvas_output.cpp", inc_vfx2d),
        ("test_vfx_data_loader", MODULE / "tests/test_vfx_data_loader.cpp", inc_vfx),
    ]

    jobs = []
    lib_objs = {}
    compile_db = []
    for lib_name, srcs, incs in lib_specs:
        lib_objs[lib_name] = []
        for idx, src in enumerate(srcs):
            obj = obj_dir / f"{lib_name}_{idx}_{src.stem}.o"
            lib_objs[lib_name].append(obj)
            cmd = [emxx, *FLAGS, *incs, "-c", str(src), "-o", str(obj)]
            jobs.append((f"cc_{lib_name}_{src.stem}", cmd))
            compile_db.append({"directory": str(build), "file": str(src), "command": " ".join(cmd)})

    extra_objs = {}
    for key, src, incs in extra_tus:
        obj = obj_dir / f"{key}.o"
        extra_objs[key] = obj
        cmd = [emxx, *FLAGS, *incs, "-c", str(src), "-o", str(obj)]
        jobs.append((f"cc_{key}", cmd))
        if key in ("purity_probe", "test_vfx2d"):
            compile_db.append({"directory": str(build), "file": str(src), "command": " ".join(cmd)})

    max_workers = max(1, int(env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6")))
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futs = [(label, pool.submit(run, label, *cmd)) for label, cmd in jobs]
        for _, fut in futs:
            fut.result()

    archives = {}
    for lib_name, objs in lib_objs.items():
        arc = build / f"lib{lib_name}.a"
        if arc.exists():
            arc.unlink()
        run(f"ar_{lib_name}", emar, "rcs", arc, *objs)
        archives[lib_name] = arc

    run(
        "link_purity_probe",
        emxx,
        *WASM_LINK_FLAGS,
        f"-Wl,-Map={build / 'nova_vfx_purity_probe.map'}",
        extra_objs["purity_probe"],
        archives["nova_vfx"],
        archives["nova_rhi"],
        archives["nova_foundation"],
        "-o",
        build / "nova_vfx_purity_probe.js",
    )
    run(
        "link_vfx2d_tests",
        emxx,
        *WASM_LINK_FLAGS,
        "-sSTACK_SIZE=131072",
        f"-Wl,-Map={build / 'nova_vfx2d_tests.map'}",
        extra_objs["test_vfx2d"],
        extra_objs["vfx_canvas_output"],
        archives["nova_vfx_2d_adapter"],
        archives["nova_vfx"],
        archives["nova_renderer_2d"],
        archives["nova_render_core"],
        archives["nova_camera_2d"],
        archives["nova_scene"],
        archives["nova_rhi"],
        archives["nova_foundation"],
        "-o",
        build / "nova_vfx2d_tests.js",
    )
    run(
        "link_vfx_data_tests",
        emxx,
        *WASM_LINK_FLAGS,
        extra_objs["test_vfx_data_loader"],
        archives["nova_vfx"],
        archives["nova_rhi"],
        archives["nova_foundation"],
        "-o",
        build / "nova_vfx_data_tests.js",
    )

    (build / "links.txt").write_text(_parse_vfx_cmake_links(), encoding="utf-8")
    (build / "compile_commands.json").write_text(strict_json_dumps(compile_db, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=Path(tempfile.gettempdir()) / "nova-vfx2d")
    parser.add_argument("--direct-emxx", action="store_true", help="Force direct em++ build instead of emcmake/ninja")
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")
    env = prepare_env(out)

    def run(name, *cmd_args):
        cmd = list(map(str, cmd_args))
        cmd[0] = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        cmd = _validate_cmd(cmd)
        timeout = _validate_timeout(600 if name.endswith("_build") or name.startswith("link_") else 240)
        run_env = _child_env(env)
        result = subprocess.run(
            cmd,
            cwd=out,
            env=run_env,
            shell=False,
            timeout=timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    node_ver = parse_semver(run("node", "node", "--version"))
    require(node_ver is not None and node_ver >= (20, 0, 0), f"Node >= 20 required, got {node_ver}")

    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 6, f"expected 6 public headers in engine/vfx/, got {len(headers)}")
    all_sources = [
        *headers,
        *sorted(MODULE.glob("*.cpp")),
        *sorted((MODULE / "data").glob("*.hpp")),
        *sorted((MODULE / "data").glob("*.cpp")),
        *sorted((MODULE / "tests").glob("*.cpp")),
        *sorted(HERE.glob("*.hpp")),
        *sorted(HERE.glob("*.cpp")),
    ]
    for source in all_sources:
        text = source.read_text(encoding="utf-8")
        require(
            not re.search(
                r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+)\b)|"
                r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>",
                text,
            ),
            f"forbidden STL usage in {source}",
        )

    results = {}
    for abi, compiler in (("wasm", "em++"),):
        print("Building", abi, flush=True)
        em_ver_str = run(abi + "_version", compiler, "--version")
        em_ver = parse_semver(em_ver_str)
        require(
            em_ver is not None and em_ver >= (3, 1, 41) and ("emcc" in em_ver_str.lower() or "emscripten" in em_ver_str.lower()),
            f"{abi} compiler version >= 3.1.41 required, got: {em_ver_str.splitlines()[0] if em_ver_str else ''}",
        )

        # Standalone public header compilation: ONLY engine/vfx, engine/foundation, engine/rendering/rhi!
        include = ["-I" + str(ROOT / "engine" / p) for p in ("vfx", "foundation", "rendering/rhi")]
        for header in headers:
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
            trace = run(
                abi + "_" + header.stem + "_header",
                compiler,
                *FLAGS,
                *include,
                "-H",
                "-c",
                path,
                "-o",
                f"{abi}_{header.stem}.o",
            )
            require(
                not re.search(
                    r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
                    trace,
                    re.I,
                ),
                f"forbidden transitive dependency in {header.name}",
            )

        build = out / abi
        build.mkdir(parents=True, exist_ok=True)
        has_cmake_ninja = (
            not args.direct_emxx
            and shutil.which("emcmake", path=env["PATH"]) is not None
            and shutil.which("cmake", path=env["PATH"]) is not None
            and shutil.which("ninja", path=env["PATH"]) is not None
        )
        if has_cmake_ninja:
            run(
                abi + "_configure",
                "emcmake",
                "cmake",
                "-G",
                "Ninja",
                "-S",
                MODULE,
                "-B",
                build,
                "-DNOVA_BUILD_VFX_DATA_TESTS=ON",
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            )
            run(
                abi + "_build",
                "cmake",
                "--build",
                build,
                "--target",
                *TARGETS,
                "nova_vfx_data_tests",
                "--parallel",
                env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"),
                "--verbose",
            )
        else:
            missing = [t for t in ("emcmake", "cmake", "ninja") if shutil.which(t, path=env["PATH"]) is None]
            print(f"Using direct em++ fallback (missing/bypassed: {', '.join(missing) or 'forced'})", flush=True)
            _direct_emxx_build(build, run, env)

        # Strict ADR/architecture link boundary: nova_vfx links ONLY nova_foundation and nova_rhi!
        direct_links = (build / "links.txt").read_text(encoding="utf-8").strip()
        require(direct_links == "nova_foundation;nova_rhi", f"unexpected nova_vfx direct links: {direct_links}")

        commands = strict_json_loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        own = [
            item
            for item in commands
            if any(Path(item["file"]).resolve().is_relative_to(folder) for folder in (MODULE, HERE))
            and not Path(item["file"]).resolve().is_relative_to(MODULE / "tests")
        ]
        require(len(own) >= 9, f"expected >= 9 own translation units, got {len(own)}")
        for item in own:
            tokens = item["command"].split()
            require(all(flag in tokens for flag in FLAGS), f"missing required compile flags in {item['file']}")

        nm_tool = shutil.which("llvm-nm", path=env["PATH"]) or shutil.which("emnm", path=env["PATH"])
        if nm_tool:
            symbols = run("vfx_symbols", nm_tool, "-C", build / "libnova_vfx.a")
            require(
                not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", symbols),
                "forbidden STL symbol in libnova_vfx.a",
            )

        results[abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = abi + "_" + target
            text = run(label, "node", exe)
            text_repeat = run(label + "_repeat", "node", exe)
            require(text == text_repeat, f"{label} non-deterministic repeat output")
            print(text, flush=True)
            results[abi].append(text)

            link_map = (build / (target + ".map")).read_text(errors="replace")
            if target == "nova_vfx_purity_probe":
                require(
                    not re.search(
                        r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                        link_map,
                        re.I,
                    ),
                    f"{label} link map contains forbidden dependency",
                )
            else:
                require(
                    not re.search(r"libnova_(?:ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2", link_map, re.I),
                    f"{label} link map contains forbidden OS/GPU/UI/script dependency",
                )

            script = (
                "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            )
            imports = strict_json_loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            require(
                all(
                    item["module"] in {"env", "wasi_snapshot_preview1"}
                    and not FORBIDDEN_WASM_IMPORT_RE.search(item["name"])
                    for item in imports
                ),
                f"{label} unexpected wasm imports: {imports}",
            )

        data_exe = build / "nova_vfx_data_tests.js"
        if data_exe.is_file():
            data_out = run(abi + "_nova_vfx_data_tests", "node", data_exe)
            print(data_out, flush=True)
            require(
                re.search(r"NOVA_VFX_DATA_TESTS groups=4 checks=\d+ failures=0 leaks=0", data_out),
                f"{abi} data loader tests failed",
            )

        rows = re.findall(
            r"^tick=(\d+) alive=(\d+) spawned=(\d+) dropped=(\d+) ribbon=(\d+) hash=([\da-f]{16})$",
            results[abi][0],
            re.M,
        )
        require(len(rows) == 12, f"expected 12 simulation trace rows, got {len(rows)}")
        for idx, (tick, alive, spawned, dropped, ribbon, _) in enumerate(rows, start=1):
            require(int(tick) == idx, f"unexpected tick {tick} at row {idx}")
            require(int(alive) <= 12, f"alive exceeded maxParticles budget at tick {idx}")
        require(int(rows[-1][3]) > 0, "expected droppedSpawns > 0 under tight budget")
        require(int(rows[-1][4]) >= 2, "expected ribbon points >= 2")
        require(
            re.search(r"NOVA_VFX2D_TESTS groups=5 checks=\d+ failures=0 leaks=0", results[abi][0]),
            f"{abi} test summary check failed",
        )
        require(results[abi][1] == "NOVA_VFX_PURITY ok", f"{abi} purity probe output mismatch")

    print(f"PASS headers={len(headers)} target=wasm deterministic outputs, wasm imports clean")


if __name__ == "__main__":
    main()
