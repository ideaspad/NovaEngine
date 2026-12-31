"""Check update headers and unmodified ordinary consumers on a relocated SDK.

Pass --sdk <installed tree beside sdk.json> --out <fresh absolute directory>.
Use --baseline for the previous Trace SDK without World updates. For Wasm
also pass --emscripten <directory> --cache <populated cache> --node <path>.
"""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("trace_headers", HERE.parent / "header_check.py")
base = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(base)
shared = base.shared
digest, inventory, read, require, write = base.digest, base.inventory, base.read, base.require, base.write

# The World bridge belongs to the Resources installation, but its usage
# requirements are distinct from those of the standalone Resources target.
OWNERS = {
    "world": "World", "resources": "Resources", "world_resources_bridge": "WorldResources",
    "graphics": "Graphics", "graphics_trace": "Graphics", "trace": "Trace", "trace_session": "Trace",
    "world_update": "World", "world_update_bridge": "WorldResources",
}
TYPES = {
    "world": "nova::world::ComponentRef",
    "resources": "nova::resources::Version",
    "world_resources_bridge": "decltype(&nova::resources::IncludeWorlds)",
    "graphics": "nova::graphics::Surface",
    **base.TYPES,
    "world_update": "nova::world::TextureUpdate",
    "world_update_bridge": "nova::resources::UpdateSpec",
}
UPDATES = {
    "world_update": ("world", "engine/scene/library", "world"),
    "world_update_bridge": ("resources", "engine/asset/library", "world_resources_bridge"),
}
PROFILES = ("default", "ship", "dev", "fault")

PROJECT = r"""cmake_minimum_required(VERSION 3.24)
project(UpdateHeaders LANGUAGES CXX)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    add_compile_options(/W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus)
else()
    add_compile_options(-Wall -Wextra -Werror -fno-exceptions -fno-rtti)
endif()
if(PROFILE STREQUAL "default")
    # This existing consumer has no knowledge of either option.
    if(DEFINED NOVA_WORLD_UPDATES OR DEFINED NOVA_SHIPPING)
        message(FATAL_ERROR "The default consumer inherited a profile")
    endif()
    find_package(NovaWorld 2.0.0 EXACT CONFIG REQUIRED)
    find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS WorldResources)
elseif(PROFILE STREQUAL "ship")
    find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
    if(NovaGraphics_TRACE OR NOT NovaGraphics_SHIPPING OR TARGET Nova::Trace)
        message(FATAL_ERROR "Unexpected shipping profile")
    endif()
else()
    if(PROFILE STREQUAL "fault")
        find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS WorldResources)
        find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
    endif()
    find_package(NovaTrace 1.0.0 EXACT CONFIG REQUIRED)
    if(NOT NovaGraphics_TRACE OR NovaGraphics_SHIPPING OR NovaTrace_SHIPPING OR
       NOT NovaTrace_TESTS STREQUAL NOVA_GRAPHICS_TESTS)
        message(FATAL_ERROR "Unexpected Trace profile")
    endif()
endif()
foreach(package IN ITEMS NovaWorld NovaResources)
    if(NOT BASELINE AND NOT DEFINED ${package}_UPDATES)
        message(FATAL_ERROR "Missing ${package}_UPDATES")
    endif()
    if((${package}_UPDATES AND NOT NOVA_WORLD_UPDATES) OR
       (NOT ${package}_UPDATES AND NOVA_WORLD_UPDATES))
        message(FATAL_ERROR "Unexpected ${package} profile")
    endif()
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/exports.txt" "")
foreach(owner IN ITEMS Runtime World Resources WorldResources Graphics Trace)
    if(TARGET Nova::${owner})
        get_target_property(headers Nova::${owner} HEADER_SET)
        foreach(path IN LISTS headers)
            file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/exports.txt" "${owner}|${path}\n")
        endforeach()
    endif()
endforeach()
function(header stem owner)
    if(TARGET Nova::${owner})
        add_library(check_${stem} OBJECT EXCLUDE_FROM_ALL ${stem}.cpp)
        target_compile_features(check_${stem} PRIVATE cxx_std_20)
        target_link_libraries(check_${stem} PRIVATE Nova::${owner})
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${stem}.txt"
            CONTENT "$<JOIN:$<TARGET_PROPERTY:check_${stem},INCLUDE_DIRECTORIES>,\n>")
    endif()
endfunction()
"""


