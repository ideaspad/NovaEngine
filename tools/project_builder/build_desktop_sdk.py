"""Build a relocatable Windows or Web SDK from the engine source tree."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WINDOWS_HOOK = HERE / "windows_sdk.cmake"
sys.path.insert(0, str(HERE))
from nova_builder import library_distribution, platform as builder, platform_web
from nova_builder.cmake_work import cmake_work


def components(sdk, hostfxr=None, *, halo_source=None, windows_hook=WINDOWS_HOOK):
    """Use exact installed package paths. Do not discover a previous SDK on the host."""
    for name, directory, options in _components(sdk, hostfxr, halo_source):
        if hostfxr:
            hook = HERE / "nova_builder/library_runtime.cmake" if name == "runtime" else windows_hook
            options.append(f"-DCMAKE_PROJECT_INCLUDE={hook.as_posix()}")
        yield name, directory, options


def _components(sdk, hostfxr, halo_source):
    def package(name, directory):
        return f"-D{name}_DIR={(sdk / directory / 'lib/cmake' / name).as_posix()}"

    runtime = package("NovaRuntime", "runtime")
    world = package("NovaWorld", "world")
    # Only the compatibility caller supplies a V05 module. The SDK producer
    # has no sample path to search for if that input is absent.
    halo = [package("NovaHalo", "ship")] if halo_source else []
    modules = package("NovaModules", "modules")
    yield "runtime", "cmake/library", []
    yield "modules", "engine/extension/package", [runtime]
    if halo_source:
        yield "ship", halo_source, [modules, "-DNOVA_HALO_DEVELOPMENT=OFF"]
    language_options = halo or ["-DNOVA_LANGUAGE_HALO=OFF"]
    yield "language", "engine/scripting/language", [runtime, *language_options]
    yield "world", "engine/scene/library", [runtime, "-DNOVA_WORLD_UPDATES=OFF"]
    if hostfxr:
        yield "coreclr", "engine/modules/coreclr", [
            runtime, *halo, package("NovaLanguage", "language"), f"-DHOSTFXR_INCLUDE={hostfxr.as_posix()}"]
    for profile, directory, shipping in (("dev", "resources", "OFF"), ("ship", "resources/ship", "ON")):
        yield directory, "engine/asset/library", [runtime, world, "-DNOVA_RESOURCES_WORLD=ON",
                                                 f"-DNOVA_RESOURCES_SHIPPING_STRIP={shipping}"]
        yield "graphics/" + profile, "engine/rendering/library", [
            runtime, world, package("NovaResources", directory), f"-DNOVA_SHIPPING={shipping}",
            "-DNOVA_GRAPHICS_TESTS=OFF", "-DNOVA_GRAPHICS_TRACE=OFF"]


def check_windows_runtime(runtime):
    archive = library_distribution.ARCHIVES["windows"]
    name = f"runtime/windows/{archive}"
    library_distribution.check_paths(library_distribution.read_file(runtime / archive, name), name)


def msvc_compiler_flag():
    # CMake's compiler search can abort in a non-ASCII working directory.
    compiler = shutil.which("cl.exe")
    if not compiler or ";" in compiler:
        raise ValueError("expected cl.exe on PATH in an MSVC x64 developer environment")
    return f"-DCMAKE_CXX_COMPILER:FILEPATH={Path(compiler).resolve(strict=True).as_posix()}"


def build(target, out, jobs, *, hostfxr=None, emscripten=None, cache=None, build_node=None,
          halo_source=None, windows_hook=WINDOWS_HOOK):
    web = target == "web"
    if target not in ("windows", "web") or type(jobs) is not int or jobs < 1:
        raise ValueError("expected a desktop target and positive job count")
    if web and (hostfxr or not all((emscripten, cache, build_node))):
        raise ValueError("Web requires --emscripten, --cache and --build-node only")
    if not web and (not hostfxr or any((emscripten, cache, build_node))):
        raise ValueError("Windows requires --hostfxr only")
    inputs = [p.resolve(strict=True) for p in (hostfxr, emscripten, cache, build_node) if p]
    out = builder._fresh(out, ROOT, *inputs)
    with cmake_work(out, cache=cache) as scratch:
        return _build(target, out, jobs, inputs, scratch, halo_source, windows_hook)


def _build(target, out, jobs, inputs, scratch, halo_source, windows_hook):
    web = target == "web"
    hostfxr = None
    sdk = out / "sdk"
    flags = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
             "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"]
    if web:
        em, cache, node = inputs
        env = platform_web._environment(scratch, dict(emscripten=em, cache=cache, build_node=node, jobs=jobs))
        flags += [f"-DCMAKE_TOOLCHAIN_FILE={em.as_posix()}/cmake/Modules/Platform/Emscripten.cmake",
                  f"-DCMAKE_CROSSCOMPILING_EMULATOR={node.as_posix()}", "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG"]
    else:
        hostfxr, = inputs
        flags.append(msvc_compiler_flag())
        temp = out / "temp"
        temp.mkdir()
        env = dict(os.environ, TEMP=str(temp), TMP=str(temp), VSLANG="1033")
    logs = out / "logs"
    logs.mkdir()

    def run(label, *args):
        log = logs / (label + ".log")
        cmd = ["cmake", *map(str, args)]
        with log.open("xb") as stream:
            result = subprocess.run(cmd, stdout=stream, stderr=subprocess.STDOUT, env=env, cwd=scratch, timeout=1800)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=cmd, cwd=str(scratch), exit=result.returncode, log=log.name)), file=stream)
        if result.returncode:
            raise RuntimeError(f"failed {label}, see {log}")

    for name, source, options in components(sdk, hostfxr, halo_source=halo_source, windows_hook=windows_hook):
        label = name.replace("/", "-")
        tree = out / "build" / label
        run(label + "-configure", "-S", ROOT / source, "-B", tree, *flags, *options)
        selection = ["--target", "nova_halo"] if name == "ship" else []
        run(label + "-build", "--build", tree, "--parallel", jobs, *selection)
        run(label + "-install", "--install", tree, "--prefix", sdk / name)
        if name == "runtime" and not web:
            check_windows_runtime(sdk / name)

    files = builder._files(sdk)
    build_id = builder._language(sdk, target, files)
    archive = "libnova_resources.a" if web else "nova_resources.lib"
    if files["resources/lib/" + archive] == files["resources/ship/lib/" + archive]:
        raise ValueError("shipping archive matches development")
    manifest = out / "sdk.json"
    manifest.write_bytes(builder._canonical(files))
    return dict(target=target, sdk=builder._sha(manifest), languageBuildId=build_id, files=len(files))


def argument_parser(description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--target", choices=("web", "windows"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=2)
    for name in ("hostfxr", "emscripten", "cache", "build-node"):
        parser.add_argument("--" + name, type=Path)
    return parser


if __name__ == "__main__":
    args = argument_parser(__doc__).parse_args()
    print(json.dumps(build(**vars(args)), sort_keys=True))
