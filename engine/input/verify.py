"""Isolated acceptance verifier for NovaEngine Input module (TASK-004-01 / WP-05)."""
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
import sys

sys.dont_write_bytecode = True

REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
DEFAULT_SUBPROCESS_TIMEOUT = 240

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_input_tests", "nova_input_purity_probe")
INPUT_SOURCES = ("key_codes.cpp", "raw_events.cpp", "action_map.cpp", "input_router.cpp")
CAMERA_SOURCES = ("screen_adapter.cpp", "camera2d_controller.cpp", "camera2d_system.cpp")
EXPECTED_GROUPS = 12
ALLOWED_WASM_IMPORTS = {
    "exit",
    "__assert_fail",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(value, detail):
    if not value:
        raise RuntimeError(detail)


def _validate_timeout(timeout):
    if (isinstance(timeout, bool) or not isinstance(timeout, (int, float))
            or not math.isfinite(timeout) or timeout <= 0):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _is_reparse_or_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & FILE_ATTRIBUTE_REPARSE_POINT)


def validate_output_dir(raw_output, forbidden_roots) -> Path:
    raw_str = os.fspath(raw_output)
    if not isinstance(raw_str, str) or not raw_str or not raw_str.strip():
        raise RuntimeError("output directory must be a non-empty path")
    if "\x00" in raw_str or any(ord(ch) < 32 or ord(ch) == 127 for ch in raw_str):
        raise RuntimeError("output directory contains disallowed control or NUL characters")
    raw_path = Path(raw_str)
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise RuntimeError(f"output directory contains invalid colon or ADS syntax: {raw_str}")
    prefix = Path(raw_path.anchor) if raw_path.is_absolute() else Path.cwd()
    rel_parts = raw_path.parts[1:] if raw_path.is_absolute() else raw_path.parts
    for part in rel_parts:
        if part == ".":
            continue
        if part == "..":
            prefix = prefix.parent
            continue
        prefix = prefix / part
        if _is_reparse_or_link(prefix):
            raise RuntimeError(f"output directory must not traverse symlink or junction: {prefix}")
    candidate = Path(os.path.abspath(raw_str))
    anchor = Path(candidate.anchor) if candidate.anchor else None
    for current in (candidate, *candidate.parents):
        if anchor is not None and current == anchor:
            break
        if sys.platform == "darwin" and str(current) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_or_link(current):
            raise RuntimeError(f"output directory must not use symlink or junction: {current}")
    if candidate.exists() and not candidate.is_dir():
        raise RuntimeError(f"output path exists and is not a directory: {candidate}")
    resolved = candidate.resolve(strict=False)
    for path_item in (candidate, resolved):
        if (path_item == path_item.parent
                or (path_item.anchor and path_item == Path(path_item.anchor))
                or len(path_item.parts) <= 1):
            raise RuntimeError(f"output directory must not be a filesystem or drive root: {path_item}")
    for forbidden in forbidden_roots:
        for forbidden_root in (forbidden, forbidden.resolve()):
            for path_item in (candidate, resolved):
                if path_item.is_relative_to(forbidden_root):
                    raise RuntimeError(f"use an out-of-tree directory outside {forbidden_root}: {path_item}")
                if forbidden_root.is_relative_to(path_item):
                    raise RuntimeError(f"output directory must not be an ancestor of {forbidden_root}: {path_item}")
    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte is not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token):
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def parse_json_strict(text, *, context="JSON"):
    if not isinstance(text, str):
        raise ValueError(f"{context}: expected JSON string")
    if "\x00" in text:
        raise ValueError(f"{context}: NUL byte is not allowed in JSON")
    try:
        return json.loads(
            text,
            object_pairs_hook=_unique_json_object,
            parse_constant=_reject_json_constant,
            parse_float=_strict_json_float,
        )
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{context}: invalid JSON: {exc}") from exc


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--abi", choices=("auto", "wasm", "native", "both"), default="auto")
    args = parser.parse_args()
    out = validate_output_dir(args.output, [ROOT])
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    def which(tool):
        return shutil.which(tool, path=env.get("PATH"))

    def run(name, *cmd_args, timeout=DEFAULT_SUBPROCESS_TIMEOUT):
        _validate_timeout(timeout)
        cmd = list(map(str, cmd_args))
        cmd[0] = which(cmd[0]) or cmd[0]
        if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        try:
            result = subprocess.run(
                cmd,
                cwd=out,
                env=env,
                shell=False,
                timeout=timeout,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
            )
        except subprocess.TimeoutExpired as exc:
            partial = exc.stdout if isinstance(exc.stdout, bytes) else (exc.stdout or "").encode("utf-8", "replace")
            (out / (name + ".log")).write_bytes(partial + f"\nTIMEOUT after {timeout}s\n".encode("utf-8"))
            raise
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    node_ver = run("node", "node", "--version")
    require(node_ver.startswith("v"), f"unexpected Node version: {node_ver}")
    headers = sorted(HERE.glob("*.hpp"))
    for source in [*headers, *HERE.rglob("*.cpp")]:
        require(not re.search(r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread)\b)|"
                              r"#include\s*<(vector|map|array|string|memory|algorithm|span)>",
                              source.read_text(encoding="utf-8")), source)

    has_cmake = bool(which("cmake") and which("ninja"))
    has_native = bool(which("g++"))
    if args.abi == "both":
        abis = (("native", "g++"), ("wasm", "em++"))
    elif args.abi == "native":
        abis = (("native", "g++"),)
    elif args.abi == "wasm":
        abis = (("wasm", "em++"),)
    else:
        abis = (("native", "g++"), ("wasm", "em++")) if has_native else (("wasm", "em++"),)

    results = {}
    for abi, compiler in abis:
        wasm = abi == "wasm"
        print("Building", abi, flush=True)
        comp_ver = run(abi + "_version", compiler, "--version")
        require(bool(comp_ver), f"missing {compiler} version")
        include = ["-I" + str(ROOT / "engine" / p) for p in ("input", "foundation", "camera/2d")]
        def check_header(header):
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
            trace = run(abi + "_" + header.stem + "_header", compiler, *FLAGS, *include, "-H", "-c", path,
                        "-o", f"{abi}_{header.stem}.o")
            require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|glfw3.h|GLES\w*|scripting|backends|scene|rendering|platform|ui)[/\\\s]?",
                                  trace, re.I), "platform dependency in " + header.name)

        with ThreadPoolExecutor(max_workers=4) as pool:
            for fut in [pool.submit(check_header, h) for h in headers]:
                fut.result()
        build = out / abi
        build.mkdir(parents=True, exist_ok=True)
        if has_cmake:
            prefix = ["emcmake"] if wasm else []
            options = [] if wasm else ["-DCMAKE_CXX_COMPILER=g++"]
            run(abi + "_configure", *prefix, "cmake", "-G", "Ninja", "-S", HERE, "-B", build,
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *options)
            run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", "6", "--verbose")
            require((build / "input_links.txt").read_text(encoding="utf-8") == "nova_foundation;nova_camera_2d",
                    "direct links")
            commands = parse_json_strict(
                (build / "compile_commands.json").read_text(encoding="utf-8"),
                context="compile_commands.json",
            )
            require(
                isinstance(commands, list) and all(isinstance(item, dict) for item in commands),
                "compile_commands.json must be a list of objects",
            )
            for item in commands:
                if Path(item["file"]).resolve().is_relative_to(HERE):
                    require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
        else:
            # Direct compiler fallback when CMake/Ninja are absent on the host.
            obj_dir = build / "obj"
            obj_dir.mkdir(parents=True, exist_ok=True)
            input_objs = [obj_dir / (Path(src).stem + ".o") for src in INPUT_SOURCES]
            fnd_obj = obj_dir / "nova_foundation.o"
            cam_objs = [obj_dir / (Path(src).stem + ".o") for src in CAMERA_SOURCES]
            test_srcs = {
                "nova_input_tests": HERE / "tests" / "test_input.cpp",
                "nova_input_purity_probe": HERE / "tests" / "purity_probe.cpp",
            }
            test_objs = {t: obj_dir / (t + ".o") for t in TARGETS}
            compile_jobs = [
                *((f"{abi}_cc_{Path(src).stem}", HERE / src, obj) for src, obj in zip(INPUT_SOURCES, input_objs)),
                (f"{abi}_cc_foundation", ROOT / "engine" / "foundation" / "nova_foundation.cpp", fnd_obj),
                *((f"{abi}_cc_{Path(src).stem}", ROOT / "engine" / "camera" / "2d" / src, obj)
                  for src, obj in zip(CAMERA_SOURCES, cam_objs)),
                *((f"{abi}_cc_{t}", test_srcs[t], test_objs[t]) for t in TARGETS),
            ]
            with ThreadPoolExecutor(max_workers=4) as pool:
                futs = [pool.submit(run, lbl, compiler, *FLAGS, *include, "-c", src, "-o", obj)
                        for lbl, src, obj in compile_jobs]
                for fut in futs:
                    fut.result()

            ar_tool = ("emar" if which("emar") else "llvm-ar") if wasm else "ar"
            lib_input = build / "libnova_input.a"
            if lib_input.exists():
                lib_input.unlink()
            run(f"{abi}_ar_input", ar_tool, "rcs", lib_input, *input_objs)

            support_objs = [fnd_obj, *cam_objs]
            link_extra = (
                ["-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1", "-sSTACK_OVERFLOW_CHECK=2"]
                if wasm
                else ["-static-libgcc", "-static-libstdc++", "-Wl,--no-insert-timestamp", "-lkernel32", "-lmsvcrt"]
            )
            for target in TARGETS:
                exe = build / (target + (".js" if wasm else ".exe"))
                run(f"{abi}_link_{target}", compiler, "-O2", f"-Wl,-Map={build / (target + '.map')}",
                    *link_extra, test_objs[target], lib_input, *support_objs, "-o", exe)

        nm_tool = ("llvm-nm" if which("llvm-nm") else "emnm") if wasm else "nm"
        if which(nm_tool):
            symbols = run(abi + "_input_symbols", nm_tool, "-C", build / "libnova_input.a")
            require(not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
                    "STL symbol in input")

        results[abi] = []
        for target in TARGETS:
            exe = build / (target + (".js" if wasm else ".exe"))
            label = abi + "_" + target
            text = run(label, *(["node"] if wasm else []), exe)
            print(text)
            results[abi].append(text)
            link = (build / (target + ".map")).read_text(errors="replace")
            require(not re.search(r"libnova_(?:kernel|jobs|platform_core|rhi|scene|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                                  link, re.I), label + " link map")
            if not wasm:
                report = run(label + "_imports", "objdump", "-p", exe)
                imports = set(re.findall(r"DLL Name:\s*(\S+)", report.lower(), re.I))
                require(imports == {"kernel32.dll", "msvcrt.dll"}, imports)
            else:
                script = ("const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                          "console.log(JSON.stringify(WebAssembly.Module.imports(m)))")
                imports = parse_json_strict(
                    run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")),
                    context=label + "_imports",
                )
                require(
                    isinstance(imports, list)
                    and all(isinstance(item, dict) and isinstance(item.get("name"), str) for item in imports),
                    "invalid wasm imports JSON",
                )
                require(all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports), imports)
        require(f"NOVA_INPUT_TESTS groups={EXPECTED_GROUPS}" in results[abi][0] and
                results[abi][1] == "NOVA_INPUT_PURITY ok", abi)
    if "native" in results and "wasm" in results:
        require(results["native"] == results["wasm"], "normalized output mismatch")
    print(f"PASS headers={len(headers)} targets=2 abis={','.join(results.keys())} groups={EXPECTED_GROUPS}")


if __name__ == "__main__":
    main()
