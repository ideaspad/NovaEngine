"""Install WebGL2 Graphics/Trace and build the relocated Web trace applications.

--sdk takes the Resources consumer-sdk and its sibling consumer-sdk.json.
Use --apps to build applications too, or --from-sdk <producer>/sdk --apps
with a fresh --out to link them separately. Supply the same --emscripten,
--cache and --node as for tests/library/resources/graphics/build_web.py.
--jobs sets the number of parallel build jobs within each sequential profile.
No command opens a device, runs an application or starts a web server.
"""

import argparse
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "resources/graphics"))
import build_web as graphics
from build_web import ROOT, digest, inventory, read, require, write


TRACE = Path("engine/bridges/trace")
SESSION = TRACE.parent / "dev_session"
TRACE_SOURCES = {TRACE / f"{name}.cpp" for name in ("copy", "history", "region")}
TRACE_SOURCES.update(SESSION / f"{name}.cpp"
                     for name in ("channel", "controller", "inputs", "request", "response"))
TRACE_FILES = TRACE_SOURCES | {
    TRACE / "CMakeLists.txt", TRACE / "NovaTraceConfig.cmake.in", TRACE / "src.hpp",
    TRACE / "public/nova/trace.hpp", TRACE / "public/nova/trace_session.hpp", SESSION / "trace_internal.hpp",
}
APP = HERE.relative_to(ROOT)
IO = APP.parent / "resources/project"
APP_SOURCES = {APP / f"{name}.cpp" for name in ("app", "browser", "frame", "scene", "hud")} | {IO / "io.cpp"}
APP_FILES = APP_SOURCES | {APP / "app.hpp", APP / "CMakeLists.txt", IO / "io.hpp"}
TARGET = "nova_trace_app"
PROFILES = ("dev", "fault", "ship")


def switches(profile):
    shipping, tests = graphics.PROFILES[profile]
    return {"SHIPPING": shipping, "GRAPHICS_TESTS": tests,
            "GRAPHICS_TRACE": "OFF" if profile == "ship" else "ON"}


def dependencies(sdk, profile, target):
    packages = graphics.packages(sdk, profile if target != "nova_graphics" else None)
    if target == TARGET and profile != "ship":
        packages["NovaTrace"] = sdk / "trace" / profile
    return packages


