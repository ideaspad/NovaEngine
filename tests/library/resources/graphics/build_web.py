"""Build independent WebGL2 Graphics SDKs and optionally link the browser suite.

Use --sdk <run_web output>/consumer-sdk with its adjacent consumer-sdk.json.
--old-sdk points at a pre-texture-port Resources run's archived-sdk for rejection
and recovery checks. To build just the applications, use --from-sdk <out>/sdk
--apps in a new --out. No command in this driver opens a browser or a device.
"""

import argparse
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import run_web as web
from run_isolated import ROOT, digest, inventory, read, require, write


LIB = Path("engine/rendering/library")
PORT = Path("engine/asset/library/src/texture_port.hpp")
PROFILES = {"dev": ("OFF", "OFF"), "ship": ("ON", "OFF"), "fault": ("OFF", "ON")}
CPU = {"runtime", "services", "world", "dev", "shipping", "resources"}


def stage(destination, paths):
    files = {}
    for path in sorted(paths):
        source = ROOT / path
        target = destination / path
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        files[path.as_posix()] = digest(source)
    require(files == inventory(destination), "source changed during staging")
    return files


def stage_provider(destination):
    # Keep foreign backends, the legacy host and the resource store out of this build.
    paths = {PORT, LIB / "CMakeLists.txt", LIB / "NovaGraphicsConfig.cmake.in",
             LIB / "src/build_shaders.py", LIB / "src/quad.vert", LIB / "src/quad.frag"}
    for folder in (LIB, Path("engine/foundation"), Path("engine/rendering/rhi")):
        for path in (ROOT / folder).rglob("*"):
            relative = path.relative_to(ROOT)
            if path.suffix not in (".hpp", ".cpp") or "tests" in relative.parts:
                continue
            if "backends" in relative.parts and "webgl2" not in relative.parts:
                continue
            if relative != LIB / "src/d3d12.cpp":
                paths.add(relative)
    return stage(destination, paths)


def copy_sdk(source, destination, graphics):
    manifest = read(source.with_name(source.name + ".json"))
    require(manifest == inventory(source), "SDK differs from the published manifest")
    require({p.parts[0] for p in map(Path, manifest)} == (CPU | {"graphics"} if graphics else CPU),
            "wrong SDK components")
    require(not any(p.endswith((".lib", ".dll", ".exe")) for p in manifest), "expected wasm32 SDK")
    for name, folder, header in (("runtime", "engine/library", "frame.hpp"),
                                 ("world", "engine/scene/library", "world.hpp"),
                                 ("resources", "engine/asset/library", "resources_change.hpp")):
        require(manifest[f"{name}/include/nova/{header}"] == digest(ROOT / folder / "public/nova" / header),
                f"stale SDK header: {header}")
    if not graphics:
        receipt = source.parent / "inputs.json"
        require(receipt.is_file(), "missing Resources build inputs.json")
        upstream = read(receipt)
        provider = upstream.get("provider") if isinstance(upstream, dict) else None
        require(isinstance(provider, dict) and provider.get(PORT.as_posix()) == digest(ROOT / PORT),
                "Resources was built with a different texture port")
    shutil.copytree(source, destination)
    require(inventory(destination) == manifest, "SDK changed during copy")
    return manifest


def packages(sdk, profile=None, resources=None):
    result = {"NovaRuntime": sdk / "runtime", "NovaWorld": sdk / "world",
              "NovaResources": resources or sdk / "resources"}
    if profile:
        result["NovaGraphics"] = sdk / "graphics" / profile
    return result


def expect_error(tools, log, reason, *command):
    try:
        tools.run(log, *command)
    except RuntimeError:
        msg = (tools.logs / (log + ".log")).read_text(encoding="utf-8", errors="replace")
        if reason in " ".join(msg.split()):
            return
        raise
    raise RuntimeError(f"{log} unexpectedly succeeded")


def reject(tools, label, reason, source, dependencies, *options):
    # A subsequent successful configure must recover this exact build directory.
    paths = [f"-D{name}_DIR={(path / 'lib/cmake' / name).as_posix()}"
             for name, path in dependencies.items()]
    build = tools.root / ("build-" + label)
    expect_error(tools, label + "-reject", reason, "cmake", "-S", source, "-B", build,
                 *tools.flags, *paths, *options)
    require(not (build / "build.ninja").exists(), f"{label} generated a rejected configuration")


