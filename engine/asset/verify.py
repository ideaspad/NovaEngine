"""Isolated Emscripten WASM acceptance for engine/asset/ (RFC-0012 G05 / ADR-0021)."""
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
CORE_HEADERS = ("asset.hpp", "asset_manager.hpp", "bundle.hpp", "presentation_catalog.hpp")
GPU_BRIDGE_HEADERS = ("texture_hydrator.hpp", "hydration.hpp")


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


def discover_emscripten_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if not shutil.which("em++", path=env.get("PATH")):
        dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
        dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
        dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
        if (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            env["PATH"] = f"{dotnet_sdk / 'emscripten'}{os.pathsep}{dotnet_sdk / 'bin'}{os.pathsep}" + env.get("PATH", "")
            if not env.get("EM_CONFIG") and dotnet_cache.is_dir():
                cfg = out / "emconfig.py"
                node_js = shutil.which("node", path=env.get("PATH")) or "node"
                cfg.write_text(
                    f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                    f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                    f"NODE_JS = r'{node_js}'\n"
                    f"CACHE = r'{dotnet_cache}'\n"
                    f"FROZEN_CACHE = True\n",
                    encoding="ascii",
                )
                env["EM_CONFIG"] = str(cfg)
                env["EM_CACHE"] = str(dotnet_cache)
                env["EM_FROZEN_CACHE"] = "1"
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        seed_sdk(em_cache)
        env["EM_CACHE"] = str(em_cache)
    return env


def build_direct_empp(out: Path, build: Path, run):
    build.mkdir(parents=True, exist_ok=True)
    inc_core = ["-I" + str(ROOT / "engine" / p) for p in ("asset", "foundation")]
    inc_rhi = [*inc_core, "-I" + str(ROOT / "engine/rendering/rhi")]
    objs_core = []
    for name, src in (
        ("nova_foundation.o", ROOT / "engine/foundation/nova_foundation.cpp"),
        ("asset_manager.o", HERE / "asset_manager.cpp"),
        ("bundle.o", HERE / "bundle.cpp"),
        ("presentation_catalog.o", HERE / "presentation_catalog.cpp"),
    ):
        obj = build / name
        run("cc_" + name, "em++", *FLAGS, *inc_core, "-c", src, "-o", obj)
        objs_core.append(obj)
    asset_lib = build / "libnova_asset.a"
    run("ar_asset", "emar", "rcs", asset_lib, build / "asset_manager.o", build / "bundle.o", build / "presentation_catalog.o")
    (build / "asset_links.txt").write_text("nova_foundation", encoding="utf-8")

    # Build pure asset probe (zero RHI, zero Scene!).
    run(
        "link_purity",
        "em++",
        *FLAGS,
        *inc_core,
        HERE / "tests/purity_probe.cpp",
        asset_lib,
        build / "nova_foundation.o",
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sSTACK_OVERFLOW_CHECK=2",
        f"-Wl,-Map={build / 'nova_asset_purity_probe.map'}",
        "-o",
        build / "nova_asset_purity_probe.js",
    )

    # Build RHI core + NullDevice strictly for nova_asset_tests (TextureHydrator GPU bridge test).
    rhi_root = ROOT / "engine/rendering/rhi"
    rhi_srcs = sorted(
        p for p in rhi_root.rglob("*.cpp")
        if "tests" not in p.parts and "vulkan" not in p.parts and "webgl2" not in p.parts
    )
    rhi_objs = []
    for idx, src in enumerate(rhi_srcs):
        obj = build / f"rhi_{idx}_{src.stem}.o"
        run(f"cc_rhi_{idx}", "em++", *FLAGS, *inc_rhi, "-c", src, "-o", obj)
        rhi_objs.append(obj)
    run(
        "link_tests",
        "em++",
        *FLAGS,
        *inc_rhi,
        HERE / "tests/test_asset.cpp",
        asset_lib,
        *rhi_objs,
        build / "nova_foundation.o",
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sSTACK_OVERFLOW_CHECK=2",
        "-sALLOW_MEMORY_GROWTH=1",
        f"-Wl,-Map={build / 'nova_asset_tests.map'}",
        "-o",
        build / "nova_asset_tests.js",
    )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)
    env = discover_emscripten_env(out)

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

    node_ver = run("node", "node", "--version")
    require(node_ver.startswith("v"), "Node version: " + node_ver)
    headers = sorted(HERE.glob("*.hpp"))
    for source in [*headers, *HERE.rglob("*.cpp")]:
        require(
            not re.search(
                r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|this_thread)\b)|"
                r"#include\s*<(vector|map|array|string|memory|algorithm|span)>",
                source.read_text(encoding="utf-8"),
            ),
            source,
        )

    abi, compiler = "wasm", "em++"
    print("Building", abi, flush=True)
    em_ver = run(abi + "_version", compiler, "--version")
    require("emcc" in em_ver.lower() or "3." in em_ver, "compiler version: " + em_ver)

    # Verify core asset headers compile cleanly with ONLY asset + foundation includes (ZERO scene/rhi!).
    inc_core = ["-I" + str(ROOT / "engine" / p) for p in ("asset", "foundation")]
    for hname in CORE_HEADERS:
        path = out / (Path(hname).stem + "_header.cpp")
        path.write_text(f'#include "{hname}"\n', encoding="utf-8")
        trace = run(abi + "_" + Path(hname).stem + "_header", compiler, *FLAGS, *inc_core, "-H", "-c", path,
                    "-o", f"{abi}_{Path(hname).stem}.o")
        require(
            not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|rhi|kernel|platform|scripting|backends|ui)[/\\\s]?",
                          trace, re.I),
            "forbidden upward/platform dependency in core header " + hname,
        )

    # Verify separated GPU bridge headers compile cleanly with asset + foundation + rhi (ZERO scene/kernel/platform/OS).
    inc_gpu = [*inc_core, "-I" + str(ROOT / "engine/rendering/rhi")]
    for hname in GPU_BRIDGE_HEADERS:
        path = out / (Path(hname).stem + "_header.cpp")
        path.write_text(f'#include "{hname}"\n', encoding="utf-8")
        trace = run(abi + "_" + Path(hname).stem + "_header", compiler, *FLAGS, *inc_gpu, "-H", "-c", path,
                    "-o", f"{abi}_{Path(hname).stem}.o")
        require(
            not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|kernel|platform|scripting|backends|ui)[/\\\s]?",
                          trace, re.I),
            "forbidden dependency in GPU bridge header " + hname,
        )

    build = out / abi
    has_cmake_ninja = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))
    if has_cmake_ninja:
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", HERE, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"), "--verbose")
        commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        for item in commands:
            if Path(item["file"]).resolve().is_relative_to(HERE):
                require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
    else:
        build_direct_empp(out, build, run)

    require((build / "asset_links.txt").read_text(encoding="utf-8").strip() == "nova_foundation",
            "nova_asset core must link ONLY nova_foundation")
    symbols = run("asset_symbols", "llvm-nm", "-C", build / "libnova_asset.a")
    require(not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
            "STL symbol in asset")
    require(not re.search(r"nova::(?:rhi|scene)::", symbols), "RHI or Scene symbol leaked into libnova_asset.a")

    results = []
    for target in TARGETS:
        exe = build / (target + ".js")
        label = abi + "_" + target
        text = run(label, "node", exe)
        print(text)
        results.append(text)
        link = (build / (target + ".map")).read_text(errors="replace")
        require(not re.search(r"libnova_(?:scene|kernel|platform_core|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                              link, re.I), label + " link map")
        if target == "nova_asset_purity_probe":
            require(not re.search(r"libnova_rhi\.a\(|nova::rhi::", link, re.I),
                    "RHI symbol leaked into nova_asset_purity_probe")
    require("NOVA_ASSET_TESTS groups=12" in results[0] and results[1] == "NOVA_ASSET_PURITY ok", abi)
    print(f"PASS headers={len(headers)} targets={len(TARGETS)} abi=wasm32 symbols_clean=1")


if __name__ == "__main__":
    main()
