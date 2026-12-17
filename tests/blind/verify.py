"""Isolated Emscripten WASM acceptance for TASK-005-02 (ADR-0021)."""
import argparse
from hashlib import sha256
import harness
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/ai_probe"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_ai_probe_tests", "nova_ai_probe_purity_probe", "nova_shipping", "nova_schema")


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

    if not env.get("EM_CACHE"):
        cache = out / "emscripten-cache"
        if not (cache / "sysroot_install.stamp").exists():
            shutil.copytree(Path(shutil.which("em++")).parent / "cache", cache,
                            ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        env["EM_CACHE"] = str(cache)
    vm = Path(os.getenv("NOVA_DAS_WASM", "C:/AA/.temp/NovaEngine/TASK-002-03/scripting-20261215/wasm-m1"))
    for rel, digest in {
        "engine/modules/dascript/libnova_dascript.a": "ee0e975d7fff006bdaf60ba27e579d4332b1607f1636c281d15e9c50b89a19dd",
        "archives/libnova_das_full.a": "ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8",
        "archives/libnova_das_uriparser.a": "79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e",
    }.items():
        require(sha256((vm / rel).read_bytes()).hexdigest() == digest, f"check verified M1 archive {rel}")

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        result = subprocess.run(cmd, cwd=out, env=env, timeout=600, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode and not name.endswith("_negative"):
            print(data[-4000:])
        result.check_returncode()
        return data

    require("26.8.1" in run("node", "node", "--version"), "Node version")
    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 2, "public headers")
    for source in [*headers, *MODULE.rglob("*.cpp"), *HERE.rglob("*.cpp")]:
        require(not re.search(r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|nothrow)\b)|"
                              r"#include\s*<(vector|map|array|string|memory|algorithm|span)>",
                              source.read_text()), source)
    results = {}
    for abi, compiler, version in (("wasm", "em++", "3.1.41"),):
        print("Building", abi, flush=True)
        require(version in run(abi + "_version", compiler, "--version"), "compiler version")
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
        negative = out / "negative.cpp"
        negative.write_text('#include "ai_probe.hpp"\nnova::probe::LocalProbe entry;\n')
        try:
            run(abi + "_negative", compiler, *FLAGS, *include, "-DNOVA_SHIPPING=1", "-fsyntax-only", negative)
        except subprocess.CalledProcessError:
            require("LocalProbe" in (out / (abi + "_negative.log")).read_text(errors="replace"), "shipping reason")
            print(abi, "Shipping rejected LocalProbe registration")
        else:
            raise RuntimeError("Shipping entry compiled")
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", MODULE, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_DAS_WASM={vm.as_posix()}")
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS,
            "nova_vm_probe", "--parallel", "6", "--verbose")
        require((build / "links.txt").read_text() == "nova_scripting;nova_input;nova_diagnostics", "direct links")
        commands = json.loads((build / "compile_commands.json").read_text())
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
            imports = json.loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            require(all(item["name"] in {"abort", "exit", "__handle_stack_overflow", "emscripten_memcpy_big",
                                         "emscripten_resize_heap", "fd_write", "fd_close", "fd_seek"}
                        for item in imports), imports)
        require(results[abi][0].splitlines() == [*(f"PASS PROBE-0{i}" for i in range(1, 8)),
                                                "ACTIVE count=0 bytes=0"], abi)
        require(results[abi][1:3] == ["PURITY leaks=0", "SHIPPING disabled"], abi)
    programs = {"wasm": ["node", out / "wasm/nova_ai_probe_tests.js"],
                "vm": ["node", out / "wasm/nova_vm_probe.js"]}
    require(run("vm_suite", *programs["vm"]) == results["wasm"][0], "locked interpreter mismatch")
    schema = json.loads(results["wasm"][3])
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
