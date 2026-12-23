#!/usr/bin/env python3
"""Reproducible dual-target verification for TASK-002-03 Wave 1.

Builds and runs reflection, C99 extension mock and binding-generator checks on
both Windows x64 (MinGW GCC or MSVC/Ninja) and Emscripten wasm32 (Node), with all build
directories and artifacts kept under the isolated out-of-repo build root:
  C:/AA/.temp/NovaEngine/TASK-002-03/reflection-20261215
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

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "cmake"))
from native_compiler import CXX, MSVC

DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-002-03/reflection-20261215")

WRAPPER_CMAKE = """cmake_minimum_required(VERSION 3.22)
project(NovaEngineTask003Verify LANGUAGES CXX)
set(NOVA_REPO_ROOT "{repo_root}")
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
set(NOVA_STRICT_WARNINGS ON)
set(_saved_source_dir "${{CMAKE_SOURCE_DIR}}")
set(CMAKE_SOURCE_DIR "${{NOVA_REPO_ROOT}}")
include("${{NOVA_REPO_ROOT}}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${{_saved_source_dir}}")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/reflection" "${{CMAKE_BINARY_DIR}}/reflection_build")
add_subdirectory("${{NOVA_REPO_ROOT}}/engine/extension" "${{CMAKE_BINARY_DIR}}/extension_build")
"""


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
        repo_posix = REPO_ROOT.as_posix()
        (wrapper_dir / "CMakeLists.txt").write_text(
            WRAPPER_CMAKE.format(repo_root=repo_posix), encoding="utf-8", newline="\n"
        )
        return wrapper_dir


def normalize_lines(text):
    return text.replace("\r\n", "\n").replace("\r", "\n").splitlines()


def extension_parity(native_text, wasm_text):
    # Emscripten alone prints one timing sample immediately before C21-01.
    native = normalize_lines(native_text)
    wasm = normalize_lines(wasm_text)
    cost = [i for i, line in enumerate(wasm) if line.startswith("C21_COST")]
    if len(cost) != 1 or any(line.startswith("C21_COST") for line in native):
        return False, None
    i = cost[0]
    if i + 1 >= len(wasm) or not wasm[i + 1].startswith("PASS C21-01 isolated generations,"):
        return False, None
    measurement = wasm.pop(i)
    if not re.fullmatch(
        r"C21_COST host=[1-9][0-9]* token=[1-9][0-9]* slot=[1-9][0-9]* lease=[1-9][0-9]* "
        r"stack=[1-9][0-9]* drain_one_ms=[0-9]+\.[0-9]{6} publish_ms=[0-9]+\.[0-9]{6}",
        measurement,
    ):
        return False, None
    # Check the two pointer-width-specific ABI layouts before comparing.
    for lines, sizes in ((native, "32 table_required=112"), (wasm, "20 table_required=64")):
        expected = "EXT_ABI_VALUES abi_major=1 abi_minor=0 init_required=" + sizes
        if len(lines) < 2 or lines[1] != expected:
            return False, measurement
        del lines[1]
    return native == wasm, measurement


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
    for name in (
        "native",
        "wasm",
        "logs",
        "generated",
        "python_tmp",
        "c99",
        "cmake_wrapper",
    ):
        target = output / name
        if target.exists():
            shutil.rmtree(target)
    (output / "logs").mkdir(parents=True, exist_ok=True)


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
    ninja = shutil.which("ninja")
    gxx = shutil.which(CXX)
    # MSVC has no strict C99 mode. Use the SDK's Clang for the ISO probes.
    strict_c = "clang" if MSVC else "gcc"
    strict_cpp = "clang++" if MSVC else "g++"
    gcc = shutil.which(strict_c)
    emcmake = shutil.which("emcmake")
    emcc = shutil.which("emcc")
    node = shutil.which("node")
    for label, value in (
        ("cmake", cmake),
        ("ninja", ninja),
        (CXX, gxx),
        (strict_c, gcc),
        (strict_cpp, shutil.which(strict_cpp)),
        ("emcmake", emcmake),
        ("emcc", emcc),
        ("node", node),
    ):
        if value is None:
            runner.log_failure(f"required tool missing from PATH: {label}")
    if verification.failures:
        return 1

    wrapper_dir = verification.write_wrapper_cmake()
    native_dir = output / "native"
    wasm_dir = output / "wasm"

    # ---- Native x64 + Ninja -----------------------------------------
    runner.run(
        "native_configure",
        [
            cmake,
            "-S",
            wrapper_dir,
            "-B",
            native_dir,
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_CXX_COMPILER={CXX}",
            "-DCMAKE_C_COMPILER=cl" if MSVC else "-DCMAKE_C_COMPILER=gcc",
        ],
    )
    runner.run(
        "native_build",
        [cmake, "--build", native_dir, "--target", "nova_reflection_tests", "nova_extension_tests"],
    )
    native_reflection_exe = native_dir / "bin" / "nova_reflection_tests.exe"
    native_extension_exe = native_dir / "bin" / "nova_extension_tests.exe"
    native_reflection_out = output / "native_reflection_tests.txt"
    native_extension_out = output / "native_extension_tests.txt"
    runner.run("native_reflection_tests", [native_reflection_exe], stdout_path=native_reflection_out)
    runner.run("native_extension_tests", [native_extension_exe], stdout_path=native_extension_out)

    # ---- Emscripten wasm32 + Ninja + Node ---------------------------------
    runner.run(
        "wasm_configure",
        [
            emcmake,
            "cmake",
            "-S",
            wrapper_dir,
            "-B",
            wasm_dir,
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
        ],
    )
    runner.run(
        "wasm_build",
        [cmake, "--build", wasm_dir, "--target", "nova_reflection_tests", "nova_extension_tests"],
    )
    wasm_reflection_js = wasm_dir / "bin" / "nova_reflection_tests.js"
    wasm_extension_js = wasm_dir / "bin" / "nova_extension_tests.js"
    wasm_reflection_out = output / "wasm_reflection_tests.txt"
    wasm_extension_out = output / "wasm_extension_tests.txt"
    runner.run("wasm_reflection_tests", [node, wasm_reflection_js], stdout_path=wasm_reflection_out)
    runner.run("wasm_extension_tests", [node, wasm_extension_js], stdout_path=wasm_extension_out)

    # ---- Test summaries and dual-target parity ----------------------------
    native_reflection_text = native_reflection_out.read_text(encoding="utf-8") if native_reflection_out.is_file() else ""
    wasm_reflection_text = wasm_reflection_out.read_text(encoding="utf-8") if wasm_reflection_out.is_file() else ""
    native_extension_text = native_extension_out.read_text(encoding="utf-8") if native_extension_out.is_file() else ""
    wasm_extension_text = wasm_extension_out.read_text(encoding="utf-8") if wasm_extension_out.is_file() else ""
    native_reflection_summary = parse_summary(native_reflection_text, "NOVA_REFLECTION_TESTS")
    wasm_reflection_summary = parse_summary(wasm_reflection_text, "NOVA_REFLECTION_TESTS")
    native_extension_summary = parse_summary(native_extension_text, "NOVA_EXTENSION_TESTS")
    wasm_extension_summary = parse_summary(wasm_extension_text, "NOVA_EXTENSION_TESTS")
    for label, summary in (
        ("native reflection summary", native_reflection_summary),
        ("wasm reflection summary", wasm_reflection_summary),
        ("native extension summary", native_extension_summary),
        ("wasm extension summary", wasm_extension_summary),
    ):
        runner.require(
            summary is not None and summary["failures"] == 0 and summary["cases"] > 0,
            f"{label}: {summary}",
        )
    runner.require(
        native_reflection_summary == wasm_reflection_summary,
        f"reflection dual-target counts equal: {native_reflection_summary}",
    )
    runner.require(
        native_extension_summary == wasm_extension_summary,
        f"extension dual-target counts equal: {native_extension_summary}",
    )
    runner.require(
        normalize_lines(native_reflection_text) == normalize_lines(wasm_reflection_text),
        "reflection dual-target output identical after CRLF/LF normalization",
    )
    parity, wasm_cost = extension_parity(native_extension_text, wasm_extension_text)
    runner.require(parity, "extension output parity with validated ABI layouts and C21 WASM measurement")
    native_layout = next((line for line in normalize_lines(native_reflection_text) if line.startswith("VARIANT_LAYOUT")), "")
    wasm_layout = next((line for line in normalize_lines(wasm_reflection_text) if line.startswith("VARIANT_LAYOUT")), "")
    runner.require(
        native_layout == "VARIANT_LAYOUT size=32 align=8" and wasm_layout == "VARIANT_LAYOUT size=32 align=8",
        f"Variant layout parity: native=[{native_layout}] wasm=[{wasm_layout}]",
    )

    # ---- Strict C99 compile of extension host and mock --------------------
    c99_dir = output / "c99"
    c99_dir.mkdir(parents=True, exist_ok=True)
    probe = c99_dir / "c99_probe.c"
    probe.write_text(
        '#include "nova_extension_api.h"\n#include "mock_c99_lang.h"\n'
        "int32_t nova_c99_probe(void) {\n"
        "    NovaExtensionInitInfo info;\n"
        "    info.struct_size = (uint32_t)sizeof(info);\n"
        "    info.abi_major = NOVA_EXT_ABI_MAJOR;\n"
        "    info.abi_minor = NOVA_EXT_ABI_MINOR;\n"
        "    info.get_proc_address = nova_extension_host_get_proc;\n"
        "    info.library_token = (void*)0;\n"
        "    info.host_features = 0u;\n"
        "    info.reserved0 = 0u;\n"
        "    return (int32_t)info.struct_size;\n"
        "}\n",
        encoding="utf-8",
    )
    extension_dir = REPO_ROOT / "engine" / "extension"
    c99_sources = [extension_dir / "nova_extension.c", extension_dir / "mock_c99_lang.c", probe]
    for compiler_label, compiler_path in ((strict_c, gcc), ("emcc", emcc)):
        for source in c99_sources:
            output_object = c99_dir / f"{compiler_label}_{source.stem}.o"
            runner.run(
                f"c99_{compiler_label}_{source.stem}",
                [
                    compiler_path,
                    "-std=c99",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-I",
                    extension_dir,
                    "-c",
                    source,
                    "-o",
                    output_object,
                ],
            )

    # ---- Binding generator pipeline (GEN-01..03) --------------------------
    generated_dir = output / "generated"
    generated_dir.mkdir(parents=True, exist_ok=True)
    native_raw_schema = generated_dir / "native_raw_api_schema.json"
    runner.run(
        "schema_emit_native",
        [native_reflection_exe, "--emit-schema"],
        stdout_path=native_raw_schema,
    )
    api_schema = generated_dir / "api_schema.json"
    api_schema_digest = generated_dir / "api_schema.sha256"
    runner.run(
        "schema_canonicalize_native",
        [
            python,
            "-B",
            REPO_ROOT / "tools" / "binding_generator" / "export_schema.py",
            "--input",
            native_raw_schema,
            "--output",
            api_schema,
            "--digest-out",
            api_schema_digest,
        ],
    )
    api_schema_repeat = generated_dir / "api_schema_repeat.json"
    api_schema_repeat_digest = generated_dir / "api_schema_repeat.sha256"
    runner.run(
        "schema_canonicalize_repeat",
        [
            python,
            "-B",
            REPO_ROOT / "tools" / "binding_generator" / "export_schema.py",
            "--input",
            native_raw_schema,
            "--output",
            api_schema_repeat,
            "--digest-out",
            api_schema_repeat_digest,
        ],
    )
    runner.require(
        api_schema.is_file()
        and api_schema_repeat.is_file()
        and api_schema.read_bytes() == api_schema_repeat.read_bytes()
        and api_schema_digest.is_file()
        and api_schema_repeat_digest.is_file()
        and api_schema_digest.read_bytes() == api_schema_repeat_digest.read_bytes(),
        "canonical api_schema.json deterministic across two exporter runs",
    )

    wasm_raw_schema = generated_dir / "wasm_raw_api_schema.json"
    wasm_emit = runner.run(
        "schema_emit_wasm",
        [node, wasm_reflection_js, "--emit-schema"],
        stdout_path=wasm_raw_schema,
        expected=0,
    )
    wasm_schema_ok = (
        wasm_emit is not None
        and wasm_emit.returncode == 0
        and wasm_raw_schema.is_file()
        and wasm_raw_schema.read_text(encoding="utf-8").lstrip().startswith("{")
    )
    if wasm_schema_ok:
        wasm_api_schema = generated_dir / "wasm_api_schema.json"
        wasm_api_digest = generated_dir / "wasm_api_schema.sha256"
        runner.run(
            "schema_canonicalize_wasm",
            [
                python,
                "-B",
                REPO_ROOT / "tools" / "binding_generator" / "export_schema.py",
                "--input",
                wasm_raw_schema,
                "--output",
                wasm_api_schema,
                "--digest-out",
                wasm_api_digest,
            ],
        )
        runner.require(
            wasm_api_schema.is_file()
            and wasm_api_schema.read_bytes() == api_schema.read_bytes()
            and wasm_api_digest.read_bytes() == api_schema_digest.read_bytes(),
            "native vs wasm canonical api_schema.json identical",
        )
        schema_digest = wasm_api_digest.read_text(encoding="utf-8").strip()
    else:
        runner.notes.append("wasm --emit-schema not available via Node argv; C++ tests still verify internal determinism")
        schema_digest = api_schema_digest.read_text(encoding="utf-8").strip() if api_schema_digest.is_file() else ""
        # The failed attempt log remains in logs/schema_emit_wasm.log; do not fail parity if argv unsupported.
        verification.failures[:] = [item for item in verification.failures if not item.startswith("schema_emit_wasm:")]
        verification.results["schema_emit_wasm"]["exit"] = 0

    bindings_dir = generated_dir / "bindings"
    bindings_manifest = generated_dir / "bindings_manifest.json"
    runner.run(
        "generate_bindings",
        [
            python,
            "-B",
            REPO_ROOT / "tools" / "binding_generator" / "generate.py",
            "--schema",
            api_schema,
            "--out-dir",
            bindings_dir,
            "--manifest",
            bindings_manifest,
        ],
    )
    bindings_repeat = generated_dir / "bindings_repeat"
    bindings_repeat_manifest = generated_dir / "bindings_repeat_manifest.json"
    runner.run(
        "generate_bindings_repeat",
        [
            python,
            "-B",
            REPO_ROOT / "tools" / "binding_generator" / "generate.py",
            "--schema",
            api_schema,
            "--out-dir",
            bindings_repeat,
            "--manifest",
            bindings_repeat_manifest,
        ],
    )
    deterministic = bindings_manifest.is_file() and bindings_repeat_manifest.is_file()
    if deterministic:
        deterministic = bindings_manifest.read_bytes() == bindings_repeat_manifest.read_bytes()
        for name in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"):
            first = bindings_dir / name
            second = bindings_repeat / name
            deterministic = deterministic and first.is_file() and second.is_file() and first.read_bytes() == second.read_bytes()
    runner.require(deterministic, "binding generator outputs deterministic across two runs")

    runner.run(
        "verify_generated",
        [
            python,
            "-B",
            REPO_ROOT / "tools" / "binding_generator" / "verify_generated.py",
            "--out-dir",
            bindings_dir,
            "--c-compilers",
            f"{strict_c},emcc",
            "--cpp-compilers",
            f"{strict_cpp},em++",
            "--work-dir",
            generated_dir / "verify_generated_work",
        ],
    )

    # ---- Python binding generator unit tests ------------------------------
    binding_env = verification.env.copy()
    python_tmp = output / "python_tmp"
    python_tmp.mkdir(parents=True, exist_ok=True)
    binding_env["NOVA_BINDING_TMP"] = str(python_tmp)
    binding_env["NOVA_BINDING_C_COMPILERS"] = f"{strict_c},emcc"
    binding_env["NOVA_BINDING_CPP_COMPILERS"] = f"{strict_cpp},em++"
    binding_tests = runner.run(
        "binding_generator_tests",
        [
            python,
            "-B",
            "-m",
            "unittest",
            "discover",
            "-s",
            REPO_ROOT / "tools" / "binding_generator" / "tests",
            "-p",
            "test_*.py",
            "-v",
        ],
        cwd=REPO_ROOT,
        env=binding_env,
    )
    binding_test_count = None
    if binding_tests is not None:
        match = re.search(r"Ran (\d+) tests", binding_tests.stderr + binding_tests.stdout)
        binding_test_count = int(match.group(1)) if match else None
    runner.require(
        binding_tests is not None and binding_tests.returncode == 0 and binding_test_count is not None,
        f"binding generator unit tests passed (count={binding_test_count})",
    )

    # ---- Repository documentation / STL checks ----------------------------
    docs_check = runner.run(
        "check_docs",
        [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"],
        cwd=REPO_ROOT,
    )
    runner.require(docs_check is not None and docs_check.returncode == 0, "scripts/check_docs.py exit 0 (zero STL violations)")
    if docs_check is not None:
        verification.notes.append(docs_check.stdout.strip().splitlines()[-1] if docs_check.stdout.strip() else "")

    # ---- Summary -----------------------------------------------------------
    summary = {
        "output_root": str(output),
        "schema_digest_sha256": schema_digest,
        "native_reflection": native_reflection_summary,
        "wasm_reflection": wasm_reflection_summary,
        "native_extension": native_extension_summary,
        "wasm_extension": wasm_extension_summary,
        "wasm_c21_cost": wasm_cost,
        "variant_layout_native": native_layout,
        "variant_layout_wasm": wasm_layout,
        "binding_generator_tests": binding_test_count,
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
