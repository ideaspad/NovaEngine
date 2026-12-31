"""Install NovaWorld and test a standalone application on Windows x64.

Run with Python 3.11+, CMake 3.23+, Ninja and VS 2022. Supply the SDK root
containing files.json, runtime, modules, dev and ship. Use a new --out directory.
"""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import sys
from types import SimpleNamespace


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HELPER = ROOT / "tests/library/embed/run_isolated.py"
SPEC = importlib.util.spec_from_file_location("embed", HELPER)
embed = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(embed)
OPTIONS = ("-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
           "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
           "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY")


def project_sample():
    contract = ROOT / "specs/010-library/contracts/project-sample.md"
    return json.loads(contract.read_text(encoding="utf-8").split("```json", 1)[1].split("```", 1)[0])


def prepare_inputs(directory):
    """Rebake the project sample with the repository importer, including two negative inputs."""
    sys.path.insert(0, str(ROOT / "tools/asset_baker"))
    from nova_baker.atlas import texture

    sample = project_sample()
    metadata = sample["art/blade.png.meta"]
    main = sample["prefabs/main.json"]["nodes"][0]["image"]
    preview = sample["prefabs/preview.json"]["nodes"][0]["image"]
    part = metadata["import"]["slices"][0]
    embed.require(metadata["guid"] == preview["guid"] == "c300000000000012" and
                  metadata["key"] == main["key"] == "gear/blade" and
                  part["localId"] == main["localId"] == preview["localId"] == "7" and
                  part["rect"] == [0, 0, 1, 1], "V05 texture identity changed")
    directory.mkdir()
    png = directory / "blade.png"
    shutil.copyfile(ROOT / "tests/authoring/fixture_project/assets_src/hero.png", png)
    embed.require(embed.digest(png) == "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0",
                  "unexpected V05 source")
    payload = texture(SimpleNamespace(data=png.read_bytes(), name="art/blade.png", deps=[]))
    good = directory / "blade.nrg1"
    good.write_bytes(payload)
    embed.require(embed.digest(good) == "660aecae89102fcabacc91a92090e9247df8f9b7fd9bbfec35799d65292e8716",
                  "unexpected V05 payload")
    (directory / "short.nrg1").write_bytes(payload[:-1])
    # Damage the last pixel. Merely checking the header or the sampled slice must not suffice.
    (directory / "corrupt.nrg1").write_bytes(payload[:-1] + bytes([payload[-1] ^ 1]))
    embed.write_json(directory / "blade.png.meta", metadata)
    return embed.inventory(directory)


def stage(work, origin, projects=("lifetime",)):
    sdk = work / "sdk"
    manifest = json.loads((origin / "files.json").read_text(encoding="utf-8"))
    for package in ("runtime", "modules", "dev", "ship"):
        shutil.copytree(origin / package, sdk / package)
        embed.require(embed.inventory(sdk / package) == manifest[package], f"SDK drift in {package}")

    # The installed provider and each of the consumers have distinct source trees.
    app = work / "app"
    source = work / "source"
    for part in ("engine/scene/library", "engine/foundation"):
        shutil.copytree(ROOT / part, source / part)
    bridges = Path("engine/bridges/scene")
    (source / bridges).mkdir(parents=True)
    for unit in ("world_service.cpp", "world_draw.cpp"):
        shutil.copyfile(ROOT / bridges / unit, source / bridges / unit)
    files = ["project/test_catalog.hpp", "project/test_catalog.cpp", "project/halo_adapter.hpp",
             "project/halo_adapter.cpp"]
    if "draw" in projects:
        files.extend(("project/draw_catalog.hpp", "project/draw_catalog.cpp"))
    for project in projects:
        files.extend((f"{project}/main.cpp", f"{project}/CMakeLists.txt"))
    for name in files:
        (app / name).parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(HERE.parent / name, app / name)
    scripts = [Path(__file__).resolve(), HELPER, ROOT / "tools/asset_baker/nova_baker/atlas.py",
               ROOT / "specs/010-library/contracts/project-sample.md"]
    inputs = {"sdk": embed.inventory(sdk), "manifest": embed.digest(origin / "files.json"),
              "provider": embed.inventory(source), "application": embed.inventory(app),
              "inputs": prepare_inputs(work / "inputs"),
              "tools": {p.relative_to(ROOT).as_posix(): embed.digest(p) for p in scripts}}
    embed.write_json(work / "inputs.json", inputs)
    return inputs


def search_paths(*prefixes):
    paths = ";".join(p.as_posix() for p in prefixes)
    return (f"-DCMAKE_PREFIX_PATH={paths}", f"-DCMAKE_FIND_ROOT_PATH={paths}")