def stage(args):
    sdk, work = args.sdk, args.out
    receipt = sdk.parent / "sdk.json"
    files = read(receipt)
    require(inventory(sdk) == files, "SDK receipt mismatch")
    for stem, (folder, producer, _) in UPDATES.items():
        name = stem + ".hpp"
        path = f"updates/{folder}/include/nova/{name}"
        found = {p for p in files if Path(p).name.casefold() == name}
        require(found == (set() if args.baseline else {path}), f"unexpected locations of {name}: {found}")
        if not args.baseline:
            require(files[path] == digest(shared.ROOT / producer / "public/nova" / name), f"stale {name}")
    prefixes = {p.split("/")[1] for p in files if p.startswith("updates/")}
    require(prefixes == (set() if args.baseline else {"world", "resources"}), "wrong update prefixes")
    for stem, package in base.HEADERS.items():
        name = stem + ".hpp"
        folder = "graphics" if package == "NovaGraphics" else "trace"
        expected = {f"{folder}/{profile}/include/nova/{name}" for profile in ("dev", "fault")}
        found = {p for p in files if Path(p).name.casefold() == name}
        require(found == expected, f"unexpected locations of {name}: {found}")
        if not args.baseline:
            producer = "engine/rendering/library" if folder == "graphics" else "engine/bridges/trace"
            reference = digest(shared.ROOT / producer / "public/nova" / name)
            require(all(files[p] == reference for p in expected), f"stale {name}")
    shutil.copytree(sdk, work / "installed")
    (work / "installed").rename(work / "SDK Q")
    require(inventory(work / "SDK Q") == files, "relocation changed the SDK")

    project = work / "project"
    project.mkdir()
    extra = {"world_update_bridge": ("nova::resources::UpdateTicket", "decltype(&nova::resources::QueueUpdate)",
                                     "decltype(&nova::resources::CollectUpdate)")}
    if not args.baseline:
        extra["trace_session"] = ("nova::trace::Project", "decltype(&nova::trace::ExchangeProject)")
    cmake = PROJECT
    for stem, owner in OWNERS.items():
        cmake += f"header({stem} {owner})\n"
        source = f"#include <nova/{stem}.hpp>\n"
        for symbol in (TYPES[stem], *extra.get(stem, ())):
            source += f"static_assert(sizeof({symbol}) > 0);\n"
        (project / (stem + ".cpp")).write_text(source, encoding="utf-8")
    (project / "CMakeLists.txt").write_text(cmake, encoding="utf-8")
    scripts = (Path(__file__), *(Path(module.__file__) for module in
                (base, shared, shared.embed, shared.lifetime, base.run_web)))
    inputs = {"sdk": files, "receipt": digest(receipt), "project": inventory(project),
              "scripts": {p.resolve().relative_to(shared.ROOT).as_posix(): digest(p) for p in scripts}}
    write(work / "inputs.json", inputs)
    return inputs


def reject(run, work, build, profile, headers, updates, web):
    failures = []
    substitutes = {stem: old for stem, (_, _, old) in UPDATES.items()}
    if updates:
        substitutes["trace_session"] = "trace"
    for stem, old in substitutes.items():
        absent = (profile + "-absent-" + stem, stem, "file not found" if web else "C1083", ".hpp")
        if not updates:
            failures.append(base.rejected_compile(run, work, build, *absent))
            continue
        # Exercise the actual compiler before the first successful object.
        # Restore each original even if the diagnostic is unexpected.
        path = headers[stem]
        saved = work / path.name
        path.rename(saved)
        try:
            failures.append(base.rejected_compile(run, work, build, *absent))
            shutil.copyfile(headers[old], path)
            failures.append(base.rejected_compile(run, work, build, profile + "-wrong-" + stem, stem,
                                                  "error:" if web else "C2039", ".cpp:2:" if web else ".cpp(2)"))
        finally:
            saved.replace(path)
    return failures


