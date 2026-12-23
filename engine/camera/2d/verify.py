#!/usr/bin/env python3
"""Reproducible dual-target verification for TASK-003-03 Wave 1 (CAM-01..CAM-05).

Builds and runs nova_camera_2d_tests and nova_camera_2d_purity_probe on Windows
x64 (MinGW GCC or MSVC) and Emscripten wasm32 (Node), validates standalone header
compilation on both the native compiler and em++, dependency closure, native DLL import purity
(KERNEL32.dll + msvcrt.dll only), link-map purity, normalized dual-target
output parity, scripts/check_docs.py, and scripts unit tests.

All build artifacts live under:
  C:/AA/.temp/NovaEngine/TASK-003-03/camera2d-20261215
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

CAMERA2D_ROOT = Path(__file__).resolve().parent
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-003-03/camera2d-20261215")

WRAPPER_CMAKE = """cmake_minimum_required(VERSION 3.22)
project(NovaEngineTask00303Camera2DVerify LANGUAGES CXX)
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
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/camera/2d" "${{CMAKE_BINARY_DIR}}/camera2d_build")
if(MSVC)
    foreach(target nova_camera_2d_tests nova_camera_2d_purity_probe)
        target_link_options(${{target}} PRIVATE "/MAP:${{CMAKE_BINARY_DIR}}/${{target}}.map")
    endforeach()
