"""Build and relocate the three Windows x64 D3D12 SDKs. Never run a graphics binary.

Supply --sdk <Resources prefix> --out <fresh absolute directory>. The prefix
must have a sibling sdk.json and inputs.json from the isolated CPU build.
Pass --old-sdk <pre-texture-port SDK> to verify rejection and recovery of
both the producer and the installed consumer in the same build directories.
Use --apps to also link the suites, or --apps --from-sdk <previous out>/sdk
instead of --sdk to link them in a separate fresh directory without rebuilding.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HELPER = HERE.parent / "run_isolated.py"
SPEC = importlib.util.spec_from_file_location("installed_resources", HELPER)
shared = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(shared)
embed = shared.embed
lifetime = shared.lifetime
require = shared.require
digest = shared.digest
inventory = shared.inventory
read = shared.read
write = shared.write
LIBRARY = Path("engine/rendering/library")
RHI = Path("engine/rendering/rhi")
FOUNDATION = Path("engine/foundation")
PORT = Path("engine/asset/library/src/texture_port.hpp")
PROFILES = ("ship", "dev", "fault")
PARTS = ("runtime", "world", "resources")
GRAPHICS = ("graphics", "d3d12", "pipeline", "vertices", "render", "packet", "upload", "retire", "images", "first_use")
RHI_UNITS = ("device/rhi_types", "device/device_base", "device/release_owner", "resources/format",
             "resources/descriptors", "resources/upload_ring", "resources/deferred_deletion", "binding/binding",
             "binding/pipeline", "binding/pipeline_cache", "commands/command_stream", "commands/command_encoder",
             "sync/barrier_compiler", "sync/tracker", "backends/d3d12/d3d12_device")
ARCHIVE = "lib/nova_graphics.lib"
HEADER = "include/nova/graphics.hpp"
TEST_HEADER = "include/nova/graphics_test.hpp"
CONFIG = "lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake"


def snapshot(destination, files):
    """Keep the staged files in the same relative layout as the selected inputs."""
    for name in sorted(files):
        source, target = ROOT / name, destination / name
        require(source.is_file() and source.resolve() == source, f"missing or redirected input: {name}")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    return inventory(destination)


def stage_provider(destination):
    files = {LIBRARY / name for name in ("CMakeLists.txt", "NovaGraphicsConfig.cmake.in",
                                         "public/nova/graphics.hpp", "public/nova/graphics_test.hpp",
                                         "src/build_shaders.py", "src/quad.hlsl", "src/graphics_internal.hpp")}
    units = {LIBRARY / "src" / (name + ".cpp") for name in GRAPHICS}
    units.update(RHI / (name + ".cpp") for name in RHI_UNITS)
    units.add(FOUNDATION / "nova_foundation.cpp")
    for folder in (FOUNDATION, RHI):
        files.update(path.relative_to(ROOT) for path in (ROOT / folder).rglob("*.hpp")
                     if "tests" not in path.parts and ("backends" not in path.parts or "d3d12" in path.parts))
    files.update(path.relative_to(ROOT) for path in (ROOT / RHI / "backends/d3d12").glob("*.inc"))
    return snapshot(destination, files | units | {PORT}), {destination / name for name in units}


def copy_sdk(origin, destination, *, graphics=False):
    expected = read(origin.parent / "sdk.json")
    require(inventory(origin) == expected, "SDK differs from sealed sdk.json")
    sections = {*PARTS, "dev", "ship", "modules"}
    if graphics:
        sections.add("graphics")
    require({Path(name).parts[0] for name in expected} == sections, "unexpected SDK components")
    for name, folder, header in (("runtime", "library", "frame.hpp"), ("world", "scene/library", "world.hpp"),
                                 ("resources", "asset/library", "resources_change.hpp")):
        require(expected[f"{name}/include/nova/{header}"] == digest(ROOT / "engine" / folder / "public/nova" / header),
                f"stale SDK header: {header}")
    shutil.copytree(origin, destination)
    require(inventory(destination) == expected, "SDK changed during copy")
    return expected


def configure(run, label, project, build, roots, *flags, error=None):
    resources = roots[-1] / "lib/cmake/NovaResources"
    run(label, "cmake", "-S", project, "-B", build, *lifetime.OPTIONS, *lifetime.search_paths(*roots),
        f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}",
        f"-DNovaResources_DIR:PATH={resources.as_posix()}", *flags, expected_error=error)
    if error:
        require(not (build / "build.ninja").exists(), f"{label}: generated a rejected configuration")


def compile_checked(run, label, build, *allowed):
    # Both Graphics and RHI have a pipeline.cpp. The object path, unlike the
    # source basename, is unique even with two cl processes in flight.
    run(label + "-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    commands = read(build / "compile_commands.json")
    sources = {(Path(item["directory"]) / item["file"]).resolve() for item in commands}
    records = [json.loads(p.read_text(encoding="utf-8-sig"))["Data"] for p in build.rglob("*.obj.json")]
    units = {Path(row["Source"]).resolve(): {Path(p).resolve() for p in row["Includes"]} for row in records}
    require(sources == units.keys() and len(sources) == len(records) == len(commands),
            f"{label}: missing or duplicated compiler dependency reports")
    system = tuple(Path(p).resolve() for p in run.env["INCLUDE"].split(";") if p)
    for path in sources.union(*units.values()):
        require(any(path.is_relative_to(folder) for folder in (build, *allowed, *system)),
                f"{label}: unexpected source or include: {path}")
    for entry in commands:
        require(all(flag in entry["command"] for flag in ("/GR-", "/EHs-c-")),
                f"{label}: missing compile policy for {entry['file']}")
    write(run.work / f"{label}-includes.json", {str(src): sorted(map(str, deps)) for src, deps in units.items()})
    return units, commands


def check_package(prefix, tag):
    files = inventory(prefix)
    expected = {HEADER, ARCHIVE, CONFIG, *("lib/cmake/NovaGraphics/NovaGraphics" + name + ".cmake"
                                          for name in ("ConfigVersion", "Targets", "Targets-release"))}
    if tag == "fault":
        expected.add(TEST_HEADER)
    require(files.keys() == expected, f"{tag}: unexpected installed Graphics files: {files.keys() ^ expected}")
    config = (prefix / CONFIG).read_text(encoding="utf-8")
    for key, value in (("BACKEND", '"d3d12"'), ("SHIPPING", "ON" if tag == "ship" else "OFF"),
                       ("TESTS", "ON" if tag == "fault" else "OFF")):
        require(f"set(NovaGraphics_{key} {value})" in config, f"{tag}: wrong installed {key}")
    return files


def produce(run, tag, expected_sources, dxc):
    work = run.work
    source = work / "source"
    project = source / LIBRARY
    roots = [work / "upstream" / name for name in PARTS]
    build = work / ("provider-" + tag)
    fault = tag == "fault"
    flags = [f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", f"-DNOVA_DXC={dxc.as_posix()}",
             "-DNOVA_SHIPPING=" + ("ON" if tag == "ship" else "OFF")]
    if tag == "ship":
        configure(run, "reject-shipping-fault", project, build, roots, *flags, "-DNOVA_GRAPHICS_TESTS=ON",
                  error="Device fault injection is unavailable in shipping builds")
    if tag == "dev" and (work / "legacy").is_dir():
        configure(run, "reject-legacy-provider", project, build, [*roots[:-1], work / "legacy"], *flags,
                  error="Rebuild with NovaResources texture port 1")
    configure(run, tag + "-configure", project, build, roots, *flags,
              "-DNOVA_GRAPHICS_TESTS=" + ("ON" if fault else "OFF"))
    units, commands = compile_checked(run, tag, build, source, *(root / "include" for root in roots))
    require(units.keys() == expected_sources, f"{tag}: unexpected translation units")
    for item in commands:
        command = item["command"]
        require("NOVA_BACKEND_D3D12=1" in command and "NOVA_RHI_ENABLE_TEST_HOOKS=0" in command and
                ("NOVA_SHIPPING=" + str(int(tag == "ship"))) in command and
                ("NOVA_GRAPHICS_TESTS=1" in command) == fault and
                ("NOVA_D3D12_LOCAL_RECOVERY_TEST=1" in command) == fault, f"{tag}: wrong variant flags")
    shader = build / "generated/quad_shaders.hpp"
    require(shader in units[project / "src/pipeline.cpp"] and source / PORT in units[project / "src/graphics.cpp"],
            f"{tag}: missing shader or texture port")
    required = {roots[0] / "include/nova/frame.hpp", roots[1] / "include/nova/world_draw.hpp",
                roots[2] / "include/nova/resources_change.hpp"}
    require(required <= set().union(*units.values()), f"{tag}: missing installed dependency")
    stage = work / "installed" / tag
    run(tag + "-install", "cmake", "--install", build, "--prefix", stage)
    files = check_package(stage, tag)
    for name in (HEADER, TEST_HEADER) if fault else (HEADER,):
        require(files[name] == digest(project / "public/nova" / Path(name).name), f"{tag}: header drift")
    symbols = run(tag + "-symbols", "dumpbin", "/linkermember:1", stage / ARCHIVE)
    for symbol in ("?Open@graphics@nova", "?Draw@graphics@nova", "?Recover@graphics@nova"):
        require(symbol in symbols, f"{tag}: missing {symbol}")
    for symbol in ("?RemoveLocal@test@graphics", "?RejectUpload@test@graphics", "?QuarantineForStop@test@graphics",
                   "?RemoveLocalTestDevice@"):
        require((symbol in symbols) == fault, f"{tag}: wrong fault symbol visibility: {symbol}")
    write(work / (tag + "-install.json"), files)
    return {"files": files, "units": len(units), "shader": digest(shader)}


def relocate(run, origin, inputs, dxc):
    work = run.work
    sdk = work / "sdk"
    cpu = work / "upstream"
    inputs["sdk"] = copy_sdk(origin, cpu)
    inputs["provider"], units = stage_provider(work / "source")
    trusted = read(origin.parent / "inputs.json")
    require(trusted["provider"][PORT.as_posix()] == inputs["provider"][PORT.as_posix()],
            "Graphics and Resources disagree about texture_port.hpp")
    write(work / "inputs.json", inputs)
    profiles = {tag: produce(run, tag, units, dxc) for tag in PROFILES}
    require(inventory(work / "source") == inputs["provider"], "provider inputs changed")
    require(len({v["shader"] for v in profiles.values()}) == 1, "shader changed between builds")
    require(len({v["files"][ARCHIVE] for v in profiles.values()}) == 3, "identical profile archives")
    require(inventory(cpu) == inputs["sdk"], "CPU SDK changed during build")
    cpu.rename(sdk)
    (work / "installed").rename(sdk / "graphics")
    for name in ("source", *("provider-" + p for p in PROFILES)):
        (work / name).rename(work / ("retired-" + name))
    return profiles


# The link check holds addresses only. It never opens a window or a device.
PROBE_CMAKE = """cmake_minimum_required(VERSION 3.23)
project(GraphicsLink LANGUAGES CXX)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
if(NOT NovaGraphics_BACKEND STREQUAL "d3d12" OR
   NOT NovaGraphics_TESTS STREQUAL NOVA_GRAPHICS_TESTS OR NOT NovaGraphics_SHIPPING STREQUAL NOVA_SHIPPING)
    message(FATAL_ERROR "Wrong Graphics package profile")
