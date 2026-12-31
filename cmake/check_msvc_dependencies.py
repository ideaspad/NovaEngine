"""Check C25 incremental builds from an MSVC developer prompt. All outputs are isolated."""
import argparse
import ctypes
import json
import sys
from pathlib import Path
import subprocess

from contextlib import nullcontext

ROOT = Path(__file__).resolve().parents[1]
PROJECT = """cmake_minimum_required(VERSION 3.22)
project(NovaIncremental LANGUAGES C CXX)
if(NOT MSVC)
    message(FATAL_ERROR "Run the real dependency test from an MSVC developer prompt")
endif()
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
if(DEFINED probe_override)
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${probe_override}")
endif()
if(enable_fix)
    # Mirror standalone roots such as tests/project_shader_recovery.
    set(saved_source "${CMAKE_SOURCE_DIR}")
    get_filename_component(CMAKE_SOURCE_DIR "${module}/../.." ABSOLUTE)
    include("${module}")
    set(CMAKE_SOURCE_DIR "${saved_source}")
endif()
add_library(live STATIC a.cpp b.c stable.cpp)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE live)
if(probe_repeat)
    add_subdirectory(part first)
    add_subdirectory(part second)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/direct.txt" CONTENT "$<TARGET_PROPERTY:unit_second,LINK_LIBRARIES>")
endif()
"""


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def other_console(page, command):
    # SetConsoleCP affects every process attached to that console. Only change
    # a fresh private console, never the prompt running this regression.
    launch = """
import ctypes, subprocess, sys
kernel = ctypes.windll.kernel32
if not kernel.SetConsoleCP(int(sys.argv[1])) or not kernel.SetConsoleOutputCP(int(sys.argv[2])):
    raise RuntimeError("cannot select child console code page")
sys.exit(subprocess.call(sys.argv[3:]))
"""
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    read_cp, write_cp = page if isinstance(page, tuple) else (page, page)
    return ([sys.executable, "-B", "-c", launch, str(read_cp), str(write_cp), *command],
            dict(startupinfo=startup, creationflags=subprocess.CREATE_NEW_CONSOLE))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--cross-codepage", action="store_true",
                        help="also probe a distinct Windows console code page in a private child console")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("use an isolated output outside the repository")
    out.mkdir(parents=True, exist_ok=False)
    # A localized prefix can be correct while the header paths are still
    # written in the wrong encoding. Keep the build ASCII to catch SDK-like
    # external includes even when the build directory gives no such hint.
    try:
        unicode_paths = "中文".encode("mbcs").decode("mbcs") == "中文"
    except (UnicodeEncodeError, LookupError):
        unicode_paths = False
    src = out / ("中文 source with spaces" if unicode_paths else "source with spaces")
    build = out / "build with spaces"
    src.mkdir()
    module = ROOT / "cmake/NovaFoundation.cmake"
    (src / "CMakeLists.txt").write_text(PROJECT, encoding="ascii")
    for name, code in {
        "a.cpp": '#include "transitive.hpp"\nint value(){return V;}',
        "transitive.hpp": '#include "leaf.h"',
        "b.c": '#include "leaf.h"\nint cvalue(void){return V;}',
        "stable.cpp": 'int stable(){return 0;}',
        "main.cpp": '#include "front.h"\n#include <stdio.h>\nint value(); extern "C" int cvalue(void);\n'
                    'int main(){printf("%d %d %d", value(), cvalue(), FRONT);return 0;}',
        "leaf.h": "#define V 1",
        "front.h": "#define FRONT 10",
    }.items():
        (src / name).write_text(code + "\n", encoding="ascii")

    part = src / "part"
    part.mkdir()
    (part / "CMakeLists.txt").write_text(
        'get_filename_component(unit "${CMAKE_CURRENT_BINARY_DIR}" NAME)\n'
        'add_library(unit_${unit} OBJECT part.cpp)\n', encoding="ascii")
    (part / "part.cpp").write_text("int value() { return 1; }\n", encoding="ascii")

    def run(label, *cmd, page=None, reject=False):
        cwd = nullcontext(out)
        if cmd[0] == "cmake" and not str(out).isascii():
            # The unmodified mixed-language baseline reaches project() before
            # Nova can patch the pre-4.3 Windows Ninja find_program failure.
            sys.path.insert(0, str(ROOT / "tools/project_builder"))
            try:
                from nova_builder.cmake_work import cmake_work
            finally:
                sys.path.pop(0)
            cwd = cmake_work(out)
        cmd, options = other_console(page, cmd) if page else (cmd, {})
        with cwd as directory:
            result = subprocess.run(cmd, cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    timeout=240, **options)
        (out / (label + ".log")).write_bytes(result.stdout)
        if reject:
            check(result.returncode != 0 and b"MSVC /showIncludes bytes differ" in result.stdout,
                  "mismatched console did not fail before compilation")
            return result.stdout
        if result.returncode:
            print(result.stdout.decode("utf-8", "replace")[-2000:])
            result.check_returncode()
        return result.stdout

    # The real project emits a single per-config options file from both
    # languages. A language-specific COMPILE_OPTIONS list breaks file(GENERATE).
    root_build = out / "engine-root"
    run("engine_root", "cmake", "-G", "Ninja", "-S", ROOT, "-B", root_build,
        "-DCMAKE_BUILD_TYPE=Release", "-DNOVA_BUILD_FOUNDATION_TESTS=ON")
    manifest = (root_build / "target_options_Release.txt").read_text(encoding="utf-8")
    for name in ("nova_foundation", "nova_foundation_tests"):
        check(f"{name} COMPILE_OPTIONS=" in manifest, f"missing root options for {name}")

    def configure(label, *extra, page=None):
        run(label, "cmake", "-G", "Ninja", "-S", src, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
            "-Dmodule=" + module.as_posix(), *extra, page=page)
        rules = (build / "CMakeFiles/rules.ninja").read_bytes()
        return next((line.partition(b" = ")[2] for line in rules.splitlines()
                     if line.startswith(b"msvc_deps_prefix = ")), b"")

    runs = {}
    ninja_page = subprocess.run(["ninja", "-t", "wincodepage"], cwd=out, capture_output=True)
    utf8_ninja = b"UTF-8" in ninja_page.stdout

    def execute(label, page=None):
        run(label + "_build", "cmake", "--build", build, "--target", "consumer", "--parallel", "2", page=page)
        deps = run(label + "_deps", "ninja", "-C", build, "-t", "deps")
        output = run(label + "_result", build / "consumer.exe").decode("ascii")
        targets = [*build.rglob("*.obj"), build / "live.lib", build / "consumer.exe"]
        times = {path.name: path.stat().st_mtime_ns for path in targets}
        runs[label] = {"result": output, "mtime_ns": times, "leaf_entries": deps.count(b"leaf.h")}
        if unicode_paths and utf8_ninja and not label.startswith("baseline"):
            lines = [line for line in deps.splitlines() if line.endswith(b"leaf.h")]
            check(len(lines) == 2 and all(src.name.encode() in line for line in lines),
                  f"{label} has missing or wrongly encoded header paths")
        print(label, output, "leaf entries", runs[label]["leaf_entries"], flush=True)
        return output, times

    old = configure("baseline", "-Denable_fix=OFF")
    check(execute("baseline")[0] == "1 1 10", "invalid baseline")
    (src / "leaf.h").write_text("#define V 2\n", encoding="ascii")
    observed, _ = execute("baseline_changed")
    check(observed in ("1 1 10", "2 2 10"), "baseline languages disagree")
    fixed = configure("fixed", "-Denable_fix=ON")
    result, first = execute("migrated")
    check(result == "2 2 10", "reconfiguring an existing tree left stale consumers")
    check(runs["migrated"]["leaf_entries"] == 2, "C and C++ must both own leaf.h")
    check(fixed == configure("repeat_config"), "unstable prefix")
    check(execute("idle")[1] == first, "reconfiguration rebuilt unchanged consumers")

    (src / "leaf.h").write_text("#define V 3\n", encoding="ascii")
    output, second = execute("library_changed")
    check(output == "3 3 10", "static library did not propagate to consumer")
    changed = {k for k in first if first[k] != second[k]}
    check(changed == {"a.cpp.obj", "b.c.obj", "live.lib", "consumer.exe"}, f"library rebuild set {changed}")
    (src / "front.h").write_text("#define FRONT 20\n", encoding="ascii")
    output, third = execute("consumer_changed")
    check(output == "3 3 20", "direct header was ignored")
    changed = {k for k in second if second[k] != third[k]}
    check(changed == {"main.cpp.obj", "consumer.exe"}, f"consumer rebuild set {changed}")
    check(execute("final_idle")[1] == third, "no-op build did work")
    # An English /showIncludes prefix may be identical across code pages.
    # Check the actual compiler output before expecting the guard to reject.
    if args.cross_codepage and (not fixed.isascii() or fixed == b"NovaMSVC: "):
        kernel = ctypes.windll.kernel32
        alt = 65001 if kernel.GetConsoleOutputCP() != 65001 else kernel.GetOEMCP()
        probe = run("other_console", "cl", "/nologo", "/showIncludes", "/Zs", "/TP",
                    src / "a.cpp", page=alt)
        if fixed not in probe:
            (src / "leaf.h").write_text("#define V 4\n", encoding="ascii")
            run("prevent_stale", "ninja", "-C", build, "-j1", "consumer", page=alt, reject=True)
            check(all(path.stat().st_mtime_ns == third[path.name] for path in build.rglob("*.obj")),
                  "mismatched console changed objects")
            alternate = configure("other_config", page=alt)
            if utf8_ninja and alt != 65001:
                check(alternate == b"NovaMSVC: ", "missing UTF-8 path conversion")
            else:
                check(alternate and alternate in probe, "configured prefix differs from compiler bytes")
            check(execute("other_build", page=alt)[0] == "4 4 20" and runs["other_build"]["leaf_entries"] == 2,
                  "other code page did not rebuild C and C++")
            check(execute("other_idle", page=alt)[1] == runs["other_build"]["mtime_ns"],
                  "unchanged headers caused repeated rebuilds on the alternate code page")
            check(configure("original_config") == fixed, "original code page did not round trip")
            (src / "leaf.h").write_text("#define V 5\n", encoding="ascii")
            check(execute("original_build")[0] == "5 5 20" and runs["original_build"]["leaf_entries"] == 2,
                  "original code page did not rebuild C and C++")
            # Redirected Windows hosts can read and write different code pages.
            # The generated rules must match cl's output, regardless of input.
            original = kernel.GetConsoleOutputCP() or kernel.GetOEMCP()
            for value, pair, expected in ((6, (original, alt), alternate), (7, (alt, original), fixed)):
                label = f"split_{pair[0]}_{pair[1]}"
                check(configure(label, page=pair) == expected, "split-console prefix does not match output")
                (src / "leaf.h").write_text(f"#define V {value}\n", encoding="ascii")
                check(execute(label, page=pair)[0] == f"{value} {value} 20" and runs[label]["leaf_entries"] == 2,
                      "split console lost a C or C++ dependency")
            configure("repeat_subdirectory", "-Dprobe_repeat=ON")
            check(not (build / "direct.txt").read_bytes(), "guard leaked into direct links")
            for target in ("unit_first", "unit_second"):
                run(target + "_mismatch", "ninja", "-C", build, "-j1", target, page=alt, reject=True)
                run(target + "_matched", "ninja", "-C", build, "-j1", target)
            configure("restore_unique", "-Uprobe_repeat")
    check(configure("project_override", "-Dprobe_override=CustomHeader:") == b"CustomHeader:",
          "project override lost")
    check(configure("cache_override", "-Uprobe_override", "-DCMAKE_CL_SHOWINCLUDES_PREFIX=ExplicitHeader:")
          == b"ExplicitHeader:", "cache override lost")
    check(configure("restore", "-UCMAKE_CL_SHOWINCLUDES_PREFIX") == fixed, "override persisted after removal")
    # Isolate the no-op guard from the actual compiler checks above.
    guard = out / "guard.cmake"
    guard.write_text('set(CMAKE_CXX_COMPILER_ID "Clang")\nset(CMAKE_GENERATOR "Ninja")\n'
                     'set(CMAKE_CL_SHOWINCLUDES_PREFIX "unchanged")\n'
                     f'include("{module.with_name("NovaMsvcIncludes.cmake").as_posix()}")\n'
                     'if(NOT CMAKE_CL_SHOWINCLUDES_PREFIX STREQUAL "unchanged")\n'
                     'message(FATAL_ERROR "non-MSVC modified")\nendif()\n', encoding="utf-8")
    run("non_msvc_guard", "cmake", "-P", guard)
    (out / "summary.json").write_text(json.dumps({
        "prefix_before_hex": old.hex(), "prefix_after_hex": fixed.hex(),
        "unicode_paths": unicode_paths, "utf8_ninja": utf8_ninja,
        "baseline_stale": observed == "1 1 10", "runs": runs,
    }, indent=2), encoding="utf-8")
    print("MSVC_INCREMENTAL_PASS baseline_stale=", observed == "1 1 10")


if __name__ == "__main__":
    main()
