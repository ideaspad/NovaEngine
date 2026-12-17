"""Isolated Emscripten WASM acceptance for engine/asset/ (ADR-0021)."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()
TARGETS = ("nova_asset_tests", "nova_asset_purity_probe")


def require(value, detail):
    if not value:
        raise RuntimeError(detail)


def seed_sdk(em_cache: Path):
    empp = shutil.which("em++")
    if not empp or (em_cache / "sysroot_install.stamp").is_file():
        return
    src_cache = Path(empp).resolve().parent / "cache"
    if not src_cache.is_dir():
        return
    for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
        src_item = src_cache / item_name
        dst_item = em_cache / item_name
        if src_item.is_dir():
            shutil.copytree(src_item, dst_item, dirs_exist_ok=True)
        elif src_item.is_file():
            shutil.copy2(src_item, dst_item)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)
    em_cache_raw = os.environ.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em_cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    seed_sdk(em_cache)
    env = dict(
        os.environ,
        TEMP=str(out),
        TMP=str(out),
        EM_CACHE=str(em_cache),
        PYTHONDONTWRITEBYTECODE="1",
    )

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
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
                              source.read_text(encoding="utf-8")), source)

    abi, compiler, version = "wasm", "em++", "3.1.41"
    print("Building", abi, flush=True)
    require(version in run(abi + "_version", compiler, "--version"), "compiler version")
    include = ["-I" + str(ROOT / "engine" / p) for p in
               ("asset", "foundation", "scene", "rendering/rhi", "kernel/core", "kernel/jobs", "platform/core")]
    for header in headers:
        path = out / (header.stem + "_header.cpp")
        path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
        trace = run(abi + "_" + header.stem + "_header", compiler, *FLAGS, *include, "-H", "-c", path,
                    "-o", f"{abi}_{header.stem}.o")
        require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|glfw3.h|GLES\w*|scripting|backends|ui)[/\\\s]?",
                              trace, re.I), "platform dependency in " + header.name)
    build = out / abi
    run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", HERE, "-B", build,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")
    run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", "6", "--verbose")
    require((build / "asset_links.txt").read_text(encoding="utf-8") == "nova_foundation;nova_scene;nova_rhi",
            "direct links")
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    for item in commands:
        if Path(item["file"]).resolve().is_relative_to(HERE):
            require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
    symbols = run("asset_symbols", "llvm-nm", "-C", build / "libnova_asset.a")
    require(not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
            "STL symbol in asset")
    results = []
    for target in TARGETS:
        exe = build / (target + ".js")
        label = abi + "_" + target
        text = run(label, "node", exe)
        print(text)
        results.append(text)
        link = (build / (target + ".map")).read_text(errors="replace")
        require(not re.search(r"libnova_(?:kernel|platform_core|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                              link, re.I), label + " link map")
    require("NOVA_ASSET_TESTS groups=12" in results[0] and results[1] == "NOVA_ASSET_PURITY ok", abi)
    print(f"PASS headers={len(headers)} targets={len(TARGETS)} abi=wasm32 symbols_clean=1")


if __name__ == "__main__":
    main()
