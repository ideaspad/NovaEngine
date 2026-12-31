"""RFCORE-03 order diagnostic. Pair shipping Direct with the development observer."""
import importlib.util
from pathlib import Path
import sys


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("compare_sdk", HERE.parent / "sdk.py")
compare = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(compare)
gfx, trace = compare.gfx, compare.mixed.trace
scripts = [Path(__file__).resolve(), *compare.scripts]
stage = compare.stage


def _check_abi(commands, *, direct):
    trace.check_graphics("ship" if direct else "dev", commands)
    # Private layouts use defined(...), so a test macro set to zero is also wrong.
    forbidden = ("NOVA_GRAPHICS_TESTS", "NOVA_D3D12_LOCAL_RECOVERY_TEST",
                 "NOVA_GRAPHICS_TRACE" if direct else "NOVA_GRAPHICS_DIRECT")
    for entry in commands:
        command = entry["command"]
        gfx.require(all(key not in command for key in forbidden) and
                    ("NOVA_GRAPHICS_DIRECT=1" in command) == direct,
                    f"unexpected graphics ABI: {entry['file']}")


def _observer(run, roots, python, dxc):
    source = run.work / "source"
    project = source / gfx.LIBRARY
    label = "sdk-graphics-dev"
    build = run.work / "build" / label
    gfx.configure(run, label + "-configure", project, build, roots, *trace.flags("dev"), python, dxc)
    units, commands = gfx.compile_checked(run, label, build, project, source / gfx.PORT, source / gfx.RHI,
                                          source / gfx.FOUNDATION, *(p / "include" for p in roots))
    _check_abi(commands, direct=False)
    shader = build / "generated/quad_shaders.hpp"
    headers = units[project / "src/graphics.cpp"]
    gfx.require({project / "public/nova/graphics_trace.hpp", source / gfx.PORT} <= headers and
                shader in units[project / "src/pipeline.cpp"], "missing observer, texture port or shader")
    gfx.require(gfx.digest(shader) == gfx.digest(run.work / "build/direct/generated/quad_shaders.hpp"),
                "Direct and Graphics built different shaders")
    prefix = run.work / "provider/graphics/dev"
    run(label + "-install", "cmake", "--install", build, "--prefix", prefix)
    files = trace.check_package(prefix, "Graphics", "dev")
    gfx.require(files[gfx.ARCHIVE] == gfx.digest(build / "nova_graphics.lib"), "changed Graphics archive")
    symbols = run(label + "-symbols", "dumpbin", "/linkermember:1", prefix / gfx.ARCHIVE)
    gfx.require("?DrawObserved@graphics@nova" in symbols and "@test@graphics" not in symbols and
                "?RemoveLocalTestDevice@" not in symbols, "expected observer without fault injection")
    return prefix


def install(run, dxc: Path) -> dict[str, list[Path]]:
    """Use the comparison's CPU and language packages with one renderer per prefix list."""
    run.env["DOTNET_PROCESSOR_COUNT"] = "2"
    engine = compare.coreclr.runtime(run)
    pack = (Path(engine["dotnet"]).parent / "packs/Microsoft.NETCore.App.Host.win-x64" /
            engine["version"] / "runtimes/win-x64/native")
    gfx.require((pack / "hostfxr.h").is_file(), f"missing .NET host pack: {pack}")
    python = f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"
    compiler = f"-DNOVA_DXC={dxc.as_posix()}"
    source, staging, sdk = (run.work / name for name in ("source", "provider", "sdk"))
    roots = compare.mixed._cpu(run, source, staging)
    runtime, world, resources = roots
    package = compare._package
    halo = package(run, "halo", "tests/library/metadata", [], python, "-DNOVA_HALO_DEVELOPMENT=OFF")
    language = package(run, "language", "engine/scripting/language", [runtime, halo], python, "-DNOVA_LANGUAGE_HALO=ON")
    clr = package(run, "coreclr", "engine/modules/coreclr", [runtime, halo, language],
                  f"-DHOSTFXR_INCLUDE={pack.as_posix()}", extra_includes=(pack,))
    manifest = gfx.read(language / "share/NovaLanguage/manifest.json")
    gfx.require(manifest["haloDigest"] == gfx.digest(halo / "share/NovaHalo/halo.json") and
                not (halo / "share/NovaHalo/halo_dev.json").exists(), "wrong Halo binding or profile")
    lean = package(run, "direct-resources", "engine/asset/library", [runtime],
                   "-DNOVA_SHIPPING=ON", "-DNOVA_RESOURCES_WORLD=OFF", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON")
    direct = package(run, "direct", "engine/library/direct", [runtime, lean], python, compiler, "-DNOVA_SHIPPING=ON")
    _check_abi(gfx.read(run.work / "build/direct/compile_commands.json"), direct=True)
    graphics = _observer(run, roots, python, compiler)
    files = gfx.inventory(staging)
    staging.rename(sdk)
    gfx.require(gfx.inventory(sdk) == files, "SDK changed during relocation")
    shared = [runtime, halo, language, clr]
    groups = {"direct": [*shared, lean, direct], "graphics": [*shared, world, resources, graphics]}
    return {name: [sdk / root.relative_to(staging) for root in paths] for name, paths in groups.items()}
