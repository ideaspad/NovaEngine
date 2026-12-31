"""TEST-010-03: build and relocate NovaModules, then run independent Windows consumers.

Use --sdk <installed NovaRuntime prefix> --out <new external directory>.
Requires Python 3.11+, VS 2022 x64, CMake 3.23+, CTest and Ninja.
"""

import argparse
from contextlib import contextmanager
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
LIBRARY = ROOT / "tests/library"
HELPER = LIBRARY / "embed/run_isolated.py"
spec = importlib.util.spec_from_file_location("embed", HELPER)
embed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(embed)
require = embed.require


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


@contextmanager
def withheld(path):
    """Only for fresh, private copies in this run."""
    hidden = path.with_name("withheld-" + path.name)
    path.rename(hidden)
    try:
        yield
    finally:
        hidden.rename(path)


def stage(work):
    source = work / "source"
    files = {}
    for name in ("extension/package/CMakeLists.txt", "extension/package/NovaModulesConfig.cmake.in",
                 "extension/public/nova/modules.hpp", "extension/public/nova/services.hpp",
                 "extension/services.cpp", "bridges/registration/generate.py"):
        files[source / name] = ROOT / "engine" / name
    for role in ("game", "tool"):
        app = work / role
        files[app / "CMakeLists.txt"] = HERE / "CMakeLists.txt"
        for name in ("main.cpp", "project.json", "halo.hpp", role + ".cpp"):
            files[app / name] = HERE.parent / name
    files[work / "game/lifecycle.cpp"] = LIBRARY / "frame/lifecycle/main.cpp"
    files[work / "game/throwing.cpp"] = LIBRARY / "frame/lifecycle/throwing.cpp"
    files[work / "game/fixture.hpp"] = HERE.parent / "services/fixture.hpp"
    files[work / "game/events.hpp"] = LIBRARY / "embed/contract/events.hpp"
    hashes = {p.relative_to(ROOT).as_posix(): embed.digest(p)
              for p in [*files.values(), HELPER, Path(__file__).resolve()]}
    for dest, path in files.items():
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
        require(embed.digest(dest) == hashes[path.relative_to(ROOT).as_posix()], f"input changed: {path}")
    return hashes


def options(*prefixes):
    roots = ";".join(p.as_posix() for p in prefixes)
    return ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_PREFIX_PATH={roots}", f"-DCMAKE_FIND_ROOT_PATH={roots}",
            "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF"]


def install(run, origin):
    work = run.work
    original = work / "original"
    runtime = original / "runtime"
    source = work / "source"
    empty = work / "empty"
    empty.mkdir()
    for name, enabled in (("registration", False), ("full", True)):
        if enabled:
            shutil.copytree(origin, runtime)
            require(embed.inventory(runtime) == embed.inventory(origin), "Runtime SDK changed during copy")
        build = work / "provider" / name
        run(name + "-configure", "cmake", "-S", source / "extension/package", "-B", build,
            *options(runtime if enabled else empty), "-DNOVA_BUILD_SERVICES=" + ("ON" if enabled else "OFF"))
        run(name + "-build", "cmake", "--build", build, "--parallel", "1", "--verbose")
        run(name + "-install", "cmake", "--install", build, "--prefix", original / name)
        prefix = original / name
        for header in ("modules.hpp", "services.hpp"):
            path = prefix / "include/nova" / header
            require(path.is_file() == (enabled or header == "modules.hpp"), f"unexpected {name}/{header}")
            if path.exists():
                require(embed.digest(path) == embed.digest(source / "extension/public/nova" / header), header)
        require(embed.digest(prefix / "share/NovaModules/generate.py") ==
                embed.digest(source / "bridges/registration/generate.py"), "wrong generator")
        require((prefix / "lib/nova_services.lib").is_file() == enabled, "service installation mismatch")
        require(not any(prefix.rglob("*.cpp")) and not any(prefix.rglob("nova_runtime.lib")),
                f"{name} contains provider sources or Runtime")
    sdk = work / "relocated"
    shutil.copytree(original, sdk)
    expected = embed.inventory(original)
    require(expected == embed.inventory(sdk), "relocation changed files")
    embed.write_json(work / "installed.json", expected)
    for path in (source, original, work / "provider"):
        path.rename(work / ("retired-" + path.name))
    return sdk, expected


