"""RFFX-01 Windows x64. Install the CPU effects DLL and consume a relocated SDK."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
HELPER = ROOT / "tests/library/world/lifetime/run_isolated.py"
SPEC = importlib.util.spec_from_file_location("lifetime", HELPER)
lifetime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lifetime)
embed = lifetime.embed
digest, inventory, require, write = embed.digest, embed.inventory, embed.require, embed.write_json

LIBRARY = Path("engine/vfx/library")
UNITS = ("effects.cpp", "simulation.cpp", "emitter.cpp", "particle_buffer.cpp", "vfx_system.cpp")
HEADER = "include/nova/effects.h"
DLL = "bin/NovaEffects.dll"
IMPORT = "lib/NovaEffects.lib"
CONFIG = "lib/cmake/NovaEffects/NovaEffects"
FILES = {HEADER, DLL, IMPORT, *(CONFIG + tail + ".cmake" for tail in
                               ("Config", "ConfigVersion", "Targets", "Targets-release"))}
API = {"NovaFxCreate", "NovaFxStep", "NovaFxRead", "NovaFxDestroy"}
APPS = {"native": "consumer.cpp", "faults": "main.cpp"}

# One pure C executable and two independent translation units which only
# include the public header. All include and link paths come from find_package.
PROJECT = """cmake_minimum_required(VERSION 3.23)
project(CheckEffects LANGUAGES C CXX)
set(CMAKE_C_STANDARD_LIBRARIES "kernel32.lib")
find_package(NovaEffects 1.0.0 EXACT CONFIG REQUIRED)
foreach(prop INTERFACE_LINK_LIBRARIES INTERFACE_COMPILE_DEFINITIONS INTERFACE_COMPILE_OPTIONS
             INTERFACE_LINK_OPTIONS INTERFACE_COMPILE_FEATURES)
    get_target_property(value Nova::Effects ${prop})
    if(value)
        message(FATAL_ERROR "Unexpected ${prop}: ${value}")
    endif()
endforeach()
add_library(headers OBJECT only.c only.cpp)
add_executable(effects_smoke smoke.c)
foreach(target headers effects_smoke)
    target_link_libraries(${target} PRIVATE Nova::Effects)
    target_compile_options(${target} PRIVATE /W4 /WX /utf-8 /permissive-)