def check_profile(args, run, env, flags, profile):
    work, web = args.out, bool(args.emscripten)
    sdk, build = work / "SDK Q", work / ("build-" + profile)
    tracing = profile in ("dev", "fault")
    updates = tracing and not args.baseline
    selected = sdk / "updates" if updates else sdk
    packages = {"Runtime": sdk / "runtime", "World": selected / "world", "Resources": selected / "resources"}
    options = [f"-DPROFILE={profile}", "-DBASELINE=" + ("ON" if args.baseline else "OFF")]
    if profile != "default":
        packages["Graphics"] = sdk / "graphics" / profile
        options += ["-DNOVA_SHIPPING=" + ("OFF" if tracing else "ON"),
                    "-DNOVA_WORLD_UPDATES=" + ("ON" if updates else "OFF"),
                    "-DNOVA_GRAPHICS_TRACE=" + ("ON" if tracing else "OFF"),
                    "-DNOVA_GRAPHICS_TESTS=" + ("ON" if profile == "fault" else "OFF")]
    if tracing:
        packages["Trace"] = sdk / "trace" / profile
    paths = [f"-DNova{k}_DIR:PATH={(p / 'lib/cmake' / ('Nova' + k)).as_posix()}" for k, p in packages.items()]
    run(profile + "-configure", "cmake", "-S", work / "project", "-B", build, *flags, *options, *paths)
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    require(all(p[2:] in cache for p in paths), "wrong package paths")
    packages["WorldResources"] = packages["Resources"]
    exported = {}
    for line in (build / "exports.txt").read_text(encoding="utf-8").splitlines():
        owner, name = line.split("|", 1)
        path = Path(name).resolve()
        require(owner in packages and path.parent == packages[owner] / "include/nova" and path.is_file(),
                f"incorrect export {line}")
        require(path not in exported, f"duplicate header export: {path}")
        exported[path] = owner
    # Graphics is also present in shipping, where it exports only graphics.hpp.
    targets = {s: o for s, o in OWNERS.items()
               if o in packages and (s not in UPDATES or updates) and (s not in base.HEADERS or tracing)}
    headers = {s: packages[o] / "include/nova" / (s + ".hpp") for s, o in targets.items()}
    for stem, path in headers.items():
        require(exported.get(path) == targets[stem], f"missing or misowned public header: {path}")
    require(not {p.stem for p in exported}.intersection(OWNERS.keys() - targets.keys()),
            f"unexpected header export for {profile}")
    negative = reject(run, work, build, profile, headers, updates, web)
    units = base.dependencies(run, env, work, build, profile, targets, web)
    if web:
        # WasmBuild may isolate the private cache outside a Unicode build root.
        system = [(Path(env["EM_CACHE"]) / "sysroot").resolve(strict=True), args.emscripten.parent / "lib/clang"]
    else:
        system = [Path(p).resolve() for p in env["INCLUDE"].split(os.pathsep) if p]
    allowed = {"World": {"Runtime", "World"}, "Resources": {"Runtime", "Resources"},
               "WorldResources": {"Runtime", "Resources", "World", "WorldResources"},
               "Graphics": set(packages) - {"Trace"}, "Trace": set(packages)}
    used = {}
    for stem, owner in targets.items():
        roots = {packages[k] / "include" for k in allowed[owner]}
        declared = {Path(p).resolve() for p in (build / (stem + ".txt")).read_text(encoding="utf-8").splitlines()}
        require(packages[owner] / "include" in declared and declared <= roots, f"wrong roots for {stem}")
        source = work / "project" / (stem + ".cpp")
        require({source, headers[stem]} <= units[stem], f"wrong source or header for {stem}")
        public = []
        for path in units[stem] - {source}:
            if path.is_relative_to(sdk):
                require(exported.get(path) in allowed[owner], f"unexported or forbidden dependency: {path}")
                public.append(path.relative_to(sdk).as_posix())
            else:
                require(any(path.is_relative_to(root) for root in system), f"private dependency: {path}")
        used[stem] = sorted(public)
    return {"public": used, "negative": negative, "exports": digest(build / "exports.txt"),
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
    inputs = stage(args)
    if args.emscripten:
        tools = base.run_web.WasmBuild(args)
        run, flags, record = tools.run, tools.flags, "tools.json"
    else:
        tools = shared.embed.Run(work, vs_root=args.vs_root)
        run, flags, record = tools, shared.lifetime.OPTIONS, "toolchain.json"
        run("compiler", "cl")
        run("cmake", "cmake", "--version")
        run("ninja", "ninja", "--version")
    summary = {"baseline": args.baseline, "tools": digest(work / record), "inputs": digest(work / "inputs.json")}
    for profile in PROFILES:
        summary[profile] = check_profile(args, run, tools.env, flags, profile)
    require(inventory(work / "SDK Q") == inventory(args.sdk) == inputs["sdk"], "SDK drift")
    require(digest(args.sdk.parent / "sdk.json") == inputs["receipt"], "SDK receipt changed")
    require(inventory(work / "project") == inputs["project"], "test source changed")
    require(all(digest(shared.ROOT / p) == d for p, d in inputs["scripts"].items()), "test driver changed")
    summary.update(commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", summary)
    print("Update header checks passed", work / "summary.json")


if __name__ == "__main__":
    main()