def check_package(sdk, package, profile, build=None):
    prefix = sdk / package / profile
    name = "Nova" + package.title()
    flags = switches(profile)
    settings = {"SHIPPING": flags["SHIPPING"], "TESTS": flags["GRAPHICS_TESTS"]}
    if package == "graphics":
        source = graphics.LIB
        settings.update(BACKEND="webgl2", TRACE=flags["GRAPHICS_TRACE"])
        headers = ["graphics.hpp"]
        if profile != "ship":
            headers.append("graphics_trace.hpp")
        if profile == "fault":
            headers.append("graphics_test.hpp")
    else:
        require(profile != "ship", "shipping Trace package")
        source = TRACE
        headers = ["trace.hpp", "trace_session.hpp"]
    archive = f"lib/libnova_{package}.a"
    metadata = f"lib/cmake/{name}/{name}"
    expected = {archive} | {"include/nova/" + h for h in headers} | {
        metadata + suffix + ".cmake" for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release")}
    files = inventory(prefix)
    require(files.keys() == expected, f"{prefix}: unexpected files {files.keys() ^ expected}")
    for header in headers:
        require(files["include/nova/" + header] == digest(ROOT / source / "public/nova" / header),
                f"{prefix}: stale {header}")
    config = (prefix / (metadata + "Config.cmake")).read_text(encoding="utf-8").replace('"', "")
    for key, value in settings.items():
        require(f"set({name}_{key} {value})" in config, f"{prefix}: wrong {key}")
    if build:
        require(files[archive] == digest(build / Path(archive).name), f"{prefix}: archive changed")
    return files


def check_layout(sdk):
    require({item.name for item in sdk.iterdir()} == graphics.CPU | {"graphics", "trace"},
            "expected Resources, Graphics and Trace prefixes")
    installed = {}
    for package, profiles in (("graphics", PROFILES), ("trace", ("dev", "fault"))):
        require({p.name for p in (sdk / package).iterdir()} == set(profiles), f"unexpected {package} profiles")
        installed[package] = {tag: check_package(sdk, package, tag) for tag in profiles}
    return installed


def copy_sdk(source, staging, full):
    if not full:
        return graphics.copy_sdk(source, staging, False)
    files = read(source.with_name(source.name + ".json"))
    require(files == inventory(source), "SDK differs from published manifest")
    require(not any(path.endswith((".lib", ".exe", ".dll")) for path in files), "expected wasm32 SDK")
    check_layout(source)
    for component, folder, header in (("runtime", "library", "frame.hpp"), ("world", "scene/library", "world.hpp"),
                                      ("resources", "asset/library", "resources_change.hpp")):
        current = digest(ROOT / "engine" / folder / "public/nova" / header)
        require(files.get(f"{component}/include/nova/{header}") == current, f"stale SDK header: {header}")
    shutil.copytree(source, staging)
    require(inventory(staging) == files, "SDK changed during relocation")
    return files


def configure_and_build(tools, sdk, source, profile, label, target):
    flags = switches(profile)
    options = [f"-DNOVA_{key}={value}" for key, value in flags.items()]
    if target == "nova_graphics":
        options.append(f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}")
    elif target == TARGET:
        options.append("-DNOVA_TRACE_CHECKS=OFF")
    packages = dependencies(sdk, profile, target)
    if target == "nova_graphics" and profile == "ship":
        # Correct this same CMake directory below, retaining both outcomes.
        graphics.reject(tools, label, "Graphics trace is unavailable in shipping builds", source, packages,
                        "-DNOVA_SHIPPING=ON", "-DNOVA_GRAPHICS_TESTS=OFF", "-DNOVA_GRAPHICS_TRACE=ON")
    elif target == "nova_trace" and profile == "dev":
        graphics.reject(tools, label, "NovaTrace requires explicit development graphics", source, packages,
                        "-DNOVA_SHIPPING=OFF", "-DNOVA_GRAPHICS_TESTS=OFF", "-DNOVA_GRAPHICS_TRACE=OFF")
    dirs = [f"-D{name}_DIR:PATH={(prefix / 'lib/cmake' / name).as_posix()}" for name, prefix in packages.items()]
    build = tools.root / ("build-" + label)
    tools.run(label + "-configure", "cmake", "-S", source, "-B", build, *tools.flags, *dirs, *options)
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    require(all(option[2:] in cache for option in dirs), f"{label}: wrong package prefix")
    tools.run(label + "-build", "cmake", "--build", build, "--target", target,
              "--parallel", str(tools.jobs), "--verbose")
    deps = tools.run(label + "-deps", "ninja", "-C", build, "-t", "deps").replace("\\", "/")
    commands = tools.run(label + "-commands", "ninja", "-C", build, "-t", "commands", target).replace("\\", "/")
    units = [item for item in read(build / "compile_commands.json")
             if f"{target}.dir/" in item.get("output", item["command"]).replace("\\", "/")]
    require(units, f"{label}: no compilation units")
    for item in units:
        cmd = item["command"]
        require("-fno-exceptions" in cmd and "-fno-rtti" in cmd, f"{label}: exception or RTTI policy")
        require(f"-DNOVA_SHIPPING={int(profile == 'ship')}" in cmd, f"{label}: wrong shipping mode")
        require(("-DNOVA_GRAPHICS_TRACE=1" in cmd) == (profile != "ship"), f"{label}: wrong trace mode")
        require(("-DNOVA_GRAPHICS_TESTS=1" in cmd) == (profile == "fault"), f"{label}: wrong fault mode")
    if target != "nova_graphics":
        hidden = (ROOT.as_posix() + "/", "/archived-provider/", "/graphics_internal.hpp",
                  "/texture_port.hpp", "/rhi.hpp", "/engine/foundation/")
        for path in hidden:
            require(path.lower() not in (deps + commands).lower(), f"{label}: unexpected input {path}")
        for name, header in (("NovaGraphics", "graphics"), ("NovaTrace", "trace")):
            if name in packages:
                require((packages[name] / f"include/nova/{header}.hpp").as_posix() in deps,
                        f"{label}: wrong {name} include")
    return build, units, deps, commands


def install(tools, staging, package, profile, source, nm):
    label = package + "-" + profile
    target = "nova_" + package
    project = source / (graphics.LIB if package == "graphics" else TRACE)
    build, units, deps, _ = configure_and_build(tools, staging, project, profile, label, target)
    paths = {Path(unit["file"]).relative_to(source) for unit in units}
    if package == "graphics":
        require({"graphics.cpp", "webgl2.cpp", "webgl2_device.cpp", "webgl2_commands.cpp", "nova_foundation.cpp"}
                <= {p.name for p in paths}, "missing WebGL2 implementation")
        require(not any({"tests", "null", "d3d12"}.intersection(p.parts) for p in paths), "wrong graphics backend")
        for unit in units:
            cmd = unit["command"]
            for flag in ("-DNOVA_RHI_ENABLE_TEST_HOOKS=0", "-DNOVA_BACKEND_WEBGL2=1"):
                require(flag in cmd, f"{label}: missing {flag}")
        for path in (source / graphics.PORT, build / "generated/quad_shaders.hpp"):
            require(path.as_posix() in deps, f"{label}: missing {path}")
        require(("/nova/graphics_trace.hpp" in deps) == (profile != "ship"), f"{label}: observer dependency")
    else:
        require(paths == TRACE_SOURCES and len(paths) == len(units), f"{label}: unexpected trace units")
        require((staging / "graphics" / profile / "include/nova/graphics_trace.hpp").as_posix() in deps,
                "Trace must consume installed Graphics trace declarations")
    original = tools.root / ("install-" + label)
    tools.run(label + "-install", "cmake", "--install", build, "--prefix", original)
    dest = staging / package / profile
    dest.parent.mkdir(exist_ok=True)
    original.rename(dest)
    files = check_package(staging, package, profile, build)
    symbols = tools.run(label + "-symbols", nm, "--demangle", "--defined-only", dest / "lib" / f"lib{target}.a")
    if package == "graphics":
        require("nova::graphics::Open(" in symbols, "missing graphics entry point")
        require(("nova::graphics::test::" in symbols) == (profile == "fault"), "fault symbol mismatch")
        require(("nova::graphics::DrawObserved(" in symbols) == (profile != "ship"), "trace symbol mismatch")
    else:
        for method in ("Query", "Save", "Open", "Start", "Exchange", "Shutdown"):
            require(f"nova::trace::{method}(" in symbols, f"{label}: missing {method}")
    build.rename(tools.root / ("archived-" + label))
    return files


def application(tools, sdk, project, profile):
    build, units, deps, commands = configure_and_build(tools, sdk, project / APP, profile, profile, TARGET)
    sources = {Path(unit["file"]).relative_to(project) for unit in units}
    require(sources == APP_SOURCES and len(sources) == len(units), f"{profile}: application source mismatch")
    trace = profile != "ship"
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    require(("NovaTrace_DIR:" in cache) == trace, f"{profile}: wrong Trace package selection")
    for flag in ("MIN_WEBGL_VERSION=2", "MAX_WEBGL_VERSION=2", "MODULARIZE=1", "EXPORT_NAME=NovaTraceApp",
                 "EXIT_RUNTIME=1", "ALLOW_MEMORY_GROWTH=1", "ENVIRONMENT=web",
                 "EXPORTED_RUNTIME_METHODS=FS,callMain"):
        require("-s" + flag in commands, f"{profile}: missing -s{flag}")
    for package, lib in (("graphics/" + profile, "graphics"), ("resources", "resources"),
                         ("resources", "world_resources"), ("world", "world"), ("runtime", "runtime")):
        archive = sdk / package / "lib" / f"libnova_{lib}.a"
        require(archive.as_posix() in commands, f"{profile}: missing {archive}")
    link_map = build / (TARGET + ".map")
    mapped = link_map.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
    require("libnova_graphics.a(" in mapped, "missing Graphics from link map")
    for log in (mapped, commands):
        require(("libnova_trace.a" in log) == trace, f"{profile}: Trace linkage mismatch")
        if trace:
            require((sdk / "trace" / profile / "lib/libnova_trace.a").as_posix() in log, "wrong Trace prefix")
    for header in ("graphics_trace.hpp", "trace.hpp", "trace_session.hpp"):
        require((("/nova/" + header) in deps) == trace, f"{profile}: unexpected {header} dependency")
    require(("/nova/graphics_test.hpp" in deps) == (profile == "fault"), f"{profile}: test header mismatch")
    for hidden in ("/engine/bridges/", "/trace_internal.hpp", "/src.hpp", "/stage/"):
        require(hidden not in deps + commands, f"{profile}: private dependency {hidden}")
    js, wasm = (build / (TARGET + ext) for ext in (".js", ".wasm"))
    require(js.stat().st_size and wasm.read_bytes()[:8] == b"\x00asm\x01\x00\x00\x00", "invalid Web artifacts")
    return {item.name: digest(item) for item in (js, wasm)}, digest(link_map)


def produce(tools, sdk, inputs, result):
    nm = shutil.which("llvm-nm", path=tools.env["PATH"])
    require(nm, "llvm-nm required")
    result["nm"] = {"path": nm, "sha256": digest(Path(nm))}
    # Build the bridge only after the Graphics source and build trees have moved.
    archived = tools.root / "archived-provider"
    for package, profiles, folder in (("graphics", PROFILES, "provider"), ("trace", ("dev", "fault"), "bridge")):
        source = tools.root / folder
        for profile in profiles:
            graphics.check_inputs(inputs)
            result["installed"][package][profile] = install(tools, sdk, package, profile, source, nm)
        if package == "graphics":
            source.rename(archived)
        else:
            (source / "engine/bridges").rename(archived / "engine/bridges")
    require(inventory(archived) == inputs["provider"], "provider changed during build")


def check_headers(tools, sdk):
    compiler = read(tools.root / "tools.json")["emscripten"]["path"]
    common = tools.root / "graphics.cpp"
    common.write_text("#include <nova/graphics.hpp>\n", encoding="utf-8")
    trace = tools.root / "trace.cpp"
    trace.write_text("#include <nova/graphics_trace.hpp>\n#include <nova/trace.hpp>\n"
                     "#include <nova/trace_session.hpp>\n", encoding="utf-8")
    for tag in ("ship", "dev", "fault"):
        paths = dependencies(sdk, tag, TARGET)
        cmd = [compiler, "-fsyntax-only", "-std=c++20", "-fno-exceptions", "-fno-rtti",
               *["-I" + str(path / "include") for path in paths.values()]]
        if tag == "ship":
            graphics.expect_error(tools, "reject-shipping-trace", "'nova/graphics_trace.hpp' file not found",
                                  *cmd, trace)
            tools.run("header-ship", *cmd, common)
        else:
            tools.run("header-" + tag, *cmd, trace)


def parse():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--sdk", type=Path)
    group.add_argument("--from-sdk", type=Path)
    parser.add_argument("--apps", action="store_true")
    parser.add_argument("--jobs", type=int, choices=range(1, 7), default=1,
                        help="parallel build jobs per profile (default: 1)")
    for key in ("out", "node", "emscripten", "cache"):
        parser.add_argument("--" + key, required=True, type=Path)
    args = parser.parse_args()
    if args.from_sdk and not args.apps:
        parser.error("use --from-sdk with --apps")
    if not args.out.is_absolute() or args.out.exists():
        parser.error("--out must be a new absolute directory")
    for key, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, key, value.resolve(strict=key != "out"))
    protected = (ROOT, args.sdk or args.from_sdk, args.emscripten, args.cache)
    if any(args.out.is_relative_to(path) for path in protected):
        parser.error("use --out outside sources and tools")
    return args


