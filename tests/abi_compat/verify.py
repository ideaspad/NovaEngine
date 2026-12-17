#!/usr/bin/env python3
"""Reproducible Emscripten WASM Release + ASan/UBSan verification for D5 C ABI
cross-minor binary compatibility (v1.0 / v1.1 / v1.2) under ADR-0021.

Run from c:/AA/tools/GameEngine with Python 3.11+:
    python -B tests/abi_compat/verify.py

All build trees, probes, binaries and logs are placed outside the repository at:
    C:/AA/.temp/NovaEngine/abi_compat/  (or --output)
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

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
EXT_DIR = REPO_ROOT / "engine" / "extension"
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/abi_compat")

NODE_FLAGS = [
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
]


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def normalize_lines(text: str) -> list[str]:
    return text.replace("\r\n", "\n").replace("\r", "\n").splitlines()


def parse_summary(text: str) -> dict | None:
    match = re.search(
        r"NOVA_ABI_COMPAT_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)",
        text,
    )
    if not match:
        return None
    return {
        "cases": int(match.group(1)),
        "checks": int(match.group(2)),
        "failures": int(match.group(3)),
        "failed_cases": int(match.group(4)),
    }


class Runner:
    def __init__(self, output: Path):
        self.output = output.resolve()
        self.logs = self.output / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.failures: list[str] = []
        self.results: dict[str, dict] = {}

    def fail(self, msg: str):
        self.failures.append(msg)
        print(f"FAIL {msg}", flush=True)

    def require(self, cond: bool, msg: str) -> bool:
        if cond:
            print(f"PASS {msg}", flush=True)
        else:
            self.fail(msg)
        return cond

    def run(self, name: str, cmd: list, cwd: Path | None = None, expected: int | None = 0, timeout: int = 300):
        values = wrap_command(cmd)
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}", flush=True)
        try:
            comp = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else None,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            self.fail(f"{name}: execution failed: {exc}")
            self.results[name] = {"exit": -1, "error": str(exc)}
            return None

        (self.logs / f"{name}.log").write_text(
            f"command: {readable}\nexit: {comp.returncode}\n"
            f"--- stdout ---\n{comp.stdout}\n--- stderr ---\n{comp.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        self.results[name] = {
            "command": readable,
            "exit": comp.returncode,
            "stdout": comp.stdout,
            "stderr": comp.stderr,
        }
        if expected is not None and comp.returncode != expected:
            self.fail(
                f"{name}: exit {comp.returncode}, expected {expected}\n"
                f"stderr: {comp.stderr.strip()[-1200:]}"
            )
        elif expected is not None:
            print(f"PASS {name} (exit {comp.returncode})", flush=True)
        return comp


def run_strict_c99_checks(runner: Runner, out: Path, emcc: str) -> dict:
    c99_dir = out / "c99_standalone"
    if c99_dir.exists():
        shutil.rmtree(c99_dir)
    c99_dir.mkdir(parents=True, exist_ok=True)

    # Pure v1.0 TUs MUST compile with ONLY -I engine/extension (zero access to tests/abi_compat headers).
    v10_only_sources = [
        EXT_DIR / "nova_extension.c",
        EXT_DIR / "mock_c99_lang.c",
        HERE / "plugin_v10_heap.c",
    ]
    v1x_sources = [
        HERE / "layout_freeze_c99.c",
        HERE / "host_v1x_c99.c",
        HERE / "plugin_v11_c99.c",
        HERE / "plugin_v12_c99.c",
    ]

    summary = {"emcc": []}
    for label, compiler in (("emcc", emcc),):
        for src in v10_only_sources:
            obj = c99_dir / f"{label}_v10_{src.stem}.o"
            res = runner.run(
                f"c99_{label}_{src.stem}",
                [
                    compiler,
                    "-std=c99",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-I",
                    EXT_DIR,
                    "-c",
                    src,
                    "-o",
                    obj,
                ],
            )
            if res is not None and res.returncode == 0:
                summary[label].append(src.name)
        for src in v1x_sources:
            obj = c99_dir / f"{label}_v1x_{src.stem}.o"
            res = runner.run(
                f"c99_{label}_{src.stem}",
                [
                    compiler,
                    "-std=c99",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-I",
                    HERE,
                    "-I",
                    EXT_DIR,
                    "-c",
                    src,
                    "-o",
                    obj,
                ],
            )
            if res is not None and res.returncode == 0:
                summary[label].append(src.name)
    return summary


def run_emscripten_sanitizer_selfcheck(runner: Runner, out: Path, emcc: str, node: str) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_src = HERE / "asan_oob_probe_c99.c"
    info = {}

    # 1) ASan catches the exact pre-fix whole-struct OOB read on v1.0 short heap table
    old_bug_js = probe_dir / "probe_old_bug_asan.js"
    runner.run(
        "probe_asan_old_bug_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_OLD_BUG",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            old_bug_js,
        ],
    )
    old_bug_run = runner.run("probe_asan_old_bug_run", [node, old_bug_js], expected=None)
    old_combined = (old_bug_run.stdout + "\n" + old_bug_run.stderr) if old_bug_run else ""
    asan_caught = (
        old_bug_run is not None
        and old_bug_run.returncode != 0
        and "AddressSanitizer: heap-buffer-overflow" in old_combined
    )
    runner.require(asan_caught, "Emscripten ASan LIVE: caught pre-fix v1.0->v1.2 heap-buffer-overflow read")
    matched_asan = next(
        (ln.strip() for ln in old_combined.splitlines() if "AddressSanitizer: heap-buffer-overflow" in ln),
        "",
    )

    # 2) ASan passes the fixed bounded prefix copy cleanly
    fixed_js = probe_dir / "probe_fixed_copy_asan.js"
    runner.run(
        "probe_asan_fixed_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_FIXED_COPY",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            fixed_js,
        ],
    )
    fixed_run = runner.run("probe_asan_fixed_run", [node, fixed_js], expected=0)
    fixed_ok = fixed_run is not None and "FIXED_COPY_PASS" in fixed_run.stdout
    runner.require(fixed_ok, "Emscripten ASan PASS: bounded prefix copy passed with 0 OOB and 0 tail bytes")

    # 3) UBSan catches intentional signed integer overflow
    ubsan_js = probe_dir / "probe_ubsan.js"
    runner.run(
        "probe_ubsan_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_UBSAN",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            ubsan_js,
        ],
    )
    ubsan_run = runner.run("probe_ubsan_run", [node, ubsan_js], expected=None)
    ub_combined = (ubsan_run.stdout + "\n" + ubsan_run.stderr) if ubsan_run else ""
    ubsan_caught = (
        ubsan_run is not None
        and ubsan_run.returncode != 0
        and "runtime error: signed integer overflow" in ub_combined
    )
    runner.require(ubsan_caught, "Emscripten UBSan LIVE: caught intentional signed integer overflow")
    matched_ub = next(
        (ln.strip() for ln in ub_combined.splitlines() if "runtime error: signed integer overflow" in ln),
        "",
    )

    info["asan_old_bug_caught"] = asan_caught
    info["asan_old_bug_exit"] = old_bug_run.returncode if old_bug_run else -1
    info["asan_old_bug_diagnostic"] = matched_asan
    info["asan_fixed_copy_pass"] = fixed_ok
    info["ubsan_caught"] = ubsan_caught
    info["ubsan_exit"] = ubsan_run.returncode if ubsan_run else -1
    info["ubsan_diagnostic"] = matched_ub
    return info


def build_and_run_target(
    runner: Runner,
    out: Path,
    name: str,
    cmake: str,
    emcmake: str,
    node: str,
    sanitizer: str = "",
) -> dict:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    cfg_cmd = [
        emcmake,
        "cmake",
        "-S",
        HERE,
        "-B",
        build_dir,
        "-G",
        "Ninja",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cfg_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    runner.run(f"{name}_configure", cfg_cmd)
    runner.run(f"{name}_build", [cmake, "--build", build_dir, "--target", "nova_abi_compat_tests"])

    exe = build_dir / "bin" / "nova_abi_compat_tests.js"
    run_res = runner.run(f"{name}_run", [node, exe])

    stdout = run_res.stdout if run_res is not None else ""
    summary = parse_summary(stdout)
    layout_line = next((ln for ln in normalize_lines(stdout) if ln.startswith("ABI_COMPAT_LAYOUT ")), "")
    runner.require(
        summary is not None and summary["failures"] == 0 and summary["cases"] == 5 and "NOVA_ABI_COMPAT_TESTS PASS" in stdout,
        f"{name} suite summary valid: {summary}",
    )
    return {
        "exit": run_res.returncode if run_res else -1,
        "summary": summary,
        "layout": layout_line,
        "lines_no_layout": [ln for ln in normalize_lines(stdout) if not ln.startswith("ABI_COMPAT_LAYOUT ")],
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT):
        parser.error("Output directory must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    os.environ["TEMP"] = os.environ["TMP"] = str(out)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    if not os.environ.get("EM_CACHE"):
        os.environ["EM_CACHE"] = str(out / "em_cache")

    runner = Runner(out)
    python = sys.executable
    tools = {name: shutil.which(name) for name in ("emcc", "em++", "emcmake", "cmake", "ninja", "node")}
    for label, path in tools.items():
        if path is None:
            runner.fail(f"required tool missing from PATH: {label}")
    if runner.failures:
        return 1

    versions = {}
    for label in ("emcc", "cmake", "ninja", "node"):
        res = runner.run(f"version_{label}", [tools[label], "--version"])
        if res is not None and res.stdout:
            versions[label] = res.stdout.splitlines()[0].strip()
    versions["python"] = sys.version.splitlines()[0].strip()

    # 1. Strict C99 standalone compile checks (emcc)
    c99_summary = run_strict_c99_checks(runner, out, tools["emcc"])

    # 2. Emscripten ASan/UBSan LIVE self-check (old OOB caught vs fixed copy clean)
    selfcheck = run_emscripten_sanitizer_selfcheck(runner, out, tools["emcc"], tools["node"])

    # 3. Full matrix across Emscripten wasm32 Release, wasm32 ASan, wasm32 UBSan (ADR-0021)
    runs = {
        "wasm32_release": build_and_run_target(
            runner, out, "wasm32_release", tools["cmake"], tools["emcmake"], tools["node"]
        ),
        "wasm32_asan": build_and_run_target(
            runner, out, "wasm32_asan", tools["cmake"], tools["emcmake"], tools["node"], sanitizer="address"
        ),
        "wasm32_ubsan": build_and_run_target(
            runner, out, "wasm32_ubsan", tools["cmake"], tools["emcmake"], tools["node"], sanitizer="undefined"
        ),
    }

    # 4. Cross-configuration parity checks (Release vs ASan/UBSan)
    ref_summary = runs["wasm32_release"]["summary"]
    ref_lines = runs["wasm32_release"]["lines_no_layout"]
    for cfg in ("wasm32_asan", "wasm32_ubsan"):
        runner.require(
            runs[cfg]["summary"] == ref_summary,
            f"case/check count parity wasm32_release vs {cfg}: {runs[cfg]['summary']}",
        )
        runner.require(
            runs[cfg]["lines_no_layout"] == ref_lines,
            f"output parity wasm32_release vs {cfg} (excluding pointer-width layout line)",
        )

    for cfg in ("wasm32_release", "wasm32_asan", "wasm32_ubsan"):
        runner.require(
            runs[cfg]["layout"]
            == "ABI_COMPAT_LAYOUT ptr=4 init_req=20 init_v10=28 init_v11=36 init_v12=56 table_req=64 table_v10=64 table_v11=76 table_v12=96",
            f"frozen wasm32 layout exact ({cfg}): {runs[cfg]['layout']}",
        )

    # 5. Repository docs / STL & script tests
    docs_res = runner.run("check_docs", [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"], cwd=REPO_ROOT)
    scripts_res = runner.run(
        "scripts_unittests",
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
    )

    report = {
        "output_root": str(out),
        "versions": versions,
        "strict_c99_compiled": c99_summary,
        "sanitizer_selfcheck": selfcheck,
        "targets": {
            k: {"exit": v["exit"], "summary": v["summary"], "layout": v["layout"]}
            for k, v in runs.items()
        },
        "check_docs_exit": docs_res.returncode if docs_res else -1,
        "check_docs_line": docs_res.stdout.strip().splitlines()[-1] if (docs_res and docs_res.stdout.strip()) else "",
        "scripts_unittests_exit": scripts_res.returncode if scripts_res else -1,
        "failures": runner.failures,
        "result": "PASS" if not runner.failures else "FAIL",
    }
    summary_path = out / "verification_summary.json"
    summary_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    print("----")
    print(f"Summary: {summary_path}")
    print(f"RESULT {report['result']}")
    return 0 if report["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