def compile_checked(run, name, build, *roots):
    # Localized /showIncludes lines may leave an empty Ninja database. Require
    # an MSVC dependency record for each translation unit on both sides.
    records = build / "compiler-inputs"
    records.mkdir()
    run.env["_CL_"] = f'/sourceDependencies "{records}"'
    try:
        run(name + "-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    finally:
        del run.env["_CL_"]
    allowed = [build, *roots]
    allowed.extend(Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p)
    units = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    compiled = {(Path(u["directory"]) / u["file"]).resolve() for u in units}
    reports = [json.loads(p.read_text(encoding="utf-8-sig"))["Data"] for p in records.glob("*.json")]
    dependencies = {Path(row["Source"]).resolve(): {Path(p).resolve() for p in row["Includes"]}
                    for row in reports}
    embed.require(compiled == dependencies.keys() and len(compiled) == len(reports) == len(units),
                  f"missing {name} compiler dependency record")
    inputs = set().union(*dependencies.values())
    for path in inputs | compiled:
        embed.require(any(path.is_relative_to(directory) for directory in allowed),
                      f"unexpected source or include: {path}")
    return dependencies, inputs


def install(run):
    work = run.work
    provider = work / "provider"
    source = work / "source"
    original = work / "installed"
    sdk = work / "sdk"
    run("configure", "cmake", "-S", source / "engine/scene/library", "-B", provider, *OPTIONS,
        *search_paths(sdk / "runtime"))
    compiled, inputs = compile_checked(run, "provider", provider, source, sdk / "runtime/include")
    embed.require(sdk / "runtime/include/nova/runtime.hpp" in inputs, "missing installed Runtime header")
    draw = source / "engine/bridges/scene/world_draw.cpp"
    expected = {source / "engine/scene/library/src/world_internal.hpp",
                source / "engine/scene/library/public/nova/world_draw.hpp",
                sdk / "runtime/include/nova/frame.hpp"}
    embed.require(draw in compiled and expected <= compiled[draw], "missing draw bridge dependencies")
    run("provider-deps", "ninja", "-C", provider, "-t", "deps")
    run("install", "cmake", "--install", provider, "--prefix", original)
    manifest = embed.inventory(original)
    embed.write_json(work / "install.json", manifest)
    headers = {p for p in manifest if p.startswith("include/")}
    embed.require(headers == {"include/nova/world.hpp", "include/nova/world_resources.hpp",
                              "include/nova/world_prefab.hpp", "include/nova/world_draw.hpp"},
                  "unexpected public World headers")
    for header in headers:
        embed.require(embed.digest(source / "engine/scene/library/public" / Path(header).relative_to("include"))
                      == manifest[header], f"changed during installation: {header}")
    # Move only fresh outputs of this invocation. The build, private source and
    # original prefix must be unavailable for all external applications.
    for before, after in ((original, sdk / "world"), (source, work / "retired-source"),
                          (provider, work / "retired-build")):
        embed.require(before.resolve().parent == work and after.resolve().is_relative_to(work),
                      "unexpected path outside isolated build")
        before.rename(after)
    embed.require(embed.inventory(sdk / "world") == manifest, "relocation changed the World package")
    return {"units": len(compiled), "headers": len(inputs), "library": manifest["lib/nova_world.lib"]}


def audit(run, build, prefixes, origin, compiled, inputs, target, headers, extra_symbols):
    work = run.work
    name = build.name
    commands = run(name + "-commands", "ninja", "-C", build, "-t", "commands")
    deps = run(name + "-deps", "ninja", "-C", build, "-t", "deps")
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    wrong_profile = work / "sdk" / ("ship" if prefixes[-1].name == "dev" else "dev")
    for hidden in (ROOT, origin, work / "source", work / "provider", work / "installed",
                   work / "retired-source", work / "retired-build", wrong_profile):
        embed.require(embed.normalized(str(hidden)) + "/" not in embed.normalized(commands + deps + cache),
                      f"application references hidden input {hidden}")
    for prefix, package in zip(prefixes, ("NovaWorld", "NovaRuntime", "NovaModules", "NovaHalo"), strict=True):
        location = prefix / "lib/cmake" / package
        embed.require(f"{package}_DIR:PATH={location.as_posix()}" in cache.splitlines(),
                      f"wrong package directory for {package}")
    for prefix, header in zip(prefixes, ("world.hpp", "runtime.hpp", "services.hpp", "halo.hpp"), strict=True):
        embed.require(prefix / "include/nova" / header in inputs, f"missing installed {header}")

    for header in headers:
        path = work / "sdk/world/include/nova" / header
        unit = build / f"include_{path.stem}.cpp"
        embed.require(unit in compiled and path in compiled[unit] and
                      unit.read_text(encoding="utf-8").strip() == f"#include <nova/{header}>",
                      f"missing standalone compile of installed {header}")
    for archive in (p for root in prefixes for p in (root / "lib").glob("*.lib")):
        embed.require(embed.normalized(str(archive)) in embed.normalized(commands),
                      f"missing relocated archive {archive}")

    exe = build / f"{target}.exe"
    map_file = build / f"{target}.map"
    symbols = map_file.read_text(encoding="utf-8", errors="replace")
    imports = run(name + "-imports", "dumpbin", "/imports", exe)
    for symbol in ("WorldService", "OpenWorld", "ServiceSet", "CreateRuntime", "nova_halo:", *extra_symbols):
        embed.require(symbol in symbols, f"implementation missing in link map: {symbol}")
    for unexpected in ("CoreCLR", "Runtime2D", "Renderer2D", "D3D12", "OpenGL32", "vulkan-1"):
        embed.require(unexpected.casefold() not in (symbols + imports).casefold(),
                      f"unexpected dependency: {unexpected}")
    dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)
    embed.require(dlls and all(re.fullmatch(
        r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase)\.dll", name, re.I)
        for name in dlls), f"unexpected runtime dependencies: {dlls}")
    return {"executable": embed.digest(exe), "map": embed.digest(map_file),
            "units": len(compiled), "headers": len(inputs), "imports": dlls}


