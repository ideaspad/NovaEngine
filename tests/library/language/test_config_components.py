"""Exercise real installed SDKs with the consumer's CMake toolchain.

Pass --prefix once per install root containing NovaRuntime, NovaHalo,
NovaLanguage and NovaCoreClr. Run in a Windows x64 developer environment.
"""

import argparse
from pathlib import Path
import subprocess


CONSUMER = """\
cmake_minimum_required(VERSION 3.23)
project(NovaComponents LANGUAGES CXX)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)

foreach(part IN ITEMS CoreClr Language Halo)
    set(package "Nova${part}")
    find_package(${package} CONFIG QUIET COMPONENTS Absent)
    if(${package}_FOUND OR NOT ${package}_NOT_FOUND_MESSAGE MATCHES "Absent")
        message(FATAL_ERROR "${package} missing component was not diagnosed")
    endif()
    foreach(name IN ITEMS Runtime Halo Language CoreClr)
        if(TARGET Nova::${name})
            message(FATAL_ERROR "Failed ${package} imported Nova::${name}")
        endif()
    endforeach()
    if(DEFINED NovaHalo_DESCRIPTION OR DEFINED NovaLanguage_MANIFEST)
        message(FATAL_ERROR "Failed ${package} published consumer paths")
    endif()
endforeach()

foreach(part IN ITEMS Halo Language CoreClr)
    set(package "Nova${part}")
    find_package(${package} CONFIG REQUIRED OPTIONAL_COMPONENTS Absent)
    if(NOT TARGET Nova::${part} OR ${package}_Absent_FOUND OR ${package}_NOT_FOUND_MESSAGE)
        message(FATAL_ERROR "${package} failed optional component recovery")
    endif()
    get_target_property(saved Nova::${part} IMPORTED_LOCATION_RELEASE)
    find_package(${package} CONFIG QUIET COMPONENTS Absent)
    if(${package}_FOUND OR NOT TARGET Nova::${part})
        message(FATAL_ERROR "${package} failed repeat lookup")
    endif()
    find_package(${package} CONFIG REQUIRED)
    get_target_property(actual Nova::${part} IMPORTED_LOCATION_RELEASE)
    if(NOT EXISTS "${saved}" OR NOT actual STREQUAL saved)
        message(FATAL_ERROR "${package} replaced an existing import")
    endif()
endforeach()
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, action="append", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    roots = [p.resolve(strict=True) for p in args.prefix]
    if any(out.is_relative_to(p) for p in [*roots, Path(__file__).resolve().parents[3]]):
        parser.error("use a new directory outside the checkout and SDKs")
    out.mkdir(parents=True, exist_ok=False)
    (out / "CMakeLists.txt").write_text(CONSUMER, encoding="utf-8")
    subprocess.run(["cmake", "-S", out, "-B", out / "build", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_PREFIX_PATH=" + ";".join(p.as_posix() for p in roots)], cwd=out, check=True)


if __name__ == "__main__":
    main()
