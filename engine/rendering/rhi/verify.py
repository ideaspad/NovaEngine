#!/usr/bin/env python3
"""Reproducible dual-target verification for TASK-003-01 Wave 1.

Builds and runs RHI and render-core tests on Windows x64 (MinGW GCC or MSVC) and
Emscripten wasm32 (Node), validates standalone header compilation, dependency
closure, link/import purity, normalized dual-target output and doc/STL checks.
All build artifacts live under:
  C:/AA/.temp/NovaEngine/TASK-003-01/rhi-core-20261215
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

sys.path.insert(0, str(REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
sys.path.insert(0, str(REPO_ROOT / "cmake"))
from native_compiler import CXX, MSVC, msvc_archive_refs, msvc_imports, syntax_probe

DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-003-01/rhi-core-20261215")

WRAPPER_CMAKE = """cmake_minimum_required(VERSION 3.22)
project(NovaEngineTask00301Verify LANGUAGES CXX)
set(NOVA_REPO_ROOT "{repo_root}")
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
set(NOVA_STRICT_WARNINGS ON)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
endif()
set(_saved_source_dir "${{CMAKE_SOURCE_DIR}}")
set(CMAKE_SOURCE_DIR "${{NOVA_REPO_ROOT}}")
include("${{NOVA_REPO_ROOT}}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${{_saved_source_dir}}")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/rendering/rhi" "${{CMAKE_BINARY_DIR}}/rhi_build")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/rendering/core" "${{CMAKE_BINARY_DIR}}/core_build")
if(MSVC)
    foreach(target nova_rhi_purity_probe nova_render_core_purity_probe)
        target_link_options(${{target}} PRIVATE "/MAP:${{CMAKE_BINARY_DIR}}/${{target}}.map")
    endforeach()
