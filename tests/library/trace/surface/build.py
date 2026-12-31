"""Relocate one development SDK and build the resize consumer without opening a device."""

import argparse
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
TRACE = HERE.parent
sys.path.insert(0, str(TRACE.parent / "resources"))
import run_isolated as shared
from run_isolated import ROOT, digest, inventory, read, require, write


def sources(target):
    files = [HERE / name for name in ("CMakeLists.txt", "case.hpp", "case.cpp", target + ".cpp")]
    files.extend(TRACE / name for name in ("app.hpp", "app.cpp", "frame.cpp", "scene.cpp", "hud.cpp"))
    files.extend(TRACE.parent / "resources/project" / name for name in ("io.hpp", "io.cpp"))
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def products(target, build):
    names = ["nova_surface.exe"] if target == "windows" else ["nova_surface.js", "nova_surface.wasm"]
    return {name: digest(build / name) for name in [*names, "nova_surface.map"]}


def verify(target, build):
    """Check the same installed bytes, source tree, commands and executable on each replay."""
    receipt = build.parent / "surface.json"
    data = read(receipt)
    require(data["target"] == target and data["builder"] == digest(Path(__file__)), "changed surface builder")
    require(data["sources"] == sources(target) == inventory(build.parent / "source"), "changed surface source")
    require(data["sdk"] == inventory(build.parent / "sdk"), "changed surface SDK")
    require(data["commands"] == digest(build.parent / "commands.jsonl"), "changed surface commands")
    require(data["products"] == products(target, build), "changed surface product")
    return digest(receipt)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=("windows", "web"), required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation for Windows")
    for key in ("sdk", "out", "node", "emscripten", "cache"):
        parser.add_argument("--" + key, type=Path, required=key in ("sdk", "out"))
    args = parser.parse_args()
    if args.vs_root and (args.target != "windows" or not args.vs_root.is_absolute()):
        parser.error("--vs-root requires an absolute Windows toolchain path and cannot be used with Web")
    args.sdk = args.sdk.resolve(strict=True)
    out = args.out.resolve()
    tools = [args.node, args.emscripten, args.cache]
    if (args.target == "web") != all(tools) or (args.target == "windows" and any(tools)):
        parser.error("only Web requires --node, --emscripten and --cache together")
    if out.exists() or any(out.is_relative_to(p.resolve()) for p in (ROOT, args.sdk, *tools) if p):
        parser.error("--out must be a fresh directory outside the checkout, input SDK and tools")
    args.out = out
    pins = read(args.sdk.parent / "sdk.json")
    require(pins == inventory(args.sdk), "changed input SDK")
    files = sources(args.target)
    sdk, source, build = out / "sdk", out / "source", out / "build"
    out.mkdir(parents=True)
    shutil.copytree(args.sdk, sdk)
    require(inventory(sdk) == pins, "invalid SDK relocation")
    for rel in files:
        (source / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / rel, source / rel)
    require(inventory(source) == files, "source changed during relocation")

    if args.target == "web":
        from run_web import WasmBuild
        args.node, args.emscripten, args.cache = (p.resolve(strict=True) for p in tools)
        wasm = WasmBuild(args)
        run = wasm.run
        flags = wasm.flags
    else:
        run = shared.embed.Run(out, vs_root=args.vs_root)
        flags = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    packages = {"NovaRuntime": "runtime", "NovaWorld": "world", "NovaResources": "resources",
                "NovaGraphics": "graphics/dev", "NovaTrace": "trace/dev"}
    dirs = [f"-D{name}_DIR:PATH={(sdk / part / 'lib/cmake' / name).as_posix()}" for name, part in packages.items()]
    run("configure", "cmake", "-S", source / HERE.relative_to(ROOT), "-B", build, *flags, *dirs)
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    require(all(option[2:] in cache for option in dirs), "wrong SDK package")
    run("build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    commands = run("link", "ninja", "-C", build, "-t", "commands", "nova_surface")
    normalized = commands.replace("\\", "/").casefold()
    for path in (ROOT, args.sdk):
        require(path.as_posix().casefold() + "/" not in normalized, f"unexpected build input {path}")
    require(inventory(args.sdk) == pins, "input SDK changed during build")
    write(out / "surface.json", dict(target=args.target, builder=digest(Path(__file__)), sources=files, sdk=pins,
                                     commands=digest(out / "commands.jsonl"), products=products(args.target, build)))
    print("Verified surface build", verify(args.target, build))


if __name__ == "__main__":
    main()