endforeach()
target_compile_features(headers PRIVATE c_std_11 cxx_std_20)
target_compile_features(effects_smoke PRIVATE c_std_11)
target_link_options(effects_smoke PRIVATE /MAP:effects_smoke.map)
add_custom_command(TARGET effects_smoke POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "$<TARGET_FILE:Nova::Effects>" "$<TARGET_FILE_DIR:effects_smoke>" VERBATIM)
"""

SMOKE = r'''#include <nova/effects.h>

#include <stdio.h>

int main(void) {
    const NovaFxEmitter emitter = {9007199254740992ULL, 0, 0, 12, 500, 48, 42};
    const NovaFxInput input = {1, 1, 1, 125000, 0, 0.0f, 0.0f};
    NovaFx* fx = NULL;
    if (NovaFxCreate(NOVA_FX_ABI + 1, 1, &emitter, 1, NULL, 0, &fx) != NOVA_FX_VERSION || fx != NULL) {
        return 1;
    }
    if (NovaFxCreate(NOVA_FX_ABI, 1, &emitter, 1, NULL, 0, &fx) != NOVA_FX_OK || fx == NULL) {
        return 2;
    }
    NovaFxReport report = {0};
    NovaFxState state = {0};
    NovaFxParticle particles[12];
    const int ok = NovaFxStep(fx, &input, &report) == NOVA_FX_OK && report.live == 12 && report.clockUs == 125000 &&
                   NovaFxRead(fx, 1, 1, &state, 1, particles, 12) == NOVA_FX_OK && state.localId == emitter.localId &&
                   state.accepted == 12 && state.dropped == 0 && particles[11].localId == emitter.localId;
    NovaFxDestroy(fx);
    if (!ok) {
        return 3;
    }
    printf("{\"abi\":%d,\"live\":%u}\n", NOVA_FX_ABI, report.live);
    return 0;
}
'''


def snapshot(work, consumers):
    paths = [LIBRARY / n for n in ("CMakeLists.txt", "NovaEffectsConfig.cmake.in", "public/nova/effects.h",
                                    "src/effects.cpp", "src/simulation.cpp", "src/simulation.hpp")]
    paths += [LIBRARY.parent / n for name in UNITS[2:] for n in (name, Path(name).with_suffix(".hpp"))]
    paths += [Path("cmake/NovaMsvcIncludes.cmake"), Path("cmake/library/NovaWindowsCompiler.cmake")]
    for folder in ("engine/foundation", "engine/rendering/rhi"):
        paths += [p.relative_to(ROOT) for p in (ROOT / folder).rglob("*.hpp")
                  if "tests" not in p.parts and "backends" not in p.parts]
    inputs = {}

    def copy(path, target):
        require(path.resolve(strict=True) == path, f"redirected source {path}")
        pin = digest(path)
        inputs[path.relative_to(ROOT).as_posix()] = pin
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        require(digest(target) == pin, f"input changed: {path}")

    for path in sorted(paths):
        copy(ROOT / path, work / "source" / path)
    if consumers:
        for app, unit in APPS.items():
            for name in ("CMakeLists.txt", unit):
                copy(HERE / app / name, work / app / name)
    for tool in (Path(__file__), HELPER, Path(embed.__file__), ROOT / "tools/project_builder/nova_builder/cmake_work.py"):
        inputs[tool.relative_to(ROOT).as_posix()] = digest(tool)
    write(work / "inputs.json", inputs)
    return inputs


def check_exports(text):
    symbols = re.findall(r"^\s*\d+\s+[\da-f]+\s+[\da-f]+\s+(\S+)", text, re.I | re.M)
    require(len(symbols) == len(API) and set(symbols) == API, f"unexpected exports {symbols}")
    return sorted(symbols)


def dependencies(text, *, app=False):
    names = set(re.findall(r"^\s*([^\s]+\.dll)\s*$", text.lower(), re.M))
    allowed = r"(?:kernel32|vcruntime140(?:_1)?|api-ms-win-crt-[a-z0-9-]+)\.dll"
    extras = {n for n in names if not re.fullmatch(allowed, n)}
    require("kernel32.dll" in names and extras == ({"novaeffects.dll"} if app else set()),
            f"unexpected runtime dependencies: {sorted(names)}")
    return sorted(names)


def sdk_files(sdk, header):
    files = inventory(sdk)
    require(files.keys() == FILES, f"unexpected SDK files: {files.keys() ^ FILES}")
    require(files[HEADER] == header, "installed header mismatch")
    return files


def check_link(link, symbols):
    # Reject an added import library even if the linker drops its last symbol.
    libs = re.findall(r'([a-z0-9_.-]+\.lib)(?=["\s]|$)', link.lower())
    require(sorted(libs) == ["kernel32.lib", "novaeffects.lib"] and
            "/implib:novaeffects.lib" in link.lower() and "@" not in link, "unexpected link inputs")
    owners = set(re.findall(r"\s(\S+\.obj)\s*$", symbols, re.M))
    actual = {name for name in owners if ":" not in name}
    archives = {name.split(":")[0].lower() for name in owners if ":" in name}
    require(actual == {u + ".obj" for u in UNITS} and archives <= {"msvcprt", "msvcrt", "vcruntime", "ucrt"},
            f"unexpected objects: {actual}, {archives}")
    require(all(re.search(rf"\s{name}\s+.*\seffects\.cpp\.obj\s*$", symbols, re.M) for name in API),
            "missing API owner in link map")
    return sorted(archives)


def produce(run):
    work = run.work
    source, build, staged, sdk = (work / name for name in ("source", "producer", "first install", "sdk"))
    # Keep records on real objects only. The localized MSVC include probe also
    # invokes cl.exe, but has no object file in the product.
    records = work / "records.cmake"
    records.write_text('string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n')
    run("configure", "cmake", "-S", source / LIBRARY, "-B", build, *lifetime.OPTIONS,
        "-DCMAKE_SHARED_LINKER_FLAGS=/MAP", f"-DCMAKE_PROJECT_INCLUDE={records.as_posix()}")
    run("producer-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    rows = [json.loads(p.read_bytes())["Data"] for p in build.rglob("*.obj.json")]
    units = {Path(row["Source"]).resolve() for row in rows}
    includes = {Path(f).resolve() for row in rows for f in row["Includes"]}
    system = [Path(d).resolve() for d in run.env["INCLUDE"].split(os.pathsep) if d]
    for path in units | includes:
        require(any(path.is_relative_to(d) for d in (source, *system)), f"unexpected input {path}")
    commands = json.loads((build / "compile_commands.json").read_bytes())
    require(len(commands) == len(rows) == len(UNITS) and sorted(p.name for p in units) == sorted(UNITS)
            and units == {Path(c["file"]).resolve() for c in commands}, "unexpected implementation")
    for item in commands:
        require(all(flag in item["command"] for flag in
                    ("/W4", "/WX", "/GR-", "/EHs-c-", "NOVA_EFFECTS_BUILD=1", "NOVA_VFX_SEPARATE_DATA_LOADER_TU=1")),
                f"incorrect compile options for {item['file']}")
    link = run("producer-link", "ninja", "-C", build, "-t", "commands", "nova_effects").strip().splitlines()[-1]
    symbol_map = build / "NovaEffects.map"
    archives = check_link(link, symbol_map.read_text(encoding="utf-8", errors="replace"))
    private = sorted(p.relative_to(source).as_posix() for p in includes if p.is_relative_to(source))
    run("install", "cmake", "--install", build, "--prefix", staged)
    files = sdk_files(staged, digest(source / LIBRARY / "public/nova/effects.h"))
    staged.rename(sdk)
    source.rename(work / "retired-source")
    build.rename(work / "retired-build")
    require(inventory(sdk) == files, "SDK changed during relocation")
    config = "".join(p.read_text(encoding="utf-8") for p in sdk.rglob("*.cmake"))
    for path in (ROOT, work):
        require(embed.normalized(str(path)) not in embed.normalized(config), f"non-relocatable SDK: {path}")
    exports = check_exports(run("exports", "dumpbin", "/exports", sdk / DLL))
    imports = dependencies(run("imports", "dumpbin", "/dependents", sdk / DLL))
    symbols = run("archive", "dumpbin", "/linkermember:1", sdk / IMPORT)
    require(all("__imp_" + name in symbols for name in API), "incomplete import library")
    write(work / "sdk.json", files)
    return dict(files=files, exports=exports, imports=imports, private=private, archives=archives,
                map=digest(work / "retired-build/NovaEffects.map"), bytes=(sdk / DLL).stat().st_size)


def make_smoke(source):
    source.mkdir()
    (source / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")
    (source / "smoke.c").write_text(SMOKE, encoding="utf-8")
    for language in ("c", "cpp"):
        (source / f"only.{language}").write_text("#include <nova/effects.h>\n", encoding="utf-8")


def configure(run, name, sdk, source, build, error=None):
    run(name + "-configure", "cmake", "-S", source, "-B", build, *lifetime.OPTIONS,
        *lifetime.search_paths(sdk), expected_error=error)


def consume(run, name, sdk, *, label=None):
    label = label or name
    source = run.work / name
    build = run.work / ("build-" + label)
    exe = build / ("effects_" + name + ".exe")
    configure(run, label, sdk, source, build)
    units, _ = lifetime.compile_checked(run, label, build, source, sdk / "include")
    expected = {"smoke.c", "only.cpp", "only.c"} if name == "smoke" else {APPS[name]}
    require(set(units) == {source / u for u in expected} and all(sdk / HEADER in row for row in units.values()),
            "expected the relocated header in every translation unit")
    link = run(label + "-link", "ninja", "-C", build, "-t", "commands", exe.stem)
    require(embed.normalized(str(sdk / IMPORT)) in embed.normalized(link), "did not use relocated import library")
    require(digest(build / "NovaEffects.dll") == digest(sdk / DLL), "did not deploy relocated DLL")
    imports = dependencies(run(label + "-imports", "dumpbin", "/dependents", exe), app=True)
    data = json.loads(run(label + "-run", exe))
    if name == "smoke":
        require(data == {"abi": 1, "live": 12}, "C ABI smoke failed")
    else:
        require(data["cases"] > 0 and data["requested"] == 12 and data["duplicate"] == 1, f"invalid {name} run")
        if name == "native":
            require(data["views"] == 2 and data["sameSeed"] and data["changedSeed"], "seed or view mismatch")
        else:
            require(data["accepted"] == 4 and data["dropped"] == 8 and data["recovered"], "capacity or retry mismatch")
    return dict(result=data, exe=digest(exe), imports=imports, map=digest(exe.with_suffix(".map")))


def install(out, vs_root, consumers):
    work = out.resolve()
    require(not work.exists() and not work.is_relative_to(ROOT), "use a fresh external output")
    work.mkdir(parents=True)
    pins = snapshot(work, consumers)
    make_smoke(work / "smoke")
    run = embed.Run(work, vs_root=vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    producer = produce(run)
    apps = ["smoke", *APPS] if consumers else ["smoke"]
    results = {app: consume(run, app, work / "sdk") for app in apps}
    require(inventory(work / "sdk") == producer["files"], "SDK changed during consumption")
    for name, pin in pins.items():
        require(digest(ROOT / name) == pin, f"source changed: {name}")
    report = dict(task="RFFX-01-INSTALL", sdk=producer, apps=results, inputs=digest(work / "inputs.json"),
                  commands=digest(work / "commands.jsonl"), toolchain=digest(work / "toolchain.json"))
    write(work / "report.json", report)
    print(json.dumps(dict(out=str(work), pin=digest(work / "report.json"), dll=producer["files"][DLL])))
    return run


def cli():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 x64 Build Tools root")
    return parser


if __name__ == "__main__":
    args = cli()
    args.add_argument("--consumers", action="store_true", help="also build and run native/ and faults/")
    install(**vars(args.parse_args()))
