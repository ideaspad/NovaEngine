"""Isolated Emscripten WASM acceptance for TASK-005-02 (ADR-0024 Web leg)."""
import sys

sys.dont_write_bytecode = True

import argparse
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import harness

ROOT = HERE.parents[1]
MODULE = ROOT / "engine/ai_probe"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_ai_probe_tests", "nova_ai_probe_purity_probe", "nova_shipping", "nova_schema")
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def require(value, detail):
    if not value:
        raise RuntimeError(detail)


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        pass
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            pass
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_fs_or_drive_root(path: Path) -> bool:
    if path == path.parent or not path.name:
        return True
    if path.anchor and path == Path(path.anchor):
        return True
    return len(path.parts) <= 1


def validate_output_dir(raw_output: Path | str, repo_root: Path) -> Path:
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")

    non_drive_parts = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive_parts):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == ".":
                continue
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except FileNotFoundError:
                cur_st = None
            except NotADirectoryError as exc:
                raise ValueError(f"--output traverses a non-directory path component: {cur}") from exc
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output exists or traverses a non-directory path: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_fs_or_drive_root(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output traverses a non-directory path: {abs_path}") from exc
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve(strict=False)
    if _is_fs_or_drive_root(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    try:
        st_res = os.lstat(resolved)
    except FileNotFoundError:
        st_res = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output resolves through a non-directory path: {resolved}") from exc
    if st_res is not None and not stat.S_ISDIR(st_res.st_mode):
        raise ValueError(f"--output resolves to a non-directory: {resolved}")

    forbidden: list[Path] = [repo_root, repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        forbidden.extend((repo_root.parent, repo_root.parent.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside repository root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of repository root ({root}): {path_item}")

    return resolved


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    obj: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        obj[key] = value
    return obj


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON number not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray):
    if isinstance(raw, (bytes, bytearray)):
        if b"\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        try:
            text = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("JSON payload is not valid UTF-8") from exc
    elif isinstance(raw, str):
        if "\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        text = raw
    else:
        raise TypeError("JSON input must be str, bytes, or bytearray")
    return json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_unique_json_object,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent: int | None = 2, sort_keys: bool = False, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: list[str] | tuple[str, ...]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    validated: list[str] = []
    for idx, item in enumerate(cmd):
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else None
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess command argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        validated.append(text)
    return validated


def _child_env(env: dict[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def _stage_file(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def _find_host_das_archives(env: dict[str, str]) -> tuple[Path | None, Path | None]:
    das_dir_raw = env.get("DASCRIPT_DIR", "").strip()
    das_dir = Path(das_dir_raw) if das_dir_raw else None
    if das_dir is not None and not (das_dir / "CMakeLists.txt").is_file():
        das_dir = None

    candidates: list[Path] = []
    for var in ("NOVA_DAS_ARCHIVE_DIR", "NOVA_RESTORE_CACHE_DIR"):
        raw = env.get(var, "").strip()
        if raw:
            candidates.append(Path(raw))
    for var, sub in (("NOVA_DAS_CACHE_DIR", "restore"), ("NOVA_DAS_CACHE", "wasm")):
        raw = env.get(var, "").strip()
        if raw:
            candidates.append(Path(raw) / sub)
            candidates.append(Path(raw))

    archive_dir = None
    for cand in candidates:
        if (cand / "libnova_das_full.a").is_file() and (cand / "libnova_das_uriparser.a").is_file():
            archive_dir = cand
            break
    return das_dir, archive_dir


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out) or not out.is_dir():
        parser.error(f"--output must be a real directory: {out}")
    env = _child_env(dict(os.environ, TEMP=str(out), TMP=str(out)))

    missing = []
    for tool in ("node", "em++", "emcmake", "cmake", "ninja"):
        if not shutil.which(tool, path=env.get("PATH")):
            missing.append(tool)
    vm = Path(os.getenv("NOVA_DAS_WASM", "C:/AA/.temp/NovaEngine/TASK-002-03/scripting-20261215/wasm-m1"))
    vm_archives = {
        "engine/modules/dascript/libnova_dascript.a": "ee0e975d7fff006bdaf60ba27e579d4332b1607f1636c281d15e9c50b89a19dd",
        "archives/libnova_das_full.a": "ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8",
        "archives/libnova_das_uriparser.a": "79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e",
    }
    has_locked_m1 = all((vm / rel).is_file() for rel in vm_archives)
    das_dir, host_archive_dir = (None, None) if has_locked_m1 else _find_host_das_archives(env)
    if not has_locked_m1 and (das_dir is None or host_archive_dir is None):
        for rel in vm_archives:
            if not (vm / rel).is_file():
                missing.append(f"NOVA_DAS_WASM:{rel}")
    require(not missing, f"missing prerequisites for blind/verify.py: {', '.join(missing)}")

    emxx_path = shutil.which("em++", path=env.get("PATH"))
    if not env.get("EM_CACHE"):
        cache = out / "emscripten-cache"
        src_cache = Path(emxx_path).parent / "cache" if emxx_path else None
        if src_cache is not None and not (cache / "sysroot_install.stamp").exists() and src_cache.is_dir():
            shutil.copytree(src_cache, cache,
                            ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        env["EM_CACHE"] = str(cache)

    def run(name, *args, timeout=900):
        valid_timeout = _validate_timeout(timeout)
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        argv_cmd = _validate_cmd(cmd)
        result = subprocess.run(
            argv_cmd,
            cwd=out,
            env=_child_env(env),
            shell=False,
            timeout=valid_timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode and not name.endswith("_negative") and "_negative_" not in name:
            print(data[-4000:])
        result.check_returncode()
        return data

    if has_locked_m1:
        for rel, digest in vm_archives.items():
            require(sha256((vm / rel).read_bytes()).hexdigest() == digest, f"check verified M1 archive {rel}")
    else:
        assert das_dir is not None and host_archive_dir is not None
        artifacts_json = host_archive_dir.parent / "artifacts.json"
        if artifacts_json.is_file():
            artifacts = strict_json_loads(artifacts_json.read_text(encoding="utf-8"))
            if "libFullWasmSha256" in artifacts:
                require(sha256((host_archive_dir / "libnova_das_full.a").read_bytes()).hexdigest()
                        == artifacts["libFullWasmSha256"], "check host libnova_das_full.a digest")
            if "libUriparserWasmSha256" in artifacts:
                require(sha256((host_archive_dir / "libnova_das_uriparser.a").read_bytes()).hexdigest()
                        == artifacts["libUriparserWasmSha256"], "check host libnova_das_uriparser.a digest")
        bridge_src = out / "das_bridge_src"
        bridge_build = out / "das_bridge_build"
        bridge_src.mkdir(parents=True, exist_ok=True)
        (bridge_src / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.24)\n"
            "project(NovaBlindDasBridge LANGUAGES C CXX)\n"
            "set(NOVA_STRICT_WARNINGS ON)\n"
            "set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            "set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            "set(NOVA_BUILD_SCRIPT_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            f"set(CMAKE_SOURCE_DIR \"{ROOT.as_posix()}\")\n"
            f"include(\"{(ROOT / 'cmake/NovaFoundation.cmake').as_posix()}\")\n"
            "set(CMAKE_SOURCE_DIR \"${CMAKE_CURRENT_SOURCE_DIR}\")\n"
            "foreach(dir platform/core kernel scene reflection extension scripting modules/dascript)\n"
            f"    add_subdirectory(\"{(ROOT / 'engine').as_posix()}/${{dir}}\" \"engine/${{dir}}\" EXCLUDE_FROM_ALL)\n"
            "endforeach()\n",
            encoding="utf-8",
        )
        run("das_bridge_configure", "emcmake", "cmake", "-G", "Ninja", "-S", bridge_src, "-B", bridge_build,
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={das_dir.as_posix()}",
            f"-DNOVA_DAS_ARCHIVE_DIR={host_archive_dir.as_posix()}")
        run("das_bridge_build", "cmake", "--build", bridge_build, "--target", "nova_dascript", "--parallel", "6")
        vm = out / "das_wasm_stage"
        _stage_file(bridge_build / "engine/modules/dascript/libnova_dascript.a",
                    vm / "engine/modules/dascript/libnova_dascript.a")
        _stage_file(host_archive_dir / "libnova_das_full.a", vm / "archives/libnova_das_full.a")
        _stage_file(host_archive_dir / "libnova_das_uriparser.a", vm / "archives/libnova_das_uriparser.a")
        harness.write(out / "vm_archives.json", {
            "mode": "host_rebuilt_dascript",
            "dascriptDir": str(das_dir),
            "archiveDir": str(host_archive_dir),
            "sha256": {rel: sha256((vm / rel).read_bytes()).hexdigest() for rel in vm_archives},
        })

    require(re.search(r"\bv26\.\d+\.\d+\b", run("node", "node", "--version")), "Node version")
    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 2, "public headers")
    for source in [*headers, *MODULE.rglob("*.cpp"), *HERE.rglob("*.cpp")]:
        require(not re.search(
            r"std::(?!(?:atomic(?:_flag|_ref)?|memory_order_\w+|move|forward|exchange|swap|launder|declval|"
            r"initializer_list|nothrow|thread|mutex|unique_lock|lock_guard|condition_variable|"
            r"is_\w+|enable_if\w*|conditional\w*|remove_\w+|add_\w+|decay\w*|underlying_type\w*|"
            r"true_type|false_type|integral_constant|nullptr_t|size_t|ptrdiff_t|byte|numeric_limits)\b)|"
            r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|"
            r"memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>",
            source.read_text(encoding="utf-8")), source)
    results = {}
    for abi, compiler, version_re in (("wasm", "em++", r"\b3\.1\.\d+\b"),):
        print("Building", abi, flush=True)
        require(re.search(version_re, run(abi + "_version", compiler, "--version")), "compiler version")
        include = ["-I" + str(ROOT / "engine" / p) for p in
                   ("ai_probe", "scripting", "foundation", "scene", "kernel/core", "kernel/jobs", "platform/core")]
        for header in headers:
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n')
            trace = run(abi + "_" + header.stem + "_header", compiler, *FLAGS, *include, "-H", "-c", path,
                        "-o", f"{abi}_{header.stem}.o")
            require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|glfw3.h|GLES\w*|dascript|backends|rendering|ui)[/\\\s]?",
                                  trace, re.I), "platform dependency in " + header.name)
        build = out / abi
        # Compiling a development registration in a Shipping consumer must fail.
        for neg_name, neg_src, neg_token in (
            ("negative", '#include "ai_probe.hpp"\nnova::probe::LocalProbe entry;\n', "LocalProbe"),
            ("negative_world", '#include "ai_probe.hpp"\nstruct S : nova::probe::WorldStateSource {};\n', "WorldStateSource"),
        ):
            negative = out / f"{neg_name}.cpp"
            negative.write_text(neg_src, encoding="utf-8")
            try:
                run(abi + "_" + neg_name, compiler, *FLAGS, *include, "-DNOVA_SHIPPING=1", "-fsyntax-only", negative)
            except subprocess.CalledProcessError:
                require(neg_token in (out / (abi + "_" + neg_name + ".log")).read_text(errors="replace"),
                        f"shipping reason ({neg_token})")
                print(abi, f"Shipping rejected {neg_token} registration")
            else:
                raise RuntimeError(f"Shipping {neg_token} compiled")
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", MODULE, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_DAS_WASM={vm.as_posix()}")
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS,
            "nova_vm_probe", "--parallel", "6", "--verbose")
        require((build / "links.txt").read_text() == "nova_scripting;nova_input;nova_diagnostics", "direct links")
        commands = strict_json_loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        own = [item for item in commands if any(Path(item["file"]).resolve().is_relative_to(folder)
                                               for folder in (MODULE, HERE))]
        require(len(own) == 8, "translation unit count")
        for item in own:
            require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
        llvm_nm = shutil.which("llvm-nm")
        if llvm_nm:
            symbols = run("ai_probe_symbols", llvm_nm, "-C", build / "libnova_ai_probe.a")
            require(not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
                    "STL symbol in ai_probe")
        results[abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = abi + "_" + target
            text = run(label, "node", exe)
            if target != "nova_schema":
                print(text)
            results[abi].append(text)
            link = (build / (target + ".map")).read_text(errors="replace")
            require(not re.search(r"libnova_(?:platform_core|rhi|render_core|renderer_2d|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                                  link, re.I), label + " link map")
            if target == "nova_shipping":
                require("libnova_ai_probe.a" not in link, "Shipping linked probe")
            script = ("const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                      "console.log(JSON.stringify(WebAssembly.Module.imports(m)))")
            imports = strict_json_loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            require(all(item.get("module") in {"env", "wasi_snapshot_preview1"}
                        and item["name"] in {"abort", "exit", "proc_exit", "__assert_fail",
                                             "__handle_stack_overflow", "emscripten_memcpy_big",
                                             "emscripten_memcpy_js", "emscripten_resize_heap",
                                             "fd_write", "fd_close", "fd_seek"}
                        for item in imports), imports)
        require(results[abi][0].splitlines() == [*(f"PASS PROBE-0{i}" for i in range(1, 8)),
                                                "ACTIVE count=0 bytes=0"], abi)
        require(results[abi][1:3] == ["PURITY leaks=0", "SHIPPING disabled"], abi)
    programs = {"wasm": ["node", out / "wasm/nova_ai_probe_tests.js"],
                "vm": ["node", out / "wasm/nova_vm_probe.js"]}
    require(run("vm_suite", *programs["vm"]) == results["wasm"][0], "locked interpreter mismatch")
    schema = strict_json_loads(results["wasm"][3])
    harness.write(out / "api_schema.json", schema)
    prepared = harness.prepare(out, schema)
    reference = None
    for label, command in programs.items():
        result = harness.exercise(out, label, command, env, prepared)
        if reference is None:
            reference = result
        require(reference == result, f"candidate trace mismatch {label}")
        print(f"{label} rounds=7 autonomous=1 assisted=1 unfinished=5", flush=True)
    print("PASS BLIND-01 signatures=3 VM examples=3")
    print("PASS BLIND-02 public=2 leakage=0 deliberate=2")
    print("PASS BLIND-03 trials=5 rounds=7 reference=pass identical state, layout and PNG traces")
    print("PASS headers=2 target=wasm Shipping disabled wasm imports clean")


if __name__ == "__main__":
    main()