endif()
"""

FORBIDDEN_LIB_PATTERN = re.compile(
    r"(lib)?(user32|gdi32|shell32|ole32|oleaut32|uuid|comdlg32|winspool|vulkan|opengl32|glu32|"
    r"libgl|libegl|libgles|dxgi|d3d11|d3d12|dcomp|dwmapi|sdl2?|glfw3?|imgui|quartzcore|cocoa|"
    r"uikit|appkit|metal|wayland|xcb|x11|wsi|openvr|openxr)(\.a|\.lib|\.dll|\.so|\.dylib|\b)",
    re.I,
)
FORBIDDEN_INCLUDE_PATTERN = re.compile(
    r"(vulkan/vulkan|vk_mem_alloc\.h|GL/|GLES|gl3\.h|egl\.h|emscripten/|d3d12|d3d11|dxgi|"
    r"Metal/|QuartzCore|UIKit|AppKit|windows\.h|SDL|glfw|imgui|scene/|engine/scene|platform/|"
    r"engine/platform|shells/|engine/kernel|jobs/|host\.hpp)",
    re.I,
)
# ADR-0012 §7: Private backend .cpp bridges may include their own graphics/WSI SDK headers;
# public headers and backend-agnostic files remain strictly SDK-free, and all own C++ forbids STL.
PRIVATE_BACKEND_ALLOWED_SDK_INCLUDES = {
    "vulkan": re.compile(r"^(?:vulkan/vulkan(?:_[A-Za-z0-9_]+)?\.h|vk_mem_alloc\.h|windows\.h)$", re.I),
    "webgl2": re.compile(r"^(?:GLES3/gl3\.h|emscripten/(?:emscripten|html5|html5_webgl)\.h)$", re.I),
}
FORBIDDEN_STL_HEADERS = {
    "algorithm", "any", "array", "bitset", "deque", "execution", "expected", "filesystem",
    "flat_map", "flat_set", "format", "forward_list", "fstream", "functional", "generator",
    "hive", "inplace_vector", "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator",
    "list", "map", "mdspan", "memory", "memory_resource", "numeric", "optional", "ostream",
    "print", "queue", "random", "ranges", "ratio", "regex", "scoped_allocator", "set",
    "span", "spanstream", "sstream", "stack", "stacktrace", "string", "string_view",
    "strstream", "syncstream", "tuple", "typeindex", "unordered_map", "unordered_set",
    "valarray", "variant", "vector",
}
FORBIDDEN_STL_NAMES = {
    "array", "vector", "deque", "forward_list", "list", "map", "multimap", "set", "multiset",
    "unordered_map", "unordered_set", "unordered_multimap", "unordered_multiset", "flat_map",
    "flat_multimap", "flat_set", "flat_multiset", "inplace_vector", "hive", "queue",
    "priority_queue", "stack", "bitset", "span", "mdspan", "pair", "tuple", "make_pair",
    "make_tuple", "tie", "get", "optional", "nullopt", "make_optional", "variant", "visit",
    "monostate", "get_if", "holds_alternative", "expected", "unexpected", "any", "any_cast",
    "function", "move_only_function", "bind", "bind_front", "bind_back", "mem_fn",
    "reference_wrapper", "allocator", "allocator_traits", "allocator_arg", "pmr",
    "shared_ptr", "unique_ptr", "weak_ptr", "enable_shared_from_this", "make_shared",
    "make_unique", "allocate_shared", "default_delete", "make_unique_for_overwrite",
    "make_shared_for_overwrite", "pointer_traits", "ranges", "views", "iterator",
    "iterator_traits", "reverse_iterator", "back_inserter", "inserter", "begin", "end",
    "cbegin", "cend", "sort", "stable_sort", "partial_sort", "nth_element", "lower_bound",
    "upper_bound", "binary_search", "equal_range", "find", "find_if", "find_if_not",
    "for_each", "transform", "copy", "copy_if", "fill", "remove", "remove_if", "unique",
    "reverse", "rotate", "shuffle", "count", "count_if", "accumulate", "reduce", "min",
    "max", "clamp", "min_element", "max_element", "all_of", "any_of", "none_of", "equal",
    "merge", "hash", "less", "greater", "equal_to", "cin", "cout", "cerr", "clog", "format",
    "print", "println", "filesystem", "regex", "random_device", "mt19937",
}
FORBIDDEN_STL_SPELLING = re.compile(
    r"(?:basic_|[wu]|u8|u16|u32)?(?:string(?:_view)?|regex|[io]*f?stream|[io]*stringstream)"
    r"|to_(?:w?string)|[a-z_]*iterator"
)
CPP_CODE_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"([^()\s\\]{0,16})\(.*?\)\1"|'
    r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|'
    r'(?P<ns>\b(?:std|__gnu_cxx|stdext)\b)'
    r'(?:(?:\s|/\*.*?\*/|//[^\n]*\n)*::(?:\s|/\*.*?\*/|//[^\n]*\n)*(?P<sym>\w+))?',
    re.S | re.M,
)
INCLUDE_DIRECTIVE = re.compile(r'^\s*#\s*include\s*([<"])([^">\n]+)[>"]')
ALLOWED_NATIVE_IMPORTS = {
    "kernel32.dll",
    "msvcrt.dll",
    "ucrtbase.dll",
}


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


class Verification:
    def __init__(self, output):
        self.output = output.resolve()
        self.logs = self.output / "logs"
        self.failures = []
        self.notes = []
        self.results = {}
        self.env = os.environ.copy()

    def log_failure(self, message):
        self.failures.append(message)
        print(f"FAIL {message}")

    def run(self, name, command, cwd=None, env=None, expected=0, stdout_path=None, timeout=300):
        values = wrap_command(command)
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}")
        try:
            completed = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else None,
                env=env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            self.log_failure(f"{name}: could not execute: {exc}")
            self.results[name] = {"exit": -1, "error": str(exc)}
            return None
        log_path = self.logs / f"{name}.log"
        log_path.write_text(
            f"command: {readable}\nexit: {completed.returncode}\n--- stdout ---\n{completed.stdout}\n"
            f"--- stderr ---\n{completed.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        if stdout_path is not None:
            Path(stdout_path).parent.mkdir(parents=True, exist_ok=True)
            Path(stdout_path).write_text(completed.stdout, encoding="utf-8", newline="\n")
        self.results[name] = {
            "command": readable,
            "exit": completed.returncode,
            "stdout": completed.stdout,
            "stderr": completed.stderr,
        }
        if completed.returncode != expected:
            self.log_failure(
                f"{name}: exit {completed.returncode}, expected {expected}\n"
                f"stderr: {completed.stderr.strip()[-1200:]}"
            )
        else:
            print(f"PASS {name} (exit {completed.returncode})")
        return completed

    def require(self, condition, message):
        if condition:
            print(f"PASS {message}")
        else:
            self.log_failure(message)
        return condition

    def write_wrapper_cmake(self):
        wrapper_dir = self.output / "cmake_wrapper"
        wrapper_dir.mkdir(parents=True, exist_ok=True)
        (wrapper_dir / "CMakeLists.txt").write_text(
            WRAPPER_CMAKE.format(repo_root=REPO_ROOT.as_posix()), encoding="utf-8", newline="\n"
        )
        return wrapper_dir


def normalize_lines(text):
    return text.replace("\r\n", "\n").replace("\r", "\n").splitlines()


def parse_summary(text, prefix):
    match = re.search(
        rf"{re.escape(prefix)} summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)", text
    )
    if not match:
        return None
    return {
        "cases": int(match.group(1)),
        "checks": int(match.group(2)),
        "failures": int(match.group(3)),
        "failed_cases": int(match.group(4)),
    }


def cleanup_output(output):
    output.mkdir(parents=True, exist_ok=True)
    for name in ("native", "wasm", "logs", "cmake_wrapper", "header_probes"):
        target = output / name
        if target.exists():
            shutil.rmtree(target)
    (output / "logs").mkdir(parents=True, exist_ok=True)


def extract_imports(probe_path):
    if MSVC:
        return msvc_imports(probe_path)
    objdump = shutil.which("objdump")
    if not objdump:
        return None, "objdump unavailable"
    completed = subprocess.run(
        wrap_command([objdump, "-p", str(probe_path)]),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if completed.returncode != 0:
        return None, completed.stderr.strip()
    imports = []
    for line in completed.stdout.splitlines():
        match = re.search(r"DLL Name:\s*(\S+)", line)
        if match:
            imports.append(match.group(1))
    return sorted(set(imports)), None


def map_archive_refs(map_path):
    text = map_path.read_text(encoding="utf-8", errors="replace")
    if MSVC:
        return msvc_archive_refs(text)
    return sorted(set(re.findall(r"([A-Za-z0-9_+\-.]+\.a)\([^)]*\)", text)))


def private_backend_kind(path):
    if path.suffix.lower() not in {".cpp", ".c"}:
        return None
    backends_root = REPO_ROOT / "engine" / "rendering" / "rhi" / "backends"
    try:
        rel = path.relative_to(backends_root)
    except ValueError:
        return None
    if len(rel.parts) == 2 and rel.parts[0] in PRIVATE_BACKEND_ALLOWED_SDK_INCLUDES:
        return rel.parts[0]
    return None


# D3D12 is a private split translation unit. Only these two files can
# include the named SDK headers or private implementation fragments.
D3D12_INCLUDES = {
    "d3d12_device.cpp": {
        "<d3d12.h>", "<dxgi1_6.h>", "<windows.h>", '"d3d12_device.hpp"',
        '"d3d12_commands.inc"', '"d3d12_compute.inc"', '"d3d12_core.inc"',
        '"d3d12_pipeline.inc"', '"d3d12_surface.inc"',
    },
    "d3d12_commands.inc": {'"d3d12_timestamps.inc"'},
}


def source_include_scan():
    problems = []
    roots = [REPO_ROOT / "engine" / "rendering" / "rhi", REPO_ROOT / "engine" / "rendering" / "core"]
    d3d12 = roots[0] / "backends" / "d3d12"
    for root in roots:
        for path in sorted(root.rglob("*")):
            private_d3d = path.parent == d3d12
            if (path.suffix.lower() not in {".hpp", ".h", ".cpp", ".c"}
                    and not (private_d3d and path.suffix.lower() == ".inc")):
                continue
            if "tests" in path.relative_to(root).parts:
                continue
            rel_posix = path.relative_to(REPO_ROOT).as_posix()
            backend_kind = private_backend_kind(path)
            allowed_sdk = PRIVATE_BACKEND_ALLOWED_SDK_INCLUDES.get(backend_kind)
            text = path.read_text(encoding="utf-8", errors="replace")
            for number, line in enumerate(text.splitlines(), 1):
                inc = INCLUDE_DIRECTIVE.match(line)
                if inc:
                    target = inc.group(2).replace("\\", "/")
                    target_lower = target.lower()
                    header_name = target_lower.split("/")[-1]
                    if header_name in FORBIDDEN_STL_HEADERS or re.search(
                        r"(?:^|/)(?:bits/stdc\+\+\.h|bits/stl_\w+\.h|c\+\+/|__\w+/)", target_lower
                    ):
                        problems.append(f"{rel_posix}:{number}: forbidden STL header: {line.strip()}")
                        continue
                    if FORBIDDEN_INCLUDE_PATTERN.search(line.replace("\\", "/")):
                        specifier = line[inc.start(1):inc.end()]
                        if private_d3d and specifier in D3D12_INCLUDES.get(path.name, ()):
                            continue
                        if allowed_sdk is None or not allowed_sdk.fullmatch(target):
                            problems.append(f"{rel_posix}:{number}: {line.strip()}")
                elif re.match(r"\s*#\s*include\b", line) and FORBIDDEN_INCLUDE_PATTERN.search(line.replace("\\", "/")):
                    problems.append(f"{rel_posix}:{number}: {line.strip()}")
            for token in CPP_CODE_TOKEN.finditer(text):
                ns = token.group("ns")
                if not ns:
                    continue
                sym = token.group("sym")
                if (
                    ns == "std"
                    and sym
                    and sym not in FORBIDDEN_STL_NAMES
                    and not FORBIDDEN_STL_SPELLING.fullmatch(sym)
                    and not sym.startswith("__")
                ):
                    continue
                line_no = text.count("\n", 0, token.start()) + 1
                problems.append(f"{rel_posix}:{line_no}: forbidden STL symbol: {token.group().strip()}")
            if root.name == "rhi":
                for number, line in enumerate(text.splitlines(), 1):
                    if re.match(r'\s*#\s*include\s*"core/', line):
                        problems.append(f"{rel_posix}:{number}: RHI includes core: {line.strip()}")
    return problems


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    output = args.output.resolve()
    cleanup_output(output)
    verification = Verification(output)
    runner = verification

    python = sys.executable
    cmake = shutil.which("cmake")
    gxx = shutil.which(CXX)
    emcmake = shutil.which("emcmake")
    emxx = shutil.which("em++")
    node = shutil.which("node")
    for label, value in (
        ("cmake", cmake),
        (CXX, gxx),
        ("emcmake", emcmake),
        ("em++", emxx),
        ("node", node),
    ):
        if value is None:
            runner.log_failure(f"required tool missing from PATH: {label}")
    if verification.failures:
        return 1

    wrapper_dir = verification.write_wrapper_cmake()
    native_dir = output / "native"
    wasm_dir = output / "wasm"
    targets = [
        "nova_rhi_tests",
        "nova_render_core_tests",
        "nova_rhi_purity_probe",
        "nova_render_core_purity_probe",
    ]

    # ---- Native x64 + Ninja -----------------------------------------
    runner.run(
        "native_configure",
        [cmake, "-S", wrapper_dir, "-B", native_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         f"-DCMAKE_CXX_COMPILER={CXX}"],
    )
    runner.run("native_build", [cmake, "--build", native_dir, "--target", *targets])
    native_rhi_out = output / "native_rhi_tests.txt"
    native_core_out = output / "native_render_core_tests.txt"
    runner.run("native_rhi_tests", [native_dir / "bin" / "nova_rhi_tests.exe"], stdout_path=native_rhi_out)
    runner.run("native_render_core_tests", [native_dir / "bin" / "nova_render_core_tests.exe"],
               stdout_path=native_core_out)
    runner.run("native_rhi_purity_probe", [native_dir / "bin" / "nova_rhi_purity_probe.exe"])
    runner.run("native_render_core_purity_probe", [native_dir / "bin" / "nova_render_core_purity_probe.exe"])

    # ---- Emscripten wasm32 + Ninja + Node ---------------------------------
    runner.run(
        "wasm_configure",
        [emcmake, "cmake", "-S", wrapper_dir, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
    )
    runner.run("wasm_build", [cmake, "--build", wasm_dir, "--target", *targets])
    wasm_rhi_out = output / "wasm_rhi_tests.txt"
    wasm_core_out = output / "wasm_render_core_tests.txt"
    runner.run("wasm_rhi_tests", [node, wasm_dir / "bin" / "nova_rhi_tests.js"], stdout_path=wasm_rhi_out)
    runner.run("wasm_render_core_tests", [node, wasm_dir / "bin" / "nova_render_core_tests.js"],
               stdout_path=wasm_core_out)
    runner.run("wasm_rhi_purity_probe", [node, wasm_dir / "bin" / "nova_rhi_purity_probe.js"])
    runner.run("wasm_render_core_purity_probe",
               [node, wasm_dir / "bin" / "nova_render_core_purity_probe.js"])

    # ---- Test summaries and dual-target parity ----------------------------
    native_rhi_text = native_rhi_out.read_text(encoding="utf-8") if native_rhi_out.is_file() else ""
    wasm_rhi_text = wasm_rhi_out.read_text(encoding="utf-8") if wasm_rhi_out.is_file() else ""
    native_core_text = native_core_out.read_text(encoding="utf-8") if native_core_out.is_file() else ""
    wasm_core_text = wasm_core_out.read_text(encoding="utf-8") if wasm_core_out.is_file() else ""
    native_rhi_summary = parse_summary(native_rhi_text, "NOVA_RHI_TESTS")
    wasm_rhi_summary = parse_summary(wasm_rhi_text, "NOVA_RHI_TESTS")
    native_core_summary = parse_summary(native_core_text, "NOVA_RENDER_CORE_TESTS")
    wasm_core_summary = parse_summary(wasm_core_text, "NOVA_RENDER_CORE_TESTS")
    for label, summary in (
        ("native RHI summary", native_rhi_summary),
        ("wasm RHI summary", wasm_rhi_summary),
        ("native render core summary", native_core_summary),
        ("wasm render core summary", wasm_core_summary),
    ):
        runner.require(
            summary is not None and summary["failures"] == 0 and summary["cases"] > 0,
            f"{label}: {summary}",
        )
    for target, output_text in (("native", native_rhi_text), ("wasm", wasm_rhi_text)):
        for case in ("NULL-09", "NULL-10", "NULL-11", "NULL-12"):
            counts = re.findall(rf"^PASS {case} [^\r\n]+ \(([1-9]\d*) checks\)\r?$", output_text, re.MULTILINE)
            runner.require(len(counts) == 1, f"{target}: one passing {case} with nonzero checks")
    runner.require(native_rhi_summary == wasm_rhi_summary,
                   f"RHI dual-target counts equal: {native_rhi_summary}")
    runner.require(native_core_summary == wasm_core_summary,
                   f"render core dual-target counts equal: {native_core_summary}")
    runner.require(normalize_lines(native_rhi_text) == normalize_lines(wasm_rhi_text),
                   "RHI dual-target output identical after CRLF/LF normalization")
    runner.require(normalize_lines(native_core_text) == normalize_lines(wasm_core_text),
                   "render core dual-target output identical after CRLF/LF normalization")

    # ---- Link-map / import purity and dependency closure ------------------
    purity = {"native": {}, "wasm": {}}
    for probe in ("nova_rhi_purity_probe", "nova_render_core_purity_probe"):
        native_probe = native_dir / "bin" / f"{probe}.exe"
        imports, error = extract_imports(native_probe)
        if imports is None:
            report = runner.log_failure if MSVC else runner.notes.append
            report(f"{probe}: import extraction unavailable: {error}")
        else:
            purity["native"][probe] = imports
            for dll in imports:
                if dll.lower() not in ALLOWED_NATIVE_IMPORTS and not dll.lower().startswith("api-ms-win-crt"):
                    runner.log_failure(f"{probe} imports unexpected DLL: {dll}")
            runner.require(
                all(dll.lower() in ALLOWED_NATIVE_IMPORTS or dll.lower().startswith("api-ms-win-crt")
                    for dll in imports),
                f"{probe} native imports pure: {imports}",
            )
        map_path = native_dir / f"{probe}.map"
        if map_path.is_file():
            archive_refs = map_archive_refs(map_path)
            purity["native"][f"{probe}_archive_refs"] = archive_refs
            offending = [ref for ref in archive_refs if FORBIDDEN_LIB_PATTERN.search(ref)]
            runner.require(not offending and (not MSVC or bool(archive_refs)),
                           f"{probe} native link map archive members pure ({len(archive_refs)} refs)")
        else:
            runner.log_failure(f"missing native link map: {map_path}")
        wasm_js = wasm_dir / "bin" / f"{probe}.js"
        wasm_map = wasm_dir / f"{probe}.map"
        wasm_text = wasm_map.read_text(encoding="utf-8", errors="replace") if wasm_map.is_file() else ""
        js_text = wasm_js.read_text(encoding="utf-8", errors="replace") if wasm_js.is_file() else ""
        wasm_offending = [m.group(0) for m in FORBIDDEN_LIB_PATTERN.finditer(wasm_link_names(wasm_text) + "\n" + js_text)]
        purity["wasm"][probe] = {"map_bytes": len(wasm_text), "js_bytes": len(js_text),
                                 "forbidden_matches": sorted(set(wasm_offending))}
        runner.require(bool(wasm_text.strip()) and bool(js_text.strip()) and not wasm_offending, f"{probe} wasm map/imports contain no forbidden libs")
    include_problems = source_include_scan()
    runner.require(not include_problems, "source include closure forbids SDK/Scene/Platform dependencies")
    if include_problems:
        for problem in include_problems:
            runner.log_failure(f"include closure: {problem}")

    # ---- Standalone header compilation / negative private SDK include -----
    probes_dir = output / "header_probes"
    probes_dir.mkdir(parents=True, exist_ok=True)
    rhi_root = REPO_ROOT / "engine" / "rendering" / "rhi"
    core_root = REPO_ROOT / "engine" / "rendering" / "core"
    foundation_root = REPO_ROOT / "engine" / "foundation"
    rhi_headers = sorted(
        p.relative_to(rhi_root).as_posix() for p in rhi_root.rglob("*.hpp") if "tests" not in p.relative_to(rhi_root).parts
    )
    core_headers = sorted(
        p.relative_to(REPO_ROOT / "engine" / "rendering").as_posix()
        for p in core_root.rglob("*.hpp") if "tests" not in p.relative_to(core_root).parts
    )
    header_failures = []
    standalone_dir = probes_dir / "standalone"
    standalone_dir.mkdir(parents=True, exist_ok=True)
    for index, header in enumerate(rhi_headers + core_headers):
        probe = standalone_dir / f"probe_{index:02d}.cpp"
        probe.write_text(f'#include "{header}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        completed = runner.run(
            f"header_{index:02d}_{Path(header).stem}",
            syntax_probe(gxx, probe, foundation_root, rhi_root, REPO_ROOT / "engine" / "rendering"),
        )
        if completed is None or completed.returncode != 0:
            header_failures.append(header)
    runner.require(not header_failures,
                   f"standalone header compile {CXX}: {len(rhi_headers)} RHI + {len(core_headers)} core headers")
    combined = probes_dir / "combined.cpp"
    combined_lines = ["#include \"rhi.hpp\""] + [f'#include "{h}"' for h in core_headers] + ["int main() { return 0; }"]
    combined.write_text("\n".join(combined_lines) + "\n", encoding="utf-8")
    runner.run(
        "combined_headers_emxx",
        [emxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
         "-I", foundation_root, "-I", rhi_root, "-I", REPO_ROOT / "engine" / "rendering",
         "-fsyntax-only", combined],
    )
    # Dependency closure probes: RHI headers compile with only foundation + RHI include paths;
    # core headers compile with only foundation + RHI + rendering roots (no Scene/Platform/Kernel).
    rhi_only = probes_dir / "rhi_only.cpp"
    rhi_only.write_text("#include \"rhi.hpp\"\nint main() { return 0; }\n", encoding="utf-8")
    runner.run(
        "rhi_dependency_closure",
        syntax_probe(gxx, rhi_only, foundation_root, rhi_root),
    )
    core_only = probes_dir / "core_only.cpp"
    core_only.write_text("#include \"core/core.hpp\"\nint main() { return 0; }\n", encoding="utf-8")
    runner.run(
        "core_dependency_closure",
        syntax_probe(gxx, core_only, foundation_root, rhi_root, REPO_ROOT / "engine" / "rendering"),
    )
    # Negative control: injecting a private SDK include into a public RHI header must fail.
    injected_root = probes_dir / "injected"
    (injected_root / "device").mkdir(parents=True, exist_ok=True)
    original = (rhi_root / "device" / "rhi_types.hpp").read_text(encoding="utf-8")
    (injected_root / "device" / "rhi_types.hpp").write_text(
        original + '\n#include "vulkan/vulkan.h"\n', encoding="utf-8"
    )
    injected_probe = probes_dir / "injected_probe.cpp"
    injected_probe.write_text(
        f'#include "{injected_root.as_posix()}/device/rhi_types.hpp"\nint main() {{ return 0; }}\n',
        encoding="utf-8",
    )
    negative = runner.run(
        "negative_private_sdk_include",
        syntax_probe(gxx, injected_probe, foundation_root, rhi_root, optimize=False),
        expected=2 if MSVC else 1,
    )
    runner.require(
        negative is not None and negative.returncode != 0 and "vulkan" in (negative.stdout + negative.stderr).lower(),
        "negative control: injected private SDK include is rejected with diagnostic",
    )

    # ---- Documentation / STL checks ---------------------------------------
    docs_check = runner.run("check_docs", [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"], cwd=REPO_ROOT)
    runner.require(docs_check is not None and docs_check.returncode == 0,
                   "scripts/check_docs.py exit 0 (zero ADR-0012 STL violations)")
    if docs_check is not None and docs_check.stdout.strip():
        verification.notes.append(docs_check.stdout.strip().splitlines()[-1])

    summary = {
        "output_root": str(output),
        "native_rhi": native_rhi_summary,
        "wasm_rhi": wasm_rhi_summary,
        "native_render_core": native_core_summary,
        "wasm_render_core": wasm_core_summary,
        "rhi_headers_checked": len(rhi_headers),
        "core_headers_checked": len(core_headers),
        "purity": purity,
        "check_docs_exit": docs_check.returncode if docs_check is not None else None,
        "notes": verification.notes,
        "failures": verification.failures,
        "result": "PASS" if not verification.failures else "FAIL",
    }
    (output / "verification_summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    print("----")
    print(f"Output root: {output}")
    print(f"Summary: {output / 'verification_summary.json'}")
    for note in verification.notes:
        if note:
            print(f"NOTE {note}")
    for failure in verification.failures:
        print(f"FAILURE {failure}")
    print("RESULT " + summary["result"])
    return 0 if summary["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