def check_install(directory, profile):
    shipping, tests = PROFILES[profile]
    headers = {"include/nova/graphics.hpp"}
    if tests == "ON":
        headers.add("include/nova/graphics_test.hpp")
    metadata = "lib/cmake/NovaGraphics/NovaGraphics"
    expected = headers | {"lib/libnova_graphics.a"} | {
        metadata + suffix + ".cmake" for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release")}
    files = inventory(directory)
    require(set(files) == expected, f"{profile}: unexpected Graphics install {set(files) ^ expected}")
    for name in headers:
        require(files[name] == digest(ROOT / LIB / "public/nova" / Path(name).name), f"stale {name}")
    config = (directory / (metadata + "Config.cmake")).read_text(encoding="utf-8")
    for setting in ('BACKEND "webgl2"', "SHIPPING " + shipping, "TESTS " + tests):
        require(f"set(NovaGraphics_{setting})" in config, f"{profile}: wrong {setting}")
    return files


def produce(tools, source, sdk, profile, old, nm):
    shipping, tests = PROFILES[profile]
    label = "graphics-" + profile
    options = [f"-DNOVA_SHIPPING={shipping}", f"-DNOVA_GRAPHICS_TESTS={tests}",
               f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"]
    if profile == "dev" and old:
        reject(tools, label, "Rebuild with NovaResources texture port 1", source,
               packages(sdk, resources=old), *options)
    if profile == "fault":
        reject(tools, label, "Device fault injection is unavailable in shipping builds",
               source, packages(sdk), "-DNOVA_SHIPPING=ON", "-DNOVA_GRAPHICS_TESTS=ON")
    build = tools.compile(label, source, packages(sdk), *options)
    units = read(build / "compile_commands.json")
    names = {Path(unit["file"]).name for unit in units}
    require({"graphics.cpp", "webgl2.cpp", "webgl2_device.cpp", "webgl2_commands.cpp",
             "nova_foundation.cpp"} <= names, f"{profile}: missing WebGL2 units")
    for unit in units:
        path = Path(unit["file"]).resolve()
        require(path.is_relative_to(tools.root / "provider") and
                not {"d3d12", "null", "tests"}.intersection(path.parts), str(path))
        command = unit["command"]
        for flag in ("-fno-exceptions", "-fno-rtti", "-DNOVA_BACKEND_WEBGL2=1",
                     "-DNOVA_RHI_ENABLE_TEST_HOOKS=0", f"-DNOVA_SHIPPING={int(shipping == 'ON')}"):
            require(flag in command, f"{label}: missing {flag}")
        require(("-DNOVA_GRAPHICS_TESTS=1" in command) == (tests == "ON"), f"{label}: fault switches")
    deps = (tools.logs / (label + "-deps.log")).read_text(encoding="utf-8").replace("\\", "/")
    for path in (tools.root / "provider" / PORT, build / "generated/quad_shaders.hpp"):
        require(path.as_posix() in deps, f"{label}: missing dependency {path}")
    original = tools.root / ("install-" + profile)
    tools.run(label + "-install", "cmake", "--install", build, "--prefix", original)
    dest = sdk / "graphics" / profile
    dest.parent.mkdir(exist_ok=True)
    original.rename(dest)
    files = check_install(dest, profile)
    archive = dest / "lib/libnova_graphics.a"
    require(digest(archive) == digest(build / archive.name), "archive changed during installation")
    symbols = tools.run(label + "-symbols", nm, "--demangle", "--defined-only", archive)
    require("nova::graphics::Open(" in symbols, "missing public entry point")
    for method in ("RejectUpload", "QuarantineForStop"):
        require((f"nova::graphics::test::{method}(" in symbols) == (tests == "ON"),
                f"{label}: {method} implementation mismatch")
    require(tests == "ON" or "nova::graphics::test::" not in symbols, "shipping test symbols")
    build.rename(tools.root / ("archived-" + label))
    return files


PROBE = """cmake_minimum_required(VERSION 3.23)
project(WebGraphicsProbe LANGUAGES CXX)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
if(NOT NovaGraphics_BACKEND STREQUAL "webgl2"
   OR NOT NovaGraphics_TESTS STREQUAL NOVA_GRAPHICS_TESTS
   OR NOT NovaGraphics_SHIPPING STREQUAL NOVA_SHIPPING)
    message(FATAL_ERROR "Incompatible Graphics SDK")
endif()
add_executable(link_graphics main.cpp)
target_compile_options(link_graphics PRIVATE -fno-exceptions -fno-rtti)
target_link_libraries(link_graphics PRIVATE Nova::Graphics)
if(NOVA_GRAPHICS_TESTS)
    target_compile_definitions(link_graphics PRIVATE CHECK_TEST_HEADER=1)
endif()
"""

MAIN = """#include <nova/graphics.hpp>
auto* volatile entry = &nova::graphics::Open;
#if defined(CHECK_TEST_HEADER)
#include <nova/graphics_test.hpp>
auto* volatile reject = &nova::graphics::test::RejectUpload;
auto* volatile quarantine = &nova::graphics::test::QuarantineForStop;
#endif
int main() {
#if defined(CHECK_TEST_HEADER)
    return entry == nullptr || reject == nullptr || quarantine == nullptr;
#else
    return entry == nullptr;
#endif
}
"""


def consume(tools, sdk, source, profile, old=None, *, suite=False):
    shipping, tests = PROFILES[profile]
    label = profile if suite else "probe-" + profile
    name = "nova_graphics_suite" if suite else "link_graphics"
    options = [f"-DNOVA_SHIPPING={shipping}", f"-DNOVA_GRAPHICS_TESTS={tests}"]
    if suite:
        options.append(f"-DNOVA_CONSUMER_DEVELOPMENT={'OFF' if profile == 'ship' else 'ON'}")
    else:
        includes = ["-I" + str(path / "include") for path in packages(sdk, profile).values()]
        compiler = read(tools.root / "tools.json")["emscripten"]["path"]
        command = [compiler, "-std=c++20", "-fno-rtti", "-fno-exceptions", "-fsyntax-only",
                   *includes, source / "fault.cpp"]
        if tests == "ON":
            tools.run(label + "-header", *command)
        else:
            expect_error(tools, label + "-header", "'nova/graphics_test.hpp' file not found", *command)
    if old and profile == "dev":
        reject(tools, label, "NovaResources texture port 1 is required", source,
               packages(sdk, profile, old), *options)
    elif not suite and profile == "ship":
        reject(tools, label, "Graphics SDK profile mismatch", source,
               packages(sdk, "fault"), *options)
    elif not suite and profile == "fault":
        # A test archive requires explicit opt-in even with the right prefix.
        reject(tools, label, "Graphics SDK profile mismatch", source, packages(sdk, "fault"))
    build = tools.compile(label, source, packages(sdk, profile), *options)
    commands, deps = [(tools.logs / f"{label}-{kind}.log").read_text(encoding="utf-8").replace("\\", "/")
                      for kind in ("commands", "deps")]
    for bad in (ROOT.as_posix() + "/", (tools.root / "provider").as_posix() + "/",
                (tools.root / "archived-provider").as_posix() + "/", (tools.root / "stage").as_posix() + "/",
                "/graphics_internal.hpp", "/texture_port.hpp", "/rhi.hpp"):
        require(bad.lower() not in (commands + deps).lower(), f"{label}: private dependency {bad}")
    for flag in ("-sMIN_WEBGL_VERSION=2", "-sMAX_WEBGL_VERSION=2"):
        require(flag in commands, f"{label}: missing {flag}")
    for package, archive in (("graphics/" + profile, "graphics"), ("resources", "resources"),
                             ("resources", "world_resources"), ("runtime", "runtime"), ("world", "world")):
        path = sdk / package / "lib" / f"libnova_{archive}.a"
        require(path.as_posix() in commands, f"{label}: not linked against {path}")
    require((sdk / "graphics" / profile / "include/nova/graphics.hpp").as_posix() in deps,
            f"{label}: wrong Graphics headers")
    wasm = build / (name + ".wasm")
    require(wasm.read_bytes()[:8] == b"\x00asm\x01\x00\x00\x00", f"{label}: expected wasm32 binary")
    return {p.name: digest(p) for p in (wasm, build / (name + ".js"))}


def check_inputs(inputs):
    for section in ("provider", "application", "scripts"):
        for path, expected in inputs.get(section, {}).items():
            require(digest(ROOT / path) == expected, f"source changed during build: {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path)
    mode.add_argument("--from-sdk", type=Path)
    parser.add_argument("--apps", action="store_true")
    parser.add_argument("--old-sdk", type=Path)
    for key in ("out", "node", "emscripten", "cache"):
        parser.add_argument("--" + key, type=Path, required=True)
    args = parser.parse_args()
    require(not args.from_sdk or (args.apps and not args.old_sdk), "use --from-sdk with --apps only")
    require(args.out.is_absolute(), "--out must be absolute")
    for key, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, key, value.resolve(strict=key != "out"))
    work = args.out
    upstream = args.sdk or args.from_sdk
    require(not any(work.is_relative_to(parent) for parent in
                    (ROOT, upstream, args.emscripten, args.cache, args.old_sdk) if parent),
            "choose a new output directory outside all sources")
    work.mkdir(parents=True)
    sdk = work / "sdk"
    staging = work / "stage"
    source = work / "provider"
    inputs = {"sdk": copy_sdk(upstream, staging, bool(args.from_sdk)),
              "scripts": {path.relative_to(ROOT).as_posix(): digest(path) for path in
                          (Path(__file__).resolve(), Path(web.__file__), Path(web.shared.__file__),
                           Path(web.shared.lifetime.__file__), Path(web.shared.embed.__file__))}}
    old = None
    if args.old_sdk:
        old = work / "legacy"
        shutil.copytree(args.old_sdk / "resources", old)
        inputs["legacy"] = inventory(old)
        require(inputs["legacy"] == read(args.old_sdk.parent / "installed.json"), "incorrect legacy packages")
    if args.sdk:
        inputs["provider"] = stage_provider(source)
    project = work / "project"
    if args.apps:
        inputs["application"] = stage(project, {
            path.relative_to(ROOT) for folder in (HERE, HERE.parent / "project")
            for path in folder.iterdir() if path.name != "windows.cpp" and
            (path.name == "CMakeLists.txt" or path.suffix in (".hpp", ".cpp"))})
    write(work / "inputs.json", inputs)
    tools = web.WasmBuild(args)
    home = work / "home"
    home.mkdir()
    tools.env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home))
    results = {"mode": "WebGL2", "executed": False, "installed": {}, "probes": {}, "applications": {}}
    if args.sdk:
        nm = shutil.which("llvm-nm", path=tools.env["PATH"])
        require(nm, "llvm-nm required for Graphics archive checks")
        results["nm"] = {"path": nm, "sha256": digest(Path(nm))}
        for profile in PROFILES:
            check_inputs(inputs)
            results["installed"][profile] = produce(tools, source / LIB, staging, profile, old, nm)
        require(inventory(source) == inputs["provider"], "provider source changed during build")
        source.rename(work / "archived-provider")
    staging.rename(sdk)
    for profile in PROFILES:
        results["installed"][profile] = check_install(sdk / "graphics" / profile, profile)
    manifest = inventory(sdk)
    if args.sdk:
        probe = work / "probe"
        probe.mkdir()
        (probe / "CMakeLists.txt").write_text(PROBE, encoding="utf-8")
        (probe / "main.cpp").write_text(MAIN, encoding="utf-8")
        (probe / "fault.cpp").write_text("#include <nova/graphics_test.hpp>\n", encoding="utf-8")
        for profile in PROFILES:
            results["probes"][profile] = consume(tools, sdk, probe, profile, old)
    if args.apps:
        for profile in PROFILES:
            results["applications"][profile] = consume(
                tools, sdk, project / HERE.relative_to(ROOT), profile, suite=True)
        require(inventory(project) == inputs["application"], "application changed during build")
    check_inputs(inputs)
    require(inventory(upstream) == inputs["sdk"] and inventory(sdk) == manifest,
            "installed SDK changed during verification")
    require(all(manifest.get(path) == pin for path, pin in inputs["sdk"].items()), "upstream SDK drift")
    pending = work / "sdk.pending"
    write(pending, manifest)
    results.update(sdk=digest(pending), inputs=digest(work / "inputs.json"), tools=digest(work / "tools.json"),
                   commands=digest(work / "commands.jsonl"), logs=inventory(tools.logs))
    write(work / "results.json", results)
    pending.rename(work / "sdk.json")
    print("Web Graphics SDK ready", sdk, results["sdk"])


if __name__ == "__main__":
    main()
