"""Real package rejection, recovery and evidence checks for RFFX-01."""
import json
from pathlib import Path
import shutil

import install as fx


LOOKUPS = """cmake_minimum_required(VERSION 3.23)
project(ImportEffects LANGUAGES C)
find_package(NovaEffects 0.9.0 CONFIG QUIET)
if(NovaEffects_FOUND OR TARGET Nova::Effects)
    message(FATAL_ERROR "A nonmatching version was accepted")
endif()
find_package(NovaEffects CONFIG QUIET COMPONENTS Graphics)
if(NovaEffects_FOUND OR TARGET Nova::Effects)
    message(FATAL_ERROR "Unexpected component was accepted")
endif()
find_package(NovaEffects CONFIG REQUIRED)
find_package(NovaEffects CONFIG REQUIRED)
set(first "${NovaEffects_DIR}")
set(NovaEffects_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../other/lib/cmake/NovaEffects")
find_package(NovaEffects CONFIG QUIET)
if(NovaEffects_FOUND OR NOT NovaEffects_NOT_FOUND_MESSAGE MATCHES "different installation")
    message(FATAL_ERROR "Another installation replaced the first")
endif()
set(NovaEffects_DIR "${first}")
find_package(NovaEffects CONFIG REQUIRED)
get_target_property(origin Nova::Effects NOVA_EFFECTS_ORIGIN)
if(NOT origin STREQUAL first)
    message(FATAL_ERROR "The original target was not retained")
endif()
"""


def verify(out, vs_root):
    # Keep the installed package and its signed-off command log unchanged.
    base = fx.install(out, vs_root, consumers=False).work
    work = base / "checks"
    work.mkdir()
    run = fx.embed.Run(work, vs_root=vs_root)
    fx.make_smoke(work / "smoke")
    sdk = base / "sdk"
    files = fx.inventory(sdk)
    rejected = []

    def reject(name, reason, function, *args):
        try:
            function(*args)
        except RuntimeError as error:
            fx.require(reason in str(error), f"{name}: wrong error: {error}")
            rejected.append(name)
            return
        raise AssertionError(f"{name}: accepted")

    other = work / "other"
    shutil.copytree(sdk, other)
    lookups = work / "lookups"
    lookups.mkdir()
    (lookups / "CMakeLists.txt").write_text(LOOKUPS, encoding="utf-8")
    fx.configure(run, "lookups", sdk, lookups, work / "import")
    rejected.extend(("version", "component", "conflicting installation"))

    # Omit each runtime/link input in turn. Use a real new build directory,
    # repair the SDK, then configure and link the same project again.
    for name, missing in (("missing-dll", fx.DLL), ("missing-lib", fx.IMPORT)):
        broken = work / name
        shutil.copytree(sdk, broken, ignore=shutil.ignore_patterns(Path(missing).name))
        build = work / ("build-" + name)
        fx.configure(run, name + "-reject", broken, work / "smoke", build, "references the file")
        fx.require(not (build / "build.ninja").exists(), "rejected package generated build rules")
        shutil.copyfile(sdk / missing, broken / missing)
        fx.require(fx.inventory(broken) == files, "incorrect repair")
        fx.consume(run, "smoke", broken, label=name)
        rejected.append(name)

    # A package must not grant a consumer access to the implementation headers.
    private = work / "private"
    shutil.copytree(work / "smoke", private)
    (private / "only.cpp").write_text('#include "engine/vfx/vfx_system.hpp"\n', encoding="utf-8")
    fx.configure(run, "private", sdk, private, work / "build-private")
    run("private-compile", "cmake", "--build", work / "build-private", "--target", "headers", expected_error="C1083")
    rejected.append("private header")
    shutil.copyfile(base / "retired-source" / fx.LIBRARY / "src/simulation.hpp", other / "include/nova/simulation.hpp")
    reject("extra file", "unexpected SDK files", fx.sdk_files, other, files[fx.HEADER])
    reject("header digest", "installed header mismatch", fx.sdk_files, sdk, "0" * 64)

    # Mutate captured evidence, leaving the actual SDK and logs intact.
    def log(name):
        return (base / "logs" / (name + ".log")).read_text(encoding="utf-8", errors="replace")

    link = log("producer-link").strip().splitlines()[-1]
    symbols = (base / "retired-build/NovaEffects.map").read_text(encoding="utf-8", errors="replace")
    fx.check_link(link, symbols)
    reject("link", "unexpected link inputs", fx.check_link, link + " user32.lib", symbols)
    reject("map", "unexpected objects", fx.check_link, link, symbols + "\n extra.lib:world.cpp.obj\n")
    reject("exports", "unexpected exports", fx.check_exports, log("exports") + "\n 5 4 00001001 PrivateImplementation\n")
    for name in ("D3D12", "USER32", "CoreCLR", "NovaUiLayout"):
        reject(name, "unexpected runtime", fx.dependencies, log("imports") + f"\n {name}.dll\n")
    fx.require(files == fx.inventory(sdk), "tests altered the installed SDK")
    summary = dict(task="RFFX-01-INSTALL", rejected=rejected, repaired=["missing-dll", "missing-lib"],
                   script=fx.digest(Path(__file__)), installation=fx.digest(base / "report.json"),
                   commands=fx.digest(work / "commands.jsonl"))
    fx.write(base / "negative.json", summary)
    print(json.dumps(summary))


if __name__ == "__main__":
    verify(**vars(fx.cli().parse_args()))
