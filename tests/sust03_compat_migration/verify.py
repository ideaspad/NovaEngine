#!/usr/bin/env python3
"""Isolated Emscripten WASM verification for SPEC-009 SUST-03:
- Strict C99 static plugin table lifecycle, v1->v2 reload, ABI mismatch/short-struct rejection,
  and REC-06 rollback/re-register;
- Compatibility matrix (C ABI, Reflection ClassDB::CheckCompatibilityWith,
  Interpreter vs AOT script profiles via nova_packaging, and asset binary headers);
- REC-10 multi-program hot-reload migration interruption (incompatible type & OOM),
  old session continuation, and publish-once recovery with 0 leaks;
- Cross-configuration parity across Emscripten wasm32 (Release, ASan, UBSan),
  plus regression check on tests/abi_compat/verify.py, scripts/check_docs.py, and scripts unit tests.

All build trees, binaries, EM_CACHE, and logs stay outside the repo under:
    C:/AA/.temp/NovaEngine/spec009_sust03  (or --output)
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
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/spec009_sust03")
DEFAULT_TOOLCHAIN_ROOT = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

EXPECTED_MARKERS = (
    "SUST03_CASE01 v1_score=10 v2_migrated_score=35 reload_cycles=5 leaks=0",
    "SUST03_C21 identity_rejected=4 last_restore_rejected=1 old_score=20 new_score=30 swaps=1 leaks=0",
    "SUST03_CASE02 bad_major=REJECTED short_struct=REJECTED rec06_rollback=1 rec06_reregister=1 leaks=0",
    "SUST03_CASE03 reflection_compat=OK script_profiles=OK asset_headers=OK leaks=0",
    "SUST03_CASE04 rec10_type_fail=ROLLED_BACK rec10_oom_fail=ROLLED_BACK old_continue=20 publish_once=2,2,2 v2_score=40 leaks=0",
)


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def normalize_lines(text: str) -> list[str]:
    return [ln.rstrip() for ln in text.replace("\r\n", "\n").replace("\r", "\n").splitlines()]


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    if os.name == "nt":
        tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        if not tc_root_raw and DEFAULT_TOOLCHAIN_ROOT.is_dir():
            tc_root_raw = str(DEFAULT_TOOLCHAIN_ROOT)
            env["NOVA_TOOLCHAIN_ROOT"] = tc_root_raw
        existing_path = env.get("PATH", "")
        if tc_root_raw:
            root_path = Path(tc_root_raw)
            candidates = [
                root_path / "emsdk" / "install" / "emscripten",
                root_path / "emsdk" / "install" / "bin",
                root_path / "emsdk" / "upstream" / "emscripten",
                root_path / "emsdk" / "upstream" / "bin",
                root_path,
            ]
            em_cfg = root_path / "emsdk" / ".emscripten"
            if em_cfg.is_file():
                env["EM_CONFIG"] = str(em_cfg)
            tc_parts = [str(p) for p in candidates if p.is_dir()]
            existing_parts = [
                p for p in existing_path.split(os.pathsep)
                if p and not p.strip(' "').upper().startswith("F:")
            ]
            ordered = [*tc_parts, *existing_parts]
        else:
            ordered = [p for p in existing_path.split(os.pathsep) if p]
        seen = set()
        deduped = []
        for entry in ordered:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                deduped.append(entry)
        env["PATH"] = os.pathsep.join(deduped)
    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em_cache")
    if not em_cache_raw:
        lock_file = em_cache / "cache.lock"
        if lock_file.exists():
            try:
                lock_file.unlink()
            except OSError:
                pass
        seed_candidates = []
        if env.get("NOVA_TOOLCHAIN_ROOT"):
            tc = Path(env["NOVA_TOOLCHAIN_ROOT"])
            seed_candidates.extend([
                tc / "emsdk" / "install" / "emscripten" / "cache",
                tc / "emsdk" / "upstream" / "emscripten" / "cache",
            ])
        if not (em_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file():
            if em_cache.exists():
                shutil.rmtree(em_cache, ignore_errors=True)
            seeded = False
            for seed in seed_candidates:
                if (seed / "sysroot" / "lib").is_dir():
                    shutil.copytree(
                        seed,
                        em_cache,
                        ignore=shutil.ignore_patterns("cache.lock", "build"),
                        dirs_exist_ok=True,
                    )
                    seeded = True
                    break
            if not seeded:
                em_cache.mkdir(parents=True, exist_ok=True)
    else:
        em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    env["EM_WORKAROUND_PYTHON_BUG_34780"] = "1"
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def parse_summary(text: str) -> dict | None:
    match = re.search(
        r"NOVA_SUST03_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)",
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
    def __init__(self, out: Path, env: dict[str, str]):
        self.out = out
        self.env = env
        self.logs = out / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.checks: list[dict] = []
        self.failures: list[str] = []

    def require(self, cond: bool, msg: str) -> bool:
        self.checks.append({"ok": bool(cond), "message": msg})
        if cond:
            print(f"PASS {msg}", flush=True)
        else:
            print(f"FAIL {msg}", flush=True)
            self.failures.append(msg)
        return bool(cond)

    def run(self, name: str, cmd: list, cwd: Path | None = None, expected: int | None = 0, timeout: int = 300):
        values = wrap_command(cmd)
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}", flush=True)
        try:
            comp = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else None,
                env=self.env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            self.require(False, f"{name}: execution failed: {exc}")
            return None
        (self.logs / f"{name}.log").write_text(
            f"command: {readable}\nexit: {comp.returncode}\n"
            f"--- stdout ---\n{comp.stdout}\n--- stderr ---\n{comp.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        if expected is not None:
            ok = comp.returncode == expected
            detail = "" if ok else f" stderr={comp.stderr.strip()[-800:]}"
            self.require(ok, f"{name} (exit={comp.returncode}, expected={expected}){detail}")
        return comp


def build_and_run_target(
    runner: Runner,
    out: Path,
    name: str,
    tools: dict[str, str],
    sanitizer: str = "",
) -> dict:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    cfg_cmd = [
        tools["emcmake"],
        tools["cmake"],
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

    runner.run(f"{name}_configure", cfg_cmd, timeout=600)
    runner.run(f"{name}_build", [tools["cmake"], "--build", build_dir, "--target", "nova_sust03_tests", "--parallel", "6"], timeout=600)

    plugin_archive = build_dir / "libnova_sust03_plugins_static.a"
    runner.require(plugin_archive.is_file(), f"{name} built static C99 plugin archive")
    if plugin_archive.is_file() and tools.get("llvm-nm"):
        nm_res = runner.run(f"{name}_nm_plugins", [tools["llvm-nm"], "-C", plugin_archive])
        nm_out = nm_res.stdout if nm_res else ""
        has_entries = all(
            sym in nm_out
            for sym in (
                "nova_sust03_v1_entry",
                "nova_sust03_v2_entry",
                "nova_sust03_bad_major_entry",
                "nova_sust03_short_struct_entry",
                "nova_sust03_partial_fail_entry",
                "nova_sust03_rec06_ok_entry",
            )
        )
        runner.require(has_entries, f"{name} static C99 plugin archive exports all 6 entries")

    exe = build_dir / "bin" / "nova_sust03_tests.js"
    run_res = runner.run(f"{name}_run", [tools["node"], exe])

    stdout = run_res.stdout if run_res is not None else ""
    summary = parse_summary(stdout)
    lines = normalize_lines(stdout)
    runtime_line = next((ln for ln in lines if ln.startswith("SUST03_RUNTIME ")), "")
    runner.require(
        summary is not None
        and summary["cases"] == 4
        and summary["failures"] == 0
        and summary["failed_cases"] == 0
        and "NOVA_SUST03_TESTS PASS" in stdout,
        f"{name} suite summary valid: {summary}",
    )
    for marker in EXPECTED_MARKERS:
        runner.require(marker in lines, f"{name} marker: {marker}")

    return {
        "exit": run_res.returncode if run_res else -1,
        "summary": summary,
        "runtime": runtime_line,
        "lines_no_runtime": [ln for ln in lines if not ln.startswith("SUST03_RUNTIME ")],
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--skip-abi-regression", action="store_true")
    args = parser.parse_args(argv)
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT):
        parser.error("--output must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)
    runner = Runner(out, env)

    tools = {
        name: shutil.which(name, path=env.get("PATH"))
        for name in ("emcc", "em++", "emcmake", "llvm-nm", "cmake", "ninja", "node")
    }
    for req in ("emcc", "em++", "emcmake", "cmake", "ninja", "node"):
        runner.require(tools[req] is not None, f"tool available: {req} -> {tools[req]}")
    if runner.failures:
        return 1

    versions = {"python": sys.version.splitlines()[0].strip()}
    for label in ("emcc", "cmake", "ninja", "node"):
        res = runner.run(f"version_{label}", [tools[label], "--version"])
        if res is not None and res.stdout:
            versions[label] = res.stdout.splitlines()[0].strip()

    # 1. Zero-STL source scan on tests/sust03_compat_migration
    stl_pattern = re.compile(
        r"std::(?!(?:move|forward|swap)\b)|#include\s*<(?:vector|map|array|string|memory|algorithm|span|optional|"
        r"functional|unordered_map|unordered_set|set|list|deque|thread|mutex|chrono|iostream|sstream|"
        r"fstream|filesystem|regex|variant|any)>"
    )
    src_files = sorted([*HERE.glob("*.c"), *HERE.glob("*.h"), *HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    stl_violations = []
    for path in src_files:
        m = stl_pattern.search(path.read_text(encoding="utf-8"))
        if m:
            stl_violations.append(f"{path.name}: {m.group(0)}")
    runner.require(not stl_violations and len(src_files) == 8,
                   f"zero-STL source scan files={len(src_files)} violations={len(stl_violations)}")

    # 2. Build & run 3 Emscripten WASM configurations (Release + ASan + UBSan)
    runs = {
        "wasm32_release": build_and_run_target(runner, out, "wasm32_release", tools),
        "wasm32_asan": build_and_run_target(runner, out, "wasm32_asan", tools, sanitizer="address"),
        "wasm32_ubsan": build_and_run_target(runner, out, "wasm32_ubsan", tools, sanitizer="undefined"),
    }

    # 3. Cross-configuration parity checks
    ref_summary = runs["wasm32_release"]["summary"]
    ref_lines = runs["wasm32_release"]["lines_no_runtime"]
    for cfg in ("wasm32_release", "wasm32_asan", "wasm32_ubsan"):
        runner.require(runs[cfg]["runtime"] == "SUST03_RUNTIME plugin_mode=wasm_static ptr=4",
                       f"{cfg} runtime mode verified: {runs[cfg]['runtime']}")
    for cfg in ("wasm32_asan", "wasm32_ubsan"):
        runner.require(runs[cfg]["summary"] == ref_summary,
                       f"case/check parity wasm32_release vs {cfg}: {runs[cfg]['summary']}")
        runner.require(runs[cfg]["lines_no_runtime"] == ref_lines,
                       f"normalized output parity wasm32_release vs {cfg}")

    # 4. Regression gate: tests/abi_compat/verify.py
    abi_exit = 0
    if not args.skip_abi_regression:
        abi_out = out / "abi_compat_regression"
        abi_res = runner.run(
            "abi_compat_regression",
            [sys.executable, "-B", REPO_ROOT / "tests" / "abi_compat" / "verify.py", "--output", abi_out],
            cwd=REPO_ROOT,
            timeout=600,
        )
        abi_exit = abi_res.returncode if abi_res else -1

    # 5. Repository docs/STL & scripts unittest gates
    docs_res = runner.run("check_docs", [sys.executable, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT)
    unit_res = runner.run(
        "scripts_unittests",
        [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
    )
    unit_text = (unit_res.stdout + "\n" + unit_res.stderr) if unit_res else ""
    ran_m = re.search(r"Ran (\d+) tests?", unit_text)
    ran_count = int(ran_m.group(1)) if ran_m else 0
    runner.require(ran_count >= 54 and "OK" in unit_text, f"scripts unittests count={ran_count}")

    report = {
        "task": "SPEC-009 SUST-03",
        "output_root": str(out),
        "toolchain_root": env.get("NOVA_TOOLCHAIN_ROOT", ""),
        "em_cache": env.get("EM_CACHE", ""),
        "versions": versions,
        "targets": {
            k: {
                "exit": v["exit"],
                "summary": v["summary"],
                "runtime": v["runtime"],
            }
            for k, v in runs.items()
        },
        "abi_compat_regression_exit": abi_exit,
        "check_docs_exit": docs_res.returncode if docs_res else -1,
        "check_docs_line": docs_res.stdout.strip().splitlines()[-1] if (docs_res and docs_res.stdout.strip()) else "",
        "scripts_unittests_exit": unit_res.returncode if unit_res else -1,
        "scripts_unittests_count": ran_count,
        "checks_total": len(runner.checks),
        "checks_passed": sum(1 for c in runner.checks if c["ok"]),
        "failures": runner.failures,
        "result": "PASS" if not runner.failures else "FAIL",
    }
    summary_path = out / "verification_summary.json"
    summary_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={report['checks_passed']}/{report['checks_total']} failures={len(runner.failures)}")
    print(f"Summary: {summary_path}")
    print(f"RESULT {report['result']}")
    return 0 if report["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
