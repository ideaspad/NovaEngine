#!/usr/bin/env python3
"""C10-01 Emscripten wasm32 verification for Renderer2D.

Run the root project's Node tests and purity probe, check public headers,
link maps, dependency boundaries, documentation and scripts.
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
RENDERER2D_ROOT = Path(__file__).resolve().parent
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-009-08/renderer2d")

REQUIRED_CASES = {
    f"{prefix}-{i:02d}"
    for prefix, count in (("DRAW", 6), ("CAN", 4), ("BATCH", 9))
    for i in range(1, count + 1)
} | {"C10-01 frames", "C10-01 graph"}

FORBIDDEN_LIB_PATTERN = re.compile(
    r"(?:^|[^A-Za-z0-9_])(lib)?(user32|gdi32|shell32|ole32|oleaut32|comdlg32|winspool|vulkan|opengl32|glu32|"
    r"libgl|libegl|libgles|dxgi|d3d11|d3d12|dcomp|dwmapi|sdl2?|glfw3?|imgui|rmlui|quartzcore|cocoa|"
    r"uikit|appkit|metal|wayland|xcb|x11|wsi|openvr|openxr|dascript|nova_ui|nova_script|nova_dascript|"
    r"nova_rhi_vulkan|nova_rhi_webgl2)(\.a|\.lib|\.dll|\.so|\.dylib|\b)|"
    r"(?:^|[^A-Za-z0-9_])(libuuid|uuid\.(a|lib|dll|so|dylib))",
    re.I,
)
FORBIDDEN_INCLUDE_PATTERN = re.compile(
    r"(vulkan/vulkan|GL/|GLES|gl3\.h|egl\.h|d3d12|d3d11|dxgi|Metal/|QuartzCore|UIKit|AppKit|"
    r"windows\.h|SDL|glfw|imgui|rmlui|dascript|engine/ui|engine/scripting|shells/|backends/vulkan|backends/webgl2)",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)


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


def extract_timing_lines(text: str) -> list[str]:
    lines = text.replace("\r\n", "\n").replace("\r", "\n").splitlines()
    return [line for line in lines if line.startswith("TIMING ")]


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


def configure_tools(output: Path):
    # A supplied cache may also be serving both WebGL2 verifiers. Let emcc
    # own its locks and sysroot installation.
    cache = Path(os.environ.get("EM_CACHE") or output / "em_cache").resolve()
    if cache.is_relative_to(REPO_ROOT):
        raise ValueError("EM_CACHE must be outside the repository")
    cache.mkdir(parents=True, exist_ok=True)
    os.environ["EM_CACHE"] = str(cache)
    if root := os.environ.get("NOVA_TOOLCHAIN_ROOT"):
        tc = Path(root).resolve()
        em = tc / "emsdk/install/emscripten"
        config = tc / "emsdk/.emscripten"
        if not config.is_file() or not em.is_dir():
            raise ValueError(f"invalid NOVA_TOOLCHAIN_ROOT: {tc}")
        os.environ["EM_CONFIG"] = str(config)
        os.environ["PATH"] = os.pathsep.join(
            [str(em), str(tc / "emsdk/install/bin"), str(tc), os.environ.get("PATH", "")]
        )


def source_include_scan() -> list[str]:
    problems = []
    for path in sorted(RENDERER2D_ROOT.rglob("*")):
        if path.suffix.lower() not in {".hpp", ".h", ".cpp", ".c", ".inl"}:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for number, line in enumerate(text.splitlines(), 1):
            if re.match(r"\s*#\s*include\b", line) and FORBIDDEN_INCLUDE_PATTERN.search(line):
                problems.append(f"{path.relative_to(REPO_ROOT).as_posix()}:{number}: {line.strip()}")
    return problems


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    output = args.output.resolve()
    if output.is_relative_to(REPO_ROOT):
        parser.error("--output must be outside the repository")
    runner = Verification(output)
    runner.logs.mkdir(parents=True, exist_ok=True)
    configure_tools(output)

    python = sys.executable
    cmake = shutil.which("cmake")
    emcmake = shutil.which("emcmake")
    emxx = shutil.which("em++")
    nm = shutil.which("llvm-nm") or shutil.which("emnm")
    node = shutil.which("node")
    for label, value in (
        ("cmake", cmake),
        ("ninja", shutil.which("ninja")),
        ("emcmake", emcmake),
        ("em++", emxx),
        ("llvm-nm or emnm", nm),
        ("node", node),
    ):
        if value is None:
            runner.log_failure(f"required tool missing from PATH: {label}")
    if runner.failures:
        return 1

    wasm_dir = output / "build"
    targets = ["nova_renderer_2d_tests", "nova_renderer_2d_purity_probe"]

    # ---- Emscripten wasm32 + Ninja + Node ---------------------------------
    runner.run(
        "wasm_configure",
        [emcmake, "cmake", "-S", REPO_ROOT, "-B", wasm_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
    )
    if not runner.failures:
        runner.run("wasm_build", [cmake, "--build", wasm_dir, "-j", "6", "--target", *targets])
    wasm_text = ""
    if not runner.failures:
        tests = runner.run("wasm_renderer_2d_tests", [node, wasm_dir / "bin" / "nova_renderer_2d_tests.js"],
                           stdout_path=output / "wasm_renderer2d_tests.txt")
        wasm_text = tests.stdout if tests else ""
        runner.run("wasm_renderer_2d_purity_probe", [node, wasm_dir / "bin" / "nova_renderer_2d_purity_probe.js"])
        own = wasm_dir / RENDERER2D_ROOT.relative_to(REPO_ROOT)
        objects = sorted((own / "CMakeFiles").glob("nova_renderer_2d_*.dir/tests/*.cpp.o"))
        runner.require(len(objects) >= len(targets), "renderer2d test and probe objects present")
        symbols = runner.run("wasm_own_symbols", [nm, "-C", own / "libnova_renderer_2d.a", *objects])
        if symbols:
            runner.require(not STL_CONTAINER_SYMBOL_PATTERN.search(symbols.stdout),
                           "no forbidden STL containers in Renderer2D archive or test objects")
    wasm_summary = parse_summary(wasm_text, "NOVA_RENDERER_2D_TESTS")
    passed = re.findall(r"^PASS (C10-01 \S+|\S+).* \((\d+) checks\)$", wasm_text, re.MULTILINE)
    missing = REQUIRED_CASES.difference(name for name, _ in passed)
    runner.require(not missing, f"required renderer2d cases missing: {sorted(missing)}")
    runner.require(
        wasm_summary is not None and wasm_summary["failures"] == wasm_summary["failed_cases"] == 0
        and wasm_summary["cases"] == len(passed) and all(int(n) > 0 for _, n in passed)
        and wasm_summary["checks"] == sum(int(n) for _, n in passed),
        f"wasm renderer2d summary: {wasm_summary}",
    )

    purity = {"wasm": {}}
    for binary in targets:
        wasm_js = wasm_dir / "bin" / f"{binary}.js"
        wasm_map = wasm_dir / f"{binary}.map"
        wasm_text_map = wasm_map.read_text(encoding="utf-8", errors="replace") if wasm_map.is_file() else ""
        js_text = wasm_js.read_text(encoding="utf-8", errors="replace") if wasm_js.is_file() else ""
        wasm_offending = [m.group(0) for m in FORBIDDEN_LIB_PATTERN.finditer(wasm_text_map + "\n" + js_text)]
        purity["wasm"][binary] = {
            "map_bytes": len(wasm_text_map),
            "js_bytes": len(js_text),
            "forbidden_matches": sorted(set(wasm_offending)),
        }
        runner.require(bool(wasm_text_map and js_text), f"{binary} wasm map/js present")
        runner.require(not wasm_offending, f"{binary} wasm map/js contain no forbidden libs")

    include_problems = source_include_scan()
    runner.require(not include_problems, "source include closure forbids Vulkan/GL/Win32/UI/script dependencies")
    for problem in include_problems:
        runner.log_failure(f"include closure: {problem}")

    # ---- Standalone header compilation on em++ ---------------
    probes_dir = output / "header_probes"
    probes_dir.mkdir(parents=True, exist_ok=True)
    include_dirs = [
        REPO_ROOT / "engine" / "foundation",
        REPO_ROOT / "engine" / "platform" / "core",
        REPO_ROOT / "engine" / "kernel" / "core",
        REPO_ROOT / "engine" / "kernel" / "jobs",
        REPO_ROOT / "engine" / "scene",
        REPO_ROOT / "engine" / "camera" / "2d",
        REPO_ROOT / "engine" / "rendering" / "rhi",
        REPO_ROOT / "engine" / "rendering",
        RENDERER2D_ROOT,
    ]
    inc_flags = []
    for d in include_dirs:
        inc_flags.extend(["-I", d])

    public_headers = sorted(
        p.relative_to(RENDERER2D_ROOT).as_posix() for p in RENDERER2D_ROOT.rglob("*.hpp") if "tests" not in p.parts
    )
    emxx_header_failures = []
    for index, header in enumerate(public_headers):
        probe = probes_dir / f"probe_{index:02d}_{Path(header).stem}.cpp"
        probe.write_text(f'#include "{header}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        c_emxx = runner.run(
            f"standalone_emxx_{index:02d}_{Path(header).stem}",
            [emxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             "-ffp-contract=off", *inc_flags, "-H", "-fsyntax-only", probe],
        )
        if c_emxx is None or c_emxx.returncode != 0:
            emxx_header_failures.append(header)
        elif FORBIDDEN_INCLUDE_PATTERN.search(c_emxx.stderr.replace("\\", "/")):
            runner.log_failure(f"forbidden transitive dependency in {header} (see -H log)")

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
        "wasm_renderer2d": wasm_summary,
        "wasm_timings": extract_timing_lines(wasm_text),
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