endif()
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_executable(probe main.cpp)
if(NOVA_GRAPHICS_TESTS)
    target_sources(probe PRIVATE test.cpp)
    target_compile_definitions(probe PRIVATE CHECK_FAULT=1)
endif()
target_compile_options(probe PRIVATE /W4 /WX /GR- /EHs-c- /utf-8 /permissive-)
target_link_options(probe PRIVATE /MAP:probe.map)
target_link_libraries(probe PRIVATE Nova::Graphics)
"""
PROBE_MAIN = """#include <nova/graphics.hpp>
namespace {
auto* volatile openDisplay = &nova::graphics::Open;
auto* volatile draw = &nova::graphics::Draw;
auto* volatile recover = &nova::graphics::Recover;
} // namespace
#if defined(CHECK_FAULT)
bool HasFaults() noexcept;
#endif
int main() {
#if defined(CHECK_FAULT)
    if (!HasFaults()) {
        return 1;
    }
#endif
    return openDisplay && draw && recover ? 0 : 1;
}
"""
PROBE_TEST = """#include <nova/graphics_test.hpp>
bool HasFaults() noexcept {
    auto* volatile remove = &nova::graphics::test::RemoveLocal;
    auto* volatile reject = &nova::graphics::test::RejectUpload;
    auto* volatile quarantine = &nova::graphics::test::QuarantineForStop;
    return remove && reject && quarantine;
}
"""


def packages(sdk, tag):
    return [sdk / "graphics" / tag, *(sdk / name for name in PARTS)]


def verify_links(run, label, build, roots, name, tag):
    commands = run(label + "-commands", "ninja", "-C", build, "-t", "commands")
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    for prefix, package in zip(roots, ("NovaGraphics", "NovaRuntime", "NovaWorld", "NovaResources"), strict=True):
        path = prefix / "lib/cmake" / package
        require(f"{package}_DIR:PATH={path.as_posix()}" in cache.splitlines(), f"{label}: wrong {package} prefix")
    require(embed.normalized(str(roots[0] / ARCHIVE)) in embed.normalized(commands), "wrong Graphics archive")
    for hidden in [ROOT, run.work / "source", run.work / "installed", run.work / "upstream", run.work / "legacy",
                   *(run.work / "sdk" / name for name in ("dev", "ship", "modules")),
                   *(run.work / "sdk/graphics" / other for other in PROFILES if other != tag)]:
        require(embed.normalized(str(hidden)) + "/" not in embed.normalized(commands + cache),
                f"{label}: hidden prefix found: {hidden}")
    binary = build / (name + ".exe")
    link_map = build / (name + ".map")
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    require("nova_graphics:" in mapped and "nova_resources:" in mapped and "nova_runtime:" in mapped,
            f"{label}: missing required link inputs")
    imports = run(label + "-imports", "dumpbin", "/imports", binary)
    # Some Windows SDK import libraries bind D3D12CreateDevice by ordinal.
    # Verify the DLLs in the PE and the named imports in the linker's map.
    require("d3d12.dll" in imports.lower() and "dxgi.dll" in imports.lower()
            and "__imp_D3D12CreateDevice" in mapped and "__imp_CreateDXGIFactory2" in mapped,
            f"{label}: missing D3D12 imports")
    return {"executable": digest(binary), "map": digest(link_map)}


def probe(run, tag):
    work = run.work
    project = work / "link"
    project.mkdir(exist_ok=True)
    for name, body in (("main.cpp", PROBE_MAIN), ("test.cpp", PROBE_TEST), ("CMakeLists.txt", PROBE_CMAKE)):
        (project / name).write_text(body, encoding="utf-8")
    roots = packages(work / "sdk", tag)
    label = "probe-" + tag
    build = work / label
    fault = tag == "fault"
    flags = ["-DNOVA_GRAPHICS_TESTS=" + ("ON" if fault else "OFF"),
             "-DNOVA_SHIPPING=" + ("ON" if tag == "ship" else "OFF")]
    if not fault:
        text = run(label + "-no-fault", "cl", "/nologo", "/std:c++20", "/Zs", "/GR-", "/EHs-c-",
                   *("/I" + str(p / "include") for p in roots), project / "test.cpp",
                   expected_error="graphics_test.hpp")
        require("C1083" in text, f"{tag}: unexpected negative header test")
    if tag == "dev" and (work / "legacy").is_dir():
        configure(run, "reject-legacy-consumer", project, build, [*roots[:-1], work / "legacy"], *flags,
                  error="NovaResources texture port 1 is required")
    if fault:
        # Start with an empty cache to prove that finding the test prefix
        # alone cannot enable test hooks. Reject an ordinary shipping
        # consumer, then isolate the shipping flag with tests opted in.
        configure(run, "reject-implicit-fault", project, build, roots, error="Graphics SDK profile mismatch")
        configure(run, "reject-shipping-import", project, build, roots,
                  "-DNOVA_SHIPPING=ON", "-DNOVA_GRAPHICS_TESTS=OFF", error="Graphics SDK profile mismatch")
        configure(run, "reject-shipping-opt-in", project, build, roots,
                  "-DNOVA_SHIPPING=ON", "-DNOVA_GRAPHICS_TESTS=ON", error="Graphics SDK profile mismatch")
    configure(run, label + "-configure", project, build, roots, *flags)
    units, _ = compile_checked(run, label, build, project, *(p / "include" for p in roots))
    require(roots[0] / HEADER in units[project / "main.cpp"], f"{tag}: missing graphics.hpp")
    if fault:
        require(roots[0] / TEST_HEADER in units[project / "test.cpp"], "missing fault header")
    return verify_links(run, label, build, roots, "probe", tag)


def build_apps(run):
    work = run.work
    project = work / "app"
    files = {path.relative_to(ROOT) for path in HERE.iterdir()
             if path.name == "CMakeLists.txt" or (path.suffix in (".hpp", ".cpp") and path.name != "browser.cpp")}
    files.update((HERE.parent / "project" / name).relative_to(ROOT) for name in ("io.hpp", "io.cpp"))
    inputs = snapshot(project, files)
    write(work / "application.json", inputs)
    source = project / HERE.relative_to(ROOT)
    result = {}
    for tag in PROFILES:
        roots = packages(work / "sdk", tag)
        label = "suite-" + tag
        build = work / ("build-" + tag)
        dev, fault = tag != "ship", tag == "fault"
        mode = ["-DNOVA_CONSUMER_DEVELOPMENT=" + ("ON" if dev else "OFF"),
                "-DNOVA_SHIPPING=" + ("OFF" if dev else "ON")]
        configure(run, label + "-reject", source, build, roots, *mode,
                  "-DNOVA_GRAPHICS_TESTS=" + ("OFF" if fault else "ON"), error="Graphics SDK profile mismatch")
        configure(run, label + "-configure", source, build, roots, *mode,
                  "-DNOVA_GRAPHICS_TESTS=" + ("ON" if fault else "OFF"))
        units, commands = compile_checked(run, label, build, project, *(p / "include" for p in roots))
        expected = {project / p for p in files if p.suffix == ".cpp" and (fault or p.name != "loss.cpp")}
        require(units.keys() == expected, f"{tag}: wrong application units: {units.keys() ^ expected}")
        for entry in commands:
            require(("NOVA_CONSUMER_DEVELOPMENT=1" in entry["command"]) == dev
                    and ("NOVA_GRAPHICS_TESTS=1" in entry["command"]) == fault,
                    f"{tag}: wrong application flags for {entry['file']}")
        includes = set().union(*units.values())
        require(roots[0] / HEADER in includes and (roots[0] / TEST_HEADER in includes) == fault,
                f"{tag}: wrong installed Graphics headers")
        result[tag] = verify_links(run, label, build, roots, "nova_graphics_suite", tag)
    require(inventory(project) == inputs, "application inputs changed")
    require(all(digest(ROOT / p) == value for p, value in inputs.items()), "application source changed")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--sdk", type=Path)
    source.add_argument("--from-sdk", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--old-sdk", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--apps", action="store_true")
    args = parser.parse_args()
    if args.from_sdk and (not args.apps or args.dxc or args.old_sdk):
        parser.error("--from-sdk requires --apps and cannot take --dxc or --old-sdk")
    origin = (args.sdk or args.from_sdk).resolve(strict=True)
    work = args.out.resolve()
    legacy = args.old_sdk.resolve(strict=True) if args.old_sdk else None
    if not args.out.is_absolute() or any(work.is_relative_to(p) for p in (ROOT, origin, legacy) if p):
        parser.error("--out must be a new absolute directory outside the checkout and SDK")
    work.mkdir(parents=True, exist_ok=False)
    run = embed.Run(work)
    records = work / "records.cmake"
    records.write_text('string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n',
                       encoding="utf-8")
    sdk = work / "sdk"
    inputs = {"scripts": {p.relative_to(ROOT).as_posix(): digest(p) for p in
                          (Path(__file__).resolve(), HELPER, Path(lifetime.__file__), Path(embed.__file__))},
              "records": digest(records)}
    summary = {"mode": "D3D12", "executed": False, "toolchain": digest(work / "toolchain.json")}
    if args.sdk:
        if legacy:
            old = read(legacy.parent / "install.json")
            require(old == inventory(legacy / "resources"), "legacy SDK differs from its install manifest")
            shutil.copytree(legacy / "resources", work / "legacy")
            require(old == inventory(work / "legacy"), "legacy copy differs")
            inputs["legacy"] = old
        found = args.dxc or shutil.which("dxc.exe", path=run.env["PATH"])
        require(found, "DXC not found, pass --dxc with a Windows SDK x64 dxc.exe")
        dxc = Path(found).resolve(strict=True)
        inputs["dxc"] = {"path": str(dxc), "sha256": digest(dxc)}
        run("dxc", dxc, "--version")
        summary["provider"] = relocate(run, origin, inputs, dxc)
        require(digest(dxc) == inputs["dxc"]["sha256"], "DXC changed during build")
        summary["probes"] = {tag: probe(run, tag) for tag in PROFILES}
    else:
        inputs["sdk"] = copy_sdk(origin, sdk, graphics=True)
        write(work / "inputs.json", inputs)
    for tag in PROFILES:
        files = check_package(sdk / "graphics" / tag, tag)
        if args.sdk:
            require(files == summary["provider"][tag]["files"], f"{tag}: relocation drift")
    installed = inventory(sdk)
    write(work / "sdk.json", installed)
    if args.apps:
        summary["apps"] = build_apps(run)
        summary["application"] = digest(work / "application.json")
    if legacy:
        require(inventory(legacy / "resources") == inputs["legacy"] == inventory(work / "legacy"),
                "legacy SDK changed during verification")
    require(inventory(sdk) == installed and inventory(origin) == inputs["sdk"], "SDK changed during verification")
    for group in ("provider", "scripts"):
        for name, value in inputs.get(group, {}).items():
            require(digest(ROOT / name) == value, f"changed input: {name}")
    summary.update(inputs=digest(work / "inputs.json"), sdk=digest(work / "sdk.json"),
                   commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", summary)
    print("Graphics Windows profiles built without execution", work / "summary.json")


if __name__ == "__main__":
    main()
