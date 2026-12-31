"""Compile the three public Trace headers independently on a relocated SDK.

Run with --sdk <installed root beside sdk.json> --out <fresh absolute path>.
Also pass --emscripten <directory> --cache <populated cache> --node <path> for
Web. Use --baseline to check an earlier Graphics SDK without Trace. No GPU,
browser, native window or running engine is needed.
"""

import argparse
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "resources"))
import run_isolated as shared
import run_web
from run_isolated import digest, inventory, read, require, write
sys.path.pop(0)


HEADERS = {"graphics_trace": "NovaGraphics", "trace": "NovaTrace", "trace_session": "NovaTrace"}
TYPES = {"graphics_trace": "nova::graphics::Observer", "trace": "nova::trace::Frame",
         "trace_session": "nova::trace::Request"}
PROFILES = ("ship", "dev", "fault")

# Each object gets just its package's public usage requirements. Graphics
# must work without the separate Trace package's include root.
PROJECT = r"""cmake_minimum_required(VERSION 3.24)
project(TraceHeaders LANGUAGES CXX)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    add_compile_options(/W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus)
else()
    add_compile_options(-Wall -Wextra -Werror -fno-exceptions -fno-rtti)
endif()
# The development profile discovers Graphics only through Trace. The fault
# profile imports Graphics first to exercise both orders of discovery.
if(NOT NOVA_GRAPHICS_TRACE OR NOVA_GRAPHICS_TESTS)
    find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
    if(TARGET Nova::Trace)
        message(FATAL_ERROR "Graphics imported the Trace package")
    endif()
endif()
if(NOVA_GRAPHICS_TRACE)
    find_package(NovaTrace 1.0.0 EXACT CONFIG REQUIRED)
    if(NOT TARGET Nova::Graphics OR NOT NovaGraphics_TRACE OR NovaGraphics_SHIPPING)
        message(FATAL_ERROR "Wrong Graphics dependency or profile")
    endif()
    if(NOT DEFINED NovaTrace_SHIPPING OR NovaTrace_SHIPPING OR NOT NovaTrace_TESTS STREQUAL NOVA_GRAPHICS_TESTS)
        message(FATAL_ERROR "Trace package profile mismatch")
    endif()
    set(owner Nova::Trace)
else()
    if(NovaGraphics_TRACE OR TARGET Nova::Trace)
        message(FATAL_ERROR "Unexpected Trace API in the ordinary Graphics SDK")
    endif()
    set(owner Nova::Graphics)
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/exports.txt" "")
foreach(package IN ITEMS Runtime World Resources WorldResources Graphics Trace)
    if(TARGET Nova::${package})
        get_target_property(files Nova::${package} HEADER_SET)
        foreach(path IN LISTS files)
            file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/exports.txt" "${path}\n")
        endforeach()
    endif()
endforeach()
function(header stem package)
    add_library(check_${stem} OBJECT EXCLUDE_FROM_ALL ${stem}.cpp)
    target_compile_features(check_${stem} PRIVATE cxx_std_20)
    target_link_libraries(check_${stem} PRIVATE ${package})
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${stem}.txt"
        CONTENT "$<JOIN:$<TARGET_PROPERTY:check_${stem},INCLUDE_DIRECTORIES>,\n>")
endfunction()
header(graphics Nova::Graphics)
header(graphics_trace Nova::Graphics)
header(trace ${owner})
header(trace_session ${owner})
"""