def audit_build(run, label, build, role, prefix, runtime, forbidden):
    game = role == "game"
    app = run.work / role
    require(Path((build / "generator.txt").read_text(encoding="utf-8")).resolve() ==
            prefix / "share/NovaModules/generate.py", "consumer used a different generator")
    plan = read(build / "plan.json")
    expected = ["RuntimeCore", "Glow"] if game else ["RuntimeCore", "ImportHelpers", "Glow"]
    require(plan["target"] == role and plan["platform"] == "windows" and plan["modules"] == expected
            and plan["sources"] == [role + ".cpp"] and len(plan["types"]) == 1
            and plan["types"][0]["guid"] == "a001002003004005", plan)

    commands = run(label + "-commands", "ninja", "-C", build, "-t", "commands")
    deps = run(label + "-deps", "ninja", "-C", build, "-t", "deps")
    configs = "".join(p.read_text(encoding="utf-8") for p in prefix.rglob("*.cmake"))
    paths = embed.normalized(commands + deps + configs + (build / "CMakeCache.txt").read_text(encoding="utf-8"))
    for path in forbidden:
        require(embed.normalized(str(path)) + "/" not in paths, f"undeclared dependency: {path}")

    db = read(build / "compile_commands.json")
    units = {Path(row["file"]).resolve() for row in db}
    records = [read(p)["Data"] for p in (build / "compiler-inputs").glob("*.json")]
    require(len(records) == len(db) and units == {Path(r["Source"]).resolve() for r in records},
            "missing compiler records")
    allowed = [app, build, prefix / "include"]
    headers = [prefix / "include/nova/modules.hpp"]
    if game:
        allowed.append(runtime / "include")
        headers += [prefix / "include/nova/services.hpp", runtime / "include/nova/runtime.hpp",
                    runtime / "include/nova/frame.hpp"]
    allowed += [Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p]
    includes = {Path(name).resolve() for record in records for name in record["Includes"]}
    for path in includes | units:
        require(any(path.is_relative_to(d) for d in allowed), f"unexpected compiler input: {path}")
    expected_units = {app / "main.cpp", app / (role + ".cpp"), build / "registry.cpp"}
    if game:
        expected_units.update((app / "lifecycle.cpp", app / "throwing.cpp"))
    for header in headers:
        unit = build / f"include_{header.stem}.cpp"
        expected_units.add(unit)
        require(header in includes and unit.read_text(encoding="utf-8").strip() == f"#include <nova/{header.name}>",
                f"not independently compiled: {header}")
    require(units == expected_units, f"unexpected translation units: {units ^ expected_units}")
    require(game or all(p.name not in ("services.hpp", "runtime.hpp", "frame.hpp") for p in includes),
            "tool included runtime headers")
    for row in db:
        private = Path(row["file"]).name == "throwing.cpp"
        require(("/EHsc" in row["command"]) == private and ("/EHs-c-" in row["command"]) != private,
                "only the private caller may enable C++ exceptions")

    result = {"plan": embed.digest(build / "plan.json"), "registry": embed.digest(build / "registry.cpp"),
              "compiler_records": len(records), "headers": [p.name for p in headers], "executables": {}}
    targets = ["project_game", "nova_lifecycle"] if game else ["project_tool"]
    for target in targets:
        executable = build / (target + ".exe")
        links = [line for line in embed.normalized(commands).splitlines() if f"/out:{target}.exe" in line]
        require(len(links) == 1, f"missing link command for {target}")
        for lib in (prefix / "lib/nova_services.lib", runtime / "lib/nova_runtime.lib"):
            require((embed.normalized(str(lib)) in links[0]) == game and (lib.name in links[0]) == game,
                    f"incorrect transitive dependency: {lib}")
        symbols = (build / (target + ".map")).read_text(encoding="utf-8", errors="replace")
        imports = run(label + "-" + target + "-imports", "dumpbin", "/imports", executable)
        required = {"project_tool": ("SelectedTypes", "kHaloImporter"),
                    "project_game": ("SelectedTypes", "kHaloFactory", "CreateRuntime"),
                    "nova_lifecycle": ("ServiceSet", "RunPrivateUpdate", "QueryFailures", "EndFrame")}
        require(all(name in symbols for name in required[target]), f"missing symbols in {target}")
        require(("kHaloImporter" in symbols) == (target == "project_tool") and
                ("kHaloFactory" in symbols) == (target == "project_game"), f"wrong provider in {target}")
        require(game or ("CreateRuntime" not in symbols and "ServiceSet" not in symbols), "tool links Runtime")
        require(not re.search(r"coreclr|hostfxr|mscoree|Runtime2D|Renderer2D|daScript|OpenGL32|D3D12|vulkan|USER32",
                              imports + symbols, re.I), f"unexpected dependency in {target}")
        result["executables"][target] = embed.digest(executable)
    output = run(label + "-test", "ctest", "--test-dir", build, "--no-tests=error", "-V")
    require("100% tests passed" in output and f"out of {len(targets)}" in output and
            all(f"Test #{i}: {t}" in output for i, t in enumerate(targets, 1)), "test discovery mismatch")
    require(output.count("guid=a001002003004005 field=2 rejected=1.5 accepted=0.25") == 1, "V03 failed")
    if game:
        for text in ("waiting on service=2", "writes=1 unwound=1 caught=1 cancelled=1 submits=0 drainErrors=2",
                     "stale posts rejected twice", "successful submit on frame 2"):
            require(text in output, f"missing lifecycle evidence: {text}")
    result["tests"] = targets
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    work, origin = args.out.resolve(), args.sdk.resolve()
    require(not work.is_relative_to(ROOT) and not work.is_relative_to(origin),
            "use a fresh directory outside the repository and supplied SDK")
    require((origin / "lib/nova_runtime.lib").is_file(), "supply a Windows NovaRuntime SDK")
    work.mkdir(parents=True, exist_ok=False)
    hashes = stage(work)
    embed.write_json(work / "inputs.json", hashes)
    run = embed.Run(work, vs_root=args.vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    sdk, expected = install(run, origin)
    full, registration, runtime = sdk / "full", sdk / "registration", sdk / "runtime"
    forbidden = [ROOT, origin] + [work / (tag + part) for part in ("source", "original", "provider")
                                  for tag in ("", "retired-")]
    results, errors = {}, {}

    def consume(label, prefix, role, *, version="1.0.0", error=None):
        game = role == "game"
        build = work / "consumers" / label
        roots = [prefix, runtime] if game else [prefix]
        run(label + "-configure", "cmake", "-S", work / role, "-B", build, *options(*roots),
            f"-DPython3_EXECUTABLE={sys.executable}", "-DTEST_SERVICES=" + ("ON" if game else "OFF"),
            f"-DTEST_VERSION={version}", expected_error=error)
        if error:
            errors[label] = error
            return
        inputs = build / "compiler-inputs"
        inputs.mkdir()
        run.env["_CL_"] = f'/sourceDependencies "{inputs}"'
        try:
            run(label + "-compile", "cmake", "--build", build, "--parallel", "1", "--verbose")
        finally:
            del run.env["_CL_"]
        results[label] = audit_build(run, label, build, role, prefix, runtime,
                                     forbidden + ([] if game else [runtime]))

    with withheld(runtime):
        consume("no-runtime", full, "game", error="Missing or incompatible NovaRuntime")
        consume("wrong-version", registration, "tool", version="1.0.1", error="1.0.1")
        with withheld(registration / "share/NovaModules/generate.py"):
            consume("no-generator", registration, "tool", error="generate.py")
        with withheld(registration / "include/nova/modules.hpp"):
            consume("no-header", registration, "tool", error="modules.hpp")
        consume("tool-only", registration, "tool")
        consume("tool-full", full, "tool")
    require(results["tool-only"]["registry"] == results["tool-full"]["registry"] and
            results["tool-only"]["plan"] == results["tool-full"]["plan"], "registration differs by package")
    consume("no-component", registration, "game", error="NovaModules_FOUND")
    with withheld(full / "lib/nova_services.lib"):
        consume("no-services", full, "game", error="nova_services.lib")
    consume("recovered", full, "game")
    require(embed.inventory(sdk) == expected, "recovery changed installed files")
    for path, sha in hashes.items():
        require(embed.digest(ROOT / path) == sha, f"input changed while running: {path}")
    embed.write_json(work / "summary.json", {"builds": results, "rejected": errors,
                                             "installed": embed.digest(work / "installed.json"),
                                             "runtime": embed.digest(runtime / "lib/nova_runtime.lib"),
                                             "services": embed.digest(full / "lib/nova_services.lib")})
    print("PASS registration-only and full installs, 4 consumer tests, 6 configuration failures and recovery")


if __name__ == "__main__":
    main()