endif()
"""

FORBIDDEN_LIB_PATTERN = re.compile(
    r"(lib)?(user32|gdi32|shell32|ole32|oleaut32|uuid|comdlg32|winspool|vulkan|opengl32|glu32|"
    r"libgl|libegl|libgles|dxgi|d3d11|d3d12|dcomp|dwmapi|sdl2?|glfw3?|imgui|rmlui|quartzcore|cocoa|"
    r"uikit|appkit|metal|wayland|xcb|x11|wsi|openvr|openxr|nova_rhi|nova_render|nova_scene|nova_kernel|"
    r"nova_platform|nova_ui)(\.a|\.lib|\.dll|\.so|\.dylib|\b)",
    re.I,
)
FORBIDDEN_INCLUDE_PATTERN = re.compile(
    r"(vulkan/vulkan|GL/|GLES|gl3\.h|egl\.h|d3d12|d3d11|dxgi|Metal/|QuartzCore|UIKit|AppKit|"
    r"windows\.h|SDL|glfw|imgui|rmlui|scene/|engine/scene|platform/|engine/platform|shells/|"
    r"engine/kernel|jobs/|rendering/|rhi\.hpp|host\.hpp)",
    re.I,
)
ALLOWED_NATIVE_IMPORTS = {
    "kernel32.dll",
    "msvcrt.dll",
}


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


class Verification:
    def __init__(self, output: Path):
        self.output = output.resolve()
        self.logs = self.output / "logs"
        self.failures: list[str] = []
        self.notes: list[str] = []
        self.results: dict[str, dict] = {}

    def log_failure(self, message: str):
        self.failures.append(message)
        print(f"FAIL {message}")

    def run(self, name, command, cwd=None, expected=0, stdout_path=None, timeout=300):
        values = wrap_command(command)
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}")
        try:
            completed = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else None,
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
                f"stderr: {completed.stderr.strip()[-1200:]}\n"
                f"stdout: {completed.stdout.strip()[-1200:]}"
            )
        else:
            print(f"PASS {name} (exit {completed.returncode})")
        return completed

    def require(self, condition: bool, message: str) -> bool:
        if condition:
            print(f"PASS {message}")
        else:
            self.log_failure(message)
        return condition

    def write_wrapper_cmake(self) -> Path:
        wrapper_dir = self.output / "cmake_wrapper"
        wrapper_dir.mkdir(parents=True, exist_ok=True)
        (wrapper_dir / "CMakeLists.txt").write_text(
            WRAPPER_CMAKE.format(repo_root=REPO_ROOT.as_posix()), encoding="utf-8", newline="\n"
        )
        return wrapper_dir


def normalize_lines(text: str) -> list[str]:
    return text.replace("\r\n", "\n").replace("\r", "\n").splitlines()


def parse_summary(text: str, prefix: str):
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


def cleanup_output(output: Path):
    output.mkdir(parents=True, exist_ok=True)
    for name in ("native", "wasm", "logs", "cmake_wrapper", "header_probes"):
        target = output / name
        if target.exists():
            shutil.rmtree(target)
    (output / "logs").mkdir(parents=True, exist_ok=True)


def extract_imports(binary_path: Path):
    if MSVC:
        return msvc_imports(binary_path)
    objdump = shutil.which("objdump")
    if not objdump:
        return None, "objdump unavailable"
    completed = subprocess.run(
        wrap_command([objdump, "-p", str(binary_path)]),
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


def map_archive_refs(map_path: Path) -> list[str]:
    text = map_path.read_text(encoding="utf-8", errors="replace")
    if MSVC:
        return msvc_archive_refs(text)
    return sorted(set(re.findall(r"([A-Za-z0-9_+\-.]+\.a)\([^)]*\)", text)))


def source_include_scan() -> list[str]:
    problems = []
    for path in sorted(CAMERA2D_ROOT.rglob("*")):
        if path.suffix.lower() not in {".hpp", ".h", ".cpp", ".c"}:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for number, line in enumerate(text.splitlines(), 1):
            if re.match(r"\s*#\s*include\b", line) and FORBIDDEN_INCLUDE_PATTERN.search(line.replace("\\", "/")):
                problems.append(f"{path.relative_to(REPO_ROOT).as_posix()}:{number}: {line.strip()}")
    return problems


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    output = args.output.resolve()
    cleanup_output(output)
    runner = Verification(output)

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
    if runner.failures:
        return 1

    wrapper_dir = runner.write_wrapper_cmake()
    native_dir = output / "native"
    wasm_dir = output / "wasm"
    targets = ["nova_camera_2d_tests", "nova_camera_2d_purity_probe"]

    # ---- Native x64 + Ninja -----------------------------------------
    runner.run(
        "native_configure",
        [cmake, "-S", wrapper_dir, "-B", native_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         f"-DCMAKE_CXX_COMPILER={CXX}"],
    )
    runner.run("native_build", [cmake, "--build", native_dir, "--target", *targets])
    native_out = output / "native_camera2d_tests.txt"
    runner.run("native_camera_2d_tests", [native_dir / "bin" / "nova_camera_2d_tests.exe"], stdout_path=native_out)
    runner.run("native_camera_2d_purity_probe", [native_dir / "bin" / "nova_camera_2d_purity_probe.exe"])

    # ---- Emscripten wasm32 + Ninja + Node ---------------------------------
    runner.run(
        "wasm_configure",
        [emcmake, "cmake", "-S", wrapper_dir, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
    )
    runner.run("wasm_build", [cmake, "--build", wasm_dir, "--target", *targets])
    wasm_out = output / "wasm_camera2d_tests.txt"
    runner.run("wasm_camera_2d_tests", [node, wasm_dir / "bin" / "nova_camera_2d_tests.js"], stdout_path=wasm_out)
    runner.run("wasm_camera_2d_purity_probe", [node, wasm_dir / "bin" / "nova_camera_2d_purity_probe.js"])

    # ---- Test summaries and dual-target parity ----------------------------
    native_text = native_out.read_text(encoding="utf-8") if native_out.is_file() else ""
    wasm_text = wasm_out.read_text(encoding="utf-8") if wasm_out.is_file() else ""
    native_summary = parse_summary(native_text, "NOVA_CAMERA_2D_TESTS")
    wasm_summary = parse_summary(wasm_text, "NOVA_CAMERA_2D_TESTS")
    for label, summary in (("native camera2d summary", native_summary), ("wasm camera2d summary", wasm_summary)):
        runner.require(
            summary is not None and summary["failures"] == 0 and summary["cases"] > 0,
            f"{label}: {summary}",
        )
    runner.require(native_summary == wasm_summary, f"camera2d dual-target counts equal: {native_summary}")
    runner.require(
        normalize_lines(native_text) == normalize_lines(wasm_text),
        "camera2d dual-target output identical after CRLF/LF normalization",
    )

    # ---- Link-map / DLL import purity and include closure -----------------
    purity = {"native": {}, "wasm": {}}
    for binary in ("nova_camera_2d_purity_probe", "nova_camera_2d_tests"):
        native_bin = native_dir / "bin" / f"{binary}.exe"
        imports, error = extract_imports(native_bin)
        if imports is None:
            runner.log_failure(f"{binary}: import extraction unavailable: {error}")
        else:
            purity["native"][binary] = imports
            unexpected = [dll for dll in imports if dll.lower() not in ALLOWED_NATIVE_IMPORTS]
            runner.require(not unexpected, f"{binary} native imports pure (KERNEL32.dll + msvcrt.dll only): {imports}")

        map_path = native_dir / f"{binary}.map"
        if map_path.is_file():
            archive_refs = map_archive_refs(map_path)
            purity["native"][f"{binary}_archive_refs"] = archive_refs
            offending = [ref for ref in archive_refs if FORBIDDEN_LIB_PATTERN.search(ref)]
            runner.require(not offending and (not MSVC or bool(archive_refs)),
                           f"{binary} native link map archive members pure ({len(archive_refs)} refs)")
        else:
            runner.log_failure(f"missing native link map: {map_path}")

        wasm_js = wasm_dir / "bin" / f"{binary}.js"
        wasm_map = wasm_dir / f"{binary}.map"
        wasm_text_map = wasm_map.read_text(encoding="utf-8", errors="replace") if wasm_map.is_file() else ""
        js_text = wasm_js.read_text(encoding="utf-8", errors="replace") if wasm_js.is_file() else ""
        wasm_offending = [m.group(0) for m in FORBIDDEN_LIB_PATTERN.finditer(wasm_link_names(wasm_text_map) + "\n" + js_text)]
        purity["wasm"][binary] = {
            "map_bytes": len(wasm_text_map),
            "js_bytes": len(js_text),
            "forbidden_matches": sorted(set(wasm_offending)),
        }
        runner.require(bool(wasm_text_map.strip()) and bool(js_text.strip()) and not wasm_offending,
                       f"{binary} wasm map/js are present and contain no forbidden libs")

    include_problems = source_include_scan()
    runner.require(not include_problems, "source include closure forbids GPU/window/UI/scene/PAL/kernel dependencies")
    for problem in include_problems:
        runner.log_failure(f"include closure: {problem}")

    # ---- Standalone header compilation on native and em++ ---------------
    probes_dir = output / "header_probes"
    probes_dir.mkdir(parents=True, exist_ok=True)
    foundation_root = REPO_ROOT / "engine" / "foundation"
    public_headers = sorted(
        p.relative_to(CAMERA2D_ROOT).as_posix() for p in CAMERA2D_ROOT.rglob("*.hpp")
        if "tests" not in p.relative_to(CAMERA2D_ROOT).parts
    )
    runner.require(bool(public_headers), "camera2d public headers found")
    gxx_header_failures = []
    emxx_header_failures = []
    for index, header in enumerate(public_headers):
        probe = probes_dir / f"probe_{index:02d}_{Path(header).stem}.cpp"
        probe.write_text(f'#include "{header}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        c_gxx = runner.run(
            f"standalone_gxx_{index:02d}_{Path(header).stem}",
            syntax_probe(gxx, probe, foundation_root, CAMERA2D_ROOT),
        )
        if c_gxx is None or c_gxx.returncode != 0:
            gxx_header_failures.append(header)
        c_emxx = runner.run(
            f"standalone_emxx_{index:02d}_{Path(header).stem}",
            [emxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             "-I", foundation_root, "-I", CAMERA2D_ROOT, "-fsyntax-only", probe],
        )
        if c_emxx is None or c_emxx.returncode != 0:
            emxx_header_failures.append(header)

    runner.require(not gxx_header_failures, f"standalone header compile {CXX}: {len(public_headers)} headers")
    runner.require(not emxx_header_failures, f"standalone header compile em++: {len(public_headers)} headers")

    # ---- Repository docs / ADR-0012 STL / scripts unit tests --------------
    docs_check = runner.run("check_docs", [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"], cwd=REPO_ROOT)
    runner.require(docs_check is not None and docs_check.returncode == 0,
                   "scripts/check_docs.py exit 0 (zero ADR-0012 STL violations)")
    if docs_check is not None and docs_check.stdout.strip():
        runner.notes.append(docs_check.stdout.strip().splitlines()[-1])

    scripts_tests = runner.run(
        "scripts_unittest",
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
    )
    runner.require(scripts_tests is not None and scripts_tests.returncode == 0,
                   "scripts unit tests pass")

    summary = {
        "output_root": str(output),
        "native_camera2d": native_summary,
        "wasm_camera2d": wasm_summary,
        "headers_checked": public_headers,
        "purity": purity,
        "check_docs_exit": docs_check.returncode if docs_check is not None else None,
        "scripts_unittest_exit": scripts_tests.returncode if scripts_tests is not None else None,
        "notes": runner.notes,
        "failures": runner.failures,
        "result": "PASS" if not runner.failures else "FAIL",
    }
    (output / "verification_summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    print("----")
    print(f"Output root: {output}")
    print(f"Summary: {output / 'verification_summary.json'}")
    for note in runner.notes:
        if note:
            print(f"NOTE {note}")
    for failure in runner.failures:
        print(f"FAILURE {failure}")
    print("RESULT " + summary["result"])
    return 0 if summary["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