def main():
    args = parse()
    work = args.out
    work.mkdir(parents=True)
    source, stage, sdk = work / "provider", work / "stage", work / "sdk"
    upstream = args.sdk or args.from_sdk
    web = graphics.web
    scripts = (__file__, graphics.__file__, web.__file__, web.shared.__file__,
               web.shared.lifetime.__file__, web.shared.embed.__file__)
    inputs = {"sdk": copy_sdk(upstream, stage, bool(args.from_sdk)),
              "scripts": {Path(p).resolve().relative_to(ROOT).as_posix(): digest(Path(p)) for p in scripts}}
    if args.sdk:
        inputs["provider"] = graphics.stage_provider(source)
        inputs["provider"].update(graphics.stage(work / "bridge", TRACE_FILES))
    if args.apps:
        inputs["application"] = graphics.stage(work / "project", APP_FILES)
    write(work / "inputs.json", inputs)
    tools = web.WasmBuild(args)
    tools.jobs = args.jobs
    home = work / "home"
    home.mkdir()
    tools.env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home))
    result = {"mode": "WebGL2", "executed": False, "jobs": args.jobs, "applications": {}, "maps": {},
              "installed": {"graphics": {}, "trace": {}}}
    if args.sdk:
        produce(tools, stage, inputs, result)
    stage.rename(sdk)
    manifest = inventory(sdk)
    expected = dict(inputs["sdk"])
    for package, profiles in result["installed"].items():
        for profile, files in profiles.items():
            expected.update({f"{package}/{profile}/{name}": sha for name, sha in files.items()})
    require(manifest == expected, "relocation changed SDK contents")
    result["installed"] = check_layout(sdk)
    if args.sdk:
        check_headers(tools, sdk)
    if args.apps:
        for profile in PROFILES:
            graphics.check_inputs(inputs)
            files, link_map = application(tools, sdk, work / "project", profile)
            result["applications"][profile] = files
            result["maps"][profile] = link_map
        require(inventory(work / "project") == inputs["application"], "application changed during build")
    graphics.check_inputs(inputs)
    require(inventory(upstream) == inputs["sdk"] and inventory(sdk) == manifest, "SDK changed during build")
    require(read(upstream.with_name(upstream.name + ".json")) == inputs["sdk"], "upstream manifest changed")
    pending = work / "sdk.pending"
    write(pending, manifest)
    result.update(sdk=digest(pending), inputs=digest(work / "inputs.json"), tools=digest(work / "tools.json"),
                  commands=digest(work / "commands.jsonl"), logs=inventory(tools.logs))
    write(work / "results.json", result)
    pending.rename(work / "sdk.json")
    print("Web SDK ready", sdk, result["sdk"])


if __name__ == "__main__":
    main()
