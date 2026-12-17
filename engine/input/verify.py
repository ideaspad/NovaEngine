"""Isolated dual-target acceptance for TASK-004-01."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_input_tests", "nova_input_purity_probe")


def require(value, detail):
    if not value:
        raise RuntimeError(detail)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        result = subprocess.run(cmd, cwd=out, env=env, timeout=240, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    require("26.8.1" in run("node", "node", "--version"), "Node version")
    headers = sorted(HERE.glob("*.hpp"))
    for source in [*headers, *HERE.rglob("*.cpp")]:
        require(not re.search(r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread)\b)|"
                              r"#include\s*<(vector|map|array|string|memory|algorithm|span)>",
                              source.read_text()), source)
    results = {}
    for abi, compiler, version in (("native", "g++", "15.1.0"), ("wasm", "em++", "3.1.41")):
        wasm = abi == "wasm"
        print("Building", abi, flush=True)
        require(version in run(abi + "_version", compiler, "--version"), "compiler version")
        include = ["-I" + str(ROOT / "engine" / p) for p in
                   ("input", "foundation", "camera/2d")]
        for header in headers:
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n')
            trace = run(abi + "_" + header.stem + "_header", compiler, *FLAGS, *include, "-H", "-c", path,
                        "-o", f"{abi}_{header.stem}.o")
            require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|glfw3.h|GLES\w*|scripting|backends|scene|rendering|platform|ui)[/\\\s]?",
                                  trace, re.I), "platform dependency in " + header.name)
        build = out / abi
        prefix = ["emcmake"] if wasm else []
        options = [] if wasm else ["-DCMAKE_CXX_COMPILER=g++"]
        run(abi + "_configure", *prefix, "cmake", "-G", "Ninja", "-S", HERE, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *options)
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", "6", "--verbose")
        require((build / "input_links.txt").read_text() == "nova_foundation;nova_camera_2d", "direct links")
        commands = json.loads((build / "compile_commands.json").read_text())
        for item in commands:
            if Path(item["file"]).resolve().is_relative_to(HERE):
                require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
        if not wasm:
            symbols = run("input_symbols", "nm", "-C", build / "libnova_input.a")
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
                imports = json.loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
                require(all(item["name"] in {"exit", "__handle_stack_overflow", "emscripten_memcpy_big",
                                             "emscripten_resize_heap", "fd_write", "fd_close", "fd_seek"}
                            for item in imports), imports)
        require("NOVA_INPUT_TESTS groups=9" in results[abi][0] and results[abi][1] == "NOVA_INPUT_PURITY ok", abi)
    require(results["native"] == results["wasm"], "normalized output mismatch")
    print("PASS headers=4 targets=2 identical normalized outputs, native imports clean")


if __name__ == "__main__":
    main()