def consume(run, profile, origin, *, project="lifetime", headers=("world.hpp", "world_resources.hpp"),
            extra_symbols=(), options=()):
    work = run.work
    target = f"world_{project}"
    name = profile if project == "lifetime" else f"{project}-{profile}"
    build = work / name
    source = work / "app" / project
    prefixes = [work / "sdk" / p for p in ("world", "runtime", "modules", profile)]
    configure = ("cmake", "-S", source, *OPTIONS, *search_paths(*prefixes), *options,
                 f"-DNOVA_WORLD_INPUTS={(work / 'inputs').as_posix()}")
    # Keep this profile's SDK fixed. Reject an incompatible option, then recover
    # in the same build tree before compiling and checking the selected headers.
    if profile == "ship":
        rejection = "reject-mixed-profile" if project == "lifetime" else f"{name}-reject-dev"
        run(rejection, *configure, "-B", build,
            "-DNOVA_CONSUMER_DEVELOPMENT=ON", expected_error="Missing Halo development SDK")
    else:
        run(f"{name}-reject-ship", *configure, "-B", build,
            "-DNOVA_CONSUMER_DEVELOPMENT=OFF", expected_error="Halo development SDK in shipping application")
    run(name + "-configure", *configure, "-B", build,
        f"-DNOVA_CONSUMER_DEVELOPMENT={'ON' if profile == 'dev' else 'OFF'}")
    compiled, inputs = compile_checked(run, name, build, source, work / "app/project",
                                       *(p / "include" for p in prefixes))
    report = audit(run, build, prefixes, origin, compiled, inputs, target, headers, extra_symbols)
    for iteration in (1, 2):
        result = run(f"{name}-ctest-{iteration}", "ctest", "--test-dir", build, "--no-tests=error", "-V")
        embed.require(f"Test #1: {target}" in result and f"{target}=ok" in result and
                      "100% tests passed" in result, f"incomplete {name} run {iteration}")
    report["ctest_passes"] = 2
    return report


def start(description, projects=("lifetime",)):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    work = args.out.resolve()
    origin = args.sdk.resolve()
    if work.is_relative_to(ROOT) or work.is_relative_to(origin):
        parser.error("use a new --out directory outside both checkout and original SDK")
    work.mkdir(parents=True, exist_ok=False)
    inputs = stage(work, origin, projects)
    run = embed.Run(work, vs_root=args.vs_root)
    run("cmake-version", "cmake", "--version")
    run("ninja-version", "ninja", "--version")
    run("cl-version", "cl")
    return run, origin, inputs


def finish(run, inputs, summary):
    work = run.work
    embed.require(inputs["inputs"] == embed.inventory(work / "inputs"), "input mutation during test")
    embed.require(inputs["application"] == embed.inventory(work / "app"), "application source drift")
    embed.require(inputs["provider"] == embed.inventory(work / "retired-source"), "provider source drift")
    installed = json.loads((work / "install.json").read_text(encoding="utf-8"))
    expected = {**inputs["sdk"], **{f"world/{name}": sha for name, sha in installed.items()}}
    embed.require(expected == embed.inventory(work / "sdk"), "SDK changed during consumer tests")
    summary["source"] = embed.digest(work / "inputs.json")
    summary["install"] = embed.digest(work / "install.json")
    summary["logs"] = embed.inventory(work / "logs")
    embed.write_json(work / "summary.json", summary)


def main():
    run, origin, inputs = start(__doc__)
    summary = {"provider": install(run)}
    for profile in ("dev", "ship"):
        summary[profile] = consume(run, profile, origin)
    finish(run, inputs, summary)
    print(f"Installed World lifetime passed twice per profile. See {run.work / 'summary.json'}")


if __name__ == "__main__":
    main()
