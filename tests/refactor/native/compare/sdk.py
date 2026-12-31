"""RFCORE-03. Install one managed SDK and two separate shipping render paths."""
import importlib.util
from pathlib import Path
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    # The CoreCLR driver imports the embedded host helper from tests/library.
    original = sys.path[:]
    try:
        spec.loader.exec_module(module)
    finally:
        sys.path[:] = original
    return module


mixed = _load("mixed_sdk", HERE.parent / "mixed/sdk.py")
coreclr = _load("coreclr_driver", ROOT / "tests/library/language/coreclr/run_coreclr.py")
gfx = mixed.gfx
scripts = [Path(__file__).resolve(), *(Path(m.__file__) for m in (
    mixed, mixed.trace, gfx, gfx.shared, gfx.lifetime, gfx.embed, coreclr)),
    ROOT / "tools/project_builder/nova_builder/cmake_work.py"]


def stage(source: Path) -> None:
    mixed.stage(source)
    files = {
        Path("engine/reflection/public/nova/metadata.hpp"),
        Path("engine/extension/public/nova/modules.hpp"),
        Path("engine/bridges/registration/generate.py"),
        Path("tools/binding_generator/library_metadata.py"),
    }
    # The Halo project builds its shipping bindings from the project declarations.
    files.update(Path("tests/library/metadata") / name for name in (
        "CMakeLists.txt", "NovaHaloConfig.cmake.in", "halo.json", "history.json", "references.json",
        "halo_impl.hpp", "halo_impl.cpp", "game.cpp", "tool.cpp", "example.cpp"))
    for part in ("engine/library/direct", "engine/scripting/language", "engine/modules/coreclr", "sdk/csharp"):
        files.update(p.relative_to(ROOT) for p in (ROOT / part).rglob("*")
                     if p.is_file() and "__pycache__" not in p.parts)
    gfx.snapshot(source, files)


def _package(run, name, project, roots, *flags, extra_includes=()):
    source = run.work / "source"
    build = run.work / "build" / name
    prefix = run.work / "provider" / name
    label = "sdk-" + name
    run(label + "-configure", "cmake", "-S", source / project, "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*roots), f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}",
        *flags)
    gfx.compile_checked(run, label, build, source, *(p / "include" for p in roots), *extra_includes)
    run(label + "-install", "cmake", "--install", build, "--prefix", prefix)
    return prefix


def install(run, dxc: Path) -> dict[str, list[Path]]:
    """Keep Runtime and the language ABI identical across both final link commands."""
    run.env["DOTNET_PROCESSOR_COUNT"] = "2"
    engine = coreclr.runtime(run)
    pack = (Path(engine["dotnet"]).parent / "packs/Microsoft.NETCore.App.Host.win-x64" /
            engine["version"] / "runtimes/win-x64/native")
    gfx.require((pack / "hostfxr.h").is_file(), f"missing .NET host pack: {pack}")
    python = f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"
    source, staging, sdk = (run.work / name for name in ("source", "provider", "sdk"))
    cpu = mixed._cpu(run, source, staging)
    runtime, world, resources = cpu
    halo = _package(run, "halo", "tests/library/metadata", [], python, "-DNOVA_HALO_DEVELOPMENT=OFF")
    language = _package(run, "language", "engine/scripting/language", [runtime, halo],
                        python, "-DNOVA_LANGUAGE_HALO=ON")
    clr = _package(run, "coreclr", "engine/modules/coreclr", [runtime, halo, language],
                   f"-DHOSTFXR_INCLUDE={pack.as_posix()}", extra_includes=(pack,))
    manifest = gfx.read(language / "share/NovaLanguage/manifest.json")
    gfx.require(manifest["haloDigest"] == gfx.digest(halo / "share/NovaHalo/halo.json") and
                not (halo / "share/NovaHalo/halo_dev.json").exists(), "wrong Halo binding or profile")

    lean = _package(run, "direct-resources", "engine/asset/library", [runtime],
                    "-DNOVA_SHIPPING=ON", "-DNOVA_RESOURCES_WORLD=OFF", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON")
    direct = _package(run, "direct", "engine/library/direct", [runtime, lean],
                      python, f"-DNOVA_DXC={dxc.as_posix()}", "-DNOVA_SHIPPING=ON")
    shader = mixed._graphics(run, source, staging, cpu, "ship", dxc)
    gfx.require(shader == gfx.digest(run.work / "build/direct/generated/quad_shaders.hpp"),
                "Direct and Graphics built different shaders")

    files = gfx.inventory(staging)
    staging.rename(sdk)
    gfx.require(gfx.inventory(sdk) == files, "SDK changed during relocation")
    shared = [runtime, halo, language, clr]
    groups = {"direct": [*shared, lean, direct], "graphics": [*shared, world, resources, staging / "graphics/ship"]}
    return {name: [sdk / root.relative_to(staging) for root in roots] for name, roots in groups.items()}
