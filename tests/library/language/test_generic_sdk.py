"""Check the installed no-Halo Language package after relocation.

Run in a Windows x64 developer shell with --sdk pointing at a combined
Runtime + Language prefix and --out pointing at a new external directory.
All mutations target a private copy. Requires CMake and Ninja.
"""

import argparse
from pathlib import Path
import shutil
import subprocess


CONSUMER = """\
cmake_minimum_required(VERSION 3.23)
project(GenericConsumer LANGUAGES CXX)
set(CMAKE_DISABLE_FIND_PACKAGE_NovaHalo ON)
find_package(NovaLanguage CONFIG REQUIRED)
if(NOT DEFINED NovaLanguage_HAS_HALO OR NovaLanguage_HAS_HALO OR TARGET Nova::Halo)
    message(FATAL_ERROR "Wrong language capability")
endif()
get_target_property(links Nova::Language INTERFACE_LINK_LIBRARIES)
if(NOT "Nova::Runtime" IN_LIST links OR links MATCHES "Halo")
    message(FATAL_ERROR "Unexpected linkage: ${links}")
endif()
set(share "${CMAKE_PREFIX_PATH}/share/NovaLanguage")
set(expected "${share}/Nova.Game.cs" "${share}/Nova.UI.cs" "${share}/Nova.Vfx.cs" "${share}/Nova.Spatial.cs")
if(NOT NovaLanguage_GAME_SOURCES STREQUAL expected)
    message(FATAL_ERROR "Wrong game sources: ${NovaLanguage_GAME_SOURCES}")
endif()
set(expected "${share}/Nova.Language.g.cs" "${share}/Nova.Language.cs")
if(NOT NovaLanguage_CSHARP_SOURCES STREQUAL expected)
    message(FATAL_ERROR "Wrong language sources: ${NovaLanguage_CSHARP_SOURCES}")
endif()
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    work = args.out.resolve()
    sdk = args.sdk.resolve(strict=True)
    if work.is_relative_to(Path(__file__).resolve().parents[3]) or work.is_relative_to(sdk):
        parser.error("use a new directory outside checkout and SDK")
    work.mkdir(parents=True, exist_ok=False)
    moved = shutil.copytree(sdk, work / "relocated sdk")
    (work / "CMakeLists.txt").write_text(CONSUMER, encoding="utf-8")
    configure = ["cmake", "-S", work, "-B", work / "consumer", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 f"-DCMAKE_PREFIX_PATH={moved.as_posix()}", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                 "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"]
    subprocess.run(configure, cwd=work, check=True)
    for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs", "Nova.Language.cs", "abi.json"):
        path = moved / "share/NovaLanguage" / name
        original = path.read_bytes()
        try:
            path.write_bytes(original + b" ")
            result = subprocess.run(configure, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (work / f"reject-{name}.log").write_bytes(result.stdout)
            if (not result.returncode or b"NovaLanguage file mismatch" not in result.stdout
                    or name.encode() not in result.stdout):
                raise RuntimeError(f"wrong result for modified {name}")
        finally:
            path.write_bytes(original)
    subprocess.run(configure, cwd=work, check=True)


if __name__ == "__main__":
    main()
