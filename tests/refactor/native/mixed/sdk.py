"""RFCORE-02. Stage and relocate the Windows SDKs without opening a device."""
import importlib.util
from pathlib import Path
import sys


ROOT = Path(__file__).resolve().parents[4]
DRIVER = ROOT / "tests/library/trace/windows_sdk.py"
SPEC = importlib.util.spec_from_file_location("trace_windows", DRIVER)
trace = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(trace)
gfx = trace.gfx


def stage(source: Path) -> None:
    """Select the regular graphics producer. The standalone Direct target stays out."""
    gfx.stage_provider(source)
    files = {
        Path("cmake/NovaMsvcIncludes.cmake"),
        Path("engine/asset/private/sha256.hpp"),
        Path("engine/bridges/resources/resource_service.cpp"),
        Path("engine/bridges/resources/world_resources.cpp"),
        Path("engine/bridges/scene/world_service.cpp"),
        Path("engine/bridges/scene/world_draw.cpp"),
        gfx.LIBRARY / "public/nova/graphics_trace.hpp",
    }
    for part in ("cmake/library", "engine/library/public", "engine/library/src",
                 "engine/scene/library", "engine/asset/library"):
        files.update(p.relative_to(ROOT) for p in (ROOT / part).rglob("*") if p.is_file())
    gfx.snapshot(source, files - {gfx.PORT})


def _cpu(run, source, staging):
    roots = []
    for name, project, flags in (
        ("runtime", "cmake/library", ()),
        ("world", "engine/scene/library", ("-DNOVA_SHIPPING=ON",)),
        ("resources", "engine/asset/library", ("-DNOVA_SHIPPING=ON", "-DNOVA_RESOURCES_WORLD=ON",
                                             "-DNOVA_RESOURCES_SHIPPING_STRIP=ON")),
    ):
        label = "sdk-" + name
        build = run.work / "build" / name
        run(label + "-configure", "cmake", "-S", source / project, "-B", build, *gfx.lifetime.OPTIONS,
            *gfx.lifetime.search_paths(*roots), f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}",
            *flags)
        gfx.compile_checked(run, label, build, source, *(p / "include" for p in roots))
        prefix = staging / name
        run(label + "-install", "cmake", "--install", build, "--prefix", prefix)
        roots.append(prefix)
    return roots


def _graphics(run, source, staging, roots, tag, dxc):
    label = "sdk-graphics-" + tag
    project = source / gfx.LIBRARY
    build = run.work / "build" / label
    gfx.configure(run, label + "-configure", project, build, roots, *trace.flags(tag),
                  f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", f"-DNOVA_DXC={dxc.as_posix()}")
    # World and Runtime declarations must come from the CPU installations.
    units, commands = gfx.compile_checked(run, label, build, project, source / gfx.PORT, source / gfx.RHI,
                                          source / gfx.FOUNDATION, *(p / "include" for p in roots))
    trace.check_graphics(tag, commands)
    shader = build / "generated/quad_shaders.hpp"
    gfx.require(shader in units[project / "src/pipeline.cpp"] and source / gfx.PORT in units[project / "src/graphics.cpp"],
                f"{tag}: missing shader or texture port")
    prefix = staging / "graphics" / tag
    run(label + "-install", "cmake", "--install", build, "--prefix", prefix)
    files = trace.check_package(prefix, "Graphics", tag)
    gfx.require(files[gfx.ARCHIVE] == gfx.digest(build / "nova_graphics.lib"), f"{tag}: changed graphics archive")
    symbols = run(label + "-symbols", "dumpbin", "/linkermember:1", prefix / gfx.ARCHIVE)
    for symbol in ("?DrawObserved@graphics@nova", "?RemoveLocal@test@graphics", "?RemoveLocalTestDevice@"):
        gfx.require((symbol in symbols) == (tag == "fault"), f"{tag}: wrong symbol visibility for {symbol}")
    return gfx.digest(shader)


def install(run, dxc: Path) -> dict[str, list[Path]]:
    """Return one complete prefix list per profile, with exactly one Graphics package."""
    source, staging, sdk = (run.work / name for name in ("source", "provider", "sdk"))
    roots = _cpu(run, source, staging)
    tags = ("ship", "fault")
    shaders = [_graphics(run, source, staging, roots, tag, dxc) for tag in tags]
    gfx.require(shaders[0] == shaders[1], "quad shaders differ between profiles")
    before = gfx.inventory(staging)
    staging.rename(sdk)
    gfx.require(gfx.inventory(sdk) == before, "SDK changed during relocation")
    shared = [sdk / root.name for root in roots]
    return {tag: [*shared, sdk / "graphics" / tag] for tag in tags}