def stage(origin, work, baseline):
    receipt = origin.parent / "sdk.json"
    installed = read(receipt)
    require(installed == inventory(origin), "SDK does not match its receipt")
    for stem, package in HEADERS.items():
        expected = set()
        if not baseline:
            folder = "graphics" if package == "NovaGraphics" else "trace"
            expected = {f"{folder}/{p}/include/nova/{stem}.hpp" for p in ("dev", "fault")}
            producer = "engine/rendering/library" if folder == "graphics" else "engine/bridges/trace"
            reference = shared.ROOT / producer / "public/nova" / (stem + ".hpp")
            require(all(installed.get(k) == digest(reference) for k in expected), f"stale {stem}.hpp")
        found = {p for p in installed if Path(p).name.casefold() == stem + ".hpp"}
        require(found == expected, f"unexpected {stem}.hpp locations: {found ^ expected}")
    require({p.split("/")[1] for p in installed if p.startswith("trace/")}
            == (set() if baseline else {"dev", "fault"}), "unexpected trace prefixes")
    sdk = work / "SDK Q"
    shutil.copytree(origin, work / "installed")
    (work / "installed").rename(sdk)
    require(inventory(sdk) == installed, "relocation changed files")
    source = work / "project"
    source.mkdir()
    (source / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")
    for stem in ("graphics", *HEADERS):
        text = f"#include <nova/{stem}.hpp>\n"
        if stem in TYPES:
            text += f"static_assert(sizeof({TYPES[stem]}) > 0);\n"
        (source / (stem + ".cpp")).write_text(text, encoding="utf-8")
    scripts = (Path(__file__), Path(shared.__file__), Path(shared.embed.__file__),
               Path(shared.lifetime.__file__), Path(run_web.__file__))
    inputs = {"sdk": installed, "receipt": digest(receipt), "project": inventory(source),
              "scripts": {p.resolve().relative_to(shared.ROOT).as_posix(): digest(p) for p in scripts}}
    write(work / "inputs.json", inputs)
    return inputs


def rejected_compile(run, work, build, label, stem, reason, suffix):
    try:
        run(label, "ninja", "-C", build, "-j1", "-v", "check_" + stem)
    except RuntimeError:
        text = (work / "logs" / (label + ".log")).read_text(encoding="utf-8", errors="replace")
        require(any(reason in line and stem + suffix in line for line in text.splitlines()),
                f"unrelated compiler error in {label}")
        return label
    raise RuntimeError(f"unexpected success in {label}")


def reject_headers(run, work, build, profile, packages, web):
    rejected = []
    for stem, package in HEADERS.items():
        label = profile + "-absent-" + stem
        reason = "file not found" if web else "C1083"
        if "NovaTrace" not in packages:
            rejected.append(rejected_compile(run, work, build, label, stem, reason, ".hpp"))
            continue
        # Probe before the first successful compile so a warm Ninja object
        # cannot hide the missing header.
        path = packages[package] / "include/nova" / (stem + ".hpp")
        saved = work / path.name
        path.rename(saved)
        try:
            rejected.append(rejected_compile(run, work, build, label, stem, reason, ".hpp"))
            # A real but unrelated public header at the expected location
            # must not satisfy the independent API completeness assertion.
            shutil.copyfile(packages["NovaGraphics"] / "include/nova/graphics.hpp", path)
            rejected.append(rejected_compile(run, work, build, profile + "-wrong-" + stem, stem,
                                             "error:" if web else "C2039", ".cpp:2:" if web else ".cpp(2)"))
        finally:
            saved.replace(path)
    return rejected


def dependencies(run, env, work, build, profile, targets, web):
    records = build / "records"
    if not web:
        records.mkdir()
        env["_CL_"] = f'/sourceDependencies "{records}"'
    try:
        run(profile + "-build", "ninja", "-C", build, "-j1", "-v", *("check_" + s for s in targets))
    finally:
        if not web:
            del env["_CL_"]
    if web:
        text = run(profile + "-deps", "ninja", "-C", build, "-t", "deps")
        result = {}
        for block in text.replace("\r\n", "\n").strip().split("\n\n"):
            first, *paths = block.splitlines()
            match = re.search(r"/(\w+)\.cpp\.o: #deps (\d+),.*\(VALID\)", first.replace("\\", "/"))
            require(match and len(paths) == int(match[2]), f"bad dependency record: {first}")
            result[match[1]] = {Path(p.strip()).resolve() for p in paths}
    else:
        rows = [read(path)["Data"] for path in records.glob("*.json")]
        require(len(rows) == len(targets), "missing compiler reports")
        result = {Path(row["Source"]).stem: {Path(row["Source"]).resolve(),
                  *(Path(p).resolve() for p in row["Includes"])} for row in rows}
    require(result.keys() == targets.keys(), "wrong translation units")
    write(work / (profile + "-includes.json"), {k: sorted(map(str, v)) for k, v in result.items()})
    return result


def check_profile(args, run, env, flags, profile):
    work = args.out
    web = bool(args.emscripten)
    sdk = work / "SDK Q"
    build = work / ("build-" + profile)
    enabled = profile != "ship" and not args.baseline
    packages = {"NovaRuntime": sdk / "runtime", "NovaWorld": sdk / "world",
                "NovaResources": sdk / "resources", "NovaGraphics": sdk / "graphics" / profile}
    targets = {"graphics": "NovaGraphics"}
    if enabled:
        packages["NovaTrace"] = sdk / "trace" / profile
        targets.update(HEADERS)
    paths = [f"-D{k}_DIR:PATH={(p / 'lib/cmake' / k).as_posix()}" for k, p in packages.items()]
    run(profile + "-configure", "cmake", "-S", work / "project", "-B", build, *flags, *paths,
        "-DNOVA_GRAPHICS_TRACE=" + ("ON" if enabled else "OFF"),
        "-DNOVA_GRAPHICS_TESTS=" + ("ON" if profile == "fault" else "OFF"),
        "-DNOVA_SHIPPING=" + ("ON" if profile == "ship" else "OFF"))
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    require(all(line[2:] in cache for line in paths), "wrong package paths")
    exported = {Path(p).resolve() for p in (build / "exports.txt").read_text(encoding="utf-8").splitlines()}
    public_dirs = {p / "include/nova" for p in packages.values()}
    require(all(p.parent in public_dirs and p.is_file() for p in exported), "unexpected header export")
    rejected = reject_headers(run, work, build, profile, packages, web)
    units = dependencies(run, env, work, build, profile, targets, web)
    if web:
        # WasmBuild may isolate the private cache outside a Unicode build root.
        system = [(Path(env["EM_CACHE"]) / "sysroot").resolve(strict=True), args.emscripten.parent / "lib/clang"]
    else:
        system = [Path(p).resolve() for p in env["INCLUDE"].split(os.pathsep) if p]
    used = {}
    for stem, package in targets.items():
        paths = units[stem]
        roots = {p / "include" for name, p in packages.items() if name != "NovaTrace" or package == "NovaTrace"}
        declared = {Path(line).resolve() for line in (build / (stem + ".txt")).read_text(encoding="utf-8").splitlines()}
        require(packages[package] / "include" in declared and declared <= roots,
                f"incorrect include paths for {stem}: {declared}")
        expected = packages[package] / "include/nova" / (stem + ".hpp")
        source = work / "project" / (stem + ".cpp")
        require(expected in paths and source in paths, f"wrong source or installed header for {stem}")
        public = []
        for p in paths - {source}:
            if any(p.is_relative_to(root) for root in roots):
                require(p in exported, f"unexported include: {p}")
                public.append(p.relative_to(sdk).as_posix())
            else:
                require(any(p.is_relative_to(root) for root in system), f"private dependency: {p}")
        used[stem] = sorted(public)
    return {"public": used, "negative": rejected, "exports": digest(build / "exports.txt"),
            "includes": digest(work / (profile + "-includes.json"))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", action="store_true")
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation for Windows")
    for name in ("sdk", "out", "emscripten", "cache", "node"):
        parser.add_argument("--" + name, type=Path, required=name in ("sdk", "out"))
    args = parser.parse_args()
    if args.vs_root and (args.emscripten or not args.vs_root.is_absolute()):
        parser.error("--vs-root requires an absolute Windows toolchain path and cannot be used with Web")
    if any((args.emscripten, args.cache, args.node)) and not all((args.emscripten, args.cache, args.node)):
        parser.error("Web requires --emscripten, --cache and --node")
    if not args.out.is_absolute():
        parser.error("use a new absolute --out")
    for name in ("sdk", "out", "emscripten", "cache", "node"):
        if path := getattr(args, name):
            setattr(args, name, path.resolve())
    work = args.out
    if any(work.is_relative_to(root) for root in (shared.ROOT, args.sdk, args.emscripten, args.cache) if root):
        parser.error("keep --out outside the checkout, SDK and toolchain")
    work.mkdir(parents=True, exist_ok=False)
    inputs = stage(args.sdk, work, args.baseline)
    if args.emscripten:
        tools = run_web.WasmBuild(args)
        run, flags = tools.run, tools.flags
        record = "tools.json"
    else:
        tools = shared.embed.Run(work, vs_root=args.vs_root)
        run, flags = tools, shared.lifetime.OPTIONS
        record = "toolchain.json"
        run("compiler", "cl")
        run("cmake", "cmake", "--version")
        run("ninja", "ninja", "--version")
    summary = {"baseline": args.baseline, "tools": digest(work / record), "inputs": digest(work / "inputs.json")}
    for profile in PROFILES:
        summary[profile] = check_profile(args, run, tools.env, flags, profile)
    require(inventory(work / "SDK Q") == inventory(args.sdk) == inputs["sdk"], "SDK drift")
    require(digest(args.sdk.parent / "sdk.json") == inputs["receipt"], "SDK receipt changed")
    require(inventory(work / "project") == inputs["project"], "test source changed")
    summary.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", summary)
    print("Header checks passed", work / "summary.json")


if __name__ == "__main__":
    main()
